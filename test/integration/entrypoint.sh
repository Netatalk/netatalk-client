#!/bin/sh

# Netatalk Client AFP client testsuite container entrypoint
# Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

set -e
TEST_USR="test_usr"
TEST_PWD="test_pwd"
AFP_SERVER_LOG="/var/log/afpd.log"

if [ -n "${AFP_TEST_LOG_DIR:-}" ]; then
    mkdir -p "$AFP_TEST_LOG_DIR"
    AFP_SERVER_LOG="$AFP_TEST_LOG_DIR/afpd.log"
    touch "$AFP_SERVER_LOG"
    chmod 0644 "$AFP_SERVER_LOG"
    export AFP_FUSE_DEBUG_LOG="${AFP_FUSE_DEBUG_LOG:-$AFP_TEST_LOG_DIR/afpfsd.log}"
fi

run_test() {
    test="$1"
    echo "==> Running $test"
    prove -v "$test"
}

live_afpsld_pids() {
    ps -C afpsld -o pid=,stat= 2> /dev/null \
        | awk '$2 !~ /^Z/ { print $1 }'
}

stop_afpsld() {
    pids=$(live_afpsld_pids)

    if [ -z "$pids" ]; then
        return
    fi

    echo "==> Stopping afpsld: $pids"
    kill $pids 2> /dev/null || true

    attempts=0
    while [ -n "$(live_afpsld_pids)" ] && [ "$attempts" -lt 50 ]; do
        sleep 0.1
        attempts=$((attempts + 1))
    done

    pids=$(live_afpsld_pids)

    if [ -n "$pids" ]; then
        echo "afpsld did not stop after 5 seconds; forcing shutdown" >&2
        ps -C afpsld -o pid=,ppid=,stat=,etime=,cmd= >&2 || true
        kill -KILL $pids 2> /dev/null || true
    fi
}

adduser --no-create-home --disabled-password --gecos '' "$TEST_USR" > /dev/null 2>&1 || true
echo "$TEST_USR:$TEST_PWD" | chpasswd
# Guest AFP sessions need read and traverse access to the volume.
install -d -m 0755 -o "$TEST_USR" -g "$TEST_USR" /mnt/afpfs /mnt/afpfs_nounix
rm -f /var/lock/netatalk

cat << EOF > /etc/netatalk/afp.conf
[Global]
afp read locks = yes
log file = $AFP_SERVER_LOG
log level = default:debug
server name = afpfs_testsrv
uam list = uams_guest.so uams_dhx2.so
[afpfs_test_nounix]
path = /mnt/afpfs_nounix
volume name = afpfs_test_nounix
unix priv = no
[afpfs_test]
path = /mnt/afpfs
volume name = afpfs_test
EOF
# afpd lists the volumes last defined first: afpfs_test is the picker's 1.

netatalk
sleep 2
run_test ./test_afpgetstatus.t
run_test ./test_afpcmd_batch.t
stop_afpsld
run_test ./test_afpcmd_interactive.t

if [ "${AFP_TEST_FUSE:-0}" = 1 ]; then
    if [ ! -c /dev/fuse ]; then
        echo "FUSE tests require --device /dev/fuse --cap-add SYS_ADMIN" >&2
        exit 1
    fi
    # Only fusermount3 needs mount privileges. Run the client and its daemons
    # as the test user, with SYS_ADMIN as the helper's sole bounding capability.
    fuse_workdir=$(mktemp -d /tmp/afp-fuse-test.XXXXXX)
    chown "$TEST_USR:$TEST_USR" "$fuse_workdir"
    if [ -n "${AFP_FUSE_DEBUG_LOG:-}" ]; then
        touch "$AFP_FUSE_DEBUG_LOG"
        chown "$TEST_USR:$TEST_USR" "$AFP_FUSE_DEBUG_LOG"
        chmod 0644 "$AFP_FUSE_DEBUG_LOG"
    fi
    cd "$fuse_workdir"
    # afpd's sessions keep real and saved uid 0, which the test user cannot
    # signal: this helper stops or continues an afpd at the suite's request.
    signal_fifo="$fuse_workdir/afpd-signal"
    mkfifo -m 0600 "$signal_fifo"
    chown "$TEST_USR:$TEST_USR" "$signal_fifo"
    (
        while :; do
            read -r sig pid < "$signal_fifo" || continue
            case "$pid" in
                '' | *[!0-9]*) continue ;;
                *) ;;
            esac
            case "$sig" in
                STOP | CONT)
                    [ "$(cat "/proc/$pid/comm" 2> /dev/null)" = afpd ] \
                        && kill -s "$sig" "$pid" || true
                    ;;
                *) ;;
            esac
        done
    ) &
    signal_helper=$!
    AFP_TEST_SIGNAL_FIFO="$signal_fifo" setpriv --bounding-set=-all,+sys_admin \
        --reuid="$TEST_USR" --regid="$TEST_USR" --clear-groups \
        prove -v /test/test_fuse.t
    kill "$signal_helper"
    # A container's parent opens /dev/fuse and mounts it for a client that
    # may not mount, which serves the mount as /dev/fd/N.
    fd_mnt=$(mktemp -d /tmp/afp-fuse-fd.XXXXXX)
    exec 9<> /dev/fuse
    # libmount's fsopen(2) API fails the step after a mount for another user.
    LIBMOUNT_FORCE_MOUNT2=always mount -i -t fuse \
        -o "fd=9,rootmode=40000,user_id=$(id -u "$TEST_USR"),group_id=$(id -g "$TEST_USR")" \
        afpfs "$fd_mnt"
    AFP_TEST_FUSE_FD_DIR="$fd_mnt" setpriv --bounding-set=-all \
        --reuid="$TEST_USR" --regid="$TEST_USR" --clear-groups \
        prove -v /test/test_fuse_fd.t
    exec 9>&-
    umount -l "$fd_mnt"
fi
