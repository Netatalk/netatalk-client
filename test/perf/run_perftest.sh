#!/bin/sh
# Build the performance image and run a suite over shaped links.
# Copyright (C) 2026 Andy Lemin (andylemin)
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# Builds the netatalk testsuite image at the commit .github/workflows/perf.yml
# pins and the client's two performance images, and runs a suite in one
# privileged container: the pipeline suite, which it charts, or the window
# suite, whose rates it prints. Needs Docker with a Linux backend, and perl
# and gnuplot on the host for the chart.
#
# Usage:
#   sh test/perf/run_perftest.sh [KEY=value ...]
#
# Every option may be given as a KEY=value argument or an environment
# variable; a command-line argument overrides the environment. Options:
#
#   TESTSUITE     pipeline or window         (default: pipeline)
#   RATE          tc rate, comma-separated to sweep rates
#                 (default: 10gbit, window: 1gbit; e.g. RATE=100mbit,1gbit)
#   DELAY         one-way delay asked of netem, comma-separated to sweep
#                 latencies (default: 1ms, window: 1ms,5ms; pipeline
#                 prints each run's measured round trip and writes it to
#                 its -net.csv)
#   MTU           veth MTU                    (default: 1500)
#   ITER          lookups per window          (default: 1024)
#   WINDOWS       windows to run              (default: 1,2,4,8,16,32,
#                 window: 1,2,4,8,16)
#   CHUNKS        window: dd's block sizes in KiB (default: 32,256,1024)
#   SIZE          window: the file's MiB      (default: 64)
#   OUTDIR        host output directory       (default: perftest-results)
#   NETATALK_DIR  a netatalk checkout holding the pinned commit (default: ../netatalk)
#
# Example:
#   sh test/perf/run_perftest.sh DELAY=0ms,1ms,5ms RATE=1gbit
#
# Results land in OUTDIR: for pipeline one CSV, one network statistics CSV
# and one log per run, and pipeline.png over this run's; for window one CSV
# per run, whose throughputs the runner prints.

set -eu

# The captures' figures carry a decimal point.
LC_ALL=C
export LC_ALL

usage() {
    sed -n '/^# Usage:/,/^$/s/^# \{0,1\}//p' "$0"
    exit "${1:-0}"
}

TESTSUITE="${TESTSUITE:-pipeline}"
RATE="${RATE:-}"
DELAY="${DELAY:-}"
MTU="${MTU:-1500}"
ITER="${ITER:-1024}"
WINDOWS="${WINDOWS:-}"
CHUNKS="${CHUNKS:-32,256,1024}"
SIZE="${SIZE:-64}"
OUTDIR="${OUTDIR:-perftest-results}"
NETATALK_DIR="${NETATALK_DIR:-../netatalk}"

for arg in "$@"; do
    case "$arg" in
        -h | --help) usage 0 ;;
        *=*)
            key=${arg%%=*}
            value=${arg#*=}
            case "$key" in
                TESTSUITE | RATE | DELAY | MTU | ITER | WINDOWS | CHUNKS | SIZE | OUTDIR | NETATALK_DIR)
                    eval "$key=\$value"
                    ;;
                *)
                    echo "unknown option: $key" >&2
                    usage 2
                    ;;
            esac
            ;;
        *)
            echo "arguments are KEY=value: $arg" >&2
            usage 2
            ;;
    esac
done

case "$TESTSUITE" in
    pipeline)
        RATE="${RATE:-10gbit}"
        DELAY="${DELAY:-1ms}"
        WINDOWS="${WINDOWS:-1,2,4,8,16,32}"
        ;;
    window)
        RATE="${RATE:-1gbit}"
        DELAY="${DELAY:-1ms,5ms}"
        WINDOWS="${WINDOWS:-1,2,4,8,16}"
        ;;
    *)
        echo "TESTSUITE must be pipeline or window; lan and speed run as test/perf/README.md shows" >&2
        exit 2
        ;;
esac

case "$ITER" in
    '' | *[!0-9]*) COUNT=0 ;;
    *) COUNT=$ITER ;;
esac

[ "$COUNT" -gt 0 ] || {
    echo "ITER must be a count above 0: $ITER" >&2
    exit 2
}

fatal() {
    echo "FATAL: $*" >&2
    exit 1
}

REPO=$(CDPATH='' cd -- "$(dirname "$0")/../.." && pwd)
REF=$(sed -n 's/^ *NETATALK_REF: *\([0-9a-f]*\).*/\1/p' "$REPO/.github/workflows/perf.yml" | head -1)
[ -n "$REF" ] || fatal "no NETATALK_REF in .github/workflows/perf.yml"
git -C "$NETATALK_DIR" cat-file -e "$REF^{commit}" 2> /dev/null \
    || fatal "$NETATALK_DIR does not hold netatalk commit $REF; set NETATALK_DIR"

TESTSUITE_TAG=netatalk-testsuite-perf
BASE_TAG=netatalk-client-perf-base
PERF_TAG=netatalk-client-perf
CONTAINER="netatalk-client-perf-$TESTSUITE-$$"
SRC=$(mktemp -d /tmp/netatalk-perf-base.XXXXXX)
trap 'rm -rf "$SRC"; docker rm -f "$CONTAINER" > /dev/null 2>&1 || true' EXIT
trap 'exit 130' INT TERM HUP

echo "=== building $TESTSUITE_TAG from netatalk $REF ===" >&2
git -C "$NETATALK_DIR" archive "$REF" | tar -x -C "$SRC"
docker build -q -f "$SRC/distrib/docker/testsuite_deb.Dockerfile" \
    --build-arg EXTRA_MESON_ARGS=-Dbuildtype=release \
    -t "$TESTSUITE_TAG" "$SRC" > /dev/null
echo "=== building $BASE_TAG and $PERF_TAG from $REPO ===" >&2
docker build -q -f "$REPO/test/perf/base.Dockerfile" --build-arg BASE_IMAGE="$TESTSUITE_TAG" \
    -t "$BASE_TAG" "$REPO" > /dev/null
docker build -q -f "$REPO/test/perf/Dockerfile" --build-arg BASE_IMAGE="$BASE_TAG" \
    -t "$PERF_TAG" "$REPO" > /dev/null

mkdir -p "$OUTDIR"
OUTDIR=$(CDPATH='' cd -- "$OUTDIR" && pwd)
RC=0

# A capture another run left under these names would be charted as this run's.
rm -f "$OUTDIR/$TESTSUITE.png"
for rate in $(echo "$RATE" | tr ',' ' '); do
    for delay in $(echo "$DELAY" | tr ',' ' '); do
        rm -f "$OUTDIR/$TESTSUITE-$rate-$delay.csv" "$OUTDIR/$TESTSUITE-$rate-$delay-net.csv" \
            "$OUTDIR/$TESTSUITE-$rate-$delay-stderr.log"
    done
done

# The trap finds the container by name once created, and a shell runs a trap
# only between foreground commands.
echo "=== $TESTSUITE: rates $RATE, one-way delays $DELAY, one container ===" >&2
docker create --privileged --rm --name "$CONTAINER" -v "$OUTDIR:/results" \
    -e AFP_USER=atalk1 -e AFP_PASS=afptest1 -e AFP_GROUP=afpusers \
    -e SHARE_NAME=test1 -e INSECURE_AUTH=1 -e AFP_CNID_TMPFS=1 \
    -e TESTSUITE="$TESTSUITE" -e RATE="$RATE" -e DELAY="$DELAY" -e MTU="$MTU" \
    -e AFP_TEST_ITERATIONS="$ITER" -e AFP_TEST_WINDOWS="$WINDOWS" \
    -e AFP_TEST_CHUNKS="$CHUNKS" -e AFP_TEST_SIZE="$SIZE" \
    "$PERF_TAG" > /dev/null
docker start -a "$CONTAINER" &
wait $! || RC=$?

set --
for rate in $(echo "$RATE" | tr ',' ' '); do
    for delay in $(echo "$DELAY" | tr ',' ' '); do
        [ -f "$OUTDIR/$TESTSUITE-$rate-$delay.csv" ] && set -- "$@" "$OUTDIR/$TESTSUITE-$rate-$delay.csv"
    done
done

if [ $# -eq 0 ]; then
    echo "no run wrote a capture to $OUTDIR" >&2
    RC=1
elif [ "$TESTSUITE" = window ]; then
    echo "=== MB/s per window, block size and operation ===" >&2
    for f in "$@"; do
        echo "--- $(basename "$f" .csv)" >&2
        awk -F, 'NR == 1 { next } { printf "  window %d, %5d KiB: %-5s %9.2f MB/s\n", $1, $2, $3, $6 }' "$f" >&2
    done
    exit "$RC"
elif ! command -v gnuplot > /dev/null 2>&1; then
    echo "no gnuplot on the host; the CSVs are in $OUTDIR" >&2
elif perl "$REPO/contrib/scripts/plot_pipeline.pl" "$@" -o "$OUTDIR/$TESTSUITE"; then
    echo "=== chart: $OUTDIR/$TESTSUITE.png ===" >&2
else
    RC=1
fi

echo "=== network statistics per run, per lookup ===" >&2
for f in "$@"; do
    f="${f%.csv}-net.csv"
    [ -f "$f" ] || continue
    echo "--- $(basename "$f" -net.csv), a round trip of $(awk -F, 'NR == 2 { print $11 }' "$f") ms" >&2
    awk -F, 'NR == 1 { next } { printf "  window %3d: tx %5.2f packets, %6.1f bytes; rx %5.2f packets, %6.1f bytes\n", $1, $7, $9, $8, $10 }' "$f" >&2
done

exit "$RC"
