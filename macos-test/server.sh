#!/bin/sh
# Netatalk from Homebrew on the loopback, guests as the runner's user.
P=$(brew --prefix)
mkdir -p /tmp/share /tmp/cnid
cat > /tmp/afp.conf <<CONF
[Global]
log file = /tmp/afpd.log
log level = default:info
uam list = uams_guest.so
guest account = $(id -un)
zeroconf = no
spotlight = no
vol dbpath = /tmp/cnid
[test]
path = /tmp/share
CONF
"$P/sbin/netatalk" -V 2>&1 | head -12
sudo "$P/sbin/netatalk" -F /tmp/afp.conf
sleep 4
pgrep -lf 'netatalk|afpd|cnid'
afpgetstatus 127.0.0.1 | head -12
