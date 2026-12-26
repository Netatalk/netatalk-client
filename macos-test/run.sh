#!/bin/sh
# Mount by each back end that works and run the cases on it.
# The daemons take the test's switches from here.
export AFP_TEST_DIRECT=1 AFP_TEST_NO_DEVICE=1
afpfsd --manager --foreground --loglevel debug --logmethod stdout > /tmp/afpfsd.log 2>&1 &
sleep 2
any=0
for backend in fskit; do
    for leg in directwrite=0 directwrite=1 directwrite=0,auto_cache; do
        direct=$(echo $leg | tr -dc 'a-z0-9')
        mnt=/Volumes/afp_$backend$direct
        sudo mkdir -p "$mnt" && sudo chown "$(id -un)" "$mnt"
        opts=$leg
        [ "$backend" = fskit ] && opts="$opts,backend=fskit"
        echo "################ $backend, $leg"
        ( perl -e 'alarm 40; exec @ARGV' afpc fs mount -a guest --keepcache 0 -O "$opts" 127.0.0.1:test "$mnt" ) > "/tmp/mount-$backend$direct.log" 2>&1
        echo "mount exit $?"; tail -5 "/tmp/mount-$backend$direct.log"
        for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do mount | grep -q " $mnt " && break; sleep 1; done
        mount | tail -2
        if mount | grep -q " $mnt "; then
            mount | grep " $mnt "
            any=1
            perl -e 'alarm 300; exec @ARGV' python3 macos-test/cases.py "$mnt" /tmp/share
            echo "cases exit $?"
            grep -h "cache read\|cache write\|cache open\|cache release" /tmp/afpfsd.log | tail -400 | awk '{print $2,$3}' | sort | uniq -c
        fi
        sleep 2; umount "$mnt" || diskutil unmount force "$mnt"
    done
done
[ "$any" = 1 ] || { echo "no back end mounts here"; exit 1; }
