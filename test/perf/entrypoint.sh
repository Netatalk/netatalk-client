#!/bin/sh

# Netatalk Client performance container entrypoint
# Copyright (C) 2026 Andy Lemin (andylemin)
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# Starts the Netatalk server of the base image through the testsuite
# entrypoint, mounts its volume with this image's afpfsd and, when MOUNTS
# names smb, exports the same directory through Samba and mounts it with the
# kernel CIFS client. One benchmark runs over each mount in turn and writes
# its CSV into the /results directory the caller mounts:
#   TESTSUITE=lan     vfs_lantest    -> /results/lantest-<mount>.csv
#   TESTSUITE=speed   vfs_speedtest  -> /results/speedtest-<mount>.csv
#   TESTSUITE=pipeline afp_pipeline  -> /results/pipeline-<rate>-<delay>.csv, -net.csv
#   TESTSUITE=window   dd            -> /results/window-<rate>-<delay>.csv
# The pipeline suite mounts nothing: afp_pipeline looks up the share's files
# from a client network namespace over a veth pair that tc netem shapes; it
# needs --privileged and the host kernel's sch_netem. The window suite mounts
# the share from that namespace once per window, times dd's buffered writes
# and reads of a file through the mount, and compares the bytes read.
# With FLAMEGRAPH set, perf samples the afpfsd processes during the AFP run
# and writes /results/flamegraph.svg.
#
# Environment, beyond the server variables the testsuite entrypoint takes
# (AFP_USER, AFP_PASS, AFP_GROUP, SHARE_NAME, the afp.conf knobs and
# AFP_SERVER_CPUS, which pins smbd as well):
#   TESTSUITE            lan | speed | pipeline | window (required)
#   MOUNTS               lan, speed: afp, smb, or both in run order (default afp)
#   AFP_TEST_ITERATIONS  iterations, or measured runs per size (default 10);
#                        pipeline: lookups per window (default 1024)
#   AFP_SUBTESTS         speed operations (default Read,Write,Copy,ServerCopy)
#   AFP_VERSION_LABEL    lan, speed: AFP version the mount requests (default 3.4)
#   AFP_TEST_CPUS        taskset list for afpfsd and the benchmark
#   AFP_TEST_DELAY_MS    lan, speed: ms each packet waits on loopback, decimals
#                        allowed (default none; needs the host's sch_netem)
#   TEST_FLAGS           lan, speed: flags placed before the benchmark's own
#   FLAMEGRAPH           lan, speed: profile afpfsd; PERF_FREQ sets the rate (907 Hz)
#   SMB_PORT             lan, speed: smbd port (default 445)
#   RATE                 pipeline, window: the link's rates, comma-separated
#                        (default 10gbit; window: 1gbit)
#   DELAY                pipeline, window: the one-way delays asked of netem,
#                        comma-separated (default 1ms; window: 1ms,5ms)
#   MTU                  pipeline, window: the veth MTU (default 1500)
#   AFP_TEST_WINDOWS     pipeline, window: the windows run
#                        (default 1,2,4,8,16,32; window: 1,2,4,8,16)
#   AFP_TEST_CHUNKS      window: dd's block sizes in KiB (default 32,256,1024)
#   AFP_TEST_SIZE        window: the file's MiB (default 64)

set -eu

RESULTS=/results
# The window suite's file as it is written, and as it is read back.
WINDOW_SRC=/tmp/window-written.bin
WINDOW_BACK=/tmp/window-read.bin
AFP_MNT=/mnt/afpfs
SMB_MNT=/mnt/smb
SMB_PORT="${SMB_PORT:-445}"
FLAMEGRAPH_DIR=/opt/FlameGraph
PERF_FREQ="${PERF_FREQ:-907}"
SERVER_PIN=""
PIN=""
PERF_PID=""
RC=0

fatal() {
    echo "FATAL: $*" >&2
    exit 1
}

start_profiling() {
    pids=$(pgrep afpfsd | tr '\n' ',' | sed 's/,$//')
    [ -n "$pids" ] || fatal "no afpfsd process to profile"
    echo "*** perf record on afpfsd PIDs $pids at $PERF_FREQ Hz" >&2
    perf record --inherit -F "$PERF_FREQ" --call-graph dwarf -p "$pids" \
        -o /tmp/perf.data &
    PERF_PID=$!
    sleep 1
}

# Folded stacks, the SVG, the ten busiest leaf functions and the share of
# samples whose leaf is a symbol of afpfsd or libafpclient.
stop_profiling() {
    kill -INT "$PERF_PID" 2> /dev/null || true
    wait "$PERF_PID" 2> /dev/null || true
    sync
    [ -f /tmp/perf.data ] || fatal "perf record left no data"
    perf script -i /tmp/perf.data > /tmp/perf.script
    "$FLAMEGRAPH_DIR/stackcollapse-perf.pl" /tmp/perf.script > /tmp/perf.folded
    "$FLAMEGRAPH_DIR/flamegraph.pl" \
        --title "Netatalk Client afpfsd flamegraph, $TESTSUITE on the Netatalk (AFP) FUSE mount, $(date -u '+%Y-%m-%d %H:%M UTC')" \
        --subtitle "release build with -g, perf @ ${PERF_FREQ} Hz, DWARF unwinding" \
        /tmp/perf.folded > /tmp/flamegraph.svg
    echo "*** Folded stacks: $(wc -l < /tmp/perf.folded) unique stacks"
    awk '{
            count = $NF
            stack = $0
            sub(/ [0-9]+$/, "", stack)
            n = split(stack, parts, ";")
            totals[parts[n]] += count
         }
         END { for (f in totals) print totals[f], f }' /tmp/perf.folded \
        | sort -rn | head -10 > /tmp/leaves
    while read -r cnt fn; do
        echo "FLAMEGRAPH_LEAF: $cnt $fn"
    done < /tmp/leaves
    nm /usr/local/bin/afpfsd /usr/local/lib/libafpclient.so* \
        | awk '/^[0-9a-f]+ [TtWw] / { print $3 }' | sort -u > /tmp/client_syms
    awk -v symfile=/tmp/client_syms '
        BEGIN { while ((getline s < symfile) > 0) syms[s] = 1 }
        {
            count = $NF
            stack = $0
            sub(/ [0-9]+$/, "", stack)
            n = split(stack, parts, ";")
            total += count
            if (parts[n] in syms) self += count
        }
        END {
            printf "FLAMEGRAPH_SELF_TIME: %.1f%%\n",
                (total > 0 ? 100 * self / total : 0)
        }' /tmp/perf.folded
    cp /tmp/flamegraph.svg "$RESULTS/flamegraph.svg"
}

mount_afp() {
    mkdir -p "$AFP_MNT"
    # The manager logs this line after its socket listens; afpc probed
    # before that would start a second, unpinned manager of its own.
    # shellcheck disable=SC2086
    $PIN afpfsd --foreground --manager --logmethod stdout 2>&1 | tee /tmp/afpfsd.log >&2 &
    wait_for 10 grep -q "Starting manager daemon on" /tmp/afpfsd.log \
        || fatal "afpfsd did not start"
    afpc fs mount -u "$AFP_USER" -p "$AFP_PASS" -a dhx2 \
        -f "${AFP_VERSION_LABEL:-3.4}" "127.0.0.1:$SHARE_NAME" "$AFP_MNT" >&2 \
        || fatal "AFP mount failed"
    mountpoint -q "$AFP_MNT" || fatal "$AFP_MNT is not a mount"
}

unmount_afp() {
    afpc fs unmount "$AFP_MNT" >&2 || echo "WARNING: unmount of $AFP_MNT failed" >&2
    afpc fs exit >&2 || true
}

# Samba exports the directory the AFP volume serves, with the Apple
# interoperability modules a Mac-serving Samba carries and Samba's default
# locking and caching; the AFP user gets the same password.
mount_smb() {
    mkdir -p "$SMB_MNT" /var/log/samba /var/lib/samba/private /run/samba /etc/samba
    cat << EOF > /etc/samba/smb.conf
[global]
    security = user
    map to guest = never
    smb ports = $SMB_PORT
    log file = /var/log/samba/smbd.log
    log level = 1
    ea support = yes
    vfs objects = catia fruit streams_xattr
    # the kernel deletes a file it still holds under a hidden .__smb name,
    # which fruit's default veto of ._ names turns into EIO
    fruit:veto_appledouble = no

[$SHARE_NAME]
    path = ${NETATALK_SHARE_DIR:-/mnt/afpshare}
    read only = no
    valid users = $AFP_USER
EOF
    printf '%s\n%s\n' "$AFP_PASS" "$AFP_PASS" | smbpasswd -a -s "$AFP_USER" >&2 \
        || fatal "smbpasswd could not add $AFP_USER"
    # shellcheck disable=SC2086
    $SERVER_PIN smbd --daemon
    wait_for 30 afp_listening "$SMB_PORT" 127.0.0.1 || fatal "smbd did not start"
    mount -t cifs "//127.0.0.1/$SHARE_NAME" "$SMB_MNT" \
        -o "user=$AFP_USER,pass=$AFP_PASS,port=$SMB_PORT,vers=3.1.1" \
        || fatal "CIFS mount failed; the host kernel needs the cifs module"
}

unmount_smb() {
    umount "$SMB_MNT" || echo "WARNING: unmount of $SMB_MNT failed" >&2
}

# One suite over the mount at $1, named $2; its CSV is /results/$STEM-$2.csv.
run_suite() {
    mnt="$1"
    name="$2"
    out="$RESULTS/$STEM-$name.csv"
    set +e
    case "$TESTSUITE" in
        lan)
            # shellcheck disable=SC2086
            $PIN vfs_lantest ${TEST_FLAGS:-} -n "${AFP_TEST_ITERATIONS:-10}" \
                -P "$mnt" > "$out"
            ;;
        speed)
            # shellcheck disable=SC2086
            $PIN vfs_speedtest ${TEST_FLAGS:-} -n "${AFP_TEST_ITERATIONS:-10}" \
                -f "${AFP_SUBTESTS:-Read,Write,Copy,ServerCopy}" -P "$mnt" > "$out"
            ;;
        *)
            fatal "TESTSUITE must be lan or speed"
            ;;
    esac
    rc=$?
    set -e
    echo "==== $TESTSUITE over $name completed (exit code: $rc) ====" >&2
    [ "$rc" -eq 0 ] || RC=$rc
}

# The pipeline suite's link: a veth pair into a client namespace, whose
# counters, without offloads or IPv6, hold the session's packets alone.
SRV_IP=10.99.0.1
CLI_IP=10.99.0.2
NS=perfcli
FILES=64

make_link() {
    ip netns add "$NS" || fatal "no network namespace could be made; run with --privileged"
    ip link add v-srv type veth peer name v-cli
    ip link set v-cli netns "$NS"
    [ ! -e /proc/sys/net/ipv6/conf/v-srv/disable_ipv6 ] \
        || echo 1 > /proc/sys/net/ipv6/conf/v-srv/disable_ipv6
    ip netns exec "$NS" sh -c '[ ! -e /proc/sys/net/ipv6/conf/v-cli/disable_ipv6 ] \
        || echo 1 > /proc/sys/net/ipv6/conf/v-cli/disable_ipv6'
    ip addr add "$SRV_IP/24" dev v-srv
    ip link set v-srv up mtu "${MTU:-1500}"
    ip netns exec "$NS" ip addr add "$CLI_IP/24" dev v-cli
    ip netns exec "$NS" ip link set v-cli up mtu "${MTU:-1500}"
    ip netns exec "$NS" ip link set lo up
    ethtool -K v-srv tso off gso off gro off > /dev/null
    ip netns exec "$NS" ethtool -K v-cli tso off gso off gro off > /dev/null
}

shape_link() {
    link_rate="$1"
    link_delay="$2"
    tc qdisc replace dev v-srv root netem rate "$link_rate" delay "$link_delay" \
        || fatal "tc netem is unusable; the host kernel needs sch_netem"
    ip netns exec "$NS" tc qdisc replace dev v-cli root netem rate "$link_rate" delay "$link_delay"
    # The first exchange resolves the two addresses.
    ip netns exec "$NS" ping -c 1 -W 10 "$SRV_IP" > /dev/null 2>&1 \
        || fatal "the server's end of the shaped veth does not answer"
    round_trip=$(ip netns exec "$NS" ping -c 10 -i 0.2 -q "$SRV_IP" \
        | sed -n 's|^.*min/avg/max[^=]*= *[0-9.]*/\([0-9.]*\)/.*$|\1|p')
    [ -n "$round_trip" ] || fatal "ping gave no round trip over the shaped veth"
}

unshape_link() {
    ip netns del "$NS" 2> /dev/null || true
}

# Whether the link is idle: no connection of the namespace is open, and
# neither end's netem holds a packet.
link_idle() {
    [ -z "$(ip netns exec "$NS" ss -Htan | grep -v TIME-WAIT)" ] \
        && tc -s qdisc show dev v-srv | grep -q 'backlog 0b 0p' \
        && ip netns exec "$NS" tc -s qdisc show dev v-cli | grep -q 'backlog 0b 0p'
}

# The client veth's tx_packets tx_bytes rx_packets rx_bytes once the link is
# idle, polled for 30 s at most. A busy link or an unreadable counter fails.
veth_counters() {
    if ! wait_for 30 link_idle; then
        {
            echo "the pipeline suite's link is not idle after 30 s; its connections and queues:"
            ip netns exec "$NS" ss -Htan
            tc -s qdisc show dev v-srv
            ip netns exec "$NS" tc -s qdisc show dev v-cli
        } >&2
        return 1
    fi

    counters=

    for f in tx_packets tx_bytes rx_packets rx_bytes; do
        counter=$(ip netns exec "$NS" cat "/sys/class/net/v-cli/statistics/$f") || counter=

        case "$counter" in
            '' | *[!0-9]*)
                echo "the pipeline suite cannot read the client veth's $f counter" >&2
                return 1
                ;;
            *) ;;
        esac

        counters="$counters$counter "
    done

    echo "$counters"
}

# One afp_pipeline run in the client namespace, the veth's counters around it
# in $before and $after. usage: pipeline_run LOOKUPS WINDOW CSV LOG
pipeline_run() {
    run_lookups="$1"
    run_window="$2"
    run_csv="$3"
    run_log="$4"
    run_rc=0
    before=$(veth_counters) || return 1
    # shellcheck disable=SC2086
    ip netns exec "$NS" $PIN afp_pipeline -n "$run_lookups" -k "$FILES" -w "$run_window" \
        -u "$AFP_USER" -p "$AFP_PASS" "$SRV_IP" "$SHARE_NAME" pipeline \
        > "$run_csv" 2>> "$run_log" || run_rc=$?
    after=$(veth_counters) || return 1
    return "$run_rc"
}

# One run per window at one rate and delay. A run with no timed lookups comes
# first: its counters come off every window's before the division.
run_pipeline_at() {
    rate="$1"
    delay="$2"
    name="pipeline-$rate-$delay"
    out="$RESULTS/$name.csv"
    net="$RESULTS/$name-net.csv"
    log="$RESULTS/$name-stderr.log"
    shape_link "$rate" "$delay"
    echo "==== link at $rate, $delay one way asked: a round trip of $round_trip ms ====" >&2
    : > "$log"
    echo "window,lookups,tx_packets,tx_bytes,rx_packets,rx_bytes,tx_packets_per_lookup,rx_packets_per_lookup,tx_bytes_per_lookup,rx_bytes_per_lookup,round_trip_ms" > "$net"

    if ! pipeline_run 0 1 "$out" "$log"; then
        cat "$log" >&2
        fatal "the run with no timed lookups failed (afp_pipeline's exit code: $run_rc)"
    fi

    fixed="$before $after"

    for w in $(echo "${AFP_TEST_WINDOWS:-1,2,4,8,16,32}" | tr ',' ' '); do
        rc=0
        pipeline_run "$lookups" "$w" "/tmp/pipeline-$w.csv" "$log" || rc=$?
        echo "==== pipeline window $w at $rate, $delay one way completed (exit code: $rc) ====" >&2

        if [ "$rc" -ne 0 ]; then
            RC=$rc
            continue
        fi

        tail -n +2 "/tmp/pipeline-$w.csv" >> "$out"
        echo "$fixed $before $after" | LC_ALL=C awk -v w="$w" -v n="$lookups" -v rt="$round_trip" '{
            tp = $13 - $9; tb = $14 - $10; rp = $15 - $11; rb = $16 - $12
            ftp = $5 - $1; ftb = $6 - $2; frp = $7 - $3; frb = $8 - $4
            printf "%s,%s,%d,%d,%d,%d,%.3f,%.3f,%.1f,%.1f,%s\n", w, n, tp, tb, rp, rb, \
                (tp - ftp) / n, (rp - frp) / n, (tb - ftb) / n, (rb - frb) / n, rt
        }' >> "$net"
    done
}

# The pipeline suite: every rate of RATE and delay of DELAY against this
# container's afpd, over one link shaped anew for each.
run_pipeline() {
    lookups="${AFP_TEST_ITERATIONS:-1024}"

    case "$lookups" in
        '' | *[!0-9]*) lookups=0 ;;
        *) ;;
    esac

    [ "$lookups" -gt 0 ] || fatal "AFP_TEST_ITERATIONS must be a count above 0"
    share="${NETATALK_SHARE_DIR:-/mnt/afpshare}"
    mkdir -p "$share/pipeline"
    i=0

    while [ "$i" -lt "$FILES" ]; do
        : > "$share/pipeline/f$i"
        i=$((i + 1))
    done

    make_link
    trap unshape_link EXIT
    trap 'exit 130' INT TERM

    for rate in $(echo "${RATE:-10gbit}" | tr ',' ' '); do
        for delay in $(echo "${DELAY:-1ms}" | tr ',' ' '); do
            run_pipeline_at "$rate" "$delay"
        done
    done
}

# The microseconds a command takes, which fails with it.
elapsed_us() {
    perl -MTime::HiRes=time -e '$t = time; exit 1 if system(@ARGV); printf "%d\n", (time - $t) * 1e6' -- "$@"
}

# One mount per window at one rate and delay.
run_window_at() {
    rate="$1"
    delay="$2"
    out="$RESULTS/window-$rate-$delay.csv"
    shape_link "$rate" "$delay"
    echo "window,chunk_kib,operation,mib,microseconds,throughput_mbs" > "$out"

    for w in $(echo "${AFP_TEST_WINDOWS:-1,2,4,8,16}" | tr ',' ' '); do
        afpc fs mount -u "$AFP_USER" -p "$AFP_PASS" -a dhx2 \
            -f "${AFP_VERSION_LABEL:-3.4}" --readahead "$w" --writebehind "$w" \
            "$SRV_IP:$SHARE_NAME" "$AFP_MNT" >&2 \
            || fatal "AFP mount with window $w failed"

        for k in $(echo "${AFP_TEST_CHUNKS:-32,256,1024}" | tr ',' ' '); do
            case "$k" in
                '' | *[!0-9]* | 0) fatal "AFP_TEST_CHUNKS must be counts of KiB above 0" ;;
                *) ;;
            esac

            file="$AFP_MNT/window.bin"
            blocks=$((mib * 1024 / k))
            [ "$blocks" -gt 0 ] || fatal "AFP_TEST_CHUNKS has a block of $k KiB, above the file's $mib MiB"
            rc=0
            wrote=$(elapsed_us dd if="$WINDOW_SRC" of="$file" bs="${k}k" count="$blocks" 2> /dev/null) \
                && read=$(elapsed_us dd if="$file" of="$WINDOW_BACK" bs="${k}k" 2> /dev/null) \
                && head -c "$((blocks * k * 1024))" "$WINDOW_SRC" | cmp -s - "$WINDOW_BACK" \
                || rc=$?
            rm -f "$file" "$WINDOW_BACK"
            echo "==== window $w, $k KiB at $rate, $delay one way completed (exit code: $rc) ====" >&2

            if [ "$rc" -ne 0 ]; then
                echo "window $w, $k KiB: dd failed, or the bytes read are not those written" >&2
                RC=$rc
                continue
            fi

            # dd moves whole blocks: fewer bytes than the file's size where
            # the block size does not divide it.
            echo "$w $k $blocks $wrote $read" | awk '{
                b = $2 * 1024 * $3
                printf "%s,%s,Write,%g,%s,%.2f\n", $1, $2, b / 1048576, $4, b / $4
                printf "%s,%s,Read,%g,%s,%.2f\n", $1, $2, b / 1048576, $5, b / $5
            }' >> "$out"
        done

        afpc fs unmount "$AFP_MNT" >&2 || fatal "unmount of the window $w mount failed"
    done
}

# The window suite. The manager's daemons join the client namespace for the
# network alone, so their mounts are the container's.
run_window() {
    mib="${AFP_TEST_SIZE:-64}"

    case "$mib" in
        '' | *[!0-9]* | 0) fatal "AFP_TEST_SIZE must be a count of MiB above 0" ;;
        *) ;;
    esac

    head -c "$((mib * 1048576))" /dev/urandom > "$WINDOW_SRC" \
        || fatal "the window suite cannot make the file it writes"
    make_link
    trap unshape_link EXIT
    trap 'exit 130' INT TERM
    mkdir -p "$AFP_MNT"
    # shellcheck disable=SC2086
    nsenter --net="/run/netns/$NS" $PIN afpfsd --foreground --manager --logmethod stdout 2>&1 \
        | tee /tmp/afpfsd.log >&2 &
    wait_for 10 grep -q "Starting manager daemon on" /tmp/afpfsd.log \
        || fatal "afpfsd did not start"

    for rate in $(echo "${RATE:-1gbit}" | tr ',' ' '); do
        for delay in $(echo "${DELAY:-1ms,5ms}" | tr ',' ' '); do
            run_window_at "$rate" "$delay"
        done
    done

    afpc fs exit >&2 || true
}

case "${TESTSUITE:-}" in
    lan) STEM=lantest ;;
    speed) STEM=speedtest ;;
    pipeline | window) ;;
    *) fatal "TESTSUITE must be lan, speed, pipeline or window" ;;
esac

[ -n "${AFP_USER:-}" ] && [ -n "${AFP_PASS:-}" ] && [ -n "${SHARE_NAME:-}" ] \
    || fatal "AFP_USER, AFP_PASS and SHARE_NAME must be set"

[ -d "$RESULTS" ] || fatal "no $RESULTS directory; mount one with -v <dir>:$RESULTS"

if [ -n "${AFP_SERVER_CPUS:-}" ]; then
    SERVER_PIN="taskset -c $AFP_SERVER_CPUS"
fi

if [ -n "${AFP_TEST_CPUS:-}" ]; then
    PIN="taskset -c $AFP_TEST_CPUS"
fi

# The testsuite entrypoint with no suite keeps netatalk in the foreground,
# pinned through AFP_SERVER_CPUS.
TESTSUITE="" /entrypoint.sh >&2 &
# shellcheck source=/dev/null
. /integration/lib.sh
wait_for 30 afp_listening 548 127.0.0.1 || fatal "the AFP server did not start"

if [ "$TESTSUITE" = pipeline ]; then
    run_pipeline
    exit "$RC"
fi

if [ "$TESTSUITE" = window ]; then
    run_window
    exit "$RC"
fi

# Both mounts reach their server over loopback, and so would a CNID daemon:
# the delay is the link's alone with the CNID store in afpd.
if [ "${AFP_TEST_DELAY_MS:-0}" != 0 ]; then
    tc qdisc add dev lo root netem delay "${AFP_TEST_DELAY_MS}ms" \
        || fatal "no delay on the loopback link; the host kernel needs the sch_netem module"
    echo "*** loopback link: ${AFP_TEST_DELAY_MS} ms each way" >&2
fi

for m in ${MOUNTS:-afp}; do
    case "$m" in
        afp)
            mount_afp
            START=$(date +%s)
            if [ -n "${FLAMEGRAPH:-}" ]; then
                start_profiling
            fi
            run_suite "$AFP_MNT" afp
            echo "FLAMEGRAPH_RUNTIME: $(($(date +%s) - START))s" >&2
            if [ -n "${FLAMEGRAPH:-}" ]; then
                stop_profiling
            fi
            unmount_afp
            ;;
        smb)
            mount_smb
            run_suite "$SMB_MNT" smb
            unmount_smb
            ;;
        *)
            fatal "MOUNTS names '$m'; afp and smb are the mounts"
            ;;
    esac
done

exit "$RC"
