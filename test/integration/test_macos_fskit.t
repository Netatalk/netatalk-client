#!/usr/bin/perl

# Netatalk Client FUSE client tests: mounts through FSKit on macOS
# Copyright (C) 2026 Andy Lemin (andylemin)
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

# $AFP_TEST_SHARE_DIR is the folder, on this Mac, of a volume that guests may
# write. With AFP_TEST_FSKIT_OFF=1, for a Mac where macFUSE's file system
# extension is switched off, only the refused mount is tested. Where the user
# has allowed macFUSE's kernel extension, the mounts ask for FSKit. Elsewhere the
# client falls back to it by itself, as a user meets it.

use strict;
use warnings;

use Fcntl      qw(O_RDONLY O_WRONLY O_CREAT O_TRUNC);
use File::Copy qw(copy);
use File::Temp qw(tempdir);
use IO::Handle ();
use POSIX      qw(WNOHANG);
use Test::More;
use Time::HiRes ();

my $HOST   = $ENV{AFP_TEST_HOST}   // '127.0.0.1';
my $VOLUME = $ENV{AFP_TEST_VOLUME} // 'afpfs_test';
my $share  = $ENV{AFP_TEST_SHARE_DIR};

plan skip_all => 'needs macOS and AFP_TEST_SHARE_DIR' unless $^O eq 'darwin' && defined $share;

my $KIB        = 1024;
my @CALL_SIZES = map { $_ * $KIB } 4, 16, 32, 60, 64, 128, 256, 512, 1000, 1024, 2048, 4096;
# Lengths of resource forks, by whether FSKit takes them
my @FORKS_TAKEN = map { $_ * $KIB } 60,  128, 192;
my @FORKS_LOST  = map { $_ * $KIB } 256, 1028;
# The end of every mount point's name
my $MARK    = "afpc-$$";
my $scratch = tempdir(CLEANUP => 1);
my $kernel  = qx(/usr/bin/kmutil showloaded --show all --list-only 2>/dev/null) =~ /io[.]macfuse[.]filesystems/;

# Wait up to $seconds for $check to return true, and return its last value.
sub within {
    my ($seconds, $check) = @_;
    my $deadline = Time::HiRes::time() + $seconds;
    my $result;

    until ($result = $check->()) {
        last if Time::HiRes::time() >= $deadline;
        Time::HiRes::sleep(0.05);
    }

    return $result;
}

# Say which call failed and why, and return false.
sub failed {
    my ($call) = @_;
    diag("$call: $!");
    return 0;
}

# Return a file's bytes, or '' when it cannot be read.
sub bytes_of {
    my ($path) = @_;
    open(my $fh, '<:raw', $path) or return '';
    local $/;
    return <$fh> // '';
}

# Make a file of these bytes.
sub make {
    my ($path, $bytes) = @_;
    open(my $fh, '>:raw', $path) or BAIL_OUT("Cannot make $path: $!");
    print $fh $bytes;
    close $fh or BAIL_OUT("Cannot write $path: $!");
}

# Return $length bytes in which no two aligned words are equal.
sub pattern {
    my ($length) = @_;
    return substr(pack('N*', 0 .. $length / 4), 0, $length);
}

# Test that the bytes are the wanted ones, and say where they first differ.
sub is_whole {
    my ($got, $wanted, $name) = @_;
    return 1 if ok($got eq $wanted, $name);
    (substr($got, 0, length $wanted) ^ substr($wanted, 0, length $got)) =~ /^\0*/;
    diag(length($got) . ' bytes, not ' . length($wanted) . ", and the same up to $+[0]");
    return 0;
}

# Test that a file in the server's folder gets the wanted bytes within 10 s.
sub arrives_whole {
    my ($file, $wanted, $name) = @_;
    within(10, sub { bytes_of("$share/$file") eq $wanted });
    return is_whole(bytes_of("$share/$file"), $wanted, $name);
}

# Run a command for up to $seconds. Return its exit status, or -1 when a signal
# ended it, and its output. One that hangs is killed and not waited for.
sub run {
    my ($seconds, @command) = @_;
    my $output = "$scratch/output";
    my $pid    = fork() // BAIL_OUT("Cannot fork: $!");

    if ($pid == 0) {
        open(STDIN,  '<',  '/dev/null');
        open(STDOUT, '>',  $output);
        open(STDERR, '>&', \*STDOUT);
        exec @command or POSIX::_exit(127);
    }

    my $status;
    within($seconds, sub { waitpid($pid, WNOHANG) == $pid and defined($status = $?) });
    kill 'KILL', $pid unless defined $status;
    return (!defined $status || $status & 127 ? -1 : $status >> 8, bytes_of($output));
}

# Mount the volume at a path with these FUSE options.
sub mount_with {
    my ($path, @options) = @_;
    my @fuse = @options ? ('-O', join(',', @options)) : ();
    return run(45, 'afpc', 'fs', 'mount', '-a', 'guest', @fuse, "$HOST:$VOLUME", $path);
}

# Mount the volume at a path through FSKit, with further FUSE options.
sub mount_fskit {
    my ($path, @options) = @_;
    return mount_with($path, @options, $kernel ? 'backend=fskit' : ());
}

# Return the mount table's line of this test's volume, or ''.
sub volume {
    my ($line) = grep {/$MARK \(macfuse/} split /\n/, (run(10, '/sbin/mount'))[1];
    return $line // '';
}

# Return the pids of the running mount daemons.
sub mount_daemons {
    return split /\n/, (run(10, 'pgrep', '-f', 'afpfsd --socket-id'))[1];
}

# Test that umount(8) unmounts the volume. Use force after a refusal.
sub unmounts {
    my ($path,   $name) = @_;
    my ($status, $text) = run(120, '/sbin/umount', $path);
    is($status, 0, "$name: umount(8) succeeds")
      or diag($text, 'umount -f: ', join ' ', run(120, '/sbin/umount', '-f', $path));
    is(volume(), '', "$name: the volume is gone");
}

# Write bytes to an open file in calls of one size.
sub write_in_calls {
    my ($fh, $bytes, $size) = @_;

    for (my $at = 0 ; $at < length $bytes ; $at += $size) {
        my $piece = substr($bytes, $at, $size);
        return failed("write of $size at $at") unless (syswrite($fh, $piece) // -1) == length $piece;
    }

    return 1;
}

# Write a new file in calls of one size and sync it.
sub write_and_sync {
    my ($path, $bytes, $size) = @_;
    sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_TRUNC) or return failed("create $path");
    write_in_calls($fh, $bytes, $size)                   or return 0;
    $fh->sync                                            or return failed("fsync $path");
    return close($fh) || failed("close $path");
}

# Read a whole file in calls of one size, up to one that fails, which is a
# failed test of its own.
sub read_in_calls {
    my ($path, $size) = @_;
    my $bytes = '';
    my $got;
    sysopen(my $fh, $path, O_RDONLY) or failed("open $path");
    1 while $got = sysread($fh, $bytes, $size, length $bytes);
    defined $got or fail("read: a call of $size at " . length($bytes) . ": $!");
    return $bytes;
}

BAIL_OUT('Unmount every volume of the client first: this test ends its mount daemons') if mount_daemons();

if ($ENV{AFP_TEST_FSKIT_OFF}) {
    my $path = "$ENV{HOME}/refused-$MARK";
    mkdir $path;

    for my $try ('a mount', 'a second mount') {
        my ($status, $text) = mount_fskit($path);
        is($status, 1, "switched off: $try fails");
        like($text, qr/File System Extensions/, "switched off: $try names the switch") or diag($text);
        is(volume(), '', "switched off: $try leaves no volume");
    }

    rmdir $path;
    done_testing();
    exit 0;
}

my $source = pattern(8 * $KIB * $KIB + 77);
my $long   = pattern(4 * $KIB * $KIB + 12_345);
my @names  = map { sprintf 'name-%04d', $_ } 1 .. 5000;
make("$scratch/source", $source);
copy("$scratch/source", "$share/read.$_") or BAIL_OUT("Cannot copy to $share: $!") for @CALL_SIZES, 'mapped', 'copied';
mkdir "$share/names";
make("$share/names/$_", '')         for @names;
make("$share/swap.$_",  $_)         for 'first',   'second';
make("$share/$_",       'A' x 6000) for 'shorter', 'longer';

for my $length (@FORKS_TAKEN, @FORKS_LOST) {
    make("$scratch/fork.$length",                  'data');
    make("$scratch/fork.$length/..namedfork/rsrc", substr($source, 0, $length));
}

# An earlier run's files have the bytes that this one's must get.
unlink map {"$share/$_"} 'synced', 'pasted', 'path.128', 'path.129', (map {"fork.$_"} @FORKS_TAKEN, @FORKS_LOST),
  (map {"written.$_"} @CALL_SIZES), map {"few.$_"} 1 .. 15;

# -----------------------------------------------------------------------
# A mount point in /Volumes that does not exist, with a space in its name.
# Where that fails, a plain folder serves the checks that follow.
# -----------------------------------------------------------------------
my $mnt   = "/Volumes/a space $MARK";
my $plain = "$ENV{HOME}/plain-$MARK";
my ($status, $text) = mount_fskit($mnt);
is($status, 0, 'mount: afpc fs mount succeeds where no folder is') or do {
    diag($text);
    mkdir($mnt = $plain);
    ($status, $text) = mount_fskit($mnt);
    BAIL_OUT($text) if $status;
};
ok(-e "$mnt/names", 'mount: the volume is there when the command returns');
like(volume(), qr/\bfskit\b/,             'mount: the volume is FSKit\'s');
like($text,    qr/Mounted through FSKit/, 'mount: the command says so');

SKIP: {
    skip 'the kernel extension is allowed', 4 if $kernel;
    like( $text, qr/^macFUSE kernel extension not found, falling back to FSKit$/m,
          'mount: the command says that it fell back');
    like( $text, qr/^The kernel extension is recommended: run .*load_macfuse and allow it in System Settings/m,
          'mount: the command recommends the kernel extension');
    my ($refused, $why) = mount_with($scratch, 'backend=kernel');
    is($refused, 1, 'mount: backend=kernel never falls back');
    like($why, qr/Could not find .*allow it in System Settings/, 'mount: the refusal says what to do') or diag($why);
}

# -----------------------------------------------------------------------
# Bytes and names.
# -----------------------------------------------------------------------
for my $size (@CALL_SIZES) {
    is_whole(read_in_calls("$mnt/read.$size", $size), $source, "read: every byte in calls of $size");
}

is(system('/usr/bin/cmp', "$mnt/read.mapped", "$scratch/source"), 0,
   'read: every byte through a mapping, as cmp(1) reads');
is(system('/bin/cp', "$mnt/read.copied", "$scratch/copied"), 0, 'read: cp(1) copies a file off the volume');
is_whole(bytes_of("$scratch/copied"), $source, 'read: its copy has every byte');
opendir(my $dh, "$mnt/names") or failed("open $mnt/names");
my @listed = sort grep { !/^\./ } readdir $dh;
closedir $dh;
ok("@listed" eq "@names", 'list: 5,000 names, each once') or diag(scalar(@listed) . ' names');

for my $size (@CALL_SIZES) {
    ok(write_and_sync("$mnt/written.$size", $long, $size), "write: calls of $size, fsync(2) and close(2) succeed");
    arrives_whole("written.$size", $long, "write: every byte in calls of $size");
}

my @damaged = grep {
    my ($file, $bytes) = ("few.$_", substr('ABCDEFGHIJKLMNO', 0, $_));
    !write_and_sync("$mnt/$file", $bytes, $_) || !within(5, sub { bytes_of("$share/$file") eq $bytes })
} 1 .. 15;
is("@damaged",                                          '', 'write: files of 1 to 15 bytes keep them');
is(system('/bin/cp', "$scratch/source", "$mnt/pasted"), 0,  'write: cp(1) copies a file onto the volume');
arrives_whole('pasted', $source, 'write: its copy has every byte');

# -----------------------------------------------------------------------
# Resource forks. FSKit takes an attribute in one piece of less than 256 KiB.
# cp(1) copies a fork of up to 1 MiB in one, and reads once more at its end.
# -----------------------------------------------------------------------
for my $length (@FORKS_TAKEN) {
    my $fork = substr($source, 0, $length);
    my $file = "fork.$length";
    my $back = "$scratch/back.$length";
    is(system('/bin/cp', "$scratch/$file", "$mnt/$file"), 0, "fork of $length: cp(1) copies its file onto the volume");
    arrives_whole("$file/..namedfork/rsrc", $fork, "fork of $length: every byte of it arrives");
    $status = system('/bin/cp', "$mnt/$file", $back);
    is_whole(bytes_of("$back/..namedfork/rsrc"), $fork, "fork of $length: every byte is in a copy off the volume");
    local $TODO = 'FSKit refuses the read at the end of a fork';
    is($status, 0, "fork of $length: cp(1) reports no error for that copy");
}

# cp(1) writes a fork above 1 MiB by its path. macOS passes that on in pieces of
# 128 KiB, and cp(1) ignores the error of the second one.
for my $length (@FORKS_LOST) {
    my $fork = substr($source, 0, $length);
    my $file = "fork.$length";
    $status = system('/bin/cp', "$scratch/$file", "$mnt/$file");
    arrives_whole($file, 'data', "fork of $length: the rest of its file arrives");
    local $TODO = 'FSKit takes an attribute in one piece of less than 256 KiB';
    my $whole = arrives_whole("$file/..namedfork/rsrc", $fork, "fork of $length: every byte of it arrives");
    local $TODO = $length > 1024 * $KIB ? 'cp(1) ignores the error' : undef;
    ok($status || $whole, "fork of $length: cp(1) reports the loss");
}

my ($taken, $lost) = map { substr($source, 0, $_ * $KIB) } 128, 129;
write_and_sync("$mnt/path.$_", 'data', 4) for 128, 129;
ok(write_and_sync("$mnt/path.128/..namedfork/rsrc", $taken, $KIB), 'fork by its path: one of 128 KiB is written');
arrives_whole('path.128/..namedfork/rsrc', $taken, 'fork by its path: every byte of it arrives');
$status = write_and_sync("$mnt/path.129/..namedfork/rsrc", $lost, $KIB);
ok(!$status || within(10, sub { bytes_of("$share/path.129/..namedfork/rsrc") eq $lost }),
   'fork by its path: a longer one arrives, or a call reports the loss');

# -----------------------------------------------------------------------
# fsync(2): the stopped daemon sends no byte after the call has returned.
# -----------------------------------------------------------------------
my ($daemon) = mount_daemons()                         or BAIL_OUT('No mount daemon runs');
sysopen(my $synced, "$mnt/synced", O_WRONLY | O_CREAT) or failed("create $mnt/synced");
my $done = write_in_calls($synced, $long, $KIB * $KIB) && $synced->sync;
kill 'STOP', $daemon;
my $at_server = bytes_of("$share/synced");
kill 'CONT', $daemon;
ok($done, 'fsync: the writes and fsync(2) succeed');
is_whole($at_server, $long, 'fsync: every byte is at the server when it returns');
close $synced;

# -----------------------------------------------------------------------
# What FSKit cannot do yet.
# -----------------------------------------------------------------------
TODO: {
    local $TODO = 'macfuse/macfuse#1210: FSKit passes a swap on as a rename';
    # renameatx_np(2) with RENAME_SWAP, by macOS's Perl, as others can lack
    # syscall()
    my $swap = 'syscall(488, -2, $ARGV[0], -2, $ARGV[1], 2)';
    system('/usr/bin/perl', '-e', $swap, "$mnt/swap.first", "$mnt/swap.second");
    is(join(' ', sort map { bytes_of("$share/swap.$_") } 'first', 'second'), 'first second',
       'swap: both files are kept');
}

TODO: {
    local $TODO = 'macfuse/macfuse#1222: FSKit can keep the length a file had';

    for (['shorter', 3000], ['longer', 9000]) {
        my ($way, $length) = @$_;
        bytes_of("$mnt/$way");
        make("$share/$way", 'C' x $length);
        within(30, sub { (-s "$mnt/$way" // 0) == $length });
        is_whole(bytes_of("$mnt/$way"), 'C' x $length, "change: a file made $way elsewhere reads whole");
    }
}

unmounts($mnt, 'unmount');
ok(within(20, sub { !mount_daemons() }), 'unmount: the daemon ends');

# -----------------------------------------------------------------------
# A folder elsewhere: missing, then with an accent in its name, which the
# folder has as a character of its own.
# -----------------------------------------------------------------------
my $folder = "$ENV{HOME}/cafe\xcc\x81-$MARK";
$mnt = "$ENV{HOME}/caf\xc3\xa9-$MARK";
($status, $text) = mount_fskit($mnt);
is($status, 1, 'folder: a missing one outside /Volumes is refused');
like($text, qr/does not exist/, 'folder: the refusal says that it is missing') or diag($text);
mkdir $folder;
($status, $text) = run(45, 'mount_afpfs', '-o', 'backend=fskit', "afp://$HOST/$VOLUME", $mnt);
is($status, 0, 'folder: mount_afpfs -o backend=fskit succeeds')                or diag($text);
like($text, qr/Mounted through FSKit/, 'folder: the command finds the volume') or diag($text);
unlike($text, qr/falling back|recommended/, 'folder: who asks for FSKit is not told about a fallback');
ok(-e "$mnt/names", 'folder: the volume is there when the command returns');
unmounts($mnt, 'folder');
within(20, sub { !mount_daemons() });

# -----------------------------------------------------------------------
# A mount that ends after macFUSE's first message: the client asks for no
# limit on reads, so libfuse ends one with max_read.
# -----------------------------------------------------------------------
# umount(8) asks a dead volume whose name it does not find as typed.
$mnt = $folder;
my $began = Time::HiRes::time();
($status, $text) = mount_fskit($mnt, 'max_read=65536');
is($status, 1, 'broken off: the mount fails');
like($text, qr/maximum read size/, 'broken off: libfuse says why') or diag($text);
diag(sprintf 'broken off: after %.1f s', Time::HiRes::time() - $began);
($status, $text) = mount_fskit($mnt);
is($status, 0, 'broken off: the next mount succeeds') or diag($text);

# -----------------------------------------------------------------------
# A volume whose daemon was killed.
# -----------------------------------------------------------------------
kill 'KILL', mount_daemons();
$began = Time::HiRes::time();
($status, $text) = mount_fskit($mnt);
is($status, 1, 'lost daemon: a mount on its volume is refused');
like($text, qr/umount\(8\)/, 'lost daemon: the refusal names umount(8)') or diag($text);
cmp_ok(Time::HiRes::time() - $began, '<', 20, 'lost daemon: within seconds');
unmounts($mnt, 'lost daemon');
run(20, 'afpc', 'fs', 'exit');
rmdir for $folder, $plain;
done_testing();
