#!/bin/sh
# Count the TCP segments that a file of 256 MiB takes to its server and back, per
# MiB, and the short ones among them, below the 1,448 bytes of data that fit into
# Ethernet's MTU. The server is on this host. The loopback needs an MTU of 1,500
# and no offloads before the mount is made, so that it carries the segments that a
# wire would.
#
# usage: count_segments.sh MOUNT SHARE PORT
# SHARE is the server's folder that MOUNT shows. Standard output gets metrics in
# the form that perf_history.pl reads, their keys without a section's prefix.
set -eu

mount=$1
share=$2
port=$3
mib=256
loop=lo
root=
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
[ "$(uname)" != Darwin ] || loop=lo0
[ "$(id -u)" -eq 0 ] || root=sudo

fatal() {
    echo "count_segments: $*" >&2
    exit 1
}

# Keep the heads of the packets to (dst) or from (src) the server while a command
# runs. usage: capture dst|src COMMAND...
capture() {
    way=$1
    shift
    # The capture before this one said that it listens, too
    : > "$work/said"
    $root tcpdump -i "$loop" -n -s 96 -B 16384 -w - "tcp $way port $port" \
        > "$work/packets" 2> "$work/said" &
    tcpdump=$!

    until grep -q 'listening on' "$work/said"; do
        ps -p "$tcpdump" > /dev/null || fatal "$(cat "$work/said")"
        sleep 0.1
    done

    status=0
    "$@" 2> "$work/dd" || status=$?
    # tcpdump gets its last packets after up to a second, and is behind on a busy
    # machine: it is done once its file has stopped growing.
    size=

    while [ "$(wc -c < "$work/packets")" != "$size" ]; do
        size=$(wc -c < "$work/packets")
        sleep 2
    done

    $root pkill -INT -x tcpdump
    wait "$tcpdump" || true
    [ "$status" -eq 0 ] || fatal "$(cat "$work/dd")"
    grep -q '^0 packets dropped by kernel' "$work/said" || fatal "$(cat "$work/said")"
}

# The captured packets that hold data and pass a further filter. usage: count FILTER
count() {
    filter=$1
    tcpdump -n -r "$work/packets" \
        "(ip[2:2] - ((ip[0] & 0xf) << 2)) - ((tcp[12] & 0xf0) >> 2) != 0 and $filter" 2> /dev/null | wc -l
}

# usage: report KEY NAME
report() {
    key=$1
    name=$2
    all=$(count tcp)
    [ "$all" -ge $((mib * 1048576 / 1448)) ] \
        || fatal "$key: $all segments cannot hold $mib MiB; is the MTU 1,500, with the offloads off?"
    awk -v key="$key" -v name="$name" -v mib="$mib" -v all="$all" -v short="$(count 'ip[2:2] < 1500')" '
        BEGIN {
            printf "table|%s.segments|%s: segments|per MiB|%.1f\n", key, name, all / mib
            printf "table|%s.short|%s: short ones|per MiB|%.1f\n", key, name, short / mib
        }'
}

capture dst dd if=/dev/zero of="$mount/segments-written" bs=1048576 count="$mib"
report write Write
rm "$mount/segments-written"
dd if=/dev/zero of="$share/segments-read" bs=1048576 count="$mib" 2> /dev/null
capture src dd if="$mount/segments-read" of=/dev/null bs=1048576
report read Read
rm "$share/segments-read"
