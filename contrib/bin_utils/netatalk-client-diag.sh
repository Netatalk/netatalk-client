#!/bin/sh

# Collect diagnostics of a slow AFP client on the client machine: a capture,
# the daemons' and the system's counters, optionally a trace, and reports
# with every name and address taken out, packed in one file to send.
#
# (c) 2026 Andy Lemin (andylemin)
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# usage: netatalk-client-diag [-a server] [-P port] [-m mountpoint] [-p pid]
#                             [-i interface] [-o folder] [-d seconds]
#                             [-M MiB] [-t [-s]] [-l] [-F]
#                             [[-u user] -- command [argument...]]
#        netatalk-client-diag -o folder -k label
#        netatalk-client-diag compare A B
#   -a  capture only the traffic with the server at this address
#   -P  the server's port (default: 548)
#   -m  follow the daemon of the mount at this path
#   -p  follow the client daemon with this pid, an afpfsd or an afpsld
#   -i  capture on this interface (default: the one the server or the
#       default route uses)
#   -o  the folder to write, which must not exist (default:
#       /var/tmp/netatalk-client-diag-<date>)
#   -d  without a command, stop after this many seconds (default: when
#       Enter is pressed); a run with a command ends when the command does
#   -M  stop the capture at this many MiB (default: 1024, or a quarter of
#       the free space or, on Linux and FreeBSD, half of the free memory
#       if that is less)
#   -t  trace the followed daemon's operations: DTrace on FreeBSD, bpftrace
#       on Linux
#   -s  with -t, count the daemon's system calls in place of its operations
#   -l  start before the mount: no daemon is looked up at the start
#   -F  package the reports even when the leak check finds a match
#   -u  run the command as this user (default: the user sudo was called by)
#   -k  mark the start of a phase in the capture that runs in the folder
#   compare  print two runs' reports side by side
#
# Run as root. <folder>/netatalk-client-diagnostics-<date>.tar.gz is the
# file to send; the raw capture and the daemons' status texts stay in
# <folder>.

set -u

# root runs the helper: no Perl code or option from the environment
unset PERL5LIB PERLLIB PERL5OPT PERLIO PERL_UNICODE

# the build writes both paths as quoted words: a prefix may hold a space
helper=@HELPER_SH@
perl=@PERL_SH@
# run from the source tree, the helper sits beside the script
[ -r "$helper" ] || helper=$(cd "$(dirname "$0")" && pwd)/netatalk_client_diag.pl
[ -x "$perl" ] || perl=perl

server=
port=548
mount=
pid=
iface=
stamp=$(date +%Y%m%d-%H%M%S)
out=
reports=netatalk-client-diagnostics-$stamp
duration=0
maxmib=
trace=0
syscalls=0
login=0
force=
run_user=
label=
mark=0

usage() {
    sed -n '/^# usage:/,/^#   compare/s/^# \{0,1\}//p' "$0" >&2
    exit 2
}

die() {
    echo "netatalk-client-diag: $*" >&2
    exit 1
}

note() {
    echo "$*" >> "$out/notes.txt"
}

helper_run() {
    "$perl" "$helper" "$@"
}

# die unless $1 and every folder above it are root's, and sticky or writable
# by root alone
root_owns() {
    d=$1
    while :; do
        if [ -z "$(find "$d" -prune -user 0 \( -perm -1000 -o ! -perm -020 \
            ! -perm -002 \) -print)" ]; then
            die "another user can change $d: give -o a folder below folders" \
                "that only root can change"
        fi
        [ "$d" != / ] || break
        d=$(dirname "$d")
    done
}

# $1 as one shell word, a quote in it closed, escaped and opened again
quoted() {
    word=$1
    printf "'%s'" "$(printf '%s' "$word" | sed "s/'/'\\\\''/g")"
}

if [ "${1:-}" = compare ]; then
    [ $# -eq 3 ] || usage
    command -v "$perl" > /dev/null 2>&1 || die "perl is needed"
    helper_run compare -- "$2" "$3"
    exit $?
fi

while getopts a:P:m:p:i:o:d:M:tslFu:k: opt; do
    case $opt in
        a) server=$OPTARG ;;
        P) port=$OPTARG ;;
        m) mount=$OPTARG ;;
        p) pid=$OPTARG ;;
        i) iface=$OPTARG ;;
        o) out=$OPTARG ;;
        d) duration=$OPTARG ;;
        M) maxmib=$OPTARG ;;
        t) trace=1 ;;
        s) syscalls=1 ;;
        l) login=1 ;;
        F) force=--force ;;
        u) run_user=$OPTARG ;;
        k)
            label=$OPTARG
            mark=1
            ;;
        *) usage ;;
    esac
done
shift $((OPTIND - 1))

for n in "$duration" "$port" ${maxmib:+"$maxmib"} ${pid:+"$pid"}; do
    case $n in
        '' | *[!0-9]*) usage ;;
        *) ;;
    esac
done

# $1 without leading zeros: sh arithmetic reads 010 as octal
decimal() {
    n=${1#"${1%%[1-9]*}"}
    echo "${n:-0}"
}
duration=$(decimal "$duration")
port=$(decimal "$port")
[ -z "$maxmib" ] || maxmib=$(decimal "$maxmib")
[ -z "$pid" ] || pid=$(decimal "$pid")
[ "$(id -u)" -eq 0 ] || die "run as root"
command -v "$perl" > /dev/null 2>&1 || die "perl is needed"
[ -r "$helper" ] || die "cannot read $helper"

# -k writes into the folder of a running capture, which only root may change;
# the helper checks the label
if [ "$mark" -eq 1 ]; then
    [ -n "$out" ] && [ $# -eq 0 ] || usage
    # a capture may end before its run does, at its size cap or by an error
    [ -f "$out/afp.pcap" ] && [ ! -e "$out/times.done" ] \
        && [ ! -e "$out/capture.done" ] || die "no capture runs in $out"
    out=$(cd -P "$out" && pwd) || exit 1
    [ -n "$(find "$out" -prune -user 0 ! -perm -020 ! -perm -002 -print)" ] \
        || die "another user can change $out: no mark is written there"
    root_owns "$(dirname "$out")"
    helper_run mark -- "$out" "$label" || exit 1
    echo "netatalk-client-diag: phase $label starts"
    exit 0
fi

[ "$syscalls" -eq 0 ] || [ "$trace" -eq 1 ] || die "-s goes with -t"
[ -z "$mount" ] || [ -z "$pid" ] || die "-m and -p each name the daemon: give one"
if [ "$login" -eq 1 ] && { [ -n "$mount" ] || [ -n "$pid" ]; }; then
    die "-l starts before the mount: no -m or -p"
fi
[ $# -gt 0 ] || [ -z "$run_user" ] || die "-u goes with a command"
[ -z "$run_user" ] || id -u "$run_user" > /dev/null 2>&1 \
    || die "-u names no user: $run_user"
[ "$port" -ge 1 ] && [ "$port" -le 65535 ] || die "-P takes a port, 1 to 65535"
command -v tcpdump > /dev/null 2>&1 || die "tcpdump is needed"
if [ $# -eq 0 ] && [ "$duration" -eq 0 ] && [ ! -t 0 ]; then
    die "without a terminal, give -d with the seconds to capture, or a command"
fi
case $mount in
    '' | /*) ;;
    *) die "-m takes the mount's whole path" ;;
esac
[ -n "$out" ] || out=/var/tmp/netatalk-client-diag-$stamp

os=$(uname -s)

# the folder holds names: every folder above it must be root's and closed to
# others or sticky; mkdir alone makes the rest, so a planted one stops the run
umask 077
rest=$(basename "$out")
d=$(dirname "$out")
while [ ! -d "$d" ]; do
    rest=$(basename "$d")/$rest
    d=$(dirname "$d")
done
d=$(cd -P "$d" && pwd) || exit 1
out=${d%/}
root_owns "$d"
while [ -n "$rest" ]; do
    out=$out/${rest%%/*}
    case $rest in
        */*) rest=${rest#*/} ;;
        *) rest= ;;
    esac
    mkdir "$out" 2> /dev/null && continue
    [ -n "$rest" ] || die "$out exists; give -o a folder that does not"
    die "cannot make $out: give -o a folder below folders that only" \
        "root can change"
done
echo "netatalk-client-diag: writing to $out"

# a run refused before its capture starts leaves no folder: these are all it
# has written
refuse() {
    for f in daemons.txt mounts.txt followed.txt identity.txt notes.txt; do
        rm -f "$out/$f"
    done
    rm -f "$out"/status-before-*.txt
    rmdir "$out" 2> /dev/null
    die "$@"
}

free=$(df -Pk "$out" | awk 'NR == 2 {print int($4 / 1024)}')
[ "${free:-0}" -ge 100 ] || refuse "only ${free:-0} MiB free in $out"

# MiB of memory still free to take, or nothing where the system does not say
free_memory() {
    case $os in
        Linux) awk '/^MemAvailable:/ {print int($2 / 1024)}' /proc/meminfo 2> /dev/null ;;
        FreeBSD)
            sysctl -n vm.stats.vm.v_free_count vm.stats.vm.v_inactive_count hw.pagesize 2> /dev/null \
                | awk '{v[NR] = $1} END {if (NR == 3) print int((v[1] + v[2]) * v[3] / 1048576)}'
            ;;
        *) ;;
    esac
}

# the helper holds the whole capture in memory, and somewhat more
if [ -z "$maxmib" ]; then
    maxmib=$((free / 4))
    [ "$maxmib" -le 1024 ] || maxmib=1024
    memory=$(free_memory)
    case "$memory" in
        '' | *[!0-9]*) ;;
        *) [ "$maxmib" -le $((memory / 2)) ] || maxmib=$((memory / 2)) ;;
    esac
    [ "$maxmib" -ge 16 ] || maxmib=16
fi

# ---- the client's daemons and mounts ----

tab=$(printf '\t')

# daemons.txt: pid, uid, user, role, socket and mount point of each client
# daemon, between tabs
list_daemons() {
    case $os in
        Linux)
            ps -e -o pid= -o uid= -o args= > "$out/ps.txt" 2> /dev/null
            cp /proc/self/mountinfo "$out/mounts.txt"
            ;;
        *)
            # FreeBSD's ps takes all that follows a "=" for one heading:
            # a keyword with an empty heading is an option of its own
            ps -ax -o pid= -o uid= -o args= > "$out/ps.txt" 2> /dev/null
            mount -p > "$out/mounts.txt" 2> /dev/null
            ;;
    esac
    helper_run daemons "$out/ps.txt" "$out/mounts.txt" > "$out/daemons.txt"
    rm -f "$out/ps.txt"
}

# pids of the daemons whose field $1 in daemons.txt is $2
daemon_with() {
    field=$1
    # by the environment: awk reads escapes in a -v value, and a path may
    # hold a backslash
    VALUE=$2 awk -F "$tab" -v f="$field" '$f == ENVIRON["VALUE"] {print $1}' \
        "$out/daemons.txt"
}

# sets pid to the only mount daemon, else to the only stateless daemon
only_daemon() {
    for role in mount stateless; do
        n=$(daemon_with 4 "$role" | wc -l | tr -d ' ')
        [ "$n" -ne 1 ] || [ -n "$pid" ] || pid=$(daemon_with 4 "$role")
    done
}

if [ "$login" -eq 0 ]; then
    list_daemons
    [ -s "$out/daemons.txt" ] || refuse "no client daemon runs; mount the" \
        "volume first, or give -l to start before the mount"
    if [ -n "$mount" ]; then
        pid=$(daemon_with 6 "${mount%/}")
        [ -n "$pid" ] || refuse "no client daemon serves $mount"
    elif [ -n "$pid" ]; then
        [ -n "$(daemon_with 1 "$pid")" ] || refuse "$pid is no client daemon"
    else
        only_daemon
        if [ -z "$pid" ]; then
            [ "$trace" -eq 0 ] || refuse "several client daemons run; give" \
                "-m or -p to pick one"
            note "several client daemons: the capture covers them all and" \
                "none is followed"
        fi
    fi
    [ -z "$pid" ] || echo "netatalk-client-diag: the daemon is pid $pid"
    echo "$pid" > "$out/followed.txt"
fi

# a daemon's status text, asked as the daemon's user and only where its
# socket exists, so that no daemon starts for it
daemon_status() {
    tag=$1
    command -v afpc > /dev/null 2>&1 || return 0
    while IFS=$tab read -r d_pid d_uid _ d_role d_socket d_mount; do
        [ -S "$d_socket" ] || continue
        case $d_role in
            mount)
                [ "$d_mount" != - ] || continue
                set -- fs status "$d_mount"
                ;;
            stateless) set -- sl status ;;
            *) continue ;;
        esac
        helper_run as-user "$d_uid" afpc "$@" \
            > "$out/status-$tag-$d_pid.txt" 2> /dev/null < /dev/null
    done < "$out/daemons.txt"
}

# ---- what the run must not leak ----

{
    echo "host $(uname -n)"
    [ -z "$server" ] || echo "server $server"
    [ -z "${SUDO_USER:-}" ] || echo "user $SUDO_USER"
    case $os in
        Linux)
            ip -o addr show 2> /dev/null \
                | awk '{a = $4; sub(/\/.*/, "", a); print "address " a}'
            ip -o link show 2> /dev/null | awk '{
                for (i = 1; i < NF; i++)
                    if ($i == "link/ether") print "mac " $(i + 1)
            }'
            ;;
        *)
            ifconfig -a 2> /dev/null | awk '
                $1 == "inet" || $1 == "inet6" {
                    a = $2
                    sub(/%.*/, "", a)
                    print "address " a
                }
                $1 == "ether" {print "mac " $2}'
            ;;
    esac
} > "$out/identity.txt"

# the route to the server, -a or the one the status texts name, picks the
# interface; with several servers Linux captures on every interface
[ "$login" -eq 1 ] || daemon_status before
to=$server
if [ -z "$to" ]; then
    to=$(cat "$out"/status-before-*.txt 2> /dev/null \
        | sed -n 's/^ *connection: \(.*\):[0-9]* .*/\1/p' | sort -u)
    if [ "$(echo "$to" | wc -l)" -gt 1 ]; then
        to=
        [ "$os" != Linux ] || [ -n "$iface" ] || iface=any
    fi
fi
if [ -z "$iface" ]; then
    case $os in
        Linux)
            iface=$(ip route get "${to:-1.1.1.1}" 2> /dev/null \
                | awk '{for (i = 1; i < NF; i++) if ($i == "dev") {
                    print $(i + 1); exit}}')
            ;;
        *)
            iface=$(route -n get "${to:-default}" 2> /dev/null \
                | awk '/interface:/ {print $2}')
            ;;
    esac
fi
[ -n "$iface" ] || refuse "no interface found; give -i"
case $os in
    Linux)
        [ "$iface" = any ] || ip link show "$iface" > /dev/null 2>&1 \
            || refuse "no interface $iface"
        ;;
    *)
        ifconfig "$iface" > /dev/null 2>&1 || refuse "no interface $iface"
        ;;
esac
echo "$iface" > "$out/iface.txt"

{
    uname -srm
    case $os in
        FreeBSD)
            freebsd-version -ku
            sysctl hw.model hw.ncpu hw.physmem 2> /dev/null
            ;;
        Linux)
            awk -F= '$1 == "PRETTY_NAME" {print $2}' /etc/os-release \
                2> /dev/null
            awk -F': ' '/^model name/ {print "cpu: " $2; exit}' /proc/cpuinfo
            echo "cpus: $(grep -c '^processor' /proc/cpuinfo)"
            awk '/^MemTotal/ {print "memory: " $2 " kB"}' /proc/meminfo
            ;;
        *) sysctl hw.model hw.ncpu hw.physmem 2> /dev/null ;;
    esac
    afpc version 2> /dev/null | head -1
} > "$out/system.txt" 2>&1

{
    echo "interface $iface"
    case $os in
        Linux)
            ip -d link show dev "$iface" 2> /dev/null \
                | grep -v -e 'link/' -e 'alias'
            ethtool "$iface" 2> /dev/null \
                | grep -E 'Speed|Duplex|Link detected|Port:'
            sysctl net.ipv4.tcp_rmem net.ipv4.tcp_wmem net.core.rmem_max \
                net.core.wmem_max net.ipv4.tcp_congestion_control \
                net.ipv4.tcp_window_scaling net.ipv4.tcp_sack \
                net.ipv4.tcp_timestamps net.ipv4.tcp_slow_start_after_idle \
                net.core.default_qdisc 2> /dev/null
            ;;
        *)
            ifconfig "$iface" 2> /dev/null \
                | grep -E 'flags=|options=|media:|status:|mtu'
            sysctl net.inet.tcp.sendbuf_auto net.inet.tcp.sendbuf_max \
                net.inet.tcp.sendbuf_inc net.inet.tcp.recvbuf_auto \
                net.inet.tcp.recvbuf_max net.inet.tcp.sendspace \
                net.inet.tcp.recvspace net.inet.tcp.cc.algorithm \
                net.inet.tcp.delayed_ack net.inet.tcp.delacktime \
                net.inet.tcp.mssdflt net.inet.tcp.rfc1323 \
                net.inet.tcp.sack.enable net.inet.tcp.tso 2> /dev/null
            ;;
    esac
} > "$out/network.txt" 2>&1

# ---- counters, before and after ----

linux_snapshot() {
    for f in snmp netstat; do
        echo "== $f"
        cat "/proc/net/$f"
    done
    echo "== vmstat"
    cat /proc/vmstat
    for f in cpu io memory; do
        if [ -r "/proc/pressure/$f" ]; then
            echo "== pressure.$f"
            cat "/proc/pressure/$f"
        fi
    done
    echo "== if"
    for f in /sys/class/net/"$iface"/statistics/*; do
        [ -r "$f" ] && echo "$(basename "$f"): $(cat "$f")"
    done
    if [ -n "$pid" ] && [ -d "/proc/$pid" ]; then
        for f in stat status io; do
            echo "== pid.$f"
            cat "/proc/$pid/$f"
        done
        echo "== pid.fds"
        find "/proc/$pid/fd" -mindepth 1 -maxdepth 1 | wc -l
        # status counts the first thread's context switches alone, and a
        # thread that ends takes its count with it: each thread's by its ID
        echo "== pid.threads"
        for task in "/proc/$pid"/task/*; do
            awk -v tid="${task##*/}" '
                /^voluntary_ctxt_switches:/ { v = $2 }
                /^nonvoluntary_ctxt_switches:/ { n = $2 }
                END { if (v != "" && n != "") print tid, v, n }' \
                "$task/status" 2> /dev/null
        done
    fi
}

snapshot() {
    tag=$1
    case $os in
        FreeBSD)
            netstat -s -p tcp > "$out/netstat-tcp-$tag.txt" 2>&1
            netstat -I "$iface" -b -n > "$out/netstat-if-$tag.txt" 2>&1
            [ -z "$pid" ] || procstat -r "$pid" > "$out/rusage-$tag.txt" 2>&1
            ps -ax -o pid,ppid,user,%cpu,%mem,rss,vsz,time,comm 2> /dev/null \
                | awk 'NR == 1 || $NF == "afpfsd" || $NF == "afpsld"' \
                    > "$out/ps-$tag.txt"
            ;;
        Linux)
            linux_snapshot > "$out/proc-$tag.txt" 2>&1
            ss -tin "( dport = :$port )" > "$out/ss-$tag.txt" 2>&1
            ps -e -o pid,ppid,user:64,%cpu,%mem,rss,vsz,time,comm 2> /dev/null \
                | awk 'NR == 1 || $NF == "afpfsd" || $NF == "afpsld"' \
                    > "$out/ps-$tag.txt"
            ;;
        *) ;;
    esac
}

# the system log's size now, so that the run reads only the lines after it
syslog=
for f in /var/log/messages /var/log/syslog; do
    if [ -r "$f" ] && [ -z "$syslog" ]; then
        syslog=$f
        syslog_at=$(wc -c < "$f" | tr -d ' ')
    fi
done

snapshot before
date +%s > "$out/times.txt"

# ---- the captures ----

# a background job of this shell ignores SIGINT, so the captures stop on
# SIGTERM; a run cut short stops them too
bg_pids=
trace_pids=
stop_captures() {
    for p in $trace_pids $bg_pids $tcpdump_pid; do
        kill -TERM "$p" 2> /dev/null
    done
}
abort_run() {
    status=${1:-130}
    stop_captures
    # the capture is over: -k marks no run that has this file
    : > "$out/times.done"
    exit "$status"
}

filter="tcp port $port${server:+ and host $server}"
# -Z root: a tcpdump that gives up root before it opens its file could not
# write in this folder
tcpdump -i "$iface" -s 0 -B 16384 -U -Z root -w "$out/afp.pcap" "$filter" \
    2> "$out/tcpdump.txt" &
tcpdump_pid=$!
trap abort_run INT TERM HUP

# stop tcpdump at the size cap; capture.done tells -k the capture has ended
cap=$((maxmib * 1048576))
(
    while kill -0 "$tcpdump_pid" 2> /dev/null; do
        size=0
        [ ! -f "$out/afp.pcap" ] || size=$(wc -c < "$out/afp.pcap" | tr -d ' ')
        if [ "$size" -ge "$cap" ]; then
            echo "the capture stopped at its cap of $maxmib MiB" \
                >> "$out/notes.txt"
            : > "$out/.capped"
            kill -TERM "$tcpdump_pid"
            break
        fi
        sleep 1
    done
    : > "$out/capture.done"
) &
bg_pids=$!

# the library the daemons run: the followed daemon's own mapping, or what the
# installed afpfsd loads
client_library() {
    lib=
    [ -z "$pid" ] || lib=$(awk '$6 ~ /libafpclient/ {print $6; exit}' \
        "/proc/$pid/maps" 2> /dev/null)
    [ -n "$lib" ] || lib=$(ldd "$(command -v afpfsd)" 2> /dev/null \
        | awk '/libafpclient/ {print $3; exit}')
    echo "$lib"
}

if [ "$trace" -eq 1 ] && [ "$os" = FreeBSD ]; then
    kind=operations
    [ "$syscalls" -eq 0 ] || kind=syscalls
    if [ -z "$pid" ]; then
        note "-t on FreeBSD traces one daemon: with -l none was traced"
    else
        kldstat -q -m dtraceall || kldload dtraceall
        # the pid provider, which times the library's calls, is a module
        # of its own that not every platform has
        if [ "$kind" = operations ] && ! kldstat -q -m fasttrap \
            && ! kldload fasttrap 2> /dev/null; then
            note "this system has no DTrace pid provider: the daemon's" \
                "system calls were counted in place of its operations"
            kind=syscalls
        fi
        helper_run program "$kind.d" > "$out/$kind.d"
        dtrace -q -s "$out/$kind.d" -p "$pid" -o "$out/dtrace-$kind.txt" \
            2> "$out/dtrace-$kind.err" &
        trace_pids="$!"
    fi
elif [ "$trace" -eq 1 ] && [ "$os" = Linux ]; then
    lib=$(client_library)
    if ! command -v bpftrace > /dev/null 2>&1; then
        note "no bpftrace: the daemon was not traced"
    elif [ ! -d /sys/kernel/tracing/events ] \
        && [ ! -d /sys/kernel/debug/tracing/events ]; then
        note "tracefs is not mounted (mount -t tracefs nodev" \
            "/sys/kernel/tracing): the daemon was not traced"
    elif [ "$syscalls" -eq 0 ] && [ -z "$lib" ]; then
        note "no libafpclient found: the daemon was not traced"
    else
        kind=operations
        [ "$syscalls" -eq 0 ] || kind=syscalls
        if [ "$kind" = operations ]; then
            for pattern in 'afp*' 'ml_*'; do
                bpftrace -l "uprobe:$lib:$pattern" 2> /dev/null
            done > "$out/symbols.txt"
        fi
        helper_run program ${pid:+--pid "$pid"} --lib "$lib" \
            --symbols "$out/symbols.txt" -- "$kind.bt" > "$out/$kind.bt"
        # four times the default ring buffer, for a busy daemon's records
        BPFTRACE_PERF_RB_PAGES=256 bpftrace -q ${pid:+-p "$pid"} \
            "$out/$kind.bt" > "$out/bpftrace-$kind.txt" \
            2> "$out/bpftrace-$kind.err" &
        trace_pids="$!"
        # bpftrace writes STARTED once its probes are in place, and exits
        # when it cannot place them
        i=0
        while [ "$i" -lt 60 ] \
            && ! grep -q STARTED "$out/bpftrace-$kind.txt" 2> /dev/null \
            && kill -0 "$trace_pids" 2> /dev/null; do
            sleep 1
            i=$((i + 1))
        done
        helper_run clock > "$out/clock.txt"
    fi
elif [ "$trace" -eq 1 ]; then
    note "-t needs FreeBSD or Linux: the daemon was not traced"
fi

# the daemon's thread states; perl itself in the background, so SIGTERM
# reaches it and not a subshell
if [ "$os" = Linux ] && [ -n "$pid" ]; then
    "$perl" "$helper" sample "$pid" "$out/samples.txt" &
    bg_pids="$bg_pids $!"
fi

sleep 2
if ! kill -0 "$tcpdump_pid" 2> /dev/null && [ ! -e "$out/.capped" ]; then
    echo "netatalk-client-diag: tcpdump exited: $(cat "$out/tcpdump.txt")" >&2
    abort_run 1
fi

# Ctrl-C ends the wait, and the run goes on to its reports
stop=0
status=0
trap 'stop=1' INT
if [ $# -gt 0 ]; then
    [ -n "$run_user" ] || run_user=${SUDO_USER:-root}
    echo "netatalk-client-diag: running the command as $run_user"
    helper_run mark "$out" command
    # the helper fails where the command could not start; the command's own
    # status is in command.txt
    if ! helper_run run "$run_user" "$out/command.txt" "$@"; then
        note "the command did not start"
        status=1
    fi
elif [ "$duration" -gt 0 ]; then
    echo "netatalk-client-diag: capturing for $duration s; Ctrl-C ends it early"
    end=$(($(date +%s) + duration))
    while [ "$stop" -eq 0 ] && [ "$(date +%s)" -lt "$end" ] \
        && kill -0 "$tcpdump_pid" 2> /dev/null; do
        sleep 1
    done
else
    [ "$login" -eq 0 ] || echo "Capturing. Mount the volume now."
    cat << EOF

Capturing. Do what is slow now. To mark the phases of it, run as root in
another terminal, before each:

  netatalk-client-diag -o $(quoted "$out") -k <label>

The reports keep each label as typed: use one that names nothing private,
such as cold or warm. Press Enter here when done.
EOF
    # Enter or the cap, whichever comes first; a background job's stdin is
    # /dev/null, so the read takes the terminal from descriptor 3
    exec 3<&0
    (
        read -r _ <&3
        : > "$out/.enter"
    ) &
    reader=$!
    while [ "$stop" -eq 0 ] && [ ! -e "$out/.enter" ] \
        && kill -0 "$tcpdump_pid" 2> /dev/null; do
        sleep 1
    done
    kill "$reader" 2> /dev/null
    exec 3<&-
fi
trap abort_run INT
[ ! -e "$out/.capped" ] || echo "netatalk-client-diag: the capture stopped" \
    "at its cap of $maxmib MiB"
rm -f "$out/.capped" "$out/.enter"

# -l: find the daemon while the trace still runs, so the trace covered it
if [ "$login" -eq 1 ]; then
    list_daemons
    only_daemon
    echo "$pid" > "$out/followed.txt"
fi

# a daemon's last replies are on their way: the capture takes them too
sleep 1
stop_captures
# a trace that found no probe exited long ago, with a status; one that ran
# to here traced the followed daemon
traced=0
for p in $trace_pids; do
    if wait "$p"; then
        traced=1
    else
        echo "netatalk-client-diag: a trace failed; see $out/*.err" >&2
        status=1
    fi
done
# tcpdump stopped by a signal exits 0; a write error does not
if ! wait "$tcpdump_pid"; then
    echo "netatalk-client-diag: tcpdump failed: $(tail -1 "$out/tcpdump.txt")" >&2
    status=1
fi
wait
date +%s >> "$out/times.txt"
: > "$out/times.done"

[ "$traced" -eq 0 ] || echo "$pid" > "$out/traced.txt"
if [ -n "$pid" ] && ! kill -0 "$pid" 2> /dev/null; then
    note "the daemon ended during the run: its counters after the run are" \
        "missing"
fi
snapshot after
daemon_status after

# the daemons' log lines of the run: the journal's, or the system log's past
# the size it had at the start
start=$(head -1 "$out/times.txt")
if command -v journalctl > /dev/null 2>&1 \
    && journalctl -t afpfsd -t afpsld -t afpcmd --since "@$start" -o short \
        --no-pager > "$out/journal.txt" 2> /dev/null; then
    :
elif [ -n "$syslog" ]; then
    tail -c "+$((syslog_at + 1))" "$syslog" 2> /dev/null \
        | grep -E 'afp(fsd|sld|cmd)' > "$out/journal.txt"
else
    rm -f "$out/journal.txt"
    note "no journal and no system log to read: the daemons' log lines" \
        "were not counted"
fi
trap - INT TERM HUP

[ "$trace" -eq 1 ] || note "no trace: -t was not given"

echo "netatalk-client-diag: writing the reports"
# the options first: a POSIXLY_CORRECT of the caller's ends them at an operand
helper_run report --port "$port" ${force:+"$force"} -- "$out" "$out/$reports"
case $? in
    0) ;;
    3)
        echo "netatalk-client-diag: nothing was packaged. Check the lines" \
            "above in $out/$reports; if they name nothing private, package" \
            "it with:" >&2
        printf '  tar -czf %s -C %s %s\n' "$(quoted "$out/$reports.tar.gz")" \
            "$(quoted "$out")" "$(quoted "$reports")" >&2
        exit 3
        ;;
    *) die "the reports failed" ;;
esac

# the reports are for everyone and the folder opens for traversal only: the
# archive lives where no other user could place a path for it
chmod 755 "$out/$reports"
chmod 644 "$out/$reports"/*
if ! tar -czf "$out/$reports.tar.gz" -C "$out" "$reports"; then
    rm -f "$out/$reports.tar.gz"
    die "packing $out/$reports failed"
fi
chmod 644 "$out/$reports.tar.gz"
chmod 711 "$out"
echo "netatalk-client-diag: done; send $out/$reports.tar.gz. The raw capture" \
    "and the daemons' status texts stay in $out"
exit "$status"
