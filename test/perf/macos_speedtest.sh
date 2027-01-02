#!/bin/bash
# The speedtest's sweep on macOS, on two mounts of one volume at the same time:
# by this client through FSKit, and by Apple's AFP client. The server is on this
# host, and 1 ms is added each way. Every size and operation runs on one mount
# and then on the other, and the one that is first changes each time.
#
# usage: macos_speedtest.sh sweep|count VOLUME SHARE FOLDER
# VOLUME lets guests in, and SHARE is its folder on this host, on which the sweep
# mounts a RAM disk. FOLDER gets client.csv, apple.csv, and the run's checks in
# notes.md. NETATALK_REF names the server's commit.
# After a sweep, count puts the TCP segments of a file on each mount in
# segments-client.txt and segments-apple.txt, which the sweep leaves empty.
set -eu

: "${CI:?This changes the rules of the firewall, so it runs on a CI runner alone}"

task=$1
volume=$2
share=$3
out=$4
client=/Volumes/speed-client
apple=/private/tmp/speed-apple
port=548
runs=20
sizes="0.00390625 0.0078125 0.015625 0.03125 0.0625 0.125 0.25 0.5 1 2 4 8 16 32 64 128 256"

# Five TCP connects to the server, in ms
connects() {
    perl -MIO::Socket::INET -MTime::HiRes=time -e '
        for (1 .. 5) {
            my $began = time;
            IO::Socket::INET->new("127.0.0.1:$ARGV[0]") or die "no server on port $ARGV[0]\n";
            printf "%.1f\n", (time - $began) * 1000;
        }' "$port"
}

median() {
    sort -n | awk '{ value[NR] = $1 } END { print value[int((NR + 1) / 2)] }'
}

# How many runs took over three times the median of their size and operation, and
# 10 ms beyond it, of how many. usage: stalled FILE
stalled() {
    local file=$1
    awk -F, '
        $2 ~ /^[0-9]+$/ { took[++n] = $4; next }
        $1 ~ /_median$/ {
            for (i = 1; i <= n; i++) stalled += took[i] > 3 * $4 && took[i] > $4 + 10000
            runs += n
            n = 0
        }
        END { print stalled + 0 " of " runs }' "$file"
}

# Add so many ms each way on the server's port. usage: delay MS
delay() {
    local ms=$1
    sudo dnctl pipe 1 config delay "$ms"
    sudo dnctl pipe 2 config delay "$ms"
}

# Stop where a TCP connect is too quick for that delay. usage: delayed MS
delayed() {
    local ms=$1 connect
    connect=$(connects | median)
    awk "BEGIN { exit !($connect >= 1.8 * $ms) }" || {
        echo "The link is not delayed by $ms ms: a TCP connect took $connect ms" >&2
        exit 1
    }
}

# A timed write ends with close(2), so the server must have every byte by then.
# With 20 ms each way, one that is still on its way is not in its folder yet.
# usage: closes_late FOLDER
closes_late() {
    local folder=$1
    perl -e '
        my ($mounted, $served) = map {"$_/closed"} @ARGV;
        for my $length (4096, 1 << 24) {
            my $bytes = pack("N*", 1 .. $length / 4);
            open(my $file, ">:raw", $mounted) or die "$mounted: $!\n";
            (syswrite($file, $bytes) // 0) == $length && close($file) or die "write to $mounted: $!\n";
            my $got = "";
            open($file, "<:raw", $served) and read($file, $got, $length + 1);
            $got eq $bytes or die "close(2) on $mounted returns before the server has every byte\n";
            unlink $mounted;
        }' "$folder" "$share"
}

mount_client() {
    afpc fs mount -a guest -O backend=fskit,nobrowse "127.0.0.1:$volume" "$client" < /dev/null
}

mount_apple() {
    mount_afp -s -o nobrowse "afp://127.0.0.1/$volume" "$apple"
}

# CPU seconds of macFUSE's file system extension
extension_time() {
    ps -A -o time= -o comm= \
        | awk '/io\.macfuse\..*fsmodule/ { split($1, t, ":"); sum += t[1] * 60 + t[2] } END { print sum + 0 }'
}

# Note every 2 s, once a turn has taken 30 s, what the server's connections have to
# receive and to send: a lost session shows there at which end its data waited.
# No turn of Apple's client takes that long unless it hangs, so note first where
# the server's processes are, in the kernel too, from the newest, which serves that
# client. usage: watch_turn NAME
watch_turn() {
    local name=$1 process
    sleep 30

    if [[ "$name" = apple ]]; then
        for process in $(pgrep -x afpd | sort -rn); do
            sudo spindump "$process" 1 100 -onlyTarget -noFile -noBinary | sed '/Binary Images:/,$d'
        done
    fi

    while :; do
        date +%T
        netstat -an -p tcp | grep "\.$port .*ESTABLISHED" || true
        sleep 2
    done
}

# One size and operation on one mount. A turn that fails adds no rows.
# usage: turn NAME FOLDER OPERATION MIB
turn() {
    local name=$1 folder=$2 operation=$3 mib=$4 watch status=0
    mount | grep -q " on $folder " || {
        echo "There is no volume on $folder" >&2
        return 1
    }

    connects >> "$out/connects"
    watch_turn "$name" > "$queues" 2>&1 &
    watch=$!
    vfs_speedtest -c -n "$runs" -f "$operation" -z "$mib" -P "$folder" > "$rows" || status=$?
    { kill "$watch" && wait "$watch"; } 2> /dev/null || true

    if [[ "$status" -ne 0 ]]; then
        cat "$queues"
        return 1
    fi

    cat "$rows" >> "$out/$name.csv"
}

# A turn, and once more on a new mount where it fails: Apple's client can lose its
# session, and then does not get it back. usage: sweep NAME FOLDER OPERATION MIB
sweep() {
    local name=$1 folder=$2 operation=$3 mib=$4

    if turn "$name" "$folder" "$operation" "$mib"; then
        return
    fi

    echo "::warning::$operation, $mib MiB, failed on $folder and runs again on a new mount"
    repeated="$repeated $name"
    umount -f "$folder" || true
    rm -rf "$share"/*Test-*

    # Right after a lost mount macOS can call the folder busy
    for _ in {1..12}; do
        "mount_$name" && break
        sleep 5
    done

    turn "$name" "$folder" "$operation" "$mib"
}

# How many turns ran again. usage: again NAME
again() {
    local name=$1
    tr ' ' '\n' <<< "$repeated" | grep -cx "$name" || true
}

# TCP's statistics, which macOS gives to root alone
tcp_statistics() {
    sudo netstat -s -p tcp
}

# What the sweep added to them, and dummynet's counters. A link that loses or
# reorders packets shows there.
link_counters() {
    echo "*** TCP's statistics, grown by:"
    tcp_statistics | awk '
        { text = $0; gsub(/[0-9]+/, "#", text) }
        NR == FNR { was[text] = $1; next }
        $1 != was[text] { print $1 - was[text], substr($0, index($0, $2)) }' "$tcp_before" -
    echo "*** dummynet's pipe to the server, the one that dnctl shows:"
    sudo dnctl show
}

# The limits that this script, the server and the client run under. A hosted runner
# starts the job's programs in the class "utility", at priority 20 where a user's
# have 31. Their I/O is of tier 1: macOS puts such a program to sleep for 40 ms when
# it uses a device that one of tier 0 has just used. A user's programs are never held
# back, so the job switches that off as it starts.
limits() {
    local process
    echo "*** The limits of the programs:"
    sysctl debug.lowpri_throttle_enabled

    for process in $$ $(pgrep 'afpd|afpfsd'); do
        echo "$(ps -o pri= -o comm= -p "$process")," \
            "$(sudo taskinfo "$process" | grep -E 'eff (qos clamp|iotier)' | xargs)"
    done
}

on_client() {
    sweep client "$client" "$@"
}

# FSKit workaround (macfuse/macfuse#1246): macFUSE's extension can stay busy after
# heavy writes, and would slow Apple's client. It has nothing to do in these turns,
# so count the ones in which it was busy.
on_apple() {
    local before after began=$SECONDS
    before=$(extension_time)
    sweep apple "$apple" "$@"
    after=$(extension_time)
    turns=$((turns + 1))

    if awk "BEGIN { exit !($after - $before > 0.1 + ($SECONDS - $began) / 10) }"; then
        busy=$((busy + 1))
    fi
}

# The TCP segments of a file on one mount, made again for that, as a connection
# keeps the segment size that it began with. usage: count_on NAME FOLDER
count_on() {
    local name=$1 folder=$2 counted
    counted=$(mktemp)

    if umount "$folder" && sudo ifconfig lo0 mtu 1500 && "mount_$name" \
        && sh "$(dirname "$0")/count_segments.sh" "$folder" "$share" "$port" > "$counted"; then
        cat "$counted"
        mv "$counted" "$out/segments-$name.txt"
    else
        echo "::warning::The TCP segments on $folder were not counted"
    fi
}

if [[ "$task" = count ]]; then
    count_on client "$client"
    count_on apple "$apple"
    exit
fi

mkdir -p "$out" "$apple"
# 1 GiB of memory for the server's files, as a sweep writes some 40 GiB: the speed
# of a hosted runner's disk stays out of the figures.
disk=$(hdiutil attach -nomount ram://2097152 | awk '{ print $1 }')
newfs_hfs -U "$(id -u)" -G "$(id -g)" "$disk"
sudo mount -t hfs -o nobrowse "$disk" "$share"
mount_client
mount_apple

delay 20
sudo pfctl -q -f - << EOF
dummynet in quick on lo0 proto tcp from any to any port $port pipe 1
dummynet in quick on lo0 proto tcp from any port $port to any pipe 2
EOF
sudo pfctl -q -E
delayed 20
closes_late "$client"
closes_late "$apple"
delay 1
delayed 1

turns=0
busy=0
repeated=
rows=$(mktemp)
queues=$(mktemp)
tcp_before=$(mktemp)
tcp_statistics > "$tcp_before"
trap link_counters EXIT
limits

for size in $sizes; do
    for operation in Read Write Copy; do
        case $((turns % 2)) in
            0)
                on_client "$operation" "$size"
                on_apple "$operation" "$size"
                ;;
            *)
                on_apple "$operation" "$size"
                on_client "$operation" "$size"
                ;;
        esac

        echo "$operation, $size MiB, mean MB/s: $(tail -1 "$out/client.csv" | cut -d, -f3)," \
            "Apple's client $(tail -1 "$out/apple.csv" | cut -d, -f3)"
    done
done

cat > "$out/notes.md" << EOF
Server: netatalk \`$NETATALK_REF\` · priority of the job's programs: $(ps -o pri= -p $$ | xargs), a user's have 31 · \
TCP connect: $(median < "$out/connects") ms \
($(sort -n "$out/connects" | head -1) to $(sort -n "$out/connects" | tail -1)) · \
macFUSE's extension was busy in $busy of the $turns turns of Apple's client · \
runs that stalled, over three times their median and 10 ms beyond it: $(stalled "$out/client.csv"), \
Apple's client $(stalled "$out/apple.csv") · \
turns that ran again on a new mount: $(again client), Apple's client $(again apple)
EOF
cat "$out/notes.md"
: > "$out/segments-client.txt"
: > "$out/segments-apple.txt"
