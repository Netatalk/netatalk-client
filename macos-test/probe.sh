#!/bin/sh
# Does any FUSE file system read here, and does ours without its iosize?
probe() {
    for i in 1 2 3 4 5 6 7 8 9 10; do mount | grep -q " $1 " && break; sleep 1; done
    mount | grep " $1 "
    for bs in 512 4096 131072 1048576; do
        printf '%s bs=%s: ' "$2" $bs; dd if="$1/f" bs=$bs count=1 2>&1 >/dev/null | tail -1
    done
    cksum "$1/f"
}
cc -D_FILE_OFFSET_BITS=64 macos-test/hello.c -o /tmp/hello $(pkg-config --cflags --libs fuse3) || exit 0
sudo mkdir -p /Volumes/hello /Volumes/ours && sudo chown "$(id -un)" /Volumes/hello /Volumes/ours
/tmp/hello -o backend=fskit /Volumes/hello > /tmp/mount-hello.log 2>&1 &
probe /Volumes/hello control
umount /Volumes/hello
head -c 300000 /dev/zero | tr '\0' 'h' > /tmp/share/f
export AFP_TEST_DIRECT=1 AFP_TEST_NO_DEVICE=1
afpfsd --manager --foreground --loglevel debug --logmethod stdout > /tmp/probe-afpfsd.log 2>&1 &
p=$!
sleep 2
for o in "" "--readahead 0"; do
    # shellcheck disable=SC2086
    afpc fs mount -a guest $o -O backend=fskit 127.0.0.1:test /Volumes/ours
    probe /Volumes/ours "ours [$o]"
    umount /Volumes/ours; sleep 2
done
grep -n 'cache read\|read reply\|iosize\|fuse init' /tmp/probe-afpfsd.log | tail -20
cat /tmp/mount-hello.log
kill $p; sleep 2
