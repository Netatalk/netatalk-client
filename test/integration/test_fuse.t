#!/usr/bin/perl

# Netatalk Client FUSE client tests
# Based on the original test/Makefile by Simon Vetter
# Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
# Copyright (C) 2026 Andy Lemin (andylemin)
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

use strict;
use warnings;

use Test::More;
use Config;
use Cwd qw(getcwd);
use File::Spec;
use File::Path   qw(make_path remove_tree);
use File::Temp   qw(tempdir);
use Errno        ();
use Fcntl        qw(O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_TRUNC O_SYNC O_DSYNC);
use Getopt::Long qw(GetOptions);
use IO::Handle;
use IO::Select;
use IO::Socket::INET;
use IO::Socket::IP;
use IO::Socket::UNIX;
use Math::BigInt;
use Time::HiRes ();

# O_DIRECT keeps the kernel's page cache out of a transfer, so every byte
# crosses into afpfsd. $O_DIRECT is 0 where Fcntl does not define O_DIRECT.
my $O_DIRECT = eval { Fcntl::O_DIRECT() } // 0;
use POSIX qw(WNOHANG setsid);

my $AFP_USER           = $ENV{AFP_TEST_USER}     // 'test_usr';
my $AFP_PASS           = $ENV{AFP_TEST_PASSWORD} // 'test_pwd';
my $AFP_HOST           = 'localhost';
my $AFP_VOL            = 'afpfs_test';
my $AFP_FUSE_DEBUG_LOG = $ENV{AFP_FUSE_DEBUG_LOG};
my $mnt_dir            = getcwd() . '/afpfs_mnt';
my $afpfsd_pid;

GetOptions(
           'user=s'     => \$AFP_USER,
           'password=s' => \$AFP_PASS,
) or BAIL_OUT('Invalid arguments. Usage: prove test_fuse.t :: --user USER --password PASSWORD');

sub url_escape_component {
    my ($value) = @_;
    $value =~ s/([^A-Za-z0-9._~-])/sprintf('%%%02X', ord($1))/eg;
    return $value;
}

my $AFP_AUTH_URL = sprintf(
                           'afp://%s:%s@%s/%s',
                           url_escape_component($AFP_USER),
                           url_escape_component($AFP_PASS),
                           $AFP_HOST,
                           $AFP_VOL,
);
my $AFP_GUEST_URL = "afp://$AFP_HOST/$AFP_VOL";

# afpfsd's status command: its byte, then the three 255-byte names of
# afpfsd_ipc_status_request (fuse/fuse_ipc.h), here empty.
my $STATUS_COMMAND = pack('C', 4) . ("\0" x (3 * 255));
# afpfsd's exit command, a byte alone.
my $EXIT_BYTE = 12;

# Start the suite's manager with the signals given blocked: exec keeps the mask.
sub start_afpfsd_manager {
    my @blocked = @_;
    # Own the manager's lifetime and keep daemon output out of prove's TAP
    # pipe. An orphaned manager holding that pipe open prevents prove exiting.
    my $log_path = $AFP_FUSE_DEBUG_LOG // File::Spec->devnull();
    open(my $log_fh, '>>', $log_path)
      or BAIL_OUT("Cannot open afpfsd log '$log_path': $!");
    $log_fh->autoflush(1);
    print $log_fh "\n==> Starting afpfsd manager for test_fuse.t pid $$\n";

    my $pid = fork();
    BAIL_OUT("Cannot fork afpfsd manager: $!") unless defined $pid;

    if ($pid == 0) {
        setsid() or die "setsid: $!";

        POSIX::sigprocmask(POSIX::SIG_BLOCK(), POSIX::SigSet->new(@blocked)) or die "sigprocmask: $!";

        open(STDOUT, '>&', $log_fh) or die "dup stdout: $!";
        open(STDERR, '>&', $log_fh) or die "dup stderr: $!";
        close $log_fh;
        exec('afpfsd', $AFP_FUSE_DEBUG_LOG ? '--debug' : '--foreground', '--manager')
          or die "exec afpfsd: $!";
    }

    close $log_fh;
    $afpfsd_pid = $pid;
    # Until it listens, an afpc command would start a manager of its own.
    my $manager_socket = sprintf('/tmp/afp_server-%d', $>);
    within(10, sub { IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => $manager_socket) });

    my $exited = waitpid($pid, WNOHANG);
    if ($exited == $pid) {
        undef $afpfsd_pid;
        BAIL_OUT("afpfsd manager exited early; log: $log_path");
    }

    ok($pid > 0, "prepare: afpfsd manager started, logging to $log_path");
}

END {
    if ($afpfsd_pid) {
        my $exit_status = $?;
        kill 'TERM', -$afpfsd_pid;
        waitpid($afpfsd_pid, 0);
        $? = $exit_status;
    }
}

sub mount_or_bail {
    my ($description, @cmd) = @_;
    my $rc = system(@cmd);

    is($rc, 0, $description);
    BAIL_OUT("$description failed: @cmd exited with " . ($rc >> 8))
      if $rc != 0;
}

# Run a mount command on $mnt_dir that must refuse its arguments, and unmount
# what it mounted if it did not, so that the next mount finds $mnt_dir free.
sub refused_mount {
    my ($description, @cmd) = @_;
    my $rc = system(@cmd, $mnt_dir);

    is($rc, 2 << 8, $description);
    unmount_or_bail("$description: the mount it made unmounts") if $rc == 0;
}

# Return the status text of the mounted server.
sub status_text {
    open(my $status_fh, '-|', 'afpc', 'fs', 'status', $mnt_dir)
      or BAIL_OUT("Cannot run afpc fs status: $!");
    my $text = do { local $/; <$status_fh> };
    close $status_fh
      or BAIL_OUT('afpc fs status exited with ' . ($? == -1 ? "close error: $!" : 'status ' . ($? >> 8)));
    return $text;
}

# Return the per-command request counts of the mounted server, from the
# status text: "    afpReadExt: 12" lines.
sub request_counts {
    my %counts = status_text() =~ /^\s+(afp\w+): (\d+)$/mg;
    BAIL_OUT('afpc fs status listed no request counts') unless %counts;
    return \%counts;
}

# Return the requests of one command between two counts.
sub request_delta {
    my ($before, $after, $command) = @_;
    return ($after->{$command} // 0) - ($before->{$command} // 0);
}

# Return the mounted server's directory cache counters by name, from the
# status text's "cache:" line, or an empty hash without the line.
sub cache_counts {
    my ($line) = status_text() =~ /^\s+cache: (.*)$/m;
    return {} unless defined $line;
    my %counts = reverse($line =~ /(\d+) ([a-z]+(?: [a-z]+)?)/g);
    return \%counts;
}

# Return the change of the named directory cache counters between two
# counts, summed; undef where either count lacks one, which fails a check.
sub cache_delta {
    my ($before, $after, @counters) = @_;
    my $delta = 0;

    for my $counter (@counters) {
        return undef unless exists $before->{$counter} && exists $after->{$counter};
        $delta += $after->{$counter} - $before->{$counter};
    }

    return $delta;
}

# Return the flushes between two counts, by FPFlushFork or FPSyncFork.
sub flush_delta {
    my ($before, $after) = @_;
    return request_delta($before, $after, 'afpFlushFork') + request_delta($before, $after, 'afpSyncFork');
}

# Return the counts once the kernel's pending releases finish, which is when
# the FPCloseFork count settles.
sub settled_counts {
    my $last = request_counts();

    for (1 .. 100) {
        select(undef, undef, undef, 0.1);
        my $now = request_counts();
        return $now if request_delta($last, $now, 'afpCloseFork') == 0;
        $last = $now;
    }

    BAIL_OUT('the releases did not settle');
}

# Return the counts once $closes more forks close. The kernel releases a file
# after close(2) returns. A flush at release goes before the fork's
# FPCloseFork.
sub counts_after_release {
    my ($before, $closes) = @_;

    for (1 .. 100) {
        my $after = request_counts();
        return $after if request_delta($before, $after, 'afpCloseFork') >= $closes;
        select(undef, undef, undef, 0.05);
    }

    BAIL_OUT("$closes FPCloseFork did not arrive");
}

# Return the bytes the mount has received once a file read since $before is
# released and no request is out: the release ends its window's asks.
sub received_after_release {
    my ($before) = @_;
    my $text;
    counts_after_release($before, 1);
    within(5, sub { ($text = status_text()) =~ /in queue: 0$/m })
      or BAIL_OUT('requests stayed out after the release');
    return ($text =~ /transfer: (\d+)\(rx\)/)[0];
}

# Write $bytes to $path in system calls of at most 1 MiB. Each four-byte word
# holds, big-endian, the count of four-byte words before it, so data at a
# wrong offset fails cmp.
sub write_bytes {
    my ($path, $bytes) = @_;
    sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_TRUNC)
      or BAIL_OUT("Cannot create $path: $!");
    my $offset = 0;

    while ($offset < $bytes) {
        my $len   = $bytes - $offset < (1 << 20) ? $bytes - $offset : (1 << 20);
        my $chunk = substr(pack('N*', $offset / 4 .. $offset / 4 + (($len + 3) >> 2) - 1), 0, $len);
        syswrite($fh, $chunk) == $len
          or BAIL_OUT("Short write to $path: $!");
        $offset += $len;
    }

    close $fh;
}

# Return a system call's number on x86_64 or aarch64 Linux with a 64-bit
# Perl, or undef elsewhere. The tables here cover those platforms.
sub syscall_nr {
    my (%nr) = @_;
    return $^O eq 'linux' && $Config{ptrsize} == 8 ? $nr{(POSIX::uname())[4]} : undef;
}

my $copy_file_range_nr = syscall_nr(x86_64 => 326, aarch64 => 285);
my $setxattr_nr        = syscall_nr(x86_64 => 188, aarch64 => 5);
my $getxattr_nr        = syscall_nr(x86_64 => 191, aarch64 => 8);
my $listxattr_nr       = syscall_nr(x86_64 => 194, aarch64 => 11);
my $removexattr_nr     = syscall_nr(x86_64 => 197, aarch64 => 14);
my $mknodat_nr         = syscall_nr(x86_64 => 259, aarch64 => 33);
my $SYSCALL_SKIP       = 'system calls by number need a 64-bit Perl on x86_64 or aarch64 Linux';
my $DEBUG_LOG_SKIP     = 'the daemon keeps no debug log without AFP_FUSE_DEBUG_LOG';
my $SETATTR_TODO       = "macOS's combined setattr reports a refused change as done";
our $TODO;

# Run copy_file_range(2) of $len bytes between two handles, at their file
# offsets or at the given ones. Perl has no builtin, so the call goes by its
# number. A packed offset passes as a pointer, a 0 as NULL.
sub copy_range {
    my ($in, $out, $len, $off_in, $off_out) = @_;
    my $in_ptr  = defined $off_in  ? pack('q', $off_in)  : 0;
    my $out_ptr = defined $off_out ? pack('q', $off_out) : 0;
    return syscall($copy_file_range_nr, fileno($in), $in_ptr, fileno($out), $out_ptr, $len, 0);
}

# Run copy_range() and take the request counts before and after it.
sub counted_copy {
    my $before = request_counts();
    my $copied = copy_range(@_);
    return ($copied, $before, request_counts());
}

# Return the requests a copy on the server sends and one through the client
# does not.
sub offload_delta {
    my ($before, $after) = @_;
    return request_delta($before, $after, 'afpDelete') + request_delta($before, $after, 'afpCopyFile');
}

# Run setxattr(2) on the resource fork of $path. The call ends with the
# fork's close.
sub set_resource_fork {
    my ($path, $value) = @_;
    my $name = 'user.com.apple.ResourceFork';
    syscall($setxattr_nr, $path, $name, $value, length $value, 0) == 0
      or BAIL_OUT("Cannot set the resource fork of $path: $!");
}

# Run removexattr(2) on the resource fork of $path. The call ends with the
# fork's close.
sub remove_resource_fork {
    my ($path) = @_;
    my $name = 'user.com.apple.ResourceFork';
    syscall($removexattr_nr, $path, $name) == 0
      or BAIL_OUT("Cannot remove the resource fork of $path: $!");
}

# Return the errno of a system call that returned $result, or 0 for a success.
sub errno_of {
    my ($result) = @_;
    return $result == -1 ? $! + 0 : 0;
}

# Run getxattr(2), setxattr(2) and removexattr(2) of $name on $path. Return
# each one's errno_of() and the extended attribute requests the three sent.
sub xattr_calls {
    my ($path, $name) = @_;
    my $value  = 'x';
    my $before = request_counts();
    my @errnos = (
                  errno_of(syscall($getxattr_nr,    $path, $name, 0, 0)),
                  errno_of(syscall($setxattr_nr,    $path, $name, $value, length $value, 0)),
                  errno_of(syscall($removexattr_nr, $path, $name)),
    );
    my $after    = request_counts();
    my $requests = 0;
    $requests += request_delta($before, $after, $_) for qw(afpGetExtAttr afpSetExtAttr afpRemoveExtAttr);
    return (@errnos, $requests);
}

# Return what the daemon's debug log holds from byte $offset on.
sub daemon_log_since {
    my ($offset) = @_;
    open(my $fh, '<', $AFP_FUSE_DEBUG_LOG) or BAIL_OUT("Cannot read $AFP_FUSE_DEBUG_LOG: $!");
    seek($fh, $offset, 0)                  or BAIL_OUT("Cannot seek in $AFP_FUSE_DEBUG_LOG: $!");
    my $text = do { local $/; <$fh> };
    close $fh;
    return $text // '';
}

# Return the timeouts libfuse parsed for the mount on $mnt_dir from the "fuse
# init" line logged after byte $offset, or undef; the stat waits out the init.
sub fuse_init_timeouts {
    my ($offset) = @_;
    stat $mnt_dir;
    my ($timeouts) =
      daemon_log_since($offset) =~ /\*\*\* fuse init (entry_timeout=\S+ negative_timeout=\S+ attr_timeout=\S+)/;
    return $timeouts;
}

# Test whether $len bytes of $first from $first_off equal those of $second
# from $second_off.
sub same_bytes {
    my ($first, $second, $len, $first_off, $second_off) = @_;
    return system('cmp', '-s', '-n', $len, $first, $second, $first_off // 0, $second_off // 0) == 0;
}

# Return the request quantum the mounted server advertised, from the status
# text.
sub server_quantum {
    my ($quantum) = status_text() =~ /^\s+quantum: (\d+)$/m;
    BAIL_OUT('afpc fs status listed no quantum') unless $quantum;
    return $quantum;
}

# Return the socket path of the daemon of $mountpoint, as afpc names it for
# the user $uid, by default the suite's.
sub mount_socket {
    my ($mountpoint, $uid) = @_;
    my $hash = Math::BigInt->new(5381);
    my $mask = Math::BigInt->from_hex('ffffffffffffffff');

    for my $byte (unpack('C*', $mountpoint)) {
        $hash = ((($hash << 5) + $hash) & $mask) ^ $byte;
    }

    return sprintf('/tmp/afp_server-%d-%s', $uid // $>, substr($hash->as_hex(), 2));
}

# Send a command to the daemon on $socket_path in @parts, 0.2 s apart so that
# they arrive separately, and return the result and text of its answer.
sub daemon_exchange {
    my ($socket_path, @parts) = @_;
    # A daemon that answers the first part and closes must not kill the test.
    local $SIG{PIPE} = 'IGNORE';
    my $socket = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => $socket_path)
      or BAIL_OUT("Cannot connect to $socket_path: $!");

    for my $i (0 .. $#parts) {
        select(undef, undef, undef, 0.2) if $i > 0;
        syswrite($socket, $parts[$i]);
    }

    my $header = '';
    sysread($socket, $header, 8) == 8 or BAIL_OUT("No answer on $socket_path");
    my ($result, $length) = unpack('C x3 L', $header);
    my $text = '';

    while (length($text) < $length) {
        sysread($socket, my $chunk, $length - length($text)) or last;
        $text .= $chunk;
    }

    close $socket;
    return ($result, $text);
}

# Wait up to $seconds for $test to hold, and return whether it did.
sub within {
    my ($seconds, $test) = @_;
    my $deadline = Time::HiRes::time() + $seconds;

    until ($test->()) {
        return 0 if Time::HiRes::time() > $deadline;
        Time::HiRes::sleep(0.05);
    }

    return 1;
}

# Check the suite's manager ends within $seconds; kill it and @others if not.
sub manager_ends {
    my ($name, $seconds, @others) = @_;
    my $ended = within($seconds, sub { waitpid($afpfsd_pid, WNOHANG) == $afpfsd_pid });
    ok($ended, $name);

    if (!$ended && waitpid($afpfsd_pid, WNOHANG) == 0) {
        kill 'KILL', $afpfsd_pid, @others;
        waitpid($afpfsd_pid, 0);
    }

    undef $afpfsd_pid;
}

# Start afpc fs exit in the background, which answers once the manager's
# daemons have ended; return its pid and the pipe of its output.
sub exit_in_background {
    pipe(my $out, my $in) or BAIL_OUT("Cannot make a pipe: $!");
    my $pid = fork() // BAIL_OUT("Cannot fork afpc: $!");

    if ($pid == 0) {
        close $out;
        open(STDOUT, '>&', $in) or die "stdout: $!";
        open(STDERR, '>&', $in) or die "stderr: $!";
        exec('afpc', 'fs', 'exit') or die "exec afpc: $!";
    }

    close $in;
    return ($pid, $out);
}

# Wait up to $seconds for a background afpc fs exit; return its exit status
# (128 plus a signal that ended it; undef where it did not end) and output.
sub exit_answer {
    my ($pid, $out, $seconds) = @_;
    my $ended  = within($seconds, sub { waitpid($pid, WNOHANG) == $pid });
    my $status = !$ended ? undef : $? & 127 ? 128 + ($? & 127) : $? >> 8;

    if (!$ended) {
        kill 'KILL', $pid;
        waitpid($pid, 0);
    }

    my $text = do { local $/; <$out> }
      // '';
    close $out;
    return ($status, $text);
}

# Return the pids of the running mount daemons.
sub mount_daemons {
    open(my $fh, '-|', 'pgrep', '-f', 'afpfsd --socket-id')
      or BAIL_OUT("Cannot run pgrep: $!");
    chomp(my @pids = <$fh>);
    close $fh;
    return @pids;
}

# Test whether every thread of a process has stopped.
sub stopped {
    my ($pid) = @_;
    my @tasks = glob("/proc/$pid/task/*/stat") or return 0;

    for my $task (@tasks) {
        open(my $fh, '<', $task) or return 0;
        my $stat = <$fh> // '';
        close $fh;
        return 0 unless $stat =~ /\) [Tt] [^)]*$/;
    }

    return 1;
}

# Fill the listen queue at $path: return the connections, which hold their
# places while open, and the refusal's errno, 0 for none.
sub fill_queue {
    my ($path) = @_;
    my @held;

    for (1 .. 64) {
        my $socket = IO::Socket::UNIX->new(Type => SOCK_STREAM) or BAIL_OUT("Cannot make a socket: $!");
        $socket->blocking(0);
        connect($socket, Socket::pack_sockaddr_un($path)) or return (\@held, $! + 0);
        push @held, $socket;
    }

    return (\@held, 0);
}

# Accept every waiting connection and return the byte each sent, undef for none.
sub taken_bytes {
    my ($listener) = @_;
    my @bytes;
    $listener->blocking(0);

    while (my $client = $listener->accept()) {
        my $byte;
        push @bytes, sysread($client, $byte, 1) ? unpack('C', $byte) : undef;
        close $client;
    }

    return @bytes;
}

# Return the afpd pids, the master's and one per session, but for those given.
sub afpd_pids_besides {
    my %given = map { $_ => 1 } @_;
    open(my $fh, '-|', 'pgrep', '-x', 'afpd')
      or BAIL_OUT("Cannot run pgrep: $!");
    chomp(my @pids = <$fh>);
    close $fh;
    return grep { !$given{$_} } @pids;
}

# Test whether the kernel lists a FUSE mount at a path, $mnt_dir by default.
sub fuse_mounted {
    my $path = shift // $mnt_dir;
    open(my $fh, '<', '/proc/self/mounts')
      or BAIL_OUT("Cannot read /proc/self/mounts: $!");
    my @mounts = grep { my @field = split ' '; $field[1] eq $path && $field[2] =~ /^fuse/ } <$fh>;
    close $fh;
    return scalar @mounts;
}

# Return the afpc fs status of the manager or a mount point, even on failure.
sub fs_status {
    open(my $fh, '-|', 'afpc', 'fs', 'status', @_)
      or BAIL_OUT("Cannot run afpc fs status: $!");
    my $text = do { local $/; <$fh> };
    close $fh;
    return $text // '';
}

# Detach a mount a failed case left on $mnt_dir, so later cases mount there.
sub clear_mnt_dir {
    return unless -r '/proc/self/mounts';
    system('fusermount3', '-u', '-z', $mnt_dir) if fuse_mounted();
}

sub unmount_or_bail {
    my ($description) = @_;
    my @cmd =
      $^O eq 'darwin'
      ? ('/sbin/umount', $mnt_dir)
      : ('afpc', 'fs', 'unmount', $mnt_dir);
    my $rc = system(@cmd);

    is($rc, 0, $description);
    BAIL_OUT("$description failed: @cmd exited with " . ($rc >> 8))
      if $rc != 0;
}

# Return the names a directory lists, or undef when it cannot be opened.
sub listing_of {
    my ($dir) = @_;
    opendir(my $dh, $dir) or return undef;
    my @names = grep { $_ ne '.' && $_ ne '..' } readdir $dh;
    closedir $dh;
    return \@names;
}

# Replace the folder at $path with one holding the file at $inside, made
# before the old one goes: its new inode makes the server refuse the old ID.
sub replace_folder {
    my ($path, $inside) = @_;
    my $new  = "$path.new";
    my $file = "$new/$inside";
    (my $parent = $file) =~ s{/[^/]+\z}{};
    make_path($parent);
    write_bytes($file, 0);
    remove_tree($path);
    rename $new, $path or BAIL_OUT("Cannot rename $new: $!");
}

# -----------------------------------------------------------------------
# prepare test environment: ensure mount directory exists, start afpfsd
# -----------------------------------------------------------------------
mkdir $mnt_dir unless -d $mnt_dir;
ok(-d $mnt_dir, 'prepare: mount directory exists');

start_afpfsd_manager();

# -----------------------------------------------------------------------
# fuse_auth: authenticated mount
# -----------------------------------------------------------------------
sleep 1;
mount_or_bail(
              'fuse_auth: authenticated mount succeeds',
              'mount_afpfs', $AFP_AUTH_URL, $mnt_dir
);

open(my $wfh, '>', "$mnt_dir/sample.txt")
  or BAIL_OUT("Cannot write to mounted share: $!");
print $wfh "You should read this back\n";
close $wfh;

open(my $rfh, '<', "$mnt_dir/sample.txt")
  or BAIL_OUT("Cannot read from mounted share: $!");
my $content = do { local $/; <$rfh> };
close $rfh;
like( $content, qr/^You should read this back$/m,
      'fuse_auth: file content readable after write');

# -----------------------------------------------------------------------
# fuse_resume: authenticated suspend/resume keeps mounted volume usable
# -----------------------------------------------------------------------
is(system('afpc', 'fs', 'suspend', $mnt_dir), 0,
   'fuse_resume: authenticated suspend succeeds');

open(my $status_fh, '-|', 'afpc', 'fs', 'status', $mnt_dir)
  or BAIL_OUT("Cannot run afpc fs status: $!");
my $status          = do { local $/; <$status_fh> };
my $status_close_ok = close $status_fh;
my $status_rc       = $?;
ok($status_close_ok, 'fuse_resume: status command exits successfully')
  or diag('afpc fs status exited with ' . ($status_rc == -1 ? "close error: $!" : 'status ' . ($status_rc >> 8)));
like( $status, qr/connection: .*disconnected/,
      'fuse_resume: status reports disconnected server after suspend');

# A suspended session sends no second sleep request.
open(my $suspend_fh, '-|', 'afpc', 'fs', 'suspend', $mnt_dir)
  or BAIL_OUT("Cannot run afpc fs suspend: $!");
my $suspend_text = do { local $/; <$suspend_fh> };
close $suspend_fh;
isnt($?, 0, 'fuse_resume: a suspend of a suspended mount fails');
like( $suspend_text // '', qr/Unable to suspend the connection for /,
      'fuse_resume: and says that it failed');

is(system('afpc', 'fs', 'resume', $mnt_dir), 0,
   'fuse_resume: authenticated resume succeeds without new password');

open(my $resume_fh, '-|', 'afpc', 'fs', 'resume', $mnt_dir)
  or BAIL_OUT("Cannot run afpc fs resume: $!");
my $resume_text = do { local $/; <$resume_fh> };
close $resume_fh;
isnt($?, 0, 'fuse_resume: a resume of a mount that is not suspended fails');
like( $resume_text // '', qr/The connection for .* is not suspended/,
      'fuse_resume: and says why');

open(my $resume_rfh, '<', "$mnt_dir/sample.txt")
  or BAIL_OUT("Cannot read file after resume: $!");
my $resume_content = do { local $/; <$resume_rfh> };
close $resume_rfh;
like( $resume_content, qr/^You should read this back$/m,
      'fuse_resume: existing file readable after resume');

open(my $resume_wfh, '>', "$mnt_dir/resume.txt")
  or BAIL_OUT("Cannot write file after resume: $!");
print $resume_wfh "Resume write survived reconnect\n";
close $resume_wfh;

open(my $resume_check_fh, '<', "$mnt_dir/resume.txt")
  or BAIL_OUT("Cannot read resume check file: $!");
my $resume_check = do { local $/; <$resume_check_fh> };
close $resume_check_fh;
like( $resume_check, qr/^Resume write survived reconnect$/m,
      'fuse_resume: new file writable after resume');

unlink "$mnt_dir/resume.txt";
ok(!-e "$mnt_dir/resume.txt", 'fuse_resume: resume check file removed');

unmount_or_bail('fuse_auth: authenticated unmount succeeds');

# -----------------------------------------------------------------------
# fuse_auth: guest mount immediately after authenticated unmount
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_auth: guest mount succeeds',
              'mount_afpfs', $AFP_GUEST_URL, $mnt_dir
);

ok(
   -f "$mnt_dir/sample.txt",
   'fuse_auth: guest mount shows previously written file'
);

open(my $gfh, '<', "$mnt_dir/sample.txt")
  or BAIL_OUT("Cannot read file on guest mount: $!");
my $guest_content = do { local $/; <$gfh> };
close $gfh;
like( $guest_content, qr/^You should read this back$/m,
      'fuse_auth: guest mount file content matches');

unmount_or_bail('fuse_auth: guest unmount succeeds');

# -----------------------------------------------------------------------
# fuse_auth: authenticated mount cleanup immediately after guest unmount
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_auth: cleanup mount succeeds',
              'mount_afpfs', $AFP_AUTH_URL, $mnt_dir
);

open(my $cfh, '<', "$mnt_dir/sample.txt")
  or BAIL_OUT("Cannot read file on cleanup mount: $!");
my @lines = <$cfh>;
close $cfh;
like( $lines[0], qr/^You should read this back$/,
      'fuse_auth: cleanup mount file content matches');
is(scalar @lines, 1, 'fuse_auth: file has exactly one line');

# -----------------------------------------------------------------------
# fuse_requests: the status text counts the session's requests by command.
# -----------------------------------------------------------------------
my $counts = request_counts();
is($counts->{afpOpenVol}, 1, 'fuse_requests: status counts one FPOpenVol');
ok(($counts->{afpReadExt} // 0) >= 1,
   'fuse_requests: status counts the reads of this mount');

# -----------------------------------------------------------------------
# fuse_quantum: a direct read is one FPReadExt per server quantum. dd's
# buffer sits on a page boundary, so each 1 MiB read is one FUSE request. A
# Perl buffer does not, and the kernel would split it in two.
# -----------------------------------------------------------------------
SKIP: {
    skip 'direct reads with dd are Linux', 2 unless $^O eq 'linux';
    write_bytes("$mnt_dir/quantum.bin", 4 << 20);
    my @dd     = ('dd', "if=$mnt_dir/quantum.bin", 'of=/dev/null', 'bs=1M', 'iflag=direct', 'status=none');
    my $before = request_counts();
    my $rc     = system(@dd);
    my $after  = request_counts();
    is($rc, 0, 'fuse_quantum: dd reads 4 MiB directly');
    is(request_delta($before, $after, 'afpReadExt'), 4,
       'fuse_quantum: a 4 MiB direct read is four FPReadExt');
    unlink "$mnt_dir/quantum.bin";
}

# -----------------------------------------------------------------------
# fuse_quantum_edges: reads at offsets across a quantum's edge, direct and
# through the page cache, return their range's bytes; one past the end is short.
# -----------------------------------------------------------------------
{
    my $q    = server_quantum();
    my $size = 3 * $q + 12345;
    my $step = int($q / 3) + 7;
    my $path = "$mnt_dir/edges.bin";
    # write_bytes()'s pattern, which gives the bytes of any range.
    my $expected = substr(pack('N*', 0 .. (($size + 3) >> 2) - 1), 0, $size);
    write_bytes($path, $size);

    # Read the file in order, $step bytes a read, and check each read's bytes,
    # the total and the read of 0 at the end.
    my $in_order = sub {
        my ($flags, $name) = @_;
        sysopen(my $fh, $path, O_RDONLY | $flags) or BAIL_OUT("Cannot open $path: $!");
        my ($total, $got, $bytes, @wrong) = (0);

        while ($got = sysread($fh, $bytes, $step)) {
            push @wrong, $total if $bytes ne substr($expected, $total, $got);
            $total += $got;
        }

        close $fh;
        is($total,   $size, "fuse_quantum_edges: $name read the whole file");
        is($got,     0,     "fuse_quantum_edges: $name end in a read of 0");
        is("@wrong", '',    "fuse_quantum_edges: $name each have the bytes of their range");
    };

  SKIP: {
        skip 'this Perl has no O_DIRECT', 5 unless $O_DIRECT;
        $in_order->($O_DIRECT, 'direct reads of a third of a quantum and 7 bytes');
        my @edges = (
                     [$q - 1,         2],
                     [$q - 4096,      8192],
                     [$q - 1,         $q + 2],
                     [2 * $q - 100,   200],
                     [$q >> 1,        2 * $q],
                     [3 * $q - 1,     12346],
                     [3 * $q + 12340, 100],
        );
        my (@counts, @lengths, @wrong);
        sysopen(my $fh, $path, O_RDONLY | $O_DIRECT) or BAIL_OUT("Cannot open $path for direct reading: $!");

        for my $edge (@edges) {
            my ($at, $len) = @$edge;
            sysseek($fh, $at, 0);
            my $got = sysread($fh, my $bytes, $len);
            push @counts,  $got // 'undef';
            push @lengths, $at + $len < $size ? $len : $size - $at;
            push @wrong,   $at unless defined $got && $bytes eq substr($expected, $at, $got);
        }

        close $fh;
        is("@counts", "@lengths",
           'fuse_quantum_edges: direct reads across an edge return their lengths, short past the end');
        is("@wrong", '', 'fuse_quantum_edges: direct reads across an edge each have the bytes of their range');
    }

    $in_order->(0, 'reads through the page cache');
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_create_flight: a create sends one each of FPCreateFile, FPOpenFork and
# FPSetFileDirParms; the read sent with the mode answers libfuse's stat.
# -----------------------------------------------------------------------
{
    my $before = settled_counts();
    my $cached = cache_counts();

    for my $n (1 .. 4) {
        sysopen(my $fh, "$mnt_dir/flight.$n", O_WRONLY | O_CREAT | O_EXCL, 0640)
          or BAIL_OUT("Cannot create $mnt_dir/flight.$n: $!");
        close $fh;
    }

    my $after = counts_after_release($before, 4);
    is(request_delta($before, $after, 'afpCreateFile'), 4,
       'fuse_create_flight: one FPCreateFile a file');
    is(request_delta($before, $after, 'afpOpenFork'), 4,
       'fuse_create_flight: one FPOpenFork a file');
    is(request_delta($before, $after, 'afpSetFileDirParms'), 4,
       'fuse_create_flight: one FPSetFileDirParms a file');

  SKIP: {
        skip 'this count follows the Linux kernel caches', 1 unless $^O eq 'linux';
        is(cache_delta($cached, cache_counts(), 'fetches'), 4,
           "fuse_create_flight: one fetch a file, the kernel's lookup; libfuse's stats fetch nothing");
    }

    unlink map {"$mnt_dir/flight.$_"} 1 .. 4;
}

# -----------------------------------------------------------------------
# fuse_listing: 800 entries take four FPEnumerateExt2 and one FPGetFileDirParms.
# -----------------------------------------------------------------------
{
    my $dir = "$mnt_dir/listing";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    for my $i (0 .. 799) {
        my $name = sprintf('%s/f%04d', $dir, $i);
        open(my $fh, '>', $name) or BAIL_OUT("Cannot create $name: $!");
        close $fh;
    }

    my $before = request_counts();
    my @names  = @{listing_of($dir) // BAIL_OUT("Cannot open $dir: $!")};
    my $after  = request_counts();
    is(scalar @names, 800, 'fuse_listing: 800 entries listed');
    is(request_delta($before, $after, 'afpEnumerateExt2'), 4,
       'fuse_listing: 800 entries are the first page and three pages asked ahead, the last past the end');
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_listing: the listing reads the directory\'s count once');
    unlink map {"$dir/$_"} @names;
    rmdir $dir;
    ok(!-e $dir, 'fuse_listing: listing directory removed');
}

# -----------------------------------------------------------------------
# fuse_pages_ahead: 3,000 entries list once each in seventeen FPEnumerateExt2.
# -----------------------------------------------------------------------
{
    my $dir   = "$mnt_dir/ahead";
    my @files = map { sprintf('f%04d', $_) } 0 .. 2999;
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    # This END runs also after a bail-out, before the one that ends afpfsd.
    my $clean = sub {
        unlink map {"$dir/$_"} @files;
        return rmdir $dir;
    };
    my $made = 1;
    END { $clean->() if $made }

    write_bytes("$dir/$_", 0) for @files;
    # The chmod has the mount read the directory's count again.
    chmod 0755, $dir or BAIL_OUT("Cannot chmod $dir: $!");
    stat $dir;
    my $before = request_counts();
    my @names  = sort @{listing_of($dir) // BAIL_OUT("Cannot open $dir: $!")};
    my $after  = request_counts();
    is_deeply(\@names, \@files, 'fuse_pages_ahead: 3,000 entries listed, each once');
    is(request_delta($before, $after, 'afpEnumerateExt2'), 17,
       'fuse_pages_ahead: 3,000 entries are the first page and sixteen pages asked ahead');

    # The unlink ends the cached count; the next listing has the server's.
    unlink "$dir/f2999" or BAIL_OUT("Cannot remove $dir/f2999: $!");
    $before = request_counts();
    @names  = sort @{listing_of($dir) // BAIL_OUT("Cannot open $dir: $!")};
    $after  = request_counts();
    is_deeply(\@names, [@files[0 .. 2998]],
              'fuse_pages_ahead: 2,999 entries listed after a removal, each once');
    is(request_delta($before, $after, 'afpEnumerateExt2'), 17,
       'fuse_pages_ahead: 2,999 entries are the first page and sixteen pages asked ahead');
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_pages_ahead: the listing after a removal reads the directory\'s count again');
    ok($clean->(), 'fuse_pages_ahead: listing directory removed')
      or BAIL_OUT("Cannot remove $dir: $!");
    $made = 0;
}

# -----------------------------------------------------------------------
# fuse_names: a name of forty U+0390, which decomposes from two bytes each to
# six, reaches the server.
# -----------------------------------------------------------------------
{
    my $path = "$mnt_dir/" . ("\xce\x90" x 40);
    ok(sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_EXCL), 'fuse_names: a file named with forty U+0390 is created');
    close $fh if $fh;
    ok(unlink($path) && !-e $path, 'fuse_names: the file named with forty U+0390 is removed');
}

# -----------------------------------------------------------------------
# fuse_sibling: a read beside a dirty fork of the same file sends no flush.
# -----------------------------------------------------------------------
SKIP: {
    skip 'this Perl has no O_DIRECT', 2 unless $O_DIRECT;
    my $path   = "$mnt_dir/sibling.bin";
    my $before = request_counts();
    sysopen(my $writer, $path, O_WRONLY | O_CREAT | O_TRUNC)
      or BAIL_OUT("Cannot create $path: $!");
    syswrite($writer, "\1" x 4096) == 4096
      or BAIL_OUT("Short write to $path: $!");
    sysopen(my $reader, $path, O_RDONLY | $O_DIRECT)
      or BAIL_OUT("Cannot open $path for direct reading: $!");
    my $got   = sysread($reader, my $buf, 4096);
    my $after = request_counts();
    is($got, 4096, 'fuse_sibling: the written bytes read back');
    is(flush_delta($before, $after), 0,
       'fuse_sibling: the read beside the dirty fork sends no flush');
    close $reader;
    close $writer;
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_close: close(2) sends no flush. A write to an O_SYNC or O_DSYNC file
# and fsync(2) each send one FPSyncFork.
# -----------------------------------------------------------------------
{
    my $path   = "$mnt_dir/flush.txt";
    my $before = settled_counts();
    open(my $fh, '>', $path) or BAIL_OUT("Cannot create $path: $!");
    print $fh "x" x 4096;
    close $fh;
    my $after = counts_after_release($before, 1);
    is(flush_delta($before, $after), 0,
       'fuse_close: closing a written file sends no flush');

    $before = request_counts();
    open($fh, '>', $path) or BAIL_OUT("Cannot open $path: $!");
    print $fh "y";
    $fh->flush;
    ok($fh->sync, 'fuse_fsync: fsync(2) succeeds');
    $after = request_counts();
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_fsync: fsync(2) sends one FPSyncFork');
    close $fh;

  SKIP: {
        skip 'Linux turns a write to a sync file into an fsync', 2 unless $^O eq 'linux';

        # The kernel flushes an O_DSYNC write as fdatasync(2) does.
        for my $flag ([O_SYNC, 'O_SYNC'], [O_DSYNC, 'O_DSYNC']) {
            my ($bits, $name) = @$flag;
            $before = request_counts();
            sysopen($fh, $path, O_WRONLY | $bits) or BAIL_OUT("Cannot open $path: $!");
            syswrite($fh, "z" x 4096) == 4096
              or BAIL_OUT("Short write to $path: $!");
            $after = request_counts();
            close $fh;
            is(request_delta($before, $after, 'afpSyncFork'), 1,
               "fuse_fsync: a write to an $name file sends one FPSyncFork");
        }
    }
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_resource_close: closing a written resource fork sends no flush.
# -----------------------------------------------------------------------
{
    my $path = "$mnt_dir/resource.txt";
    write_bytes($path, 16);
    my $before = settled_counts();
    open(my $fh, '>', "$mnt_dir/.AppleDouble/resource.txt")
      or BAIL_OUT("Cannot open the resource fork of $path: $!");
    print $fh "r" x 16;
    close $fh;
    my $after = counts_after_release($before, 1);
    is(flush_delta($before, $after), 0,
       'fuse_resource_close: closing a written resource fork sends no flush');
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_appledouble: ftruncate(2) through a resource fork's handle sets that
# fork's length. A FinderInfo pseudo-file's handle outlives a read and
# accepts an ftruncate(2).
# -----------------------------------------------------------------------
{
    my $path = "$mnt_dir/appledouble.txt";
    my $fork = "$mnt_dir/.AppleDouble/appledouble.txt";
    write_bytes($path, 16);
    sysopen(my $fh, $fork, O_WRONLY | O_CREAT | O_TRUNC) or BAIL_OUT("Cannot open the resource fork of $path: $!");
    syswrite($fh, "r" x 4096) == 4096
      or BAIL_OUT("Short write to the resource fork of $path: $!");
    ok(truncate($fh, 1024), 'fuse_appledouble: ftruncate(2) through a resource fork handle succeeds');
    close $fh;
    is(-s $fork, 1024, 'fuse_appledouble: the truncation sets the resource fork length');

    # O_DIRECT sends the second read to afpfsd too.
    sysopen($fh, "$fork.finderinfo", O_RDONLY | $O_DIRECT) or BAIL_OUT("Cannot open the FinderInfo of $path: $!");
    my $first = sysread($fh, my $info, 32);
    sysseek($fh, 0, 0);
    my $second = sysread($fh, $info, 32);
    ok(($first // 0) == 32 && ($second // 0) == 32 && $fh->sync,
       'fuse_appledouble: a FinderInfo pseudo-file reads twice through one handle and syncs');
    close $fh;

    sysopen($fh, "$fork.finderinfo", O_WRONLY) or BAIL_OUT("Cannot open the FinderInfo of $path: $!");
    ok(truncate($fh, 0), 'fuse_appledouble: ftruncate(2) of a FinderInfo pseudo-file succeeds');
    close $fh;
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_ftruncate: ftruncate(2) sets a fork's length whatever length its
# handle last recorded.
# -----------------------------------------------------------------------
{
    my $path = "$mnt_dir/ftruncate.txt";
    my $fork = "$mnt_dir/.AppleDouble/ftruncate.txt";
    write_bytes($path, 4096);
    sysopen(my $fh, $path, O_WRONLY) or BAIL_OUT("Cannot open $path: $!");
    ok(truncate($fh, 0), 'fuse_ftruncate: ftruncate(2) to 0 of a file opened without O_TRUNC succeeds');
    close $fh;
    ok(-z $path, 'fuse_ftruncate: the truncation empties the file opened without O_TRUNC');

    write_bytes($path, 4096);
    sysopen(my $first,  $path, O_RDWR)             or BAIL_OUT("Cannot open $path: $!");
    sysopen(my $second, $path, O_WRONLY | O_TRUNC) or BAIL_OUT("Cannot truncate $path: $!");
    close $second;
    truncate($first, 4096) or BAIL_OUT("Cannot ftruncate $path: $!");
    close $first;
    is(-s $path, 4096, 'fuse_ftruncate: ftruncate(2) restores the length another handle truncated');

    write_bytes($fork, 4096);
    sysopen($fh, $fork, O_WRONLY) or BAIL_OUT("Cannot open the resource fork of $path: $!");
    ok(truncate($fh, 0), 'fuse_ftruncate: ftruncate(2) to 0 of a written resource fork succeeds');
    close $fh;
    ok(-z $fork, 'fuse_ftruncate: the truncation empties the resource fork');
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_copy: coreutils cp uses copy_file_range, so a file copies on the
# server, with its resource fork, once its data fork reaches 8 MiB. Before
# Netatalk 4.5, the cap is 1 GiB for both forks together. Any other file goes
# through the client.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the copy operation is 64-bit Linux, tested on x86_64 and aarch64', 18
      unless $copy_file_range_nr;
    my $src = "$mnt_dir/copy_large.src";
    my $dst = "$mnt_dir/copy_large.dst";
    write_bytes($src, 16 << 20);
    utime(978307200, 978307200, $src) or BAIL_OUT("Cannot set the times of $src: $!");
    my $before = request_counts();
    is(system('cp', '-p', $src, $dst), 0, 'fuse_copy: cp -p of 16 MiB succeeds');
    my $after = request_counts();
    is(request_delta($before, $after, 'afpCopyFile'), 1,
       'fuse_copy: a 16 MiB copy is one FPCopyFile');
    is(request_delta($before, $after, 'afpReadExt'), 0,
       'fuse_copy: a 16 MiB copy reads nothing through the client');
    is(request_delta($before, $after, 'afpWriteExt'), 0,
       'fuse_copy: a 16 MiB copy writes nothing through the client');
    is(system('cmp', '-s', $src, $dst), 0,
       'fuse_copy: the 16 MiB copy matches its source');
    is((stat $dst)[9], 978307200, "fuse_copy: cp -p keeps the source's modification time");
    my $ino = (stat $dst)[1];
    # Past the kernel's entry timeout, the name is looked up again.
    Time::HiRes::sleep(1.5);
    is((stat $dst)[1], $ino, 'fuse_copy: the copy keeps its st_ino past the entry timeout');
    unlink $src, $dst;

    # The name is UTF-8 "copy_gate_é".
    $src = "$mnt_dir/copy_gate_\xc3\xa9.src";
    $dst = "$mnt_dir/copy_gate_\xc3\xa9.dst";
    write_bytes($src, 8 << 20);
    $before = request_counts();
    is(system('cp', $src, $dst), 0, 'fuse_copy: cp under a non-ASCII name succeeds');
    $after = request_counts();
    is(request_delta($before, $after, 'afpCopyFile'), 1,
       'fuse_copy: an 8 MiB copy under a non-ASCII name is one FPCopyFile');
    is(system('cmp', '-s', $src, $dst), 0,
       'fuse_copy: the copy under a non-ASCII name matches its source');
    unlink $src, $dst;

    $src = "$mnt_dir/copy_small.src";
    $dst = "$mnt_dir/copy_small.dst";
    my $quantum = server_quantum();
    my $quanta  = int(((8188 << 10) + $quantum - 1) / $quantum);
    write_bytes($src, 8188 << 10);
    $before = request_counts();
    is(system('cp', $src, $dst), 0, 'fuse_copy: cp of 8188 KiB succeeds');
    $after = request_counts();
    is(request_delta($before, $after, 'afpCopyFile'), 0,
       'fuse_copy: a copy below 8 MiB stays on the client');
    is(request_delta($before, $after, 'afpReadExt'), $quanta,
       'fuse_copy: an 8188 KiB copy reads a quantum at a time');
    is(request_delta($before, $after, 'afpWriteExt'), $quanta,
       'fuse_copy: an 8188 KiB copy writes a quantum at a time');
    is(system('cmp', '-s', $src, $dst), 0,
       'fuse_copy: the 8188 KiB copy matches its source');
    unlink $src, $dst;

    $src = "$mnt_dir/copy_forked.src";
    $dst = "$mnt_dir/copy_forked.dst";
    write_bytes($src,                                    8 << 20);
    write_bytes("$mnt_dir/.AppleDouble/copy_forked.src", 4096);
    $before = request_counts();
    is(system('cp', $src, $dst), 0, 'fuse_copy: cp of a file with a resource fork succeeds');
    $after = request_counts();
    is(request_delta($before, $after, 'afpCopyFile'), 1,
       'fuse_copy: a file with a resource fork is one FPCopyFile');
    is(-s "$mnt_dir/.AppleDouble/copy_forked.dst", 4096,
       'fuse_copy: the copy on the server carries the resource fork');
    unlink $src, $dst;
}

# -----------------------------------------------------------------------
# fuse_copy_caps: a source of 256 MiB copies on the server. On Netatalk
# before 4.5, one above 1 GiB, in its data fork or both forks, goes through
# the client.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 5 unless $copy_file_range_nr;
    my $quantum = server_quantum();
    my $src     = "$mnt_dir/caps.src";
    my $dst     = "$mnt_dir/caps.dst";

    # Run counted_copy() of a whole sparse source with $resource bytes of
    # resource fork. A truncation sets the length without moving bytes.
    my $sparse_copy = sub {
        my ($size, $resource) = @_;
        sysopen(my $fh, $src, O_WRONLY | O_CREAT | O_TRUNC) or BAIL_OUT("Cannot create $src: $!");
        truncate($fh, $size)                                or BAIL_OUT("Cannot truncate $src: $!");
        close $fh;
        write_bytes("$mnt_dir/.AppleDouble/caps.src", $resource) if $resource;
        sysopen(my $in,  $src, O_RDONLY)                    or BAIL_OUT("Cannot open $src: $!");
        sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $dst: $!");
        my @counted = counted_copy($in, $out, $size, 0, 0);
        close $out;
        close $in;
        unlink $src, $dst;
        return @counted;
    };

    my ($copied, $before, $after) = $sparse_copy->(256 << 20, 0);
    ok($copied == 256 << 20 && request_delta($before, $after, 'afpCopyFile') == 1,
       'fuse_copy_caps: a source of 256 MiB is copied on the server');

  SKIP: {
        my ($major, $minor) = status_text() =~ /^\s+type: Netatalk(\d+)\.(\d+)/m;
        skip 'Netatalk 4.5 and later copy any size on the server', 4
          if defined $minor && ($major > 4 || ($major == 4 && $minor >= 5));

        for my $case (
                      [1025 << 20, 0,       'a source above 1 GiB in its data fork'],
                      [1023 << 20, 2 << 20, 'a source above 1 GiB in both forks']
        ) {
            my ($size, $resource, $what) = @$case;
            ($copied, $before, $after) = $sparse_copy->($size, $resource);
            is(offload_delta($before, $after), 0,
               "fuse_copy_caps: $what is not copied on the server");
            is($copied, $size < 16 * $quantum ? $size : 16 * $quantum,
               "fuse_copy_caps: $what copies at most sixteen quanta through the client");
        }
    }
}

# -----------------------------------------------------------------------
# fuse_copy_bound: one copy_file_range(2) through the client returns after
# sixteen quanta, and the caller continues from there.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 3 unless $copy_file_range_nr;
    my $quantum = server_quantum();
    my $src     = "$mnt_dir/bound.src";
    my $dst     = "$mnt_dir/bound.dst";
    write_bytes($src, 20 * $quantum);
    write_bytes($dst, 0);
    # The copy stays off the server because the handle below did not create
    # the destination, not because the creating handle's release is still
    # pending.
    settled_counts();
    sysopen(my $in,  $src, O_RDONLY) or BAIL_OUT("Cannot open $src: $!");
    sysopen(my $out, $dst, O_WRONLY) or BAIL_OUT("Cannot open $dst: $!");
    my $copied = copy_range($in, $out, 20 * $quantum);
    my $rest   = copy_range($in, $out, 20 * $quantum);
    close $out;
    close $in;
    is($copied, 16 * $quantum, 'fuse_copy_bound: one call copies sixteen quanta');
    is($rest,   4 * $quantum,  'fuse_copy_bound: the next call copies the rest from there');

    is(system('cmp', '-s', $src, $dst), 0, 'fuse_copy_bound: the copy matches its source');
    unlink $src, $dst;
}

# -----------------------------------------------------------------------
# fuse_copy_ranges: copies the server cannot make, of part of the source or
# at other offsets, go through the client to the offsets asked for. So does a
# whole source into a destination at another offset, with a second handle
# open or a resource fork, or written since its create.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 13 unless $copy_file_range_nr;
    my $src = "$mnt_dir/ranges.src";
    my $dst = "$mnt_dir/ranges.dst";
    write_bytes($src, 8 << 20);
    sysopen(my $in,  $src, O_RDONLY)                    or BAIL_OUT("Cannot open $src: $!");
    sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $dst: $!");
    my $before = request_counts();
    my $part   = copy_range($in, $out, 768 << 10, 0,        0);
    my $moved  = copy_range($in, $out, 32 << 10,  16 << 10, 768 << 10);
    my $after  = request_counts();
    close $out;
    is($part,  768 << 10, 'fuse_copy_ranges: a copy of part of the source copies that part');
    is($moved, 32 << 10,  'fuse_copy_ranges: a copy between other offsets copies its length');
    is(offload_delta($before, $after), 0,
       'fuse_copy_ranges: neither copy goes to the server');
    ok(same_bytes($src, $dst, 768 << 10),
       'fuse_copy_ranges: the part lands at the start of the destination');
    ok(same_bytes($src, $dst, 32 << 10, 16 << 10, 768 << 10),
       'fuse_copy_ranges: the other range lands at its destination offset');

    my $twice = "$mnt_dir/ranges.twice";
    sysopen(my $first,  $twice, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $twice: $!");
    sysopen(my $second, $twice, O_WRONLY)                    or BAIL_OUT("Cannot open $twice: $!");
    my $copied;
    ($copied, $before, $after) = counted_copy($in, $first, 8 << 20, 0, 0);
    close $second;
    close $first;
    is(offload_delta($before, $after), 0,
       'fuse_copy_ranges: a destination with a second handle open is not copied on the server');
    ok($copied == 8 << 20 && same_bytes($src, $twice, 8 << 20),
       'fuse_copy_ranges: the destination with a second handle open holds the copy');

    my $shifted = "$mnt_dir/ranges.shifted";
    sysopen(my $shift_out, $shifted, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $shifted: $!");
    ($copied, $before, $after) = counted_copy($in, $shift_out, 8 << 20, 0, 256 << 10);
    close $shift_out;
    is(offload_delta($before, $after), 0,
       'fuse_copy_ranges: a whole source to another destination offset is not copied on the server');
    ok($copied == 8 << 20 && same_bytes($src, $shifted, 8 << 20, 0, 256 << 10),
       'fuse_copy_ranges: the whole source lands at its destination offset');

    my $written = "$mnt_dir/ranges.written";
    sysopen(my $written_out, $written, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $written: $!");
    syswrite($written_out, "\xff" x (8368 << 10)) == 8368 << 10
      or BAIL_OUT("Short write to $written: $!");
    ($copied, $before, $after) = counted_copy($in, $written_out, 8 << 20, 0, 0);
    close $written_out;
    is(offload_delta($before, $after), 0,
       'fuse_copy_ranges: a destination written since its create is not copied on the server');
    ok($copied == 8 << 20 && same_bytes($src, $written, 8 << 20) && (-s $written) == (8368 << 10),
       'fuse_copy_ranges: the copy overwrites the written destination and keeps its tail');

    my $forked = "$mnt_dir/ranges.forked";
    sysopen(my $forked_out, $forked, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $forked: $!");
    set_resource_fork($forked, "r" x 4096);
    ($copied, $before, $after) = counted_copy($in, $forked_out, 8 << 20, 0, 0);
    close $forked_out;
    close $in;
    is(offload_delta($before, $after), 0,
       'fuse_copy_ranges: a destination with a resource fork is not copied on the server');
    ok($copied == 8 << 20 && (-s "$mnt_dir/.AppleDouble/ranges.forked") == 4096,
       'fuse_copy_ranges: the destination keeps its resource fork');
    unlink $src, $dst, $twice, $shifted, $written, $forked;
}

# -----------------------------------------------------------------------
# fuse_copy_metadata: a copy on the server keeps the mode given to its
# destination and takes the time of the copy as its modification time.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 5 unless $copy_file_range_nr;
    my $src = "$mnt_dir/metadata.src";
    my $dst = "$mnt_dir/metadata.dst";
    write_bytes($src, 8 << 20);
    chmod(0600, $src)                                   or BAIL_OUT("Cannot chmod $src: $!");
    utime(978307200, 978307200, $src)                   or BAIL_OUT("Cannot set the times of $src: $!");
    sysopen(my $in, $src, O_RDONLY)                     or BAIL_OUT("Cannot open $src: $!");
    sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $dst: $!");
    chmod(0640, $dst)                                   or BAIL_OUT("Cannot chmod $dst: $!");
    my $start = time;
    my ($copied, $before, $after) = counted_copy($in, $out, 8 << 20, 0, 0);
    my @fst = stat $out;
    close $out;
    close $in;
    is($fst[7], 8 << 20, 'fuse_copy_metadata: fstat() of the destination after the copy shows its length');
    is($copied, 8 << 20, 'fuse_copy_metadata: the copy copies the whole source');
    is(request_delta($before, $after, 'afpCopyFile'), 1,
       'fuse_copy_metadata: the copy goes to the server');
    # The sleep outlasts the kernel's attribute cache, so stat(2) asks the
    # server.
    sleep 2;
    my @st = stat $dst;
    is($st[2] & 07777, 0640, 'fuse_copy_metadata: the copy keeps the mode of its destination');
    ok($st[9] >= $start - 1, 'fuse_copy_metadata: the copy takes the time of the copy');
    unlink $src, $dst;
}

# -----------------------------------------------------------------------
# fuse_copy_sync: a copy into an O_SYNC or O_DSYNC file ends with a flush, as
# a write does.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 4 unless $copy_file_range_nr;
    my $src = "$mnt_dir/sync.src";
    write_bytes($src, 8 << 20);

    for my $flag ([O_SYNC, 'O_SYNC'], [O_DSYNC, 'O_DSYNC']) {
        my ($bits, $name) = @$flag;
        my $dst = "$mnt_dir/sync.$name";
        sysopen(my $in,  $src, O_RDONLY)                            or BAIL_OUT("Cannot open $src: $!");
        sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL | $bits) or BAIL_OUT("Cannot create $dst: $!");
        my ($copied, $before, $after) = counted_copy($in, $out, 8 << 20, 0, 0);
        close $out;
        close $in;
        is($copied, 8 << 20, "fuse_copy_sync: the copy into an $name file succeeds");
        is(request_delta($before, $after, 'afpSyncFork'), 1,
           "fuse_copy_sync: the copy into an $name file sends one FPSyncFork");
        unlink $dst;
    }
    unlink $src;
}

# -----------------------------------------------------------------------
# fuse_copy_resource: a resource fork copies through the client, a read and a
# write per quantum.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 4 unless $copy_file_range_nr;
    my $src = "$mnt_dir/rsrc.src";
    my $dst = "$mnt_dir/rsrc.dst";
    write_bytes($src,                             0);
    write_bytes($dst,                             0);
    write_bytes("$mnt_dir/.AppleDouble/rsrc.src", 256 << 10);
    sysopen(my $in, "$mnt_dir/.AppleDouble/rsrc.src", O_RDONLY)
      or BAIL_OUT("Cannot open the resource fork of $src: $!");
    sysopen(my $out, "$mnt_dir/.AppleDouble/rsrc.dst", O_WRONLY)
      or BAIL_OUT("Cannot open the resource fork of $dst: $!");
    my ($copied, $before, $after) = counted_copy($in, $out, 256 << 10, 0, 0);
    close $out;
    close $in;
    is($copied, 256 << 10, 'fuse_copy_resource: the resource fork copies whole');
    is(request_delta($before, $after, 'afpReadExt'), 1,
       'fuse_copy_resource: 256 KiB of resource fork is one FPReadExt');
    is(request_delta($before, $after, 'afpWriteExt'), 1,
       'fuse_copy_resource: 256 KiB of resource fork is one FPWriteExt');
    ok(same_bytes("$mnt_dir/.AppleDouble/rsrc.src", "$mnt_dir/.AppleDouble/rsrc.dst", 256 << 10),
       'fuse_copy_resource: the copy matches its source');
    unlink $src, $dst;
}

# -----------------------------------------------------------------------
# fuse_copy_renamed: another session renames a destination or a source after
# its open and puts another file at its old name. The copy goes through the
# open fork, and the file at the old name stays as it is.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 8 unless $copy_file_range_nr;
    # A second mount is a second session, whose rename leaves this
    # session's open fork under the old name on the server.
    my $other = "$mnt_dir.other";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_copy_renamed: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);
    my $size   = 8 << 20;
    my $src    = "$mnt_dir/renamed.src";
    my $dst    = "$mnt_dir/renamed.dst";
    my $kept   = "$mnt_dir/renamed.kept";
    my $before = request_counts();
    write_bytes($src, $size);
    sysopen(my $in,  $src, O_RDONLY)                    or BAIL_OUT("Cannot open $src: $!");
    sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $dst: $!");
    rename("$other/renamed.dst", "$other/renamed.kept") or BAIL_OUT("Cannot rename $other/renamed.dst: $!");
    write_bytes("$other/renamed.dst", 0);
    # A listing through this mount caches the new file under the old name
    # in this session's server.
    opendir(my $dh, $mnt_dir) or BAIL_OUT("Cannot list $mnt_dir: $!");
    my @listing = readdir $dh;
    closedir $dh;
    my $copied = copy_range($in, $out, $size);
    my $after  = request_counts();
    close $out;
    close $in;
    is($copied, $size, 'fuse_copy_renamed: copy_file_range copies the whole source');
    is(offload_delta($before, $after), 0,
       'fuse_copy_renamed: the renamed destination is not copied on the server');
    # The copy's writes forgot the size the listing cached, through the fork's
    # node ID; the sleep outlasts the kernel's attribute cache for cmp.
    sleep 2;
    is(system('cmp', '-s', $src, $kept), 0, 'fuse_copy_renamed: the renamed destination holds the copy');
    ok(-e $dst && -z $dst, 'fuse_copy_renamed: the file at the old name stays empty');
    unlink $src, $dst, $kept;

    $src  = "$mnt_dir/renamed2.src";
    $dst  = "$mnt_dir/renamed2.dst";
    $kept = "$mnt_dir/renamed2.kept";
    write_bytes($src, $size);
    sysopen($in, $src, O_RDONLY)                          or BAIL_OUT("Cannot open $src: $!");
    sysopen($out, $dst, O_WRONLY | O_CREAT | O_EXCL)      or BAIL_OUT("Cannot create $dst: $!");
    rename("$other/renamed2.src", "$other/renamed2.kept") or BAIL_OUT("Cannot rename $other/renamed2.src: $!");
    open(my $other_src, '>', "$other/renamed2.src")       or BAIL_OUT("Cannot create $other/renamed2.src: $!");
    print $other_src "\xaa" x $size;
    close $other_src;
    opendir($dh, $mnt_dir) or BAIL_OUT("Cannot list $mnt_dir: $!");
    @listing = readdir $dh;
    closedir $dh;
    ($copied, $before, $after) = counted_copy($in, $out, $size, 0, 0);
    close $out;
    close $in;
    is(offload_delta($before, $after), 0,
       'fuse_copy_renamed: a renamed source is not copied on the server');
    ok($copied == $size && same_bytes($kept, $dst, $size),
       'fuse_copy_renamed: the copy holds the renamed source, not the file at its old name');
    unlink $src, $dst, $kept;
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_copy_renamed: the second mount unmounts');
    rmdir $other;
}

# -----------------------------------------------------------------------
# fuse_xattr_names: a name in the kernel's own namespaces is answered
# without a request, and a user. name or one without a namespace goes to
# the server. The kernel can ask for security.capability before each write
# and copy; the daemon's debug log shows when it does.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 11 unless $getxattr_nr;
    my $path = "$mnt_dir/xattr_names.txt";
    write_bytes($path, 0);
    my @kernel = xattr_calls($path, 'system.afpc_test');
    is($kernel[0], Errno::ENODATA(),    'fuse_xattr_names: getxattr(2) of system.afpc_test finds no attribute');
    is($kernel[1], Errno::EOPNOTSUPP(), 'fuse_xattr_names: setxattr(2) of system.afpc_test is not supported');
    is($kernel[2], Errno::ENODATA(),    'fuse_xattr_names: removexattr(2) of system.afpc_test finds no attribute');
    is($kernel[3], 0,                   'fuse_xattr_names: system.afpc_test sends no request');

    my @security = xattr_calls($path, 'security.afpc_test');
    is($security[0], Errno::ENODATA(), 'fuse_xattr_names: getxattr(2) of security.afpc_test finds no attribute');
    is($security[3], 0,                'fuse_xattr_names: security.afpc_test sends no request');

    for my $name ('user.afpc_test', 'afpc_test') {
        my @calls = xattr_calls($path, $name);
        is($calls[0], Errno::ENODATA(), "fuse_xattr_names: getxattr(2) of an absent $name finds no attribute");
        is($calls[3], 3,                "fuse_xattr_names: the three calls on $name send three requests");
    }

  SKIP: {
        skip $DEBUG_LOG_SKIP, 1 unless $AFP_FUSE_DEBUG_LOG;
        my $written = "$mnt_dir/xattr_names.bin";
        my $offset  = -s $AFP_FUSE_DEBUG_LOG;
        my $before  = request_counts();
        write_bytes($written, 4096);
        sysopen(my $in,  $written,        O_RDONLY)                    or BAIL_OUT("Cannot open $written: $!");
        sysopen(my $out, "$written.copy", O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $written.copy: $!");
        copy_range($in, $out, 4096, 0, 0) == 4096 or BAIL_OUT("Cannot copy $written: $!");
        close $out;
        close $in;
        my $after = request_counts();
        # The log names an inode, the node ID each file's stat(2) shows.
        my $inodes = join '|', map { (stat $_)[1] } $written, "$written.copy";
        my $asked  = () = daemon_log_since($offset) =~ m{\*\*\* getxattr ino=(?:$inodes):security\.capability}g;
        unlink $written, "$written.copy";
        skip 'this kernel does not ask the filesystem for security.capability', 1 unless $asked;
        is(request_delta($before, $after, 'afpGetExtAttr'), 0,
           'fuse_xattr_names: a write and a copy_file_range(2) send no FPGetExtAttr');
    }
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_xattr_metadata: Netatalk's metadata attribute stays the server's
# under its user. name, without a request.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 4 unless $getxattr_nr;
    my $path = "$mnt_dir/xattr_metadata.txt";
    write_bytes($path, 0);
    my @meta = xattr_calls($path, 'user.org.netatalk.Metadata');
    is($meta[0], Errno::ENODATA(), 'fuse_xattr_metadata: getxattr(2) of user.org.netatalk.Metadata finds no attribute');
    is($meta[1], 0,                'fuse_xattr_metadata: setxattr(2) of user.org.netatalk.Metadata succeeds');
    is($meta[2], Errno::EACCES(),  'fuse_xattr_metadata: removexattr(2) of user.org.netatalk.Metadata is refused');
    is($meta[3], 0,                'fuse_xattr_metadata: user.org.netatalk.Metadata sends no request');
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_xattr_parent: an attribute call on a path whose parent the server
# does not have, as a resource fork's under .AppleDouble, fails with ENOENT.
# -----------------------------------------------------------------------
SKIP: {
    skip $SYSCALL_SKIP, 4 unless $getxattr_nr;
    my $path = "$mnt_dir/xattr_parent.txt";
    my $fork = "$mnt_dir/.AppleDouble/xattr_parent.txt";
    write_bytes($path, 0);
    my @parent = xattr_calls($fork, 'user.afpc_test');
    is($parent[0], Errno::ENOENT(), 'fuse_xattr_parent: getxattr(2) under .AppleDouble fails with ENOENT');
    is($parent[1], Errno::ENOENT(), 'fuse_xattr_parent: setxattr(2) under .AppleDouble fails with ENOENT');
    is($parent[2], Errno::ENOENT(), 'fuse_xattr_parent: removexattr(2) under .AppleDouble fails with ENOENT');
    is(errno_of(syscall($listxattr_nr, $fork, 0, 0)), Errno::ENOENT(),
       'fuse_xattr_parent: listxattr(2) under .AppleDouble fails with ENOENT');
    unlink $path;
}

# -----------------------------------------------------------------------
# fuse_appledouble_setattr: a change to an .AppleDouble pseudo-file never
# reaches its file.
# -----------------------------------------------------------------------
{
    my $path = "$mnt_dir/appledouble_setattr.txt";
    my $fork = "$mnt_dir/.AppleDouble/appledouble_setattr.txt";
    write_bytes($path, 0);
    my $before  = request_counts();
    my $changed = chmod 0600, $fork;
    my $denied  = $!{EPERM};
  TODO: {
        local $TODO = $SETATTR_TODO if $^O eq 'darwin';
        ok(!$changed && $denied, 'fuse_appledouble_setattr: chmod(2) of a pseudo-file fails with EPERM');
    }
    ok(utime(1000000000, 1000000000, $fork), 'fuse_appledouble_setattr: utime(2) of a pseudo-file succeeds');
    my $after = request_counts();
    is(request_delta($before, $after, 'afpSetFileDirParms'), 0,
       'fuse_appledouble_setattr: neither change reaches the file');
    unlink $path;
}

unlink "$mnt_dir/sample.txt";
ok(!-e "$mnt_dir/sample.txt", 'fuse_auth: sample.txt removed');

unmount_or_bail('fuse_auth: cleanup unmount succeeds');

# -----------------------------------------------------------------------
# fuse_flush_on_close: with the mount option, the last close of a written
# file flushes it. Setting, emptying, or removing a resource fork as an
# extended attribute flushes it before the call returns.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_flush_on_close: mount with flush_on_close succeeds',
              'mount_afpfs', '-o', 'flush_on_close', $AFP_AUTH_URL, $mnt_dir
);

{
    # The file opens without O_TRUNC: a truncation changes the fork as a
    # write does.
    my $path = "$mnt_dir/flush_on_close.txt";
    write_bytes($path, 0);
    my $before = settled_counts();
    sysopen(my $fh, $path, O_WRONLY) or BAIL_OUT("Cannot open $path: $!");
    close $fh;
    my $after = counts_after_release($before, 1);
    is(flush_delta($before, $after), 0,
       'fuse_flush_on_close: closing an unwritten file sends no flush');

    $before = $after;
    sysopen($fh, $path, O_WRONLY) or BAIL_OUT("Cannot open $path: $!");
    syswrite($fh, "x" x 4096) == 4096
      or BAIL_OUT("Short write to $path: $!");
    close $fh;
    $after = counts_after_release($before, 1);
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: closing a written file sends one FPSyncFork');

    $before = $after;
    sysopen($fh, $path, O_WRONLY | O_TRUNC) or BAIL_OUT("Cannot open $path: $!");
    close $fh;
    $after = counts_after_release($before, 1);
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: closing a file its open truncated sends one FPSyncFork');

    $before = $after;
    sysopen($fh, $path, O_WRONLY) or BAIL_OUT("Cannot open $path: $!");
    truncate($fh, 4096)           or BAIL_OUT("Cannot truncate $path: $!");
    close $fh;
    $after = counts_after_release($before, 1);
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: closing a file truncated through its handle sends one FPSyncFork');

    $before = $after;
    open($fh, '>', "$path.new") or BAIL_OUT("Cannot create $path.new: $!");
    close $fh;
    $after = counts_after_release($before, 1);
    is(flush_delta($before, $after), 0,
       'fuse_flush_on_close: closing a file a create made, unwritten, sends no flush');
    unlink $path, "$path.new";
}

SKIP: {
    skip $SYSCALL_SKIP, 3 unless $setxattr_nr;
    my $path = "$mnt_dir/flush_on_close.rsrc";
    write_bytes($path, 0);
    my $before = settled_counts();
    set_resource_fork($path, "r" x 64);
    my $after = request_counts();
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: a resource fork written as an extended attribute sends one FPSyncFork');

    $before = $after;
    set_resource_fork($path, '');
    $after = request_counts();
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: a resource fork emptied as an extended attribute sends one FPSyncFork');

    set_resource_fork($path, "r" x 64);
    $before = request_counts();
    remove_resource_fork($path);
    $after = request_counts();
    is(request_delta($before, $after, 'afpSyncFork'), 1,
       'fuse_flush_on_close: a resource fork removed as an extended attribute sends one FPSyncFork');
    unlink $path;
}

unmount_or_bail('fuse_flush_on_close: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_options_bound: mount_afpfs -o takes an option of up to 255 bytes,
# first or last in its list, and afpc fs mount -O 255 bytes of options. One
# byte more stops the command before it mounts.
# -----------------------------------------------------------------------
{
    my $most = 'x' x 255;
    mount_or_bail(
                  'fuse_options_bound: mount_afpfs -o takes a first and a last option of 255 bytes',
                  'mount_afpfs', '-o', "$most,$most", $AFP_AUTH_URL, $mnt_dir
    );
    unmount_or_bail('fuse_options_bound: the mount_afpfs -o mount unmounts');
    refused_mount(
                  'fuse_options_bound: mount_afpfs -o refuses a first option of 256 bytes',
                  'mount_afpfs', '-o', "x$most,ro", $AFP_AUTH_URL
    );
    refused_mount(
                  'fuse_options_bound: mount_afpfs -o refuses a last option of 256 bytes',
                  'mount_afpfs', '-o', "ro,x$most", $AFP_AUTH_URL
    );

    # Leading zeros pad attr_timeout=2 to 255 bytes; a cut value reads 0 and
    # a dropped one libfuse's default of 1.
    my $zeros  = '0' x (255 - length('attr_timeout=2'));
    my @mount  = ('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-O');
    my $offset = $AFP_FUSE_DEBUG_LOG ? -s $AFP_FUSE_DEBUG_LOG : 0;
    mount_or_bail(
                  'fuse_options_bound: afpc fs mount -O takes 255 bytes of options',
                  @mount, "attr_timeout=${zeros}2", "$AFP_HOST:$AFP_VOL", $mnt_dir
    );

  SKIP: {
        skip $DEBUG_LOG_SKIP, 1 unless $AFP_FUSE_DEBUG_LOG;
        my $timeouts = fuse_init_timeouts($offset);
        skip 'the daemon logs no fuse init line', 1 unless defined $timeouts;
        is($timeouts, 'entry_timeout=1.000 negative_timeout=0.000 attr_timeout=2.000',
           'fuse_options_bound: libfuse reads attr_timeout=2 from the 255 bytes of -O');
    }
    unmount_or_bail('fuse_options_bound: the afpc fs mount -O mount unmounts');
    refused_mount(
                  'fuse_options_bound: afpc fs mount -O refuses 256 bytes of options',
                  @mount, "attr_timeout=0${zeros}2", "$AFP_HOST:$AFP_VOL"
    );
}

# -----------------------------------------------------------------------
# fuse_timeouts: mount_afpfs -o passes attr_timeout, entry_timeout and
# negative_timeout to libfuse, up to 255 bytes together. With the first two
# at zero, a stat(2)'s lookup and attributes come from the client's cache
# once it holds them; a missing name's lookup lasts the negative timeout.
# -----------------------------------------------------------------------
# Leading zeros pad the timeouts to 255 bytes and keep negative_timeout at 30.
my $timeouts       = 'attr_timeout=0,entry_timeout=0,negative_timeout=';
my $timeout_zeros  = '0' x (255 - length("${timeouts}30"));
my $timeout_offset = $AFP_FUSE_DEBUG_LOG ? -s $AFP_FUSE_DEBUG_LOG : 0;
mount_or_bail(
              'fuse_timeouts: mount_afpfs -o takes 255 bytes of timeouts',
              'mount_afpfs', '-o', "${timeouts}${timeout_zeros}30", $AFP_AUTH_URL, $mnt_dir
);

SKIP: {
    skip $DEBUG_LOG_SKIP, 1 unless $AFP_FUSE_DEBUG_LOG;
    my $timeouts_read = fuse_init_timeouts($timeout_offset);
    skip 'the daemon logs no fuse init line', 1 unless defined $timeouts_read;
    is($timeouts_read, 'entry_timeout=0.000 negative_timeout=30.000 attr_timeout=0.000',
       'fuse_timeouts: libfuse reads the three timeouts from the 255 bytes');
}

SKIP: {
    skip 'these counts follow the Linux kernel caches', 4 unless $^O eq 'linux';
    my $path = "$mnt_dir/timeouts.txt";
    write_bytes($path, 4096);
    my $before = request_counts();
    my $cached = cache_counts();
    stat $path for 1 .. 5;
    my $after = request_counts();
    cmp_ok(request_delta($before, $after, 'afpGetFileDirParms'), '<=', 1,
           'fuse_timeouts: five stat(2) of a file ask the server once at most');
    cmp_ok(cache_delta($cached, cache_counts(), 'stat hits'), '>=', 9,
           'fuse_timeouts: the cache answered the kernel nine more times, a lookup and a getattr a stat(2)');
    $before = $after;
    $cached = cache_counts();
    stat "$mnt_dir/timeouts.absent" for 1 .. 5;
    $after = request_counts();
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_timeouts: five stat(2) of a missing name ask the server once');
    is(cache_delta($cached, cache_counts(), 'negative hits'), 0,
       'fuse_timeouts: the kernel answers the four after the first, as the negative timeout holds');
    unlink $path;
}

unmount_or_bail('fuse_timeouts: unmount succeeds');
refused_mount(
              'fuse_timeouts: mount_afpfs -o refuses 256 bytes of timeouts',
              'mount_afpfs', '-o', "${timeouts}0${timeout_zeros}30", $AFP_AUTH_URL
);

# -----------------------------------------------------------------------
# fuse_append_shared: an append lands at the end the server has for the
# file, past another session's append since the client's record of the
# file; the zero timeouts send the open's lookup to the client, whose
# record holds the length before that append.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_append_shared: a mount with zero timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=0,attr_timeout=0', $AFP_AUTH_URL, $mnt_dir
);

{
    my $other = "$mnt_dir.other";
    my $path  = "$mnt_dir/append.log";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_append_shared: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);
    write_bytes($path, 1000);
    stat($path)                                 or BAIL_OUT("Cannot stat $path: $!");
    open(my $theirs, '>>', "$other/append.log") or BAIL_OUT("Cannot open $other/append.log: $!");
    print {$theirs} 'o' x 200;
    close $theirs;
  SKIP: {
        skip 'only Linux sends each write its file\'s flags', 3 unless $^O eq 'linux';
        open(my $ours, '>>', $path) or BAIL_OUT("Cannot open $path: $!");
        print {$ours} 'm' x 10;
        close $ours;
        is(-s $path, 1210, "fuse_append_shared: an append lands after another session's");
        open(my $fh, '>>', $path)                   or BAIL_OUT("Cannot open $path: $!");
        my $flags = fcntl($fh, Fcntl::F_GETFL(), 0) or BAIL_OUT("Cannot read the flags of $path: $!");
        fcntl($fh, Fcntl::F_SETFL(), $flags & ~Fcntl::O_APPEND())
          or BAIL_OUT("Cannot clear O_APPEND on $path: $!");
        sysseek($fh, 0, Fcntl::SEEK_SET()) or BAIL_OUT("Cannot seek $path: $!");
        syswrite($fh, 'X', 1) == 1         or BAIL_OUT("Cannot write $path: $!");
        close $fh;
        is(-s $path, 1210, 'fuse_append_shared: a write after fcntl(2) clears O_APPEND adds nothing at the end');
        open(my $in, '<', $path) or BAIL_OUT("Cannot open $path: $!");
        read($in, my $first, 1);
        close $in;
        is($first, 'X', 'fuse_append_shared: and lands at its offset');
    }
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_append_shared: the second mount unmounts');
    rmdir $other;
    unlink $path;
}

unmount_or_bail('fuse_append_shared: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_reopen_grown: a file another session grew reads whole at its next
# open, though the kernel's lookup before the open read the length from
# the client's record, which the open finds stale.
# -----------------------------------------------------------------------
mount_or_bail('fuse_reopen_grown: mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $other = "$mnt_dir.other";
    my $path  = "$mnt_dir/grown.log";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_reopen_grown: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);
    write_bytes($path, 1000);
    settled_counts();
    # Past the kernel's second, the stat stores the client's record.
    sleep 2;
    stat($path)                                or BAIL_OUT("Cannot stat $path: $!");
    open(my $theirs, '>>', "$other/grown.log") or BAIL_OUT("Cannot open $other/grown.log: $!");
    print {$theirs} 'o' x 500;
    close $theirs;
    # Past the kernel's second again, the open's lookup reads the record.
    sleep 2;
    open(my $in, '<', $path) or BAIL_OUT("Cannot open $path: $!");
    my $read = do { local $/; <$in> };
    close $in;
    is(length($read), 1500, 'fuse_reopen_grown: a re-open reads what another session appended');
    unlink $path;
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_reopen_grown: the second mount unmounts');
    rmdir $other;
}

unmount_or_bail('fuse_reopen_grown: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_flush_afp30: an AFP 3.0 session has no FPSyncFork and flushes with
# FPFlushFork, for fsync(2) and for afpc's -F or --flush-on-close.
# -----------------------------------------------------------------------
my @afp30_mount = ('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-f', '3.0', '-F');
mount_or_bail(
              'fuse_flush_afp30: afpc mount on AFP 3.0 with -F succeeds',
              @afp30_mount, "$AFP_HOST:$AFP_VOL", $mnt_dir
);

{
    my $path   = "$mnt_dir/flush_afp30.txt";
    my $before = settled_counts();
    sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $path: $!");
    syswrite($fh, "x" x 4096) == 4096
      or BAIL_OUT("Short write to $path: $!");
    ok($fh->sync, 'fuse_flush_afp30: fsync(2) succeeds');
    syswrite($fh, "y" x 4096) == 4096
      or BAIL_OUT("Short write to $path: $!");
    close $fh;
    my $after = counts_after_release($before, 1);
    is(request_delta($before, $after, 'afpFlushFork'), 2,
       'fuse_flush_afp30: fsync(2) and the release of a written file each send FPFlushFork');
    is(request_delta($before, $after, 'afpSyncFork'), 0,
       'fuse_flush_afp30: no FPSyncFork goes to an AFP 3.0 session');
    unlink $path;
}

unmount_or_bail('fuse_flush_afp30: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_truncate_path: truncate(2) by path sets the length asked, of a file
# and of its resource fork, and fails for a file the server will not open
# for writing, which keeps its length; a resource fork set as an extended
# attribute ends where the value does.
# -----------------------------------------------------------------------
mount_or_bail('fuse_truncate_path: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $path = "$mnt_dir/truncate_path.txt";
    my $fork = "$mnt_dir/.AppleDouble/truncate_path.txt";
    write_bytes($path, 4096);
    ok(truncate($path, 100), 'fuse_truncate_path: truncate(2) by path to 100 succeeds');
    is(-s $path, 100, 'fuse_truncate_path: the file is 100 bytes long');

    write_bytes($fork, 4096);
    ok(truncate($fork, 1024), "fuse_truncate_path: truncate(2) of a resource fork's path succeeds");
    is(-s $fork, 1024, 'fuse_truncate_path: the resource fork is 1024 bytes long');

  SKIP: {
        skip $SYSCALL_SKIP, 1 unless $setxattr_nr;
        my $named = "$mnt_dir/truncate_xattr.txt";
        write_bytes($named, 0);
        set_resource_fork($named, 'r' x 64);
        set_resource_fork($named, 's' x 8);
        is(-s "$mnt_dir/.AppleDouble/truncate_xattr.txt", 8,
           'fuse_truncate_path: a shorter resource fork set as an extended attribute keeps no old tail');
        unlink $named;
    }

    write_bytes($path, 4096);
    chmod 0444, $path or BAIL_OUT("Cannot chmod $path: $!");
    my $truncated = truncate($path, 0);
    my $denied    = $!{EACCES};
    ok(!$truncated && $denied,
       'fuse_truncate_path: truncate(2) of a file the server will not open for writing fails with EACCES');
    # The sleep outlasts the kernel's attribute cache and the client's record
    # of the file, so stat(2) asks the server.
    sleep 6;
    is(-s $path, 4096, 'fuse_truncate_path: that file keeps its length');
    chmod 0644, $path;
    unlink $path;
}

unmount_or_bail('fuse_truncate_path: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_unlink_busy: unlink(2) of a file another session holds open fails
# with EBUSY where the server refuses the delete, as Netatalk before 4.6
# does, and succeeds once that session closes the file.
# -----------------------------------------------------------------------
{
    my $other = "$mnt_dir.other";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_unlink_busy: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    mount_or_bail('fuse_unlink_busy: a second mount succeeds',      'mount_afpfs', $AFP_AUTH_URL, $other);
    my $path   = "$mnt_dir/unlink_busy.txt";
    my $before = request_counts();
    write_bytes($path, 16);
    # This mount's release goes first: libfuse renames a file it holds open
    # instead of deleting it.
    counts_after_release($before, 1);
    open(my $held, '<', "$other/unlink_busy.txt")
      or BAIL_OUT("Cannot open the file through the second mount: $!");
    my $removed = unlink $path;
    my $busy    = $!{EBUSY};
    close $held;

  SKIP: {
        skip 'the server deletes a file another session holds open', 2 if $removed && !-e $path;
        ok($busy, 'fuse_unlink_busy: unlink(2) of a file another session holds open fails with EBUSY');

        # The other session's release reaches its server after close(2).
        my $gone = 0;

        for (1 .. 50) {
            if (unlink $path) {
                $gone = 1;
                last;
            }

            select(undef, undef, undef, 0.1);
        }

        ok($gone, 'fuse_unlink_busy: unlink(2) succeeds once the other session closes the file');
    }

    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_unlink_busy: the second mount unmounts');
    rmdir $other;
    unmount_or_bail('fuse_unlink_busy: unmount succeeds');
}

# -----------------------------------------------------------------------
# fuse_owner: without the common mapping every file shows the session's
# owner and group, and the server's own are unknown: chown(2) to those
# shown sends no change, and to another owner fails with EPERM.
# -----------------------------------------------------------------------
mount_or_bail('fuse_owner: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $path = "$mnt_dir/owner.txt";
    write_bytes($path, 16);
    my @st     = stat $path;
    my $before = settled_counts();
    ok(chown($st[4], $st[5], $path), 'fuse_owner: chown(2) to the owner and group shown succeeds');
    my $after = request_counts();
    is(request_delta($before, $after, 'afpSetFileDirParms'), 0,
       'fuse_owner: chown(2) to the owner and group shown sends no change');
    my $changed = chown(65534, -1, $path);
    my $denied  = $!{EPERM};
  TODO: {
        local $TODO = $SETATTR_TODO if $^O eq 'darwin';
        ok(!$changed && $denied, 'fuse_owner: chown(2) to another owner fails with EPERM');
    }
    unlink $path;
}

unmount_or_bail('fuse_owner: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_owner_common: with the common mapping chown(2) of a file and of a
# directory to an owner or a group the server keeps fails with EPERM, and
# the object keeps both.
# -----------------------------------------------------------------------
my @common_mount = ('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-m', 'common');
mount_or_bail(
              'fuse_owner_common: a mount with the common mapping succeeds',
              @common_mount, "$AFP_HOST:$AFP_VOL", $mnt_dir
);

{
    my $file = "$mnt_dir/owner_common.txt";
    my $dir  = "$mnt_dir/owner_common.dir";
    write_bytes($file, 16);
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    for my $object (['file', $file], ['directory', $dir]) {
        my ($kind, $path) = @$object;
        my @st      = stat $path;
        my $changed = chown(65534, -1, $path);
        my $denied  = $!{EPERM};
        my $group   = chown(-1, 65534, $path);
        my $refused = $!{EPERM};
      TODO: {
            local $TODO = $SETATTR_TODO if $^O eq 'darwin';
            ok(!$changed && $denied,
               "fuse_owner_common: chown(2) of a $kind to an owner the server keeps fails with EPERM");
            ok(!$group && $refused,
               "fuse_owner_common: chown(2) of a $kind to a group the server keeps fails with EPERM");
        }
        # The sleep outlasts the kernel's attribute cache, so stat(2) asks
        # the server.
        sleep 2;
        my @now = stat $path;
        ok($now[4] == $st[4] && $now[5] == $st[5], "fuse_owner_common: the $kind keeps its owner and group");
    }

    unlink $file;
    rmdir $dir;
}

unmount_or_bail('fuse_owner_common: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_chmod_other: chmod(2) of a file another user owns fails with EPERM,
# where Netatalk answers the change with success and keeps the mode.
# -----------------------------------------------------------------------
my $other_owned = "$mnt_dir/chmod_other.txt";
mount_or_bail('fuse_chmod_other: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
write_bytes($other_owned, 16);
chmod 0644, $other_owned or BAIL_OUT("Cannot chmod $other_owned: $!");
unmount_or_bail('fuse_chmod_other: unmount succeeds');
mount_or_bail('fuse_chmod_other: guest mount succeeds', 'mount_afpfs', $AFP_GUEST_URL, $mnt_dir);

{
    my $changed = chmod 0600, $other_owned;
    my $denied  = $!{EPERM};
    my $setuid  = chmod 04644, $other_owned;
    my $refused = $!{EPERM};
  TODO: {
        local $TODO = $SETATTR_TODO if $^O eq 'darwin';
        ok(!$changed && $denied,  'fuse_chmod_other: chmod(2) of a file another user owns fails with EPERM');
        ok(!$setuid  && $refused, 'fuse_chmod_other: chmod(2) that adds the set-user-ID bit alone fails with EPERM');
    }
    # The sleep outlasts the kernel's attribute cache, so stat(2) asks the
    # server.
    sleep 2;
    is((stat $other_owned)[2] & 07777, 0644, 'fuse_chmod_other: the file keeps its mode');
}

unmount_or_bail('fuse_chmod_other: guest unmount succeeds');
mount_or_bail('fuse_chmod_other: authenticated mount for the cleanup succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
unlink $other_owned;
unmount_or_bail('fuse_chmod_other: unmount after the cleanup succeeds');

# -----------------------------------------------------------------------
# fuse_mtime_kept: a mode, owner or Finder info change keeps the
# modification time, as cp -p, rsync -a and tar -x expect after they set
# it. The server stamps its clock on a change that carries no time.
# -----------------------------------------------------------------------
mount_or_bail('fuse_mtime_kept: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $when = 1000000000;
    my $file = "$mnt_dir/mtime_kept.txt";
    my $dir  = "$mnt_dir/mtime_kept.dir";
    write_bytes($file, 16);
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    utime $when, $when, $file or BAIL_OUT("Cannot set the time of $file: $!");
    chmod 0600, $file or BAIL_OUT("Cannot chmod $file: $!");
    is((stat $file)[9], $when, 'fuse_mtime_kept: chmod(2) of a file keeps its modification time');

    utime $when, $when, $dir or BAIL_OUT("Cannot set the time of $dir: $!");
    chmod 0750, $dir or BAIL_OUT("Cannot chmod $dir: $!");
    is((stat $dir)[9], $when, 'fuse_mtime_kept: chmod(2) of a directory keeps its modification time');

  SKIP: {
        skip $SYSCALL_SKIP, 1 unless $setxattr_nr;
        my $name = 'user.com.apple.FinderInfo';
        my $info = 'TEXTttxt' . ("\0" x 24);
        utime $when, $when, $file or BAIL_OUT("Cannot set the time of $file: $!");
        syscall($setxattr_nr, $file, $name, $info, length $info, 0) == 0
          or BAIL_OUT("Cannot set the Finder info of $file: $!");
        is((stat $file)[9], $when, 'fuse_mtime_kept: a Finder info change keeps the modification time');
    }

    # cp -p creates the copy without the group's and others' bits, then
    # gives it the source's mode.
    my $copy = "$mnt_dir/mtime_kept.copy";
    chmod 0640, $file or BAIL_OUT("Cannot chmod $file: $!");
    utime $when, $when, $file or BAIL_OUT("Cannot set the time of $file: $!");
    is(system('cp', '-p', $file, $copy), 0,     'fuse_mtime_kept: cp -p succeeds');
    is((stat $copy)[9],                  $when, 'fuse_mtime_kept: cp -p keeps the modification time');
    unlink $file, $copy;
    rmdir $dir;
}

unmount_or_bail('fuse_mtime_kept: unmount succeeds');
mount_or_bail(
              'fuse_mtime_kept: a mount with the common mapping succeeds',
              @common_mount, "$AFP_HOST:$AFP_VOL", $mnt_dir
);

{
    my $when = 1000000000;
    my $file = "$mnt_dir/mtime_kept.owner";
    write_bytes($file, 16);
    utime $when, $when, $file or BAIL_OUT("Cannot set the time of $file: $!");
    my $changed = chown(65534, -1, $file);
  TODO: {
        local $TODO = $SETATTR_TODO if $^O eq 'darwin';
        ok(!$changed, 'fuse_mtime_kept: chown(2) to an owner the server keeps fails');
    }
    # The sleep outlasts the kernel's attribute cache, so stat(2) asks the
    # server.
    sleep 2;
    is((stat $file)[9], $when, 'fuse_mtime_kept: that owner request keeps the modification time');
    unlink $file;
}

unmount_or_bail('fuse_mtime_kept: unmount of the common mount succeeds');

# -----------------------------------------------------------------------
# fuse_create_mode: a file or a directory created through the mount has the
# mode the create asked for, also a file without the owner's write
# permission, which the creator still writes through its descriptor.
# FPCreateFile and FPCreateDir carry no mode. A FIFO fails to create.
# -----------------------------------------------------------------------
mount_or_bail('fuse_create_mode: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $old     = umask 077;
    my $private = "$mnt_dir/create_mode.private";
    my $before  = settled_counts();
    sysopen(my $fh, $private, O_WRONLY | O_CREAT | O_EXCL, 0600) or BAIL_OUT("Cannot create $private: $!");
    close $fh;
    my $after = counts_after_release($before, 1);
    is((stat $private)[2] & 07777, 0600, 'fuse_create_mode: a file created with mode 0600 has mode 0600');
    is(request_delta($before, $after, 'afpSetFileDirParms'), 1,
       'fuse_create_mode: the mode takes one FPSetFileDirParms');

    umask 0;
    my $readonly = "$mnt_dir/create_mode.readonly";
    sysopen($fh, $readonly, O_WRONLY | O_CREAT | O_EXCL, 0444) or BAIL_OUT("Cannot create $readonly: $!");
    my $written = syswrite($fh, 'data');
    close $fh;
    is($written,                    4,    'fuse_create_mode: the creator writes a file created with mode 0444');
    is((stat $readonly)[2] & 07777, 0444, 'fuse_create_mode: that file has mode 0444');

    umask 077;
    my $dir = "$mnt_dir/create_mode.dir";
    mkdir $dir, 0777 or BAIL_OUT("Cannot create $dir: $!");
    is((stat $dir)[2] & 0777, 0700, 'fuse_create_mode: a directory created under umask 077 has mode 0700');

  SKIP: {
        skip $SYSCALL_SKIP, 1 unless $mknodat_nr;
        my $node = "$mnt_dir/create_mode.node";
        # AT_FDCWD, and a regular file's type bits; libfuse makes the file
        # with fuse_create().
        syscall($mknodat_nr, -100, $node, 0100640, 0) == 0
          or BAIL_OUT("Cannot mknod $node: $!");
        is((stat $node)[2] & 07777, 0600, 'fuse_create_mode: mknod(2) under umask 077 gives mode 0600');
        unlink $node;
    }

    # AFP has no FIFOs.
    my $fifo    = "$mnt_dir/create_mode.fifo";
    my $made    = POSIX::mkfifo($fifo, 0644);
    my $refused = $!{EPERM};
    ok(!$made && $refused, 'fuse_create_mode: mkfifo(3) fails with EPERM');
    ok(!-e $fifo,          'fuse_create_mode: and leaves no file');
    unlink $fifo;

    umask $old;
    chmod 0644, $readonly;
    unlink $private, $readonly;
    rmdir $dir;
}

unmount_or_bail('fuse_create_mode: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_readdirplus: a fresh mount's first listing page fills the kernel's
# caches, so a stat(2) of each entry sends no FPGetFileDirParms.
# -----------------------------------------------------------------------
mount_or_bail('fuse_readdirplus: the creating mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $dir = "$mnt_dir/readdirplus";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    write_bytes(sprintf('%s/f%03d', $dir, $_), 0) for 0 .. 19;

    # A READDIRPLUS entry is 152 bytes plus its name padded to 8, so ten of
    # these 254-byte names fill a 4 KB page and 80 glibc's 32 KB buffer.
    my $grown = "$mnt_dir/readdirplus_grown";
    mkdir $grown or BAIL_OUT("Cannot create $grown: $!");
    write_bytes(sprintf('%s/%s%03d', $grown, 'g' x 251, $_), 0) for 0 .. 199;

    # More pages than a stream's first read takes; 200-byte names, as afpd
    # deletes no file whose "._" name passes 255 bytes.
    my $gone = "$mnt_dir/readdirplus_gone";
    mkdir $gone         or BAIL_OUT("Cannot create $gone: $!");
    mkdir "$gone/inner" or BAIL_OUT("Cannot create $gone/inner: $!");
    write_bytes(sprintf('%s/inner/%s%03d', $gone, 'g' x 197, $_), 0) for 0 .. 99;
}

unmount_or_bail('fuse_readdirplus: the creating mount unmounts');
mount_or_bail(
              'fuse_readdirplus: a mount with long timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

{
    my $dir    = "$mnt_dir/readdirplus";
    my $before = request_counts();
    my @names  = @{listing_of($dir) // BAIL_OUT("Cannot open $dir: $!")};
    my $listed = request_counts();
    my $cached = cache_counts();
    my $sizes  = grep { defined((stat "$dir/$_")[7]) } @names;
    my $after  = request_counts();
    my $asked  = cache_counts();
    is(scalar @names, 20, 'fuse_readdirplus: 20 entries listed');
    is($sizes,        20, 'fuse_readdirplus: every listed entry stats');
  SKIP: {
        skip 'these counts follow the Linux kernel caches', 2 unless $^O eq 'linux';
        is(request_delta($listed, $after, 'afpGetFileDirParms'), 0,
           'fuse_readdirplus: a stat(2) of every listed entry sends no FPGetFileDirParms');
        is(cache_delta($cached, $asked, 'hits', 'misses'), 0,
           'fuse_readdirplus: nor asks the client, as the listing filled the kernel');
    }
    is(request_delta($before, $listed, 'afpEnumerateExt2'), 2,
       'fuse_readdirplus: the listing is one page and the end page');

    # A rewind lists the folder again, for attributes as new as its read.
    opendir(my $again, $dir) or BAIL_OUT("Cannot open $dir: $!");
    readdir $again for 1 .. 22;
    my $read = request_counts();
    rewinddir $again;
    my @reread = grep { $_ ne '.' && $_ ne '..' } readdir $again;
    closedir $again;
    is(scalar @reread, 20, 'fuse_readdirplus: a rewound stream lists every entry again');
    is(request_delta($read, request_counts(), 'afpEnumerateExt2'), 2,
       'fuse_readdirplus: the rewind lists the folder again');

  SKIP: {
        # On a 64-bit host glibc's and musl's telldir(3) is the kernel's
        # offset, which a second stream may seek to.
        skip 'another stream\'s telldir(3) is the kernel\'s offset on Linux', 1 unless $^O eq 'linux';
        opendir(my $first, $dir) or BAIL_OUT("Cannot open $dir: $!");
        readdir $first for 1 .. 10;
        my $pos  = telldir $first;
        my $next = readdir $first;
        opendir(my $second, $dir) or BAIL_OUT("Cannot open $dir: $!");
        seekdir $second, $pos;
        is(scalar readdir $second, $next, 'fuse_readdirplus: a stream seeked to another\'s place reads on from there');
        closedir $first;
        closedir $second;
    }
    unlink map {"$dir/$_"} @names;
    rmdir $dir;

    # An append between two reads revalidates an entry of the first page,
    # which makes the kernel ask the next page for attributes.
    my $grown = "$mnt_dir/readdirplus_grown";
    my @files = map { sprintf('%s/%s%03d', $grown, 'g' x 251, $_) } 0 .. 199;
    opendir(my $dh, $grown) or BAIL_OUT("Cannot open $grown: $!");
    readdir $dh;

    for my $file (@files) {
        open(my $fh, '>>', $file) or BAIL_OUT("Cannot append to $file: $!");
        print {$fh} 'x' x 10;
        close $fh;
    }

    my @rest = readdir $dh;
    closedir $dh;
    is(scalar(grep { (stat $_)[7] != 10 } @files), 0,
       'fuse_readdirplus: no later page undoes a size grown through the mount');
    unlink @files;
    rmdir $grown;

    # libfuse hands no path to a stream beneath a folder this mount removes;
    # the stream's own folder goes through another mount, or Linux ends it.
    my $gone  = "$mnt_dir/readdirplus_gone";
    my $other = "$mnt_dir.other";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_readdirplus: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);
    opendir(my $open, "$gone/inner") or BAIL_OUT("Cannot open $gone/inner: $!");
    readdir $open;
    system('rm', '-rf', "$other/readdirplus_gone/inner") == 0
      or BAIL_OUT("Cannot remove $other/readdirplus_gone/inner");
    ok(rmdir($gone), 'fuse_readdirplus: the folder above an open stream removes');
    my @later = grep { $_ ne '.' && $_ ne '..' } readdir $open;
    closedir $open;
    is(scalar @later, 100, 'fuse_readdirplus: a stream reads on once the mount removes a folder above it');
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_readdirplus: the second mount unmounts');
    rmdir $other;
}

unmount_or_bail('fuse_readdirplus: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_listing_moved: another session replaces folders whose IDs this mount
# caches; listings, lookups and removals beneath reach the folders that stand.
# -----------------------------------------------------------------------
{
    my $other = "$mnt_dir.other";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_listing_moved: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);

    # Long timeouts make the listing the first request to meet the stale IDs.
    mount_or_bail(
                  'fuse_listing_moved: a mount with long timeouts succeeds',
                  'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
    );
    mkdir "$mnt_dir/moved"       or BAIL_OUT("Cannot create $mnt_dir/moved: $!");
    mkdir "$mnt_dir/moved/inner" or BAIL_OUT("Cannot create $mnt_dir/moved/inner: $!");
    # A stat, not a listing: after one the kernel refetches the folder's
    # attributes at opendir(3), which would meet the stale IDs first.
    ok(-d "$mnt_dir/moved/inner", 'fuse_listing_moved: the new folder is a directory');
    replace_folder("$other/moved", 'inner/x');
    is_deeply(listing_of("$mnt_dir/moved/inner"), ['x'],
              'fuse_listing_moved: the replaced folder lists its file through the stale IDs');
    unmount_or_bail('fuse_listing_moved: the mount with long timeouts unmounts');

    # Each kernel lookup asks the client, whose parent record still holds the
    # old folder; the listing beneath it is refused and resolves again.
    mount_or_bail(
                  'fuse_listing_moved: a mount with zero timeouts succeeds',
                  'mount_afpfs', '-o', 'entry_timeout=0,attr_timeout=0', $AFP_AUTH_URL, $mnt_dir
    );
    mkdir "$mnt_dir/moved2"       or BAIL_OUT("Cannot create $mnt_dir/moved2: $!");
    mkdir "$mnt_dir/moved2/inner" or BAIL_OUT("Cannot create $mnt_dir/moved2/inner: $!");
    write_bytes("$mnt_dir/moved2/inner/y", 0);
    is_deeply(listing_of("$mnt_dir/moved2/inner"), ['y'], 'fuse_listing_moved: the second folder lists its file');
    replace_folder("$other/moved2", 'inner/x');
    is_deeply(listing_of("$mnt_dir/moved2/inner"), ['x'],
              'fuse_listing_moved: the replaced folder lists its file after the kernel looks its parent up');
    unmount_or_bail('fuse_listing_moved: the mount with zero timeouts unmounts');

    # Only the listed folder's cached ID is stale: the listing reaches the
    # folder by name, and its entries' new ID makes it forget the stale one.
    mount_or_bail(
                  'fuse_listing_moved: a third mount with long timeouts succeeds',
                  'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
    );
    mkdir "$mnt_dir/moved3"       or BAIL_OUT("Cannot create $mnt_dir/moved3: $!");
    mkdir "$mnt_dir/moved3/inner" or BAIL_OUT("Cannot create $mnt_dir/moved3/inner: $!");
    write_bytes("$mnt_dir/moved3/inner/y", 0);
    # The create left the folder's attributes stale in the kernel; the stat
    # renews them, so the listing is the first request after the replacement.
    ok(-d "$mnt_dir/moved3/inner", 'fuse_listing_moved: the third folder is a directory');
    replace_folder("$other/moved3/inner", 'x');
    is_deeply(listing_of("$mnt_dir/moved3/inner"), ['x'],
              'fuse_listing_moved: the folder replaced under its own cached ID lists its file');
    ok(open(my $fh, '<', "$mnt_dir/moved3/inner/x"),
       'fuse_listing_moved: the listed file opens once the folder\'s stale ID is forgotten');
    close $fh if $fh;
    unmount_or_bail('fuse_listing_moved: the third mount unmounts');

    # The create beneath the folder forgot its parameters, so the kernel's
    # lookup fetches the file now there, and the unlink takes the type from it.
    mount_or_bail(
                  'fuse_listing_moved: a fourth mount with zero timeouts succeeds',
                  'mount_afpfs', '-o', 'entry_timeout=0,attr_timeout=0', $AFP_AUTH_URL, $mnt_dir
    );
    mkdir "$mnt_dir/moved4"       or BAIL_OUT("Cannot create $mnt_dir/moved4: $!");
    mkdir "$mnt_dir/moved4/inner" or BAIL_OUT("Cannot create $mnt_dir/moved4/inner: $!");
    write_bytes("$mnt_dir/moved4/inner/y", 0);
    remove_tree("$other/moved4/inner");
    write_bytes("$other/moved4/inner", 0);
    ok(unlink("$mnt_dir/moved4/inner"), "fuse_listing_moved: a file in a folder's old place unlinks");

    unmount_or_bail('fuse_listing_moved: the fourth mount unmounts');

    # Long timeouts: no lookup comes between a listing and a request beneath
    # it, so the listing itself forgets a replaced child folder's cached ID.
    mount_or_bail(
                  'fuse_listing_moved: a fifth mount with long timeouts succeeds',
                  'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
    );
    mkdir "$mnt_dir/moved5"     or BAIL_OUT("Cannot create $mnt_dir/moved5: $!");
    mkdir "$mnt_dir/moved5/sub" or BAIL_OUT("Cannot create $mnt_dir/moved5/sub: $!");
    write_bytes("$mnt_dir/moved5/sub/x", 0);
    mkdir "$mnt_dir/moved6" or BAIL_OUT("Cannot create $mnt_dir/moved6: $!");
    write_bytes("$mnt_dir/moved6/x", 0);
    replace_folder("$other/moved5/sub", 'y');
    replace_folder("$other/moved6",     'y');
    is_deeply(listing_of("$mnt_dir/moved5"), ['sub'], 'fuse_listing_moved: the fifth folder lists its folder');
    ok(open(my $fh5, '<', "$mnt_dir/moved5/sub/y"),
       'fuse_listing_moved: the file of a folder replaced beneath a listed folder opens');
    close $fh5 if $fh5;
    ok((grep { $_ eq 'moved6' } @{listing_of($mnt_dir) // []}),
       'fuse_listing_moved: the mount root lists the sixth folder');
    ok(open(my $fh6, '<', "$mnt_dir/moved6/y"),
       'fuse_listing_moved: the file of a folder replaced beneath the listed root opens');
    close $fh6 if $fh6;

    # The listing beneath caches the seventh folder's ID; once another
    # session replaces it, the server refuses that ID and the path resolves anew.
    make_path("$other/moved7/inner/deep");
    is_deeply(listing_of("$mnt_dir/moved7/inner"), ['deep'], 'fuse_listing_moved: the seventh folder lists its folder');
    replace_folder("$other/moved7", 'inner/deep/x');
    is_deeply(listing_of("$mnt_dir/moved7/inner/deep"), ['x'],
              'fuse_listing_moved: a folder beneath a replaced cached folder lists its file');

    # A file another session put where a cached folder stood, fresh from a
    # listing: the removal asks the server what stands there and leaves it.
    mkdir "$mnt_dir/moved8"   or BAIL_OUT("Cannot create $mnt_dir/moved8: $!");
    mkdir "$mnt_dir/moved8/x" or BAIL_OUT("Cannot create $mnt_dir/moved8/x: $!");
    write_bytes("$mnt_dir/moved8/x/y", 0);
    is_deeply(listing_of("$mnt_dir/moved8"), ['x'], 'fuse_listing_moved: the eighth folder lists its folder');
    remove_tree("$other/moved8/x");
    write_bytes("$other/moved8/x", 0);
    ok(!rmdir("$mnt_dir/moved8/x") && $!{ENOTDIR},
       'fuse_listing_moved: an rmdir(2) of a file in a cached folder\'s place fails with ENOTDIR');
    # A listing asks the server; the second mount's kernel keeps the file's
    # entry for its own timeout.
    is_deeply(listing_of("$other/moved8"), ['x'], 'fuse_listing_moved: the file in the cached folder\'s place stays');

    # A replaced folder's empty listing carries no ID, so it forgets the
    # cached one, and a create beneath reaches the new folder.
    mkdir "$mnt_dir/moved9"       or BAIL_OUT("Cannot create $mnt_dir/moved9: $!");
    mkdir "$mnt_dir/moved9/inner" or BAIL_OUT("Cannot create $mnt_dir/moved9/inner: $!");
    write_bytes("$mnt_dir/moved9/inner/y", 0);
    # The stat caches the folder's attributes again, as for the third
    # folder, so the listing is the first request after the replacement.
    ok(-d "$mnt_dir/moved9/inner", 'fuse_listing_moved: the ninth folder is a directory');
    remove_tree("$other/moved9/inner");
    make_path("$other/moved9/inner.new");
    rename "$other/moved9/inner.new", "$other/moved9/inner"
      or BAIL_OUT("Cannot rename $other/moved9/inner.new: $!");
    # A failed listing reads as no names, not even "." and "..".
    opendir(my $emptied, "$mnt_dir/moved9/inner") or BAIL_OUT("Cannot open $mnt_dir/moved9/inner: $!");
    is_deeply([sort readdir $emptied], ['.', '..'], 'fuse_listing_moved: the emptied folder lists nothing');
    closedir $emptied;
    ok(open(my $fh9, '>', "$mnt_dir/moved9/inner/z"),
       'fuse_listing_moved: a create beneath a folder replaced with an empty one succeeds');
    close $fh9 if $fh9;

    # The listing comes at the open: the folder's ID names nothing, and the
    # name's lookup again finds nothing.
    mkdir "$mnt_dir/moved10" or BAIL_OUT("Cannot create $mnt_dir/moved10: $!");
    ok(-d "$mnt_dir/moved10", 'fuse_listing_moved: the tenth folder is a directory');
    rmdir "$other/moved10" or BAIL_OUT("Cannot remove $other/moved10: $!");
    ok(
       !opendir(my $gone, "$mnt_dir/moved10") && $!{ENOENT},
       'fuse_listing_moved: a folder another session removed fails to open with ENOENT'
    ) or diag('errno: ' . ($! + 0));

    remove_tree(map {"$mnt_dir/$_"} 'moved', 'moved2', 'moved3', 'moved4', 'moved5', 'moved6', 'moved7', 'moved8',
                'moved9');

    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_listing_moved: the second mount unmounts');
    rmdir $other;
    unmount_or_bail('fuse_listing_moved: unmount succeeds');
}

# -----------------------------------------------------------------------
# fuse_rename_cache: a rename moves the ID cached under its old path to its
# new one and forgets the one cached there, so a create beneath either reaches
# the folder that stands there.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_rename_cache: a mount with long timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

{
    my $other  = "$mnt_dir.other";
    my $moved  = "$mnt_dir/renamed_away";
    my $second = "$mnt_dir/renamed_second";
    my $kept   = "$mnt_dir/renamed_kept";
    my $onto   = "$mnt_dir/renamed_onto";
    my $in     = "$mnt_dir/renamed_in";
    mkdir $other unless -d $other;
    mount_or_bail('fuse_rename_cache: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $other);
    mkdir $moved  or BAIL_OUT("Cannot create $moved: $!");
    mkdir $second or BAIL_OUT("Cannot create $second: $!");
    # A file under the folder resolves the folder, which caches its ID.
    write_bytes("$moved/x", 0);
    rename $moved,  $kept  or BAIL_OUT("Cannot rename $moved: $!");
    rename $second, $moved or BAIL_OUT("Cannot rename $second: $!");
    write_bytes("$moved/y", 0);
    is_deeply(listing_of($kept),  ['x'], 'fuse_rename_cache: the folder renamed away holds its file alone');
    is_deeply(listing_of($moved), ['y'], 'fuse_rename_cache: the folder renamed into the place holds the new file');
    # Another session moves a cached folder away; a rename onto its old
    # path forgets the ID cached there.
    mkdir $onto or BAIL_OUT("Cannot create $onto: $!");
    write_bytes("$onto/x", 0);
    mkdir $in or BAIL_OUT("Cannot create $in: $!");
    rename "$other/renamed_onto", "$other/renamed_onto.old"
      or BAIL_OUT("Cannot rename $other/renamed_onto: $!");
    rename $in, $onto or BAIL_OUT("Cannot rename $in: $!");
    write_bytes("$onto/y", 0);
    is_deeply(listing_of("$other/renamed_onto.old"), ['x'],
              'fuse_rename_cache: the folder moved away holds its file alone');
    is_deeply(listing_of("$other/renamed_onto"), ['y'],
              'fuse_rename_cache: the folder renamed onto its old path holds the new file');
    remove_tree($kept, $moved, "$other/renamed_onto", "$other/renamed_onto.old");
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_rename_cache: the second mount unmounts');
    rmdir $other;
}

unmount_or_bail('fuse_rename_cache: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_deep_path: with folders known for two minutes and a 30 s entry timeout,
# a later stat(2) of a deep file asks the server about the file alone.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_deep_path: a mount with a 30 s entry timeout succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

{
    my $dir = "$mnt_dir/deep/a/b/c";
    make_path($dir);
    write_bytes("$dir/x", 16);
    stat "$dir/x";
    sleep 11;
    my $before = request_counts();
    my $cached = cache_counts();
    stat "$dir/x";
    my $after = request_counts();
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_deep_path: a stat(2) 11 s after the last asks about the file alone');
    cmp_ok(cache_delta($cached, cache_counts(), 'hits'), '>=', 1,
           'fuse_deep_path: the file\'s folder and name came from the cache');
    remove_tree("$mnt_dir/deep");
}

unmount_or_bail('fuse_deep_path: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_stat_cache: the attributes a listing carried answer a stat(2) of
# every entry after the kernel forgot them: a file's attributes hold in the
# client for 4 s at least, the folder's from its own stat after the listing.
# -----------------------------------------------------------------------
mount_or_bail('fuse_stat_cache: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $dir = "$mnt_dir/statcache";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    write_bytes(sprintf('%s/f%02d', $dir, $_), 0) for 0 .. 49;
    my @names = @{listing_of($dir) // BAIL_OUT("Cannot open $dir: $!")};
    stat $dir;
    select(undef, undef, undef, 1.1);
    my $before = request_counts();
    my $sizes  = grep { defined((stat "$dir/$_")[7]) } @names;
    my $after  = request_counts();
    is($sizes, 50, 'fuse_stat_cache: every listed entry stats');
    is(request_delta($before, $after, 'afpGetFileDirParms'), 0,
       'fuse_stat_cache: a stat(2) of each entry after the kernel forgot it asks the server nothing');
    unlink map {"$dir/$_"} @names;
    rmdir $dir;
}

unmount_or_bail('fuse_stat_cache: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_rename_dir: a renamed directory's cached ID follows it, so one made
# at the old path lists its own contents. fuse_rename_open: a rename carries
# a file's open forks, so a copy into a destination renamed after its open
# still copies on the server.
# -----------------------------------------------------------------------
mount_or_bail('fuse_rename_dir: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $old = "$mnt_dir/renamed_dir";
    my $new = "$mnt_dir/renamed_dir.moved";
    make_path("$old/sub");
    write_bytes("$old/sub/kept", 16);
    rename($old, $new) or BAIL_OUT("Cannot rename $old: $!");
    make_path("$old/sub");
    # A failed listing reads as no names, not even "." and "..".
    opendir(my $dh, "$old/sub") or BAIL_OUT("Cannot open $old/sub: $!");
    is_deeply([sort readdir $dh], ['.', '..'], 'fuse_rename_dir: the directory made at the old path lists empty');
    closedir $dh;
    ok(-e "$new/sub/kept", 'fuse_rename_dir: the renamed directory keeps its file');
    remove_tree($old, $new);
}

# fuse_rename_replace: rename(2) of a folder onto an empty folder replaces
# it, as mv -T does, and onto a folder with entries fails with ENOTEMPTY.
{
    my $src = "$mnt_dir/replace_src";
    my $dst = "$mnt_dir/replace_dst";
    make_path($src, $dst);
    write_bytes("$src/x", 16);
    ok(rename($src, $dst), 'fuse_rename_replace: a folder renamed onto an empty folder replaces it');
    ok(-e "$dst/x" && !-e "$dst/replace_src" && !-e $src,
       'fuse_rename_replace: the folder holds the source\'s file at its new name');
    make_path($src);
    write_bytes("$src/y", 16);
    my $replaced = rename($src, $dst);
    my $errno    = $! + 0;
    ok(!$replaced && $errno == Errno::ENOTEMPTY(),
       'fuse_rename_replace: onto a folder with entries it fails with ENOTEMPTY');
    ok(-e "$src/y" && -e "$dst/x", 'fuse_rename_replace: the refused rename moves nothing');
    remove_tree($src, $dst);
}

SKIP: {
    skip $SYSCALL_SKIP, 2 unless $copy_file_range_nr;
    my $size = 8 << 20;
    my $src  = "$mnt_dir/renamed_open.src";
    my $dst  = "$mnt_dir/renamed_open.dst";
    write_bytes($src, $size);
    sysopen(my $in,  $src, O_RDONLY)                    or BAIL_OUT("Cannot open $src: $!");
    sysopen(my $out, $dst, O_WRONLY | O_CREAT | O_EXCL) or BAIL_OUT("Cannot create $dst: $!");
    rename($dst, "$dst.moved") or BAIL_OUT("Cannot rename $dst: $!");
    my ($copied, $before, $after) = counted_copy($in, $out, $size);
    close $out;
    close $in;
    is($copied, $size, 'fuse_rename_open: copy_file_range copies the whole source');
    cmp_ok(offload_delta($before, $after), '>', 0,
           'fuse_rename_open: the destination renamed after its open is copied on the server');
    unlink $src, "$dst.moved";
}

unmount_or_bail('fuse_rename_dir: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_rename_exchange: a write through a source renamed over a file shows at
# its new name at once; the zero timeouts send every stat(2) to the client.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_rename_exchange: a mount with zero timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=0,attr_timeout=0', $AFP_AUTH_URL, $mnt_dir
);

{
    my $src = "$mnt_dir/exchange.src";
    my $dst = "$mnt_dir/exchange.dst";
    write_bytes($src, 16);
    write_bytes($dst, 16);
    sysopen(my $fh, $src, O_WRONLY) or BAIL_OUT("Cannot open $src: $!");
    rename($src, $dst)              or BAIL_OUT("Cannot rename $src: $!");
    my $before = (stat $dst)[7];
    sysseek($fh, 16, 0)             or BAIL_OUT("Cannot seek in $src: $!");
    syswrite($fh, 'x' x 100) == 100 or BAIL_OUT("Cannot write through $src: $!");
    my $after = (stat $dst)[7];
    close $fh;
    is($before . '/' . $after, '16/116',
       'fuse_rename_exchange: a write through the renamed source shows at its new name at once');
    unlink $dst;
}

unmount_or_bail('fuse_rename_exchange: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_unlink_probe: an unlink(2) takes the type from its create's record; an
# rmdir(2) asks, as FPDelete would remove a file put where a cached folder
# stood. The long timeouts keep the kernel's lookups and stats out of the count.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_unlink_probe: a mount with 30 s entry and attribute timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

{
    my $dir = "$mnt_dir/probe";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    my @files = map { sprintf('%s/f%02d', $dir, $_) } 0 .. 19;

    write_bytes($_, 0) for @files;
    mkdir "$dir/sub" or BAIL_OUT("Cannot create $dir/sub: $!");
    my $before = settled_counts();
    unlink @files;
    my $after = request_counts();
    is(request_delta($before, $after, 'afpDelete'), 20, 'fuse_unlink_probe: twenty files are deleted');
    is(request_delta($before, $after, 'afpGetFileDirParms'), 0,
       'fuse_unlink_probe: no unlink(2) asks the server about the type');
    $before = request_counts();
    rmdir "$dir/sub" or BAIL_OUT("Cannot remove $dir/sub: $!");
    $after = request_counts();
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_unlink_probe: an rmdir(2) asks the server what stands at the name');
    rmdir $dir;
}

unmount_or_bail('fuse_unlink_probe: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_rename_probe: a rename over a file a listing carried asks nothing before
# its moves; the 30 s entry timeout keeps the kernel's lookups out of the count.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_rename_probe: a mount with a 30 s entry timeout succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

{
    my $dir = "$mnt_dir/renames";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    write_bytes("$dir/a", 16);
    write_bytes("$dir/b", 16);
    listing_of($dir) // BAIL_OUT("Cannot open $dir: $!");
    my $before = settled_counts();
    rename("$dir/a", "$dir/b") or BAIL_OUT("Cannot rename $dir/a: $!");
    my $after = request_counts();
    is(request_delta($before, $after, 'afpGetFileDirParms'), 2,
       'fuse_rename_probe: a rename over a listed file reads only the hidden name and the name, behind its moves');
    is(request_delta($before, $after, 'afpMoveAndRename'), 2,
       'fuse_rename_probe: the destination goes to a hidden name and the source onto its name');
    is(request_delta($before, $after, 'afpDelete'), 1, 'fuse_rename_probe: the hidden file is deleted');
    ok(!-e "$dir/a" && -e "$dir/b",                         'fuse_rename_probe: the file moved');
    ok(!grep({/^\.fuse_hidden/} @{listing_of($dir) // []}), 'fuse_rename_probe: no hidden file is left');
    unlink "$dir/b";
    rmdir $dir;
}

unmount_or_bail('fuse_rename_probe: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_metadata_cache: a listing's Finder info length and resource fork
# absence answer the size question cp -a asks before the value, which comes
# from the server; a value read once answers the second, and a set or a
# removal reads back at once. The long entry timeout keeps lookups out.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_metadata_cache: a mount with a 30 s entry timeout succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30', $AFP_AUTH_URL, $mnt_dir
);

SKIP: {
    skip $SYSCALL_SKIP, 8 unless $getxattr_nr && $setxattr_nr;
    my $dir = "$mnt_dir/metadata";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    my @files = map { sprintf('%s/f%02d', $dir, $_) } 0 .. 2;
    write_bytes($_, 16) for @files;
    my $finder = 'user.com.apple.FinderInfo';
    my $rsrc   = 'user.com.apple.ResourceFork';
    my $attr   = 'user.slot';
    my $info   = 'TEXTttxt' . ("\0" x 24);
    my $value  = 'value';
    syscall($setxattr_nr, $files[0], $finder, $info, length $info, 0) == 0
      or BAIL_OUT("Cannot set the Finder info of $files[0]: $!");
    syscall($setxattr_nr, $files[2], $attr, $value, length $value, 0) == 0
      or BAIL_OUT("Cannot set $attr of $files[2]: $!");
    listing_of($dir) // BAIL_OUT("Cannot open $dir: $!");
    my $before = request_counts();
    my $buf    = "\0" x 32;
    my $length = syscall($getxattr_nr, $files[0], $finder, 0,    0);
    my $got    = syscall($getxattr_nr, $files[0], $finder, $buf, 32);
    my $absent = errno_of(syscall($getxattr_nr, $files[1], $rsrc, 0, 0));
    my $after  = request_counts();
    is($length, 32,               'fuse_metadata_cache: the Finder info has 32 bytes');
    is($got,    32,               'fuse_metadata_cache: the Finder info reads back');
    is($absent, Errno::ENODATA(), 'fuse_metadata_cache: a file without a resource fork has no ResourceFork attribute');
    is(request_delta($before, $after, 'afpGetFileDirParms'), 1,
       'fuse_metadata_cache: the listing answered the two lengths, the server the bytes');
    $before = request_counts();
    $buf    = "\0" x 64;
    $length = syscall($getxattr_nr, $files[2], $attr, 0,    0);
    $got    = syscall($getxattr_nr, $files[2], $attr, $buf, 64);
    $after  = request_counts();
    is($length . '/' . $got, '5/5', 'fuse_metadata_cache: the attribute reads back');
    is(request_delta($before, $after, 'afpGetExtAttr'), 1,
       "fuse_metadata_cache: the size and the value of one attribute are one FPGetExtAttr");
    $value = 'other';
    # A question of the length keeps the value the set must forget.
    syscall($getxattr_nr, $files[2], $attr, 0, 0);
    syscall($setxattr_nr, $files[2], $attr, $value, length $value, 0) == 0
      or BAIL_OUT("Cannot set $attr of $files[2]: $!");
    $got = syscall($getxattr_nr, $files[2], $attr, $buf, 64);
    is(substr($buf, 0, $got), 'other', 'fuse_metadata_cache: a value set reads back at once');
    syscall($getxattr_nr, $files[2], $attr, 0, 0);
    syscall($removexattr_nr, $files[2], $attr) == 0 or BAIL_OUT("Cannot remove $attr of $files[2]: $!");
    is(errno_of(syscall($getxattr_nr, $files[2], $attr, $buf, 64)), Errno::ENODATA(),
       'fuse_metadata_cache: a value removed is gone at once');
    unlink @files;
    rmdir $dir;
}

unmount_or_bail('fuse_metadata_cache: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_afp2_dates: on an AFP 2.2 session a folder shows the dates the
# server reports, as a file does.
# -----------------------------------------------------------------------
mount_or_bail(
              'fuse_afp2_dates: an AFP 2.2 mount succeeds',
              'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-f', '2.2', "$AFP_HOST:$AFP_VOL", $mnt_dir
);

{
    my $dir = "$mnt_dir/afp2_dates";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    # The mkdir made the kernel forget the root's attributes, so the stat
    # asks the client, which reads the root as AFP 2 addresses it.
    ok(-d $mnt_dir, 'fuse_afp2_dates: the volume root reads as a directory');
    utime 1577934245, 1577934245, $dir or BAIL_OUT("Cannot date $dir: $!");
    is((stat $dir)[9], 1577934245, 'fuse_afp2_dates: a folder shows the date it was given');
    rmdir $dir;
}

# -----------------------------------------------------------------------
# fuse_afp2_write: on an AFP 2.2 session a file's data go out by FPWrite
# and read back as written.
# -----------------------------------------------------------------------
{
    my $file   = "$mnt_dir/afp2_write.bin";
    my $local  = tempdir(CLEANUP => 1) . '/afp2_write';
    my $before = request_counts();
    write_bytes($file, 3 << 20);
    my $after = request_counts();
    write_bytes($local, 3 << 20);
    ok(request_delta($before, $after, 'afpWrite') > 0,
       'fuse_afp2_write: an AFP 2.2 mount writes by FPWrite');
    is(system('cmp', '-s', $file, $local), 0,
       'fuse_afp2_write: 3 MiB written by FPWrite read back as written');
    unlink $file, $local;
}

unmount_or_bail('fuse_afp2_dates: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_appledouble_listing: without UNIX privileges the .AppleDouble view lists
# forks and comments at their lengths, Finder information at its object's mode.
# -----------------------------------------------------------------------
my $AFP_NOUNIX_URL = sprintf(
                             'afp://%s:%s@%s/afpfs_test_nounix',
                             url_escape_component($AFP_USER), url_escape_component($AFP_PASS), $AFP_HOST
);
mount_or_bail('fuse_appledouble_listing: the creating mount succeeds', 'mount_afpfs', $AFP_NOUNIX_URL, $mnt_dir);

{
    my $dir  = "$mnt_dir/adlist";
    my $view = "$dir/.AppleDouble";
    mkdir $dir       or BAIL_OUT("Cannot create $dir: $!");
    mkdir "$dir/sub" or BAIL_OUT("Cannot create $dir/sub: $!");
    write_bytes("$dir/withfork",  0);
    write_bytes("$view/withfork", 100);
    write_bytes("$dir/plain",     0);
    open(my $note, '>', "$view/plain.comment") or BAIL_OUT("Cannot comment on $dir/plain: $!");
    print {$note} 'note';
    close $note;
    # The view reads this name as the Finder information of a file "clash".
    write_bytes("$dir/clash.finderinfo", 0);
    set_resource_fork("$dir/clash.finderinfo", 'r' x 100) if defined $setxattr_nr;
}

unmount_or_bail('fuse_appledouble_listing: the creating mount unmounts');
mount_or_bail(
              'fuse_appledouble_listing: a mount with long timeouts succeeds',
              'mount_afpfs', '-o', 'entry_timeout=30,attr_timeout=30', $AFP_NOUNIX_URL, $mnt_dir
);

{
    my $dir  = "$mnt_dir/adlist";
    my $view = "$dir/.AppleDouble";
    is_deeply(
          [sort @{listing_of($view) // []}],
          [qw(clash.finderinfo.finderinfo plain.comment plain.finderinfo sub.finderinfo withfork withfork.finderinfo)],
          'fuse_appledouble_listing: the view lists the resource fork, the comment and every Finder information'
    );
    is((stat "$view/withfork")[7],      100, 'fuse_appledouble_listing: the resource fork lists at its length');
    is((stat "$view/plain.comment")[7], 4,   'fuse_appledouble_listing: the comment lists at its length');
    ok(-f "$view/sub.finderinfo", 'fuse_appledouble_listing: a folder\'s Finder information is a regular file');
    is(
       (stat "$view/sub.finderinfo")[2] & 07777, (stat "$dir/sub")[2] & 07777,
       'fuse_appledouble_listing: a folder\'s Finder information has the folder\'s mode'
    );
    remove_tree($dir);
}

unmount_or_bail('fuse_appledouble_listing: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_mount_time: ten mounts in a row each complete within a second.
# -----------------------------------------------------------------------
{
    my $slowest = 0;

    for my $round (1 .. 10) {
        my $start = Time::HiRes::time();
        mount_or_bail(
                      "fuse_mount_time: mount $round succeeds",
                      'mount_afpfs', $AFP_AUTH_URL, $mnt_dir
        );
        my $elapsed = Time::HiRes::time() - $start;
        $slowest = $elapsed if $elapsed > $slowest;
        unmount_or_bail("fuse_mount_time: unmount $round succeeds");
    }

    cmp_ok($slowest, '<', 1,
           sprintf('fuse_mount_time: the slowest of ten mounts took %.2f s', $slowest));
}

# -----------------------------------------------------------------------
# fuse_locking: with locking=yes a file open for writing refuses a second
# open for writing, through the same or another mount or from afpcmd, with
# EBUSY, while an open for reading is admitted and a write sends no
# byte-range lock. Without the option the second open for writing is
# admitted, and afpcmd refuses it only when it is told to.
# -----------------------------------------------------------------------
{
    my $other = "$mnt_dir.other";
    mkdir $other unless -d $other;
    require File::Temp;
    my $local = File::Temp::tempdir(CLEANUP => 1);
    write_bytes("$local/locking.txt", 16);

    refused_mount(
                  'fuse_locking: mount_afpfs -o refuses a locking value other than yes or no',
                  'mount_afpfs', '-o', 'locking=maybe', $AFP_AUTH_URL
    );
    refused_mount(
                  'fuse_locking: mount_afpfs -o refuses a locking option without its value',
                  'mount_afpfs', '-o', 'locking', $AFP_AUTH_URL
    );
    refused_mount(
                  'fuse_locking: afpc fs mount refuses a locking value other than yes or no',
                  'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '--locking', 'maybe', "$AFP_HOST:$AFP_VOL"
    );

    mount_or_bail('fuse_locking: a mount with locking=yes succeeds', 'mount_afpfs', '-o', 'locking=yes', $AFP_AUTH_URL,
                  $mnt_dir);
    mount_or_bail(
                  'fuse_locking: a second mount with --locking yes succeeds',
                  'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '--locking', 'yes', "$AFP_HOST:$AFP_VOL",
                  $other
    );
    my $created = request_counts();
    write_bytes("$mnt_dir/locking.txt", 16);
    my $before = counts_after_release($created, 1);
    sysopen(my $writer, "$mnt_dir/locking.txt", O_WRONLY)
      or BAIL_OUT("Cannot open $mnt_dir/locking.txt for writing: $!");
    ok(!sysopen(my $same, "$mnt_dir/locking.txt", O_WRONLY) && $!{EBUSY},
       'fuse_locking: a second open for writing through the same mount fails with EBUSY');
    ok(!sysopen(my $second, "$other/locking.txt", O_WRONLY) && $!{EBUSY},
       'fuse_locking: a second open for writing through the other mount fails with EBUSY');
    ok(sysopen(my $reader, "$other/locking.txt", O_RDONLY),
       'fuse_locking: an open for reading through the other mount succeeds');
    close $reader;
    syswrite($writer, 'x') == 1 or BAIL_OUT("Cannot write to $mnt_dir/locking.txt: $!");
    close $writer;
    ok(sysopen(my $again, "$mnt_dir/locking.txt", O_WRONLY),
       'fuse_locking: the file reopens for writing through its mount right after its close');
    close $again;
    my $released = counts_after_release($before, 2);
    is(request_delta($before, $released, 'afpByteRangeLockExt'),
       0, 'fuse_locking: the write sends no byte-range lock');
    my $truncated = sysopen(my $trunc, "$mnt_dir/locking.txt", O_WRONLY | O_TRUNC);
    ok($truncated && syswrite($trunc, 'y') == 1, 'fuse_locking: an open for writing with O_TRUNC succeeds');

    if ($truncated) {
        close $trunc;
        counts_after_release($released, 1);
    }

    is(-s "$mnt_dir/locking.txt", 1, 'fuse_locking: that open truncated the file before its write');
    ok(sysopen(my $emptied, "$mnt_dir/locking.txt", O_RDONLY | O_TRUNC),
       'fuse_locking: an open for reading with O_TRUNC succeeds');
    close $emptied;
    is(-s "$mnt_dir/locking.txt", 0, 'fuse_locking: that open emptied the file');
    sysopen(my $held, "$other/locking.txt", O_WRONLY)
      or BAIL_OUT("Cannot open $other/locking.txt for writing: $!");
    open(my $plain, '-|', 'afpcmd', "$local/locking.txt", $AFP_AUTH_URL)
      or BAIL_OUT("Cannot run afpcmd: $!");
    my $plain_out = do { local $/; <$plain> };
    close $plain;
    ok(
       $? != 0 && $plain_out =~ /result=-16\b/,
       'fuse_locking: a file afpc fs mount --locking yes holds open for writing refuses afpcmd with EBUSY'
    ) or diag($plain_out);
    close $held;
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_locking: the second mount unmounts');
    unmount_or_bail('fuse_locking: the mount unmounts');

    mount_or_bail('fuse_locking: a mount without the option succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    mount_or_bail(
                  'fuse_locking: a second mount without the option succeeds', 'afpc', 'fs', 'mount', '-u', $AFP_USER,
                  '-p',                 $AFP_PASS,
                  "$AFP_HOST:$AFP_VOL", $other
    );
    sysopen($writer, "$mnt_dir/locking.txt", O_WRONLY)
      or BAIL_OUT("Cannot open $mnt_dir/locking.txt for writing: $!");
    ok(sysopen(my $both, "$other/locking.txt", O_WRONLY),
       'fuse_locking: without the option a second open for writing succeeds');
    close $both;

    open(my $refused, '-|', 'afpcmd', '--locking', 'yes', "$local/locking.txt", $AFP_AUTH_URL)
      or BAIL_OUT("Cannot run afpcmd: $!");
    my $refusal = do { local $/; <$refused> };
    close $refused;
    isnt($?, 0, 'fuse_locking: afpcmd --locking yes does not write a file another session has open for writing');
    like($refusal, qr/result=-16\b/, 'fuse_locking: afpcmd reports EBUSY');
    is(system('afpcmd', "$local/locking.txt", $AFP_AUTH_URL), 0, 'fuse_locking: afpcmd without the option writes it');
    close $writer;
    unlink "$mnt_dir/locking.txt";
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_locking: the second mount without the option unmounts');
    unmount_or_bail('fuse_locking: the mount without the option unmounts');
    rmdir $other;
}

# -----------------------------------------------------------------------
# fuse_continue: a file held open across a suspend and resume keeps its fork,
# as the session continues: neither the volume nor the file opens again.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_continue: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $path = "$mnt_dir/continue.txt";
    sysopen(my $fh, $path, O_RDWR | O_CREAT | O_TRUNC)
      or BAIL_OUT("Cannot create $path: $!");
    syswrite($fh, 'before') == 6 or BAIL_OUT("Cannot write to $path: $!");
    my $before = request_counts();
    is(system('afpc', 'fs', 'suspend', $mnt_dir), 0, 'fuse_continue: suspend succeeds');
    is(system('afpc', 'fs', 'resume',  $mnt_dir), 0, 'fuse_continue: resume succeeds');
    is(syswrite($fh, ' after'), 6, 'fuse_continue: a write through the handle after the resume succeeds');
    my $after = request_counts();
    ok(close($fh), 'fuse_continue: the handle closes');
    is(request_delta($before, $after, 'afpDisconnectOldSession'), 1, 'fuse_continue: the resume continues the session');
    is(request_delta($before, $after, 'afpOpenVol'),              0, 'fuse_continue: the volume does not open again');
    is(request_delta($before, $after, 'afpOpenFork'),             0, 'fuse_continue: the file does not open again');
    sysopen(my $check, $path, O_RDONLY | $O_DIRECT)
      or BAIL_OUT("Cannot read $path: $!");
    my $content = '';
    sysread($check, $content, 64);
    close $check;
    is($content, 'before after', 'fuse_continue: the file holds both writes');
    unlink $path;
    unmount_or_bail('fuse_continue: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_command_parts: a mount's daemon answers a status command that comes
# in two writes, split after its command byte, with the status text.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_command_parts: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my ($result, $text) =
      daemon_exchange(mount_socket($mnt_dir), substr($STATUS_COMMAND, 0, 1), substr($STATUS_COMMAND, 1));
    is($result, 0, 'fuse_command_parts: the split command succeeds');
    like($text, qr/^Netatalk Client Version/, 'fuse_command_parts: its answer is the status text');
    unmount_or_bail('fuse_command_parts: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_command_unterminated: a mount's daemon ends, unanswered, a command whose
# mount point fills its field without its terminator, and answers the next.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_command_unterminated: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $socket = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => mount_socket($mnt_dir))
      or BAIL_OUT("Cannot connect to the mount's daemon: $!");
    syswrite($socket, pack('C', 6) . ('x' x 255) . "\0");
    my $read = IO::Select->new($socket)->can_read(5) ? sysread($socket, my $answer, 8) : -1;
    is($read, 0, 'fuse_command_unterminated: the daemon ends the connection unanswered');
    close $socket;
    my ($result) = daemon_exchange(mount_socket($mnt_dir), $STATUS_COMMAND);
    is($result, 0, 'fuse_command_unterminated: the daemon then answers a status');
    unmount_or_bail('fuse_command_unterminated: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_command_silent: a file create through a mount completes while a client
# that connected to its daemon sends nothing, and the daemon then ends that
# client's connection.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_command_silent: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $silent = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => mount_socket($mnt_dir))
      or BAIL_OUT("Cannot connect to the mount's daemon: $!");
    # The daemon takes the connection before the create starts.
    select(undef, undef, undef, 0.2);
    my $path = "$mnt_dir/silent.txt";
    my $pid  = fork() // BAIL_OUT("Cannot fork: $!");

    if ($pid == 0) {
        close $silent;
        POSIX::_exit(sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_EXCL) ? 0 : 1);
    }

    my $done    = within(2, sub { waitpid($pid, WNOHANG) == $pid });
    my $created = $done && $? == 0;
    waitpid($pid, 0) unless $done;
    ok($created, 'fuse_command_silent: a file is created while a client sends nothing');
    $silent->blocking(0);
    ok(within(4, sub { defined(sysread($silent, my $byte, 1)) }),
       'fuse_command_silent: the daemon ends the silent connection');
    close $silent;
    unlink $path;
    unmount_or_bail('fuse_command_silent: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_daemon_ends: the manager releases a killed daemon's mount within two
# seconds, even with its attributes cached by a stat(2); the path mounts again.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 5 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_daemon_ends: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    is(scalar @daemons, 1, 'fuse_daemon_ends: one daemon serves the mount');
    stat($mnt_dir);
    kill 'KILL', @daemons;
    ok(within(2, sub { !fuse_mounted() }), 'fuse_daemon_ends: the mount is released within two seconds');
    clear_mnt_dir();
    mount_or_bail('fuse_daemon_ends: the path mounts again', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    unmount_or_bail('fuse_daemon_ends: the second mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_unmount_outside: a mount's daemon ends within a second of an unmount
# by fusermount3.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 3 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_unmount_outside: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    is(system('fusermount3', '-u', $mnt_dir), 0, 'fuse_unmount_outside: fusermount3 unmounts the mount');
    ok(within(1, sub { !mount_daemons() }), 'fuse_unmount_outside: the daemon ends within a second');
}

# -----------------------------------------------------------------------
# fuse_daemon_hangup: a SIGHUP, which libfuse takes to end its loop, ends a
# mount's daemon with its mount; the loop sees the signal at its next request.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 2 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_daemon_hangup: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    kill 'HUP', mount_daemons();

    if (opendir(my $dh, $mnt_dir)) {
        closedir($dh);
    }

    ok(within(5, sub { !mount_daemons() }), 'fuse_daemon_hangup: the daemon ends');
    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_daemon_ending: a mount waits out a daemon of the path that has stopped
# listening, as after answering its unmount, then mounts with one of its own.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 4 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_daemon_ending: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    is(scalar @daemons, 1, 'fuse_daemon_ending: one daemon serves the mount');
    kill 'STOP', @daemons;
    unlink mount_socket($mnt_dir);
    open(my $mount, '-|', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir)
      or BAIL_OUT("Cannot run mount_afpfs: $!");
    Time::HiRes::sleep(0.3);
    kill 'KILL', @daemons;
    my $text = do { local $/; <$mount> };
    close $mount;
    is($?, 0, 'fuse_daemon_ending: a mount of the path while its daemon ends succeeds') or diag($text);
    unmount_or_bail('fuse_daemon_ending: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_mount_twice: of two mounts of one path at once, one succeeds and the other
# is refused, as already mounted or in progress; the manager lists one mount.
# -----------------------------------------------------------------------
{
    my @mounts;

    for (1 .. 2) {
        open(my $fh, '-|', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir)
          or BAIL_OUT("Cannot run mount_afpfs: $!");
        push @mounts, $fh;
    }

    my $succeeded = 0;
    my $refusals  = '';

    for my $fh (@mounts) {
        my $text = do { local $/; <$fh> };
        close $fh;

        if ($? == 0) {
            $succeeded++;
        } else {
            $refusals .= $text // '';
        }
    }

    is($succeeded, 1, 'fuse_mount_twice: one of two mounts of one path succeeds');
    like($refusals,   qr/already (?:mounted|in progress)/,  'fuse_mount_twice: the other is refused');
    like(fs_status(), qr/Manager daemon: 1 active mount\n/, 'fuse_mount_twice: the manager lists one mount');
    unmount_or_bail('fuse_mount_twice: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_mount_spelling: a mount point given with a trailing slash is released
# by an unmount of the path without it.
# -----------------------------------------------------------------------
{
    mount_or_bail(
                  'fuse_mount_spelling: a mount of the path with a trailing slash succeeds',
                  'mount_afpfs', $AFP_AUTH_URL, "$mnt_dir/"
    );
    is(system('afpc', 'fs', 'unmount', $mnt_dir), 0,
       'fuse_mount_spelling: an unmount of the path without the slash succeeds');

  SKIP: {
        skip 'the mount table is read from /proc/self/mounts', 1 unless -r '/proc/self/mounts';
        ok(within(1, sub { !fuse_mounted() }), 'fuse_mount_spelling: the mount is released');
    }
}

# -----------------------------------------------------------------------
# fuse_mount_fails: after a failed mount its daemon ends, its session logs out
# and the manager has no mount at the path.
# -----------------------------------------------------------------------
{
    (my $missing_url = $AFP_AUTH_URL) =~ s{/\Q$AFP_VOL\E$}{/no_such_volume};
    my @before = afpd_pids_besides();
    my $rc     = system('mount_afpfs', $missing_url, $mnt_dir);
    isnt($rc, 0, 'fuse_mount_fails: a mount of a volume the server lacks fails');
    ok(within(1, sub { !mount_daemons() }),            'fuse_mount_fails: its daemon ends within a second');
    ok(within(2, sub { !afpd_pids_besides(@before) }), 'fuse_mount_fails: its session logs out');
    my $status = fs_status($mnt_dir);
    like($status, qr/No mount found at \Q$mnt_dir\E/, 'fuse_mount_fails: the manager has no mount at the path');
}

# -----------------------------------------------------------------------
# fuse_mount_in_progress: while a mount waits for its server, another of the path
# is refused at once; the first fails once its server closes; their daemon ends.
# -----------------------------------------------------------------------
{
    my $listener;

    # afpc's URLs take ports up to 32767 only, below Linux's ephemeral range.
    for my $port (30548 .. 30647) {
        last if $listener = IO::Socket::INET->new(LocalAddr => '127.0.0.1', LocalPort => $port, Listen => 5);
    }

    BAIL_OUT("Cannot listen on a TCP port: $!") unless $listener;
    my $silent_url = sprintf(
                             'afp://%s:%s@127.0.0.1:%d/%s',
                             url_escape_component($AFP_USER),
                             url_escape_component($AFP_PASS),
                             $listener->sockport(), $AFP_VOL
    );
    my $first = open(my $waiting, '-|', 'mount_afpfs', $silent_url, $mnt_dir)
      or BAIL_OUT("Cannot run mount_afpfs: $!");
    my $server = IO::Select->new($listener)->can_read(10) ? $listener->accept() : undef;
    ok($server, 'fuse_mount_in_progress: the first mount waits on a server that does not answer');
    my $second = open(my $refused, '-|', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir)
      or BAIL_OUT("Cannot run mount_afpfs: $!");
    my $refused_at_once = within(5, sub { waitpid($second, WNOHANG) == $second }) && $? != 0;
    # Both of the first mount's connections end, whichever one was accepted.
    close $server if $server;
    close $listener;
    my $first_ended  = within(10, sub { waitpid($first, WNOHANG) == $first });
    my $first_status = $?;
    kill 'KILL', $first unless $first_ended;
    my $text = join('', <$refused>);
    close $refused;
    close $waiting;
    ok($refused_at_once, 'fuse_mount_in_progress: a second mount of the path is refused at once');
    like($text, qr/A mount on \Q$mnt_dir\E is already in progress/, 'fuse_mount_in_progress: as a mount in progress');
    ok($first_ended && $first_status != 0,  'fuse_mount_in_progress: the first mount fails once its server closes');
    ok(within(5, sub { !mount_daemons() }), 'fuse_mount_in_progress: their daemon ends');
    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_status_empty: a mount's daemon with no server says so in its status.
# -----------------------------------------------------------------------
{
    my $socket_path = mount_socket("$mnt_dir.empty");
    my $pid         = fork() // BAIL_OUT("Cannot fork afpfsd: $!");

    if ($pid == 0) {
        open(STDOUT, '>',  File::Spec->devnull()) or die "stdout: $!";
        open(STDERR, '>&', \*STDOUT)              or die "stderr: $!";
        exec('afpfsd', '--socket-id', $socket_path, '--foreground') or die "exec afpfsd: $!";
    }

    within(2, sub { IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => $socket_path) })
      or BAIL_OUT("afpfsd does not listen on $socket_path");
    my (undef, $text) = daemon_exchange($socket_path, $STATUS_COMMAND);
    like($text, qr/Not connected to any servers/, 'fuse_status_empty: the status says the daemon has no server');
    kill 'TERM', $pid;
    waitpid($pid, 0);
}

# -----------------------------------------------------------------------
# fuse_unmount_dead: afpc fs unmount releases a mount whose daemon has
# ended, here with a manager that started after it and has no record of it.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 5 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_unmount_dead: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    kill 'KILL', $afpfsd_pid;
    waitpid($afpfsd_pid, 0);
    kill 'KILL', mount_daemons();
    ok(within(1, sub { !mount_daemons() }), 'fuse_unmount_dead: the daemon has ended');
    start_afpfsd_manager();
    is(system('afpc', 'fs', 'unmount', $mnt_dir), 0, 'fuse_unmount_dead: afpc fs unmount succeeds');
    ok(!fuse_mounted(), 'fuse_unmount_dead: the mount is released');
    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_manager_silent: a mount succeeds behind a silent client of the manager,
# which holds it up at most as long as the manager waits for a command.
# -----------------------------------------------------------------------
{
    my $silent = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => sprintf('/tmp/afp_server-%d', $>))
      or BAIL_OUT("Cannot connect to the manager: $!");
    my $rc = system('mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    is($rc, 0, 'fuse_manager_silent: a mount behind a silent client succeeds');
    close $silent;
    unmount_or_bail('fuse_manager_silent: the mount unmounts') if $rc == 0;
    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_foreign_socket: afpc sends nothing to another user's listener at its
# daemon's path, and names a way round that leaves the listener alone.
# -----------------------------------------------------------------------
SKIP: {
    my $nobody = getpwnam('nobody');
    skip 'no user nobody', 4 unless defined $nobody && $nobody != $>;

    # Mount as nobody with a listener at a path; return the count of bytes afpc
    # sent it (a mount's request holds the password), the failure, afpc's stderr.
    my $mount_with_listener = sub {
        my ($path) = @_;
        unlink $path;
        my $listener = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $path, Listen => 1)
          or BAIL_OUT("Cannot listen on $path: $!");
        pipe(my $said, my $says) or BAIL_OUT("Cannot make a pipe: $!");
        my $afpc = fork() // BAIL_OUT("Cannot fork afpc: $!");

        if ($afpc == 0) {
            close $said;
            open(STDOUT, '>',  '/dev/null') or die "stdout: $!";
            open(STDERR, '>&', $says)       or die "stderr: $!";
            exec('mount_afpfs', '-o', 'user=nobody', $AFP_AUTH_URL, $mnt_dir) or die "exec mount_afpfs: $!";
        }

        close $says;
        my $taken = 0;

        if (IO::Select->new($listener)->can_read(10)) {
            my $connection = $listener->accept();

            while ($connection && IO::Select->new($connection)->can_read(2)) {
                my $got = sysread($connection, my $chunk, 65536);
                last unless $got;
                $taken += $got;
            }

            close $connection if $connection;
        }

        my $ended  = within(10, sub { waitpid($afpc, WNOHANG) == $afpc });
        my $status = $?;

        if (!$ended) {
            kill 'KILL', $afpc;
            waitpid($afpc, 0);
        }

        my $words = join('', <$said>);
        close $said;
        close $listener;
        unlink $path;
        return ($taken, $ended && $status != 0, $words);
    };

    my ($taken, $failed, $words) = $mount_with_listener->(mount_socket($mnt_dir, $nobody));
    is($taken, 0, 'fuse_foreign_socket: afpc sends nothing to a socket another user listens on');
    ok($failed, 'fuse_foreign_socket: the mount fails');
    like($words, qr/Mount at another mount point\./, 'fuse_foreign_socket: afpc names another mount point');
    (undef, undef, $words) = $mount_with_listener->(sprintf('/tmp/afp_server-%d', $nobody));
    like($words, qr/afpc fs mount --foreground/, "fuse_foreign_socket: for the manager's, a foreground mount");
    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_exit_own_user: the manager's exit asks only its own user's daemons to
# end: a socket of a user ID with the same leading digits takes no connection.
# -----------------------------------------------------------------------
{
    my $other_path = sprintf('/tmp/afp_server-%d0-0', $>);
    unlink $other_path;
    my $other = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $other_path, Listen => 1)
      or BAIL_OUT("Cannot listen on $other_path: $!");
    my ($status) = exit_answer(exit_in_background(), 10);
    is($status, 0, 'fuse_exit_own_user: afpc fs exit succeeds');
    manager_ends('fuse_exit_own_user: the manager ends', 5);
    $other->blocking(0);
    ok(!defined($other->accept()), 'fuse_exit_own_user: the other user\'s socket takes no connection');
    close $other;
    unlink $other_path;
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_manager_detached: the manager a mount starts leaves the mount's session
# and output, so $(...) around the mount ends when the mount returns.
# -----------------------------------------------------------------------
{
    my ($status) = exit_answer(exit_in_background(), 10);
    is($status, 0, 'fuse_manager_detached: the suite\'s manager exits');
    manager_ends('fuse_manager_detached: it ends', 5);
    my $read = eval {
        local $SIG{ALRM} = sub { die "timeout\n" };
        alarm 20;
        open(my $out, '-|', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir) or die "mount_afpfs: $!";
        my @lines = <$out>;
        close $out;
        alarm 0;
        1;
    };
    alarm 0;
    ok($read, 'fuse_manager_detached: the mount\'s output ends once the mount returns');

  SKIP: {
        skip 'the mount table is read from /proc/self/mounts', 1 unless -r '/proc/self/mounts';
        ok(fuse_mounted(), 'fuse_manager_detached: the mount runs');
    }
    unmount_or_bail('fuse_manager_detached: the mount unmounts')
      if !-r '/proc/self/mounts' || fuse_mounted();
    exit_answer(exit_in_background(), 10);
    # The manager the mount started removes its socket as it ends.
    my $manager_socket = sprintf('/tmp/afp_server-%d', $>);
    within(15, sub { !-e $manager_socket });
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_manager_restart: a manager killed while its daemon serves a mount can
# restart, as the daemon holds none of its sockets; the mount still unmounts.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_manager_restart: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    kill 'KILL', $afpfsd_pid;
    waitpid($afpfsd_pid, 0);
    start_afpfsd_manager();
    unmount_or_bail('fuse_manager_restart: the mount unmounts');
}

# Start afpc fs mount --foreground on a path, $mnt_dir by default, with its
# output to a file, /dev/null by default, and return its pid.
sub foreground_mount {
    my $path = shift  // $mnt_dir;
    my $said = shift  // '/dev/null';
    my $afpc = fork() // BAIL_OUT("Cannot fork afpc: $!");

    if ($afpc == 0) {
        open(STDOUT, '>',  $said)    or die "stdout: $!";
        open(STDERR, '>&', \*STDOUT) or die "stderr: $!";
        exec(
              'afpc', 'fs', 'mount', '--foreground', '--user', $AFP_USER, '--pass', $AFP_PASS, "$AFP_HOST:$AFP_VOL",
              $path
        ) or die "exec afpc: $!";
    }

    return $afpc;
}

# -----------------------------------------------------------------------
# fuse_foreground_dead: a foreground mount whose daemon a SIGTERM ends, as a
# cgroup stop does, ends afpc with status 1; the next one releases it and runs.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 3 unless -r '/proc/self/mounts';
    my $afpc = foreground_mount();
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_foreground_dead: a foreground mount runs');
    chomp(my @daemons = `pgrep -P $afpc afpfsd`);
    kill 'TERM', @daemons;
    ok(within(5, sub { waitpid($afpc, WNOHANG) == $afpc }) && $? >> 8 == 1,
       'fuse_foreground_dead: afpc ends with its daemon, which the signal ended with status 1');
    $afpc = foreground_mount();
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_foreground_dead: the next foreground mount runs');
    kill 'TERM', $afpc;
    within(5, sub { waitpid($afpc, WNOHANG) == $afpc });

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc;
        waitpid($afpc, 0);
    }

    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_foreground_hangup: a hangup sends a foreground afpc two SIGHUPs, the
# shell's and the kernel's; the second, here while a SIGSTOP holds the daemon
# before the first one's unmount, leaves the daemon to unmount and log out.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 4 unless -r '/proc/self/mounts';
    my @before = afpd_pids_besides();
    my $afpc   = foreground_mount();
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_foreground_hangup: a foreground mount runs');
    chomp(my @daemons = `pgrep -P $afpc afpfsd`);
    kill 'STOP', @daemons;
    kill 'HUP',  $afpc;
    Time::HiRes::sleep(0.5);
    kill 'HUP', $afpc;
    Time::HiRes::sleep(0.5);
    kill 'CONT', @daemons;
    ok(within(10, sub { waitpid($afpc, WNOHANG) == $afpc }) && $? == 0,
       'fuse_foreground_hangup: afpc ends with status 0');
    ok(!fuse_mounted(),                                'fuse_foreground_hangup: the mount is released');
    ok(within(2, sub { !afpd_pids_besides(@before) }), 'fuse_foreground_hangup: its session logs out');

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc, @daemons;
        waitpid($afpc, 0);
    }

    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_unmount_stalled: the manager answers an unmount of a mount it does not
# know whose daemon has stopped, and then its status.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 3 unless -r '/proc/self/mounts';
    my $afpc = foreground_mount();
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_unmount_stalled: a foreground mount runs');
    chomp(my @daemons = `pgrep -P $afpc afpfsd`);
    kill 'STOP', @daemons;
    my $asker = fork() // BAIL_OUT("Cannot fork: $!");

    if ($asker == 0) {
        # The unmount afpc sends the manager when no daemon listens.
        my $manager = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => sprintf('/tmp/afp_server-%d', $>))
          or POSIX::_exit(1);
        syswrite($manager, pack('C Z255 C', 6, $mnt_dir, 0));
        POSIX::_exit(sysread($manager, my $header, 8) == 8 ? 0 : 1);
    }

    my $answered = within(6, sub { waitpid($asker, WNOHANG) == $asker }) && $? == 0;
    my $status   = $answered ? fs_status() : '';
    # The daemon's end fails the kernel's request to it, which frees a probe.
    kill 'KILL', @daemons;
    waitpid($asker, 0) unless $answered;
    ok($answered, 'fuse_unmount_stalled: the manager answers the unmount');
    like($status, qr/^Manager daemon: /m, 'fuse_unmount_stalled: the manager then answers its status');
    within(5, sub { waitpid($afpc, WNOHANG) == $afpc });

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc;
        waitpid($afpc, 0);
    }

    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_unmount_stat_in_flight: an unmount while a stat waits on a stopped afpd
# session keeps the mount until the stat is answered, then completes.
# -----------------------------------------------------------------------
SKIP: {
    my $signals = $ENV{AFP_TEST_SIGNAL_FIFO};
    skip 'stopping an afpd session needs the entrypoint\'s helper and the debug log', 10
      unless defined $signals && -p $signals && $AFP_FUSE_DEBUG_LOG;
    my $file = "$mnt_dir/stat_in_flight";
    mount_or_bail('fuse_unmount_stat_in_flight: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    write_bytes($file, 16);
    unmount_or_bail('fuse_unmount_stat_in_flight: the mount unmounts');
    # A new mount's cache holds no record of the file: its stat's lookup asks
    # afpd, and the stat takes the lookup's attributes.
    my @before = afpd_pids_besides();
    mount_or_bail('fuse_unmount_stat_in_flight: a second mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my ($session) = afpd_pids_besides(@before);
    my $signal = sub {
        open(my $fh, '>', $signals) or BAIL_OUT("Cannot open $signals: $!");
        print {$fh} "$_[0] $session\n";
        close $fh;
    };
    $signal->('STOP');
    ok(within(5, sub { stopped($session) }), 'fuse_unmount_stat_in_flight: the session\'s afpd stops');
    my $stat_pid = fork() // BAIL_OUT("Cannot fork: $!");
    POSIX::_exit((((stat $file)[7] // -1) == 16) ? 0 : 1) if $stat_pid == 0;
    ok(!within(1, sub { waitpid($stat_pid, WNOHANG) == $stat_pid }),
       'fuse_unmount_stat_in_flight: the stat waits for the stopped session');
    my $offset      = -s $AFP_FUSE_DEBUG_LOG;
    my $unmount_pid = fork() // BAIL_OUT("Cannot fork: $!");

    if ($unmount_pid == 0) {
        exec('afpc', 'fs', 'unmount', $mnt_dir) or POSIX::_exit(127);
    }

    ok(within(10, sub { daemon_log_since($offset) =~ /\*\*\* fuse loop returned/ }),
       'fuse_unmount_stat_in_flight: the unmount returns the FUSE thread\'s loop');
    ok(waitpid($stat_pid, WNOHANG) == 0 && fuse_mounted(),
       'fuse_unmount_stat_in_flight: the mount stays while the stat is out');
    $signal->('CONT');
    ok(within(10, sub { waitpid($stat_pid, WNOHANG) == $stat_pid }) && $? == 0,
       'fuse_unmount_stat_in_flight: the stat is answered');
    ok(within(10, sub { waitpid($unmount_pid, WNOHANG) == $unmount_pid }) && $? == 0,
       'fuse_unmount_stat_in_flight: the unmount completes');
    ok(!fuse_mounted(), 'fuse_unmount_stat_in_flight: the mount is released');

    for my $pid ($stat_pid, $unmount_pid) {
        next unless waitpid($pid, WNOHANG) == 0;
        kill 'KILL', $pid;
        waitpid($pid, 0);
    }

    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_exit_logout: the manager's exit logs out a mount's session.
# -----------------------------------------------------------------------
SKIP: {
    skip 'macOS keeps a running mount\'s session to the daemon\'s end', 6 if $^O eq 'darwin';
    my @before = afpd_pids_besides();
    mount_or_bail('fuse_exit_logout: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    ok(scalar afpd_pids_besides(@before), 'fuse_exit_logout: the mount\'s session has an afpd');
    my ($status) = exit_answer(exit_in_background(), 10);
    is($status, 0, 'fuse_exit_logout: afpc fs exit succeeds');
    manager_ends('fuse_exit_logout: the manager ends', 10, mount_daemons());
    ok(within(2, sub { !afpd_pids_besides(@before) }), 'fuse_exit_logout: the exit ends the session\'s afpd');
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_spares_foreground: a foreground mount started while the manager's
# exit waits for its stopped daemon runs on, and the wait has no timer.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 10 unless -r '/proc/self/mounts';
    my $other = getcwd() . '/afpfs_mnt_exit';
    mkdir $other;
    mount_or_bail('fuse_exit_spares_foreground: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    my %stopped = map { $_ => 1 } @daemons;
    kill 'STOP', @daemons;
    # The exit's scan ends at this socket; one made after the scan is not told.
    my $after_path = sprintf('/tmp/afp_server-%d-z', $>);
    unlink $after_path;
    my $after = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $after_path, Listen => 5)
      or BAIL_OUT("Cannot listen on $after_path: $!");
    my $asked = Time::HiRes::time();
    my @exit  = exit_in_background();
    ok(IO::Select->new($after)->can_read(5), 'fuse_exit_spares_foreground: the exit\'s scan has passed');
    my $afpc = foreground_mount($other);
    ok(within(10, sub { fuse_mounted($other) && opendir(my $dh, $other) }),
       'fuse_exit_spares_foreground: a foreground mount runs');
    my $waiting = !within($asked + 15 - Time::HiRes::time(), sub { waitpid($afpfsd_pid, WNOHANG) == $afpfsd_pid });
    ok($waiting, 'fuse_exit_spares_foreground: the manager still waits for its stopped daemon 15 s after the exit');
    kill 'TERM', $afpfsd_pid if $waiting;
    manager_ends('fuse_exit_spares_foreground: a termination signal ends the manager', $waiting ? 5 : 0);
    my ($status, $said) = exit_answer(@exit, 5);
    is($status, 1, 'fuse_exit_spares_foreground: the exit fails');
    like($said, qr/The daemon of \Q$mnt_dir\E was stopped/, 'fuse_exit_spares_foreground: naming the stopped daemon');
    ok(
       within(
              5,
              sub {
                  !grep { $stopped{$_} } mount_daemons();
              }
       ),
       'fuse_exit_spares_foreground: the manager kills its stopped daemon'
    );
    ok(waitpid($afpc, WNOHANG) == 0 && fuse_mounted($other),
       'fuse_exit_spares_foreground: the foreground mount still runs');
    my @left = grep { $stopped{$_} } mount_daemons();
    kill 'KILL', @left if @left;
    kill 'TERM', $afpc;
    within(5, sub { waitpid($afpc, WNOHANG) == $afpc });

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc;
        waitpid($afpc, 0);
    }

    close $after;
    unlink $after_path;
    system('fusermount3', '-u', '-z', $other) if fuse_mounted($other);
    rmdir $other;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_full_queue: the exit kills its own daemon whose queue stays full.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 10 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_exit_full_queue: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    is(scalar @daemons, 1, 'fuse_exit_full_queue: one daemon serves the mount');
    kill 'STOP', @daemons;
    my ($held, $refusal) = within(5, sub { stopped($daemons[0]) }) ? fill_queue(mount_socket($mnt_dir)) : ([], 0);
    is($refusal, Errno::EAGAIN(), 'fuse_exit_full_queue: the stopped daemon\'s listen queue fills');
    my $offset = $AFP_FUSE_DEBUG_LOG ? -s $AFP_FUSE_DEBUG_LOG : 0;
    my $start  = Time::HiRes::time();
    my @exit   = exit_in_background();
    my $killed = within(
                        10,
                        sub {
                            !grep { $_ == $daemons[0] } mount_daemons();
                        }
    );
    my $took = Time::HiRes::time() - $start;
    ok($killed, 'fuse_exit_full_queue: the manager kills the stopped daemon');
    cmp_ok($took, '>=', 1.5,
           sprintf('fuse_exit_full_queue: the kill comes once the 2 s have passed, at %.1f s', $took));
    my ($status, $said) = exit_answer(@exit, 5);
    is($status, 1, 'fuse_exit_full_queue: afpc fs exit answers, and fails');
    like( $said, qr/The daemon of \Q$mnt_dir\E ended with signal 9/,
          'fuse_exit_full_queue: naming the daemon the kill ended by its signal');
    manager_ends('fuse_exit_full_queue: the manager ends', 5);
    kill 'KILL', @daemons unless $killed;

  SKIP: {
        skip $DEBUG_LOG_SKIP, 1 unless $AFP_FUSE_DEBUG_LOG;
        like(
              daemon_log_since($offset),
              qr/The daemon of \Q$mnt_dir\E gave no answer/,
              'fuse_exit_full_queue: the manager logs the daemon as one that gave no answer'
        );
    }

    close $_ for @$held;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_told_once: the manager's exit tells each daemon once.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 7 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_exit_told_once: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $started_path    = mount_socket($mnt_dir);
    my $unrecorded_path = sprintf('/tmp/afp_server-%d-unrecorded', $>);
    unlink $started_path, $unrecorded_path;
    my $started = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $started_path, Listen => 5)
      or BAIL_OUT("Cannot listen on $started_path: $!");
    my $unrecorded = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $unrecorded_path, Listen => 5)
      or BAIL_OUT("Cannot listen on $unrecorded_path: $!");
    my @exit = exit_in_background();
    my $told = IO::Select->new($started)->can_read(5) ? 1 : 0;
    ok($told, 'fuse_exit_told_once: the exit tells the daemon it started');
    # The daemon, which its socket's path does not reach, ends at its unmount.
    system('fusermount3', '-u', $mnt_dir);
    my ($status) = exit_answer(@exit, 10);
    is($status, 0, 'fuse_exit_told_once: afpc fs exit succeeds once that daemon has exited 0');
    manager_ends('fuse_exit_told_once: the manager ends once that daemon has', 5, mount_daemons());
    is_deeply([taken_bytes($started)],    [$EXIT_BYTE], 'fuse_exit_told_once: the daemon it started is told once');
    is_deeply([taken_bytes($unrecorded)], [$EXIT_BYTE], 'fuse_exit_told_once: a daemon it did not start is told once');
    close $started;
    close $unrecorded;
    unlink $started_path, $unrecorded_path;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_second_connect: a second connect tells a daemon whose queue was full.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 9 unless -r '/proc/self/mounts';
    my $other = getcwd() . '/afpfs_mnt_exit';
    mkdir $other;
    my $afpc = foreground_mount($other);
    ok(within(10, sub { fuse_mounted($other) && opendir(my $dh, $other) }),
       'fuse_exit_second_connect: a foreground mount runs');
    chomp(my @daemons = `pgrep -P $afpc afpfsd`);
    kill 'STOP', @daemons;
    my ($held, $refusal) = within(5, sub { stopped($daemons[0]) }) ? fill_queue(mount_socket($other)) : ([], 0);
    is($refusal, Errno::EAGAIN(), 'fuse_exit_second_connect: the stopped daemon\'s listen queue fills');
    my $after_path = sprintf('/tmp/afp_server-%d-z', $>);
    unlink $after_path;
    my $after = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $after_path, Listen => 5)
      or BAIL_OUT("Cannot listen on $after_path: $!");
    my $offset = $AFP_FUSE_DEBUG_LOG ? -s $AFP_FUSE_DEBUG_LOG : 0;
    my $start  = Time::HiRes::time();
    my @exit   = exit_in_background();
    my $passed = IO::Select->new($after)->can_read(5) ? 1 : 0;
    ok($passed, 'fuse_exit_second_connect: the exit\'s scan reaches a socket after the daemon\'s');
    close $_ for @$held;
    kill 'CONT', @daemons;
    my $told = within(10, sub { waitpid($afpc, WNOHANG) == $afpc }) && $? == 0;
    my $took = Time::HiRes::time() - $start;
    ok($told, 'fuse_exit_second_connect: the daemon is told and ends with its mount');
    cmp_ok($took, '>=', 1.5,
           sprintf('fuse_exit_second_connect: the second connect comes once the 2 s have passed, at %.1f s', $took));
    my ($status) = exit_answer(@exit, 5);
    is($status, 0, 'fuse_exit_second_connect: afpc fs exit then succeeds');
    manager_ends('fuse_exit_second_connect: the manager ends', 5);

  SKIP: {
        skip $DEBUG_LOG_SKIP, 1 unless $AFP_FUSE_DEBUG_LOG;
        my $path = mount_socket($other);
        unlike(
               daemon_log_since($offset),
               qr/The daemon at \Q$path\E gave no answer/,
               'fuse_exit_second_connect: the manager does not log the daemon as one that gave no answer'
        );
    }

    if (!$told && waitpid($afpc, WNOHANG) == 0) {
        kill 'TERM', $afpc;
        within(5, sub { waitpid($afpc, WNOHANG) == $afpc });
    }

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc, @daemons;
        waitpid($afpc, 0);
    }

    close $after;
    unlink $after_path;
    system('fusermount3', '-u', '-z', $other) if fuse_mounted($other);
    rmdir $other;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_blocked_signals: a manager started with signals blocked still exits.
# -----------------------------------------------------------------------
{
    kill 'KILL', $afpfsd_pid;
    waitpid($afpfsd_pid, 0);
    start_afpfsd_manager(POSIX::SIGCHLD(), POSIX::SIGTERM());
    mount_or_bail('fuse_exit_blocked_signals: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    is(scalar @daemons, 1, 'fuse_exit_blocked_signals: one daemon serves the mount');
    my ($status) = exit_answer(exit_in_background(), 10);
    is($status, 0, 'fuse_exit_blocked_signals: afpc fs exit succeeds');
    my $gone = within(
                      10,
                      sub {
                          !grep { $_ == $daemons[0] } mount_daemons();
                      }
    );
    ok($gone, 'fuse_exit_blocked_signals: the daemon ends');
    manager_ends('fuse_exit_blocked_signals: the manager ends once its daemon has', 5);
    kill 'KILL', @daemons unless $gone;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_term_blocked: SIGTERM, blocked at the manager's start, ends its exit.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 8 unless -r '/proc/self/mounts';

    kill 'KILL', $afpfsd_pid;
    waitpid($afpfsd_pid, 0);
    start_afpfsd_manager(POSIX::SIGTERM());
    mount_or_bail('fuse_exit_term_blocked: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    is(scalar @daemons, 1, 'fuse_exit_term_blocked: one daemon serves the mount');
    kill 'STOP', @daemons;
    within(5, sub { stopped($daemons[0]) });
    my $scan_path = sprintf('/tmp/afp_server-%d-unrecorded', $>);
    unlink $scan_path;
    my $scan = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $scan_path, Listen => 5)
      or BAIL_OUT("Cannot listen on $scan_path: $!");
    my @exit    = exit_in_background();
    my $waiting = IO::Select->new($scan)->can_read(5)
      && !within(1, sub { waitpid($afpfsd_pid, WNOHANG) == $afpfsd_pid });
    ok($waiting, 'fuse_exit_term_blocked: the manager still waits 1 s after its exit\'s scan');
    kill 'TERM', $afpfsd_pid if $waiting;
    manager_ends('fuse_exit_term_blocked: a termination signal ends the manager', $waiting ? 5 : 0);
    my ($status, $said) = exit_answer(@exit, 5);
    ok(($status // -1) == 1 && $said =~ /The daemon of \Q$mnt_dir\E was stopped/,
       'fuse_exit_term_blocked: the exit fails, naming the stopped daemon');
    my $killed = within(
                        5,
                        sub {
                            !grep { $_ == $daemons[0] } mount_daemons();
                        }
    );
    ok($killed, 'fuse_exit_term_blocked: the manager kills its stopped daemon');
    kill 'KILL', @daemons unless $killed;
    close $scan;
    unlink $scan_path;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_after_term: an exit the manager answers after a termination
# signal ends its daemons too.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the manager\'s descriptors are read from /proc', 5 unless -d "/proc/$afpfsd_pid/fd";

    mount_or_bail('fuse_exit_after_term: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $open  = sub { scalar(() = glob("/proc/$afpfsd_pid/fd/*")) };
    my $idle  = $open->();
    my $asker = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => sprintf('/tmp/afp_server-%d', $>))
      or BAIL_OUT("Cannot connect to the manager: $!");
    # The accept adds a descriptor; the manager then waits 2 s for the command.
    my $accepted = within(5, sub { $open->() > $idle });
    kill 'TERM', $afpfsd_pid;
    {
        # A manager that has given the client up must not end the suite.
        local $SIG{PIPE} = 'IGNORE';
        syswrite($asker, pack('C', $EXIT_BYTE));
    }
    my ($result, $len, $text) = (-1, 0, '');

    # The answer comes once the termination has stopped the daemons.
    if ($accepted && IO::Select->new($asker)->can_read(10) && (sysread($asker, my $header, 8) // 0) == 8) {
        ($result, $len) = unpack('C x3 L', $header);
        1 while length $text < $len
          && IO::Select->new($asker)->can_read(5)
          && sysread($asker, $text, $len - length $text, length $text);
    }

    my $answered = $result >= 0;
    close $asker;
    manager_ends('fuse_exit_after_term: the manager ends', 5);

  SKIP: {
        skip 'the manager gave the client up before its command came', 2 unless $answered;
        ok($result == 1 && $text =~ /The daemon of \Q$mnt_dir\E was stopped/,
           'fuse_exit_after_term: the exit fails, naming the daemon the termination stopped');
        ok(within(5, sub { !mount_daemons() }), 'fuse_exit_after_term: the answered exit ends its daemon');
    }

    kill 'KILL', mount_daemons();
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_manager_held: afpc waits for the manager's answer with no timer.
# -----------------------------------------------------------------------
{
    kill 'STOP', $afpfsd_pid;
    within(5, sub { stopped($afpfsd_pid) });
    my $asker = open(my $status, '-|', 'afpc', 'fs', 'status')
      or do { kill 'CONT', $afpfsd_pid; BAIL_OUT("Cannot run afpc fs status: $!") };
    my $ended = within(35, sub { waitpid($asker, WNOHANG) == $asker });
    ok(!$ended, 'fuse_manager_held: afpc still waits for the stopped manager 35 s on');
    kill 'CONT', $afpfsd_pid;
    $ended ||= within(10, sub { waitpid($asker, WNOHANG) == $asker });
    kill 'KILL', $asker unless $ended;
    my $text = do { local $/; <$status> };
    close $status;
    like($text, qr/^Manager daemon: /m, 'fuse_manager_held: the manager answers once it runs again');
}

# The share's directory on the server, which afpd serves on this host.
my $SHARE_DIR  = '/mnt/afpfs';
my $SHARE_SKIP = 'the share\'s directory is not on this host';

# Return the pid and release pipe of a child that locks the first $len bytes of
# the server's copy of $name, where afpd, which locks each write, refuses one.
sub lock_on_server {
    my ($name, $len) = @_;
    pipe(my $ready_r,   my $ready_w)   or BAIL_OUT("Cannot make a pipe: $!");
    pipe(my $release_r, my $release_w) or BAIL_OUT("Cannot make a pipe: $!");
    my $pid = fork() // BAIL_OUT("Cannot fork: $!");

    if ($pid == 0) {
        close $ready_r;
        close $release_w;
        sysopen(my $fh, "$SHARE_DIR/$name", O_RDWR) or POSIX::_exit(1);
        # struct flock of 64-bit Linux: type, whence, start, length, pid.
        my $lock = pack('s s x4 q q l x4', Fcntl::F_WRLCK(), Fcntl::SEEK_SET(), 0, $len, 0);
        fcntl($fh, Fcntl::F_SETLK(), $lock) or POSIX::_exit(2);
        syswrite($ready_w, 'x');
        sysread($release_r, my $byte, 1);
        POSIX::_exit(0);
    }

    close $ready_w;
    close $release_r;
    sysread($ready_r, my $ready, 1) == 1 or BAIL_OUT("The lock on $SHARE_DIR/$name was not taken");
    close $ready_r;
    return ($pid, $release_w);
}

# Release a lock_on_server() child.
sub unlock_on_server {
    my ($pid, $release) = @_;
    close $release;
    waitpid($pid, 0);
}

# Open $mnt_dir/$name and write a short run that afpd refuses under a lock;
# return the handle, whose fork failed, write(2)'s count and the lock.
sub refused_write {
    my ($name) = @_;
    my $path = "$mnt_dir/$name";
    sysopen(my $fh, $path, O_RDWR | O_CREAT | O_TRUNC) or BAIL_OUT("Cannot create $path: $!");
    my @lock = lock_on_server($name, 1 << 20);
    my $n    = syswrite($fh, 'x' x 100);
    return ($fh, $n, @lock);
}

# -----------------------------------------------------------------------
# fuse_lost: a write that returned before afpd refused it is a loss, for which
# the daemon, afpc fs unmount and afpc fs exit all end with status 1.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 10 unless -d $SHARE_DIR && -w $SHARE_DIR;
    mount_or_bail('fuse_lost: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my ($fh, $n, @lock) = refused_write('lost.bin');
    is($n, 100, 'fuse_lost: the write(2) returns its count');
    my $said = `afpc fs unmount $mnt_dir 2>&1`;
    is($? >> 8, 1, 'fuse_lost: afpc fs unmount exits 1');
    like( $said, qr/Volume \Q$mnt_dir\E unmounted; 1 open file\(s\) had written bytes the server did not acknowledge/,
          'fuse_lost: and says the volume unmounted with one file\'s bytes lost');
    ok(within(5, sub { !mount_daemons() }), 'fuse_lost: the daemon ends');
    close $fh;
    unlock_on_server(@lock);
    clear_mnt_dir();
    mount_or_bail('fuse_lost: the volume mounts again', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    ($fh, $n, @lock) = refused_write('lost.bin');
    my ($status, $text) = exit_answer(exit_in_background(), 20);
    is($status, 1, 'fuse_lost: afpc fs exit exits 1');
    like($text, qr/The daemon of \Q$mnt_dir\E exited with status 1/, 'fuse_lost: naming the daemon by its status 1');
    manager_ends('fuse_lost: the manager ends', 5);
    close $fh;
    unlock_on_server(@lock);
    unlink "$SHARE_DIR/lost.bin";
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_foreground_lost: a foreground mount stopped with a loss unmounts once,
# and afpc returns the daemon's status, 1.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 4 unless -d $SHARE_DIR && -w $SHARE_DIR && -r '/proc/self/mounts';
    my $said_at = tempdir(CLEANUP => 1) . '/said';
    my $afpc    = foreground_mount($mnt_dir, $said_at);
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_foreground_lost: a foreground mount runs');
    my ($fh, $n, @lock) = refused_write('lost.fg');
    kill 'INT', $afpc;
    ok(within(10, sub { waitpid($afpc, WNOHANG) == $afpc }) && $? >> 8 == 1,
       'fuse_foreground_lost: afpc ends with status 1');
    open(my $said_fh, '<', $said_at) or BAIL_OUT("Cannot read $said_at: $!");
    my $said = do { local $/; <$said_fh> };
    close $said_fh;
    my $unmounted = () = $said =~ /Volume \Q$mnt_dir\E unmounted/g;
    is($unmounted, 1, 'fuse_foreground_lost: having unmounted once');
    ok(!fuse_mounted(), 'fuse_foreground_lost: the mount is released');
    close $fh;
    unlock_on_server(@lock);
    unlink "$SHARE_DIR/lost.fg";

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc;
        waitpid($afpc, 0);
    }

    clear_mnt_dir();
}

# -----------------------------------------------------------------------
# fuse_rename_race: opens race renames over their name in a loop; each hidden
# file a rename leaves goes at its last close.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 5 unless -d $SHARE_DIR && -w $SHARE_DIR;
    mount_or_bail('fuse_rename_race: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $dir = "$mnt_dir/race";
    my $f   = "$dir/file";
    mkdir $dir               or BAIL_OUT("Cannot create $dir: $!");
    open(my $start, '>', $f) or BAIL_OUT("Cannot create $f: $!");
    print $start "start\n";
    close $start or BAIL_OUT("Cannot close $f: $!");
    my $pid = fork() // BAIL_OUT("Cannot fork: $!");

    if ($pid == 0) {
        for my $i (1 .. 300) {
            open(my $fh, '>', "$f.$i") or POSIX::_exit(2);
            print $fh "round $i\n";
            close $fh           or POSIX::_exit(2);
            rename("$f.$i", $f) or POSIX::_exit(3);
        }

        POSIX::_exit(0);
    }

    my ($opens, $failed, $short) = (0, 0, 0);

    while (waitpid($pid, WNOHANG) == 0) {
        if (open(my $fh, '<', $f)) {
            my $line = <$fh>;
            close $fh;
            $opens++;
            $short++ unless defined $line && $line =~ /\A(?:start|round \d+)\n\z/;
        } else {
            $failed++;
        }
    }

    is($?,     0, 'fuse_rename_race: every rename succeeds');
    is($short, 0, "fuse_rename_race: each of $opens opens reads a whole line");
    note("fuse_rename_race: $failed opens failed");
    my $hidden = sub {
        opendir(my $dh, "$SHARE_DIR/race") or return ();
        my @names = grep {/\A\.fuse_hidden/} readdir $dh;
        closedir $dh;
        return @names;
    };
    ok(within(3, sub { !$hidden->() }), 'fuse_rename_race: no hidden file is left on the server')
      or diag('left: ' . join(' ', $hidden->()));
    unlink $f;
    rmdir $dir;
    unmount_or_bail('fuse_rename_race: unmount succeeds');
}

# -----------------------------------------------------------------------
# fuse_inode_rules: an inode's number is its node ID, and a descriptor keeps
# its file across a rename over it, an unlink and a safe save.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 12 unless -d $SHARE_DIR && -w $SHARE_DIR;
    mount_or_bail('fuse_inode_rules: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $dir = "$mnt_dir/inodes";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    my $put = sub {
        my ($path, $text) = @_;
        open(my $fh, '>', $path) or BAIL_OUT("Cannot create $path: $!");
        print $fh $text;
        close $fh or BAIL_OUT("Cannot close $path: $!");
    };
    $put->("$dir/a", "a\n");
    my $ino = (stat "$dir/a")[1];
    rename("$dir/a", "$dir/b") or BAIL_OUT("Cannot rename $dir/a: $!");
    is((stat "$dir/b")[1], $ino, 'fuse_inode_rules: a rename to a free name keeps st_ino');
    $put->("$dir/f", "old\n");
    $put->("$dir/g", "new\n");
    sysopen(my $old, "$dir/f", O_RDONLY) or BAIL_OUT("Cannot open $dir/f: $!");
    rename("$dir/g", "$dir/f")           or BAIL_OUT("Cannot rename $dir/g: $!");
    sysread($old, my $was, 64);
    is($was, "old\n", 'fuse_inode_rules: a descriptor open across a rename over its file reads the old contents');
    close $old;
    sysopen(my $now, "$dir/f", O_RDONLY) or BAIL_OUT("Cannot open $dir/f: $!");
    sysread($now, my $is, 64);
    is($is, "new\n", 'fuse_inode_rules: the name reads the new contents');
    close $now;
    $put->("$dir/u", "keep\n");
    sysopen(my $un, "$dir/u", O_RDWR) or BAIL_OUT("Cannot open $dir/u: $!");
    unlink "$dir/u"                   or BAIL_OUT("Cannot unlink $dir/u: $!");
    sysread($un, my $kept, 64);
    is($kept, "keep\n", 'fuse_inode_rules: an unlinked open file reads through its descriptor');
    sysseek($un, 0, POSIX::SEEK_END);
    syswrite($un, "more\n");
    sysseek($un, 0, POSIX::SEEK_SET);
    sysread($un, my $all, 64);
    is($all,          "keep\nmore\n", 'fuse_inode_rules: and writes through it');
    is((stat $un)[3], 0,              'fuse_inode_rules: its fstat() shows no link');
    ok(!-e "$dir/u", 'fuse_inode_rules: the unlinked file is gone from its name');
    close $un;
    my $hidden = sub {
        opendir(my $dh, "$SHARE_DIR/inodes") or return ();
        my @names = grep {/\A\.fuse_hidden/} readdir $dh;
        closedir $dh;
        return @names;
    };
    ok(within(3, sub { !$hidden->() }), 'fuse_inode_rules: the unlinked file goes from the server at its close')
      or diag('left: ' . join(' ', $hidden->()));
    $put->("$dir/doc", "v1\n");
    sysopen(my $doc, "$dir/doc", O_RDONLY) or BAIL_OUT("Cannot open $dir/doc: $!");
    $put->("$dir/doc.tmp", "version two\n");
    rename("$dir/doc.tmp", "$dir/doc") or BAIL_OUT("Cannot rename $dir/doc.tmp: $!");
    is((stat "$dir/doc")[7], 12, "fuse_inode_rules: a safe save's stat shows the new contents' size");
    sysread($doc, my $first, 64);
    is($first, "v1\n", 'fuse_inode_rules: the descriptor of the old contents reads them');
    close $doc;
    unlink "$dir/b", "$dir/f", "$dir/doc";
    rmdir $dir;
    unmount_or_bail('fuse_inode_rules: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_unlink_race: an open that races an unlink of its file through the
# mount reads the whole file or meets no file, never anything else.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_unlink_race: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $dir = "$mnt_dir/unlinkrace";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");
    my ($read, $absent, $bad, $kept) = (0, 0, 0, 0);

    for my $i (1 .. 100) {
        my $p    = "$dir/f$i";
        my $want = "file $i of the race\n" x 200;
        open(my $o, '>', $p) or BAIL_OUT("Cannot create $p: $!");
        print $o $want;
        close $o           or BAIL_OUT("Cannot close $p: $!");
        pipe(my $r, my $w) or BAIL_OUT("Cannot make a pipe: $!");
        my $pid = fork() // BAIL_OUT("Cannot fork: $!");

        if ($pid == 0) {
            close $w;
            sysread($r, my $go, 1);

            if (open(my $h, '<', $p)) {
                local $/;
                my $got    = <$h>;
                my $closed = close $h;
                POSIX::_exit(defined $got && $got eq $want && $closed ? 0 : 2);
            }

            POSIX::_exit($!{ENOENT} ? 1 : 3);
        }

        close $r;
        syswrite($w, 'g');
        close $w;
        $kept++ unless unlink $p;
        waitpid($pid, 0);
        my $st = $? & 127 ? 128 + ($? & 127) : $? >> 8;
        $st == 0 ? $read++ : $st == 1 ? $absent++ : $bad++;
    }

    is($bad, 0, "fuse_unlink_race: $read opens read the whole file and $absent met no file, and none failed otherwise");
    is($kept, 0, 'fuse_unlink_race: every unlink beside an open succeeds');
    rmdir $dir;
    unmount_or_bail('fuse_unlink_race: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_safe_save_fstat: fstat(2) in a loop on a descriptor beside a loop of
# safe saves over its file through the same mount never fails.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_safe_save_fstat: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $f = "$mnt_dir/savefstat";
    open(my $o, '>', $f) or BAIL_OUT("Cannot create $f: $!");
    print $o "v0\n";
    close $o                     or BAIL_OUT("Cannot close $f: $!");
    sysopen(my $h, $f, O_RDONLY) or BAIL_OUT("Cannot open $f: $!");
    my $pid = fork() // BAIL_OUT("Cannot fork: $!");

    if ($pid == 0) {
        for my $i (1 .. 200) {
            open(my $t, '>', "$f.tmp") or POSIX::_exit(2);
            print $t "version $i\n";
            close $t             or POSIX::_exit(2);
            rename("$f.tmp", $f) or POSIX::_exit(3);
        }

        POSIX::_exit(0);
    }

    my ($stats, $failed) = (0, 0);

    while (waitpid($pid, WNOHANG) == 0) {
        stat($h) ? $stats++ : $failed++;
    }

    is($?,      0, 'fuse_safe_save_fstat: every safe save succeeds');
    is($failed, 0, "fuse_safe_save_fstat: each of $stats fstat()s succeeds");
    close $h;
    unlink $f;
    unmount_or_bail('fuse_safe_save_fstat: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_rename_over_another_folder: a rename over a cached file that another
# client replaced with a folder answers EISDIR and keeps both.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 7 unless -d $SHARE_DIR && -w $SHARE_DIR;
    mount_or_bail('fuse_rename_over_another_folder: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $dir = "$mnt_dir/overfolder";
    my $srv = "$SHARE_DIR/overfolder";
    mkdir $dir or BAIL_OUT("Cannot create $dir: $!");

    for my $name (qw(src dst)) {
        open(my $o, '>', "$dir/$name") or BAIL_OUT("Cannot create $dir/$name: $!");
        print $o "$name\n";
        close $o or BAIL_OUT("Cannot close $dir/$name: $!");
    }

    ok(-f "$dir/dst", 'fuse_rename_over_another_folder: the mount holds the destination as a file');
    unlink "$srv/dst" or BAIL_OUT("Cannot remove $srv/dst: $!");
    mkdir "$srv/dst", 0755 or BAIL_OUT("Cannot create $srv/dst: $!");
    ok(!rename("$dir/src", "$dir/dst") && $!{EISDIR},
       'fuse_rename_over_another_folder: the rename answers EISDIR');
    ok(-d "$srv/dst", 'fuse_rename_over_another_folder: the folder is kept');
    ok(-f "$srv/src", 'fuse_rename_over_another_folder: the source keeps its name');
    opendir(my $dh, $srv) or BAIL_OUT("Cannot list $srv: $!");
    my @hidden = grep {/\A\.fuse_hidden/} readdir $dh;
    closedir $dh;
    is(scalar @hidden, 0, 'fuse_rename_over_another_folder: no hidden file is left')
      or diag("left: @hidden");
    rmdir "$srv/dst";
    unlink "$dir/src";
    rmdir $dir;
    unmount_or_bail('fuse_rename_over_another_folder: the mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_flush: close(2) of a handle that never writes behind sends no FLUSH,
# and one that may does; a mount that writes nothing behind gets none.
# -----------------------------------------------------------------------
SKIP: {
    skip $DEBUG_LOG_SKIP,                         8 unless $AFP_FUSE_DEBUG_LOG;
    skip 'Linux honours FOPEN_NOFLUSH from 5.16', 8 unless $^O eq 'linux';
    # The log names the file's inode, its node ID, the same on each mount.
    my $ino;
    my $flushes = sub {
        my ($offset) = @_;
        return scalar(() = daemon_log_since($offset) =~ /\*\*\* flush ino=$ino\b/g);
    };
    mount_or_bail('fuse_flush: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    write_bytes("$mnt_dir/flush.txt", 4096);
    $ino = (stat "$mnt_dir/flush.txt")[1];
    my $offset = -s $AFP_FUSE_DEBUG_LOG;
    sysopen(my $fh, "$mnt_dir/flush.txt", O_RDONLY) or BAIL_OUT("Cannot open $mnt_dir/flush.txt: $!");
    close $fh;
    is($flushes->($offset), 0, 'fuse_flush: a read-only handle\'s close sends no FLUSH');
    $offset = -s $AFP_FUSE_DEBUG_LOG;
    sysopen($fh, "$mnt_dir/flush.txt", O_WRONLY) or BAIL_OUT("Cannot open $mnt_dir/flush.txt: $!");
    close $fh;
    is($flushes->($offset), 1, 'fuse_flush: a writer\'s close sends one');
    unmount_or_bail('fuse_flush: the mount unmounts');
    mount_or_bail(
                  'fuse_flush: an AFP 2.2 mount succeeds',
                  'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-f', '2.2', "$AFP_HOST:$AFP_VOL", $mnt_dir
    );
    is((stat "$mnt_dir/flush.txt")[1], $ino, 'fuse_flush: the file keeps its inode on the remount');
    $offset = -s $AFP_FUSE_DEBUG_LOG;
    sysopen($fh, "$mnt_dir/flush.txt", O_WRONLY) or BAIL_OUT("Cannot open $mnt_dir/flush.txt: $!");
    close $fh;
    is($flushes->($offset), 0, 'fuse_flush: an AFP 2.2 mount, which writes nothing behind, takes no FLUSH');
    unlink "$mnt_dir/flush.txt";
    unmount_or_bail('fuse_flush: the AFP 2.2 mount unmounts');
}

# Start a relay to afpd that marks the first FPOpenVol reply read-only and
# makes a resume open a new session; return its pid, port and liveness pipe.
sub start_relay {
    # An afp URL takes no port above 32767, where Linux's ephemeral ports start.
    my $listener = IO::Socket::IP->new(LocalHost => '127.0.0.1', LocalPort => 10548, Listen => 4, ReuseAddr => 1)
      or BAIL_OUT("Cannot listen for the relay: $!");
    pipe(my $alive_r, my $alive_w) or BAIL_OUT("Cannot make a pipe: $!");
    my $pid = fork() // BAIL_OUT("Cannot fork the relay: $!");

    if ($pid) {
        close $alive_r;
        return ($pid, $listener->sockport, $alive_w);
    }

    close $alive_w;
    # A child left by a bail-out holds no pipe that prove reads to its end.
    open(STDOUT, '>', '/dev/null');
    open(STDERR, '>', '/dev/null');
    local $SIG{PIPE} = 'IGNORE';
    my $ready = IO::Select->new($listener, $alive_r);
    my (%peer, %bytes, %asked);
    my $marked = 0;

    while (1) {
        for my $fh ($ready->can_read) {
            POSIX::_exit(0) if $fh == $alive_r;

            if ($fh == $listener) {
                my $client = $listener->accept;
                my $server = IO::Socket::IP->new(PeerHost => $AFP_HOST, PeerPort => 548) or POSIX::_exit(1);
                @peer{$client, $server}  = ($server, $client);
                @bytes{$client, $server} = ('', '');
                $ready->add($client, $server);
                next;
            }

            next unless $ready->exists($fh);
            my $to = $peer{$fh};

            if (!sysread($fh, $bytes{$fh}, 65536, length $bytes{$fh})) {
                $ready->remove($fh, $to);
                close $fh;
                close $to;
                next;
            }

            # A header: flags, command, request ID, offset, data length, reserved.
            while (length $bytes{$fh} >= 16) {
                my ($reply, $command, $id, $length) = unpack('C C n x4 N', $bytes{$fh});
                last if length $bytes{$fh} < 16 + $length;
                my $frame = substr($bytes{$fh}, 0, 16 + $length, '');
                my $afp   = !$reply && $command == 2 ? ord(substr($frame, 16, 1)) : 0;

                # A DSICommand's (2) FPOpenVol (24): its reply's attributes follow its bitmap.
                if ($afp == 24) {
                    $asked{$to}{$id} = 1;
                } elsif ($reply && delete $asked{$fh}{$id} && !$marked++) {
                    vec($frame, 19, 8) |= 1;
                } elsif ($afp == 65) {
                    # FPDisconnectOldSession's token length 0, which afpd refuses at once.
                    vec($frame, 5, 32) = 0;
                }

                print {$to} $frame;
            }
        }
    }
}

# -----------------------------------------------------------------------
# fuse_share_made_writable: a share read-only at the mount keeps the FLUSH
# callback: once a resume finds it writable, close(2) reports a refused write.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 4 unless -d $SHARE_DIR && -w $SHARE_DIR;
    my ($relay, $port, $relay_alive) = start_relay();
    my $url = sprintf(
                      'afp://%s:%s@127.0.0.1:%d/%s',
                      url_escape_component($AFP_USER),
                      url_escape_component($AFP_PASS),
                      $port, $AFP_VOL
    );
    mount_or_bail('fuse_share_made_writable: a mount through the relay succeeds', 'mount_afpfs', $url, $mnt_dir);
    ok(!sysopen(my $fh, "$mnt_dir/writable.bin", O_WRONLY | O_CREAT) && $!{EROFS},
       'fuse_share_made_writable: the share, marked read-only, refuses a write open');
    system('afpc', 'fs', 'suspend', $mnt_dir) == 0 or BAIL_OUT('fuse_share_made_writable: the suspend failed');
    system('afpc', 'fs', 'resume',  $mnt_dir) == 0 or BAIL_OUT('fuse_share_made_writable: the resume failed');
    my ($writer, undef, @lock) = refused_write('writable.bin');
    ok(!close($writer) && $!{EBUSY}, 'fuse_share_made_writable: close(2) reports the write afpd refused')
      or diag("close(2): $!");
    unlock_on_server(@lock);
    unlink "$SHARE_DIR/writable.bin";
    unmount_or_bail('fuse_share_made_writable: the mount unmounts');
    kill 'TERM', $relay;
    waitpid($relay, 0);
    close $relay_alive;
}

# -----------------------------------------------------------------------
# fuse_counts: readahead and writebehind take 0 (off) to 64 requests, prefetch 1
# to 128 quanta, each shown in the status; another count, or none, is refused.
# -----------------------------------------------------------------------
{
    mount_or_bail('fuse_counts: a mount without the options succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $quantum = server_quantum();
    my $status  = status_text();
    my $whole   = 'prefetch: files to ' . ($quantum >> 10) . ' KiB';
    like($status, qr/^\s+readahead: 32 requests$/m,   'fuse_counts: a mount without the options reads 32 ahead');
    like($status, qr/^\s+writebehind: 32 requests$/m, 'fuse_counts: and writes 32 behind');
    like($status, qr/^\s+\Q$whole\E$/m,               'fuse_counts: and reads whole a file of a quantum');
    unmount_or_bail('fuse_counts: the mount without the options unmounts');

    for my $option (
                    ['readahead',   0, 64,  sub {"readahead: $_[0] requests"}],
                    ['writebehind', 0, 64,  sub {"writebehind: $_[0] requests"}],
                    ['prefetch',    1, 128, sub { 'prefetch: files to ' . ($_[0] * $quantum >> 10) . ' KiB' }]
    ) {
        my ($name, $least, $most, $line) = @$option;
        my $over = $most + 1;

        for my $value (($least > 0 ? ('0') : ()), $over, 'x', '') {
            refused_mount("fuse_counts: mount_afpfs -o refuses $name=$value", 'mount_afpfs', '-o', "$name=$value",
                          $AFP_AUTH_URL);
        }

        refused_mount("fuse_counts: mount_afpfs -o refuses $name without a count", 'mount_afpfs', '-o', $name,
                      $AFP_AUTH_URL);
        refused_mount(
                      "fuse_counts: afpc fs mount refuses --$name $over",
                      'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, "--$name", $over, "$AFP_HOST:$AFP_VOL"
        );
        # Last, or the option would take the mount point for its count.
        my $countless = system('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, "$AFP_HOST:$AFP_VOL", $mnt_dir,
                               "--$name");
        is($countless, 2 << 8, "fuse_counts: afpc fs mount refuses --$name without a count");
        unmount_or_bail("fuse_counts: the mount --$name made unmounts") if $countless == 0;

        for my $count (1, 2, $most) {
            my $want = $line->($count);
            mount_or_bail(
                          "fuse_counts: a mount with $name=$count succeeds",
                          'mount_afpfs', '-o', "$name=$count", $AFP_AUTH_URL, $mnt_dir
            );
            like(status_text(), qr/^\s+\Q$want\E$/m, "fuse_counts: the status shows $name=$count");
            unmount_or_bail("fuse_counts: the mount with $name=$count unmounts");
        }

        my $want = $line->(3);
        mount_or_bail(
                      "fuse_counts: afpc fs mount takes --$name 3",
                      'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, "--$name", '3', "$AFP_HOST:$AFP_VOL",
                      $mnt_dir
        );
        like(status_text(), qr/^\s+\Q$want\E$/m, "fuse_counts: the status shows the $name afpc fs mount was given");
        unmount_or_bail("fuse_counts: the mount afpc made with --$name unmounts");
    }

    for my $off (
                 ['readahead',   qr/^\s+(?:readahead|prefetch): /m, 'writebehind: 32 requests'],
                 ['writebehind', qr/^\s+writebehind: /m,            'readahead: 32 requests']
    ) {
        my ($name, $lines, $other) = @$off;
        mount_or_bail("fuse_counts: a mount with $name=0 succeeds", 'mount_afpfs', '-o', "$name=0", $AFP_AUTH_URL,
                      $mnt_dir);
        $status = status_text();
        unlike($status, $lines, "fuse_counts: $name=0 turns it off");
        like($status, qr/^\s+\Q$other\E$/m, "fuse_counts: $name=0 leaves the other count at its default");
        unmount_or_bail("fuse_counts: the mount with $name=0 unmounts");
        mount_or_bail(
                      "fuse_counts: afpc fs mount takes --$name 0",
                      'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, "--$name", '0', "$AFP_HOST:$AFP_VOL",
                      $mnt_dir
        );
        unlike(status_text(), $lines, "fuse_counts: --$name 0 turns it off");
        unmount_or_bail("fuse_counts: the mount afpc made with --$name 0 unmounts");
    }

    my $bytes = 12 << 20;
    my $local = tempdir(CLEANUP => 1) . '/counts.bin';
    mount_or_bail(
                  'fuse_counts: a mount with the most of each succeeds',
                  'mount_afpfs', '-o', 'readahead=64,writebehind=64,prefetch=128', $AFP_AUTH_URL, $mnt_dir
    );
    $status = status_text();
    like($status, qr/^\s+readahead: 64 requests$/m,   'fuse_counts: the status shows the most reads');
    like($status, qr/^\s+writebehind: 64 requests$/m, 'fuse_counts: and the most writes');
    write_bytes($local,                $bytes);
    write_bytes("$mnt_dir/counts.bin", $bytes);
    ok(same_bytes($local, "$mnt_dir/counts.bin", $bytes),
       'fuse_counts: a file written and read at the most of each has its bytes');
    unlink "$mnt_dir/counts.bin", $local;
    unmount_or_bail('fuse_counts: the mount with the most of each unmounts');
    mount_or_bail(
                  'fuse_counts: a mount with both counts 0 succeeds',
                  'mount_afpfs', '-o', 'readahead=0,writebehind=0', $AFP_AUTH_URL, $mnt_dir
    );
    unlike(status_text(), qr/^\s+(?:readahead|writebehind|prefetch): /m, 'fuse_counts: and shows none of them');
    write_bytes($local,                $bytes);
    write_bytes("$mnt_dir/counts.bin", $bytes);
    ok(same_bytes($local, "$mnt_dir/counts.bin", $bytes),
       'fuse_counts: a file written and read with both off has its bytes');
    unlink "$mnt_dir/counts.bin", $local;
    unmount_or_bail('fuse_counts: the mount with both counts 0 unmounts');
    mount_or_bail(
                  'fuse_counts: a mount with readahead=2 alone succeeds',
                  'mount_afpfs', '-o', 'readahead=2', $AFP_AUTH_URL, $mnt_dir
    );
    like(status_text(), qr/^\s+writebehind: 32 requests$/m, 'fuse_counts: readahead leaves writebehind at its default');
    unmount_or_bail('fuse_counts: the mount with readahead=2 alone unmounts');
    mount_or_bail(
                  'fuse_counts: an AFP 2.2 mount succeeds',
                  'afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS, '-f', '2.2', "$AFP_HOST:$AFP_VOL", $mnt_dir
    );
    unlike(status_text(), qr/^\s+(?:readahead|writebehind|prefetch): /m,
           'fuse_counts: an AFP 2.2 mount, which uses none of them, shows none');
    unmount_or_bail('fuse_counts: the AFP 2.2 mount unmounts');
}

# -----------------------------------------------------------------------
# fuse_write_behind: writes that return before the server has them read back
# whole, show their length at once, and keep their order through two handles.
# -----------------------------------------------------------------------
mount_or_bail('fuse_write_behind: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

{
    my $local   = tempdir(CLEANUP => 1);
    my $source  = "$local/behind.src";
    my $file    = "$mnt_dir/behind.bin";
    my $held    = "$mnt_dir/behind.txt";
    my $ordered = "$mnt_dir/behind.order";
    write_bytes($source, 2 << 20);
    is(system('dd', "if=$source", "of=$file", 'bs=32k', 'status=none'), 0,
       'fuse_write_behind: dd writes the file in writes of 32 KiB');
    like( status_text(), qr/^\s+write-behind entries: \d+ taken, [1-9]\d* made$/m,
          'fuse_write_behind: which leave behind');
    is(system('cmp', '-s', $source, $file), 0, 'fuse_write_behind: the file reads back whole');
    sysopen(my $writer, $held, O_WRONLY | O_CREAT | O_TRUNC) or BAIL_OUT("Cannot create $held: $!");
    syswrite($writer, 'x' x 100) == 100                      or BAIL_OUT("Cannot write to $held: $!");
    is(-s $held, 100, 'fuse_write_behind: the file shows the length its writer reached');
    open(my $reader, '<', $held) or BAIL_OUT("Cannot open $held: $!");
    my $read = do { local $/; <$reader> };
    close $reader;
    is($read, 'x' x 100, 'fuse_write_behind: another descriptor reads what the writer wrote');
    ok(close($writer), 'fuse_write_behind: the writer closes');

    sysopen(my $first, $ordered, O_WRONLY | O_CREAT | O_TRUNC)  or BAIL_OUT("Cannot create $ordered: $!");
    syswrite($first, "a\n") == 2                                or BAIL_OUT("Cannot write to $ordered: $!");
    sysopen(my $second, $ordered, O_WRONLY | Fcntl::O_APPEND()) or BAIL_OUT("Cannot open $ordered: $!");
    syswrite($second, "b\n") == 2                               or BAIL_OUT("Cannot append to $ordered: $!");
    close $second;
    close $first;
    sysopen(my $check, $ordered, O_RDONLY | $O_DIRECT) or BAIL_OUT("Cannot read $ordered: $!");
    my $content = '';
    sysread($check, $content, 64);
    close $check;
    is($content, "a\nb\n", 'fuse_write_behind: an append lands after the bytes another descriptor wrote');
    sysopen($first, $ordered, O_WRONLY | O_TRUNC)  or BAIL_OUT("Cannot open $ordered: $!");
    syswrite($first, 'hello') == 5                 or BAIL_OUT("Cannot write to $ordered: $!");
    sysopen($second, $ordered, O_WRONLY | O_TRUNC) or BAIL_OUT("Cannot open $ordered: $!");
    close $second;
    is(-s $ordered, 0, 'fuse_write_behind: an open that truncates leaves none of another descriptor\'s bytes');
    close $first;

    unlink $file, $held, $ordered;
}

unmount_or_bail('fuse_write_behind: unmount succeeds');

# -----------------------------------------------------------------------
# fuse_held: every write that returned is at the server after a suspend, an
# unmount and an exit that come while a process still writes the file.
# -----------------------------------------------------------------------
{
    my $second_dir = "$mnt_dir.other";
    my $piece      = 1 << 18;
    my $cap        = 768 << 20;
    mkdir $second_dir unless -d $second_dir;
    mount_or_bail('fuse_held: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);

    # A process writes pieces of 256 KiB until one fails, up to the cap; the
    # sub returned waits for it and gives the bytes its writes returned for.
    my $writer_of = sub {
        my ($path) = @_;
        pipe(my $told_r, my $told_w) or BAIL_OUT("Cannot make a pipe: $!");
        my $pid = fork();
        BAIL_OUT("Cannot fork: $!") unless defined $pid;

        if ($pid == 0) {
            close $told_r;
            my $done = 0;

            if (sysopen(my $fh, $path, O_WRONLY | O_CREAT | O_TRUNC)) {
                while ($done < $cap) {
                    my $n = syswrite($fh, pack('N*', $done >> 2 .. ($done + $piece >> 2) - 1));
                    last unless defined $n;
                    $done += $n;
                    last if $n != $piece;
                }
            }

            syswrite($told_w, "$done\n");
            POSIX::_exit(0);
        }

        close $told_w;
        return sub {
            my $line = <$told_r> // '';
            waitpid($pid, 0);
            chomp $line;
            diag("the writer of $path ended with status $? and told nothing") if $line eq '';
            return $line eq '' ? 0 : $line;
        };
    };

    # Whether a file holds the pattern in the megabyte before an offset.
    my $has_tail = sub {
        my ($path, $end) = @_;
        my $start = $end > 1 << 20 ? $end - (1 << 20) : 0;
        sysopen(my $fh, $path, O_RDONLY) or return 0;
        sysseek($fh, $start, 0);
        my $text = '';
        1 while length $text < $end - $start && sysread($fh, $text, $end - $start - length $text, length $text);
        close $fh;
        return $text eq pack('N*', $start >> 2 .. ($end >> 2) - 1);
    };

    my $written = $writer_of->("$mnt_dir/held.bin");
    ok(within(5, sub { (-s "$mnt_dir/held.bin" // 0) > $piece }), 'fuse_held: a process writes a file');
    like( status_text(), qr/^\s+write-behind entries: \d+ taken, [1-9]\d* made$/m,
          'fuse_held: whose writes leave behind');
    is(system('afpc', 'fs', 'suspend', $mnt_dir), 0, 'fuse_held: a suspend succeeds under the writes');
    my $returned = $written->();
    ok($returned > $piece && $returned < $cap, "fuse_held: the writes returned for $returned bytes before one failed");
    mount_or_bail('fuse_held: the volume mounts a second time', 'mount_afpfs', $AFP_AUTH_URL, $second_dir);
    cmp_ok(-s "$second_dir/held.bin", '>=', $returned,
           'fuse_held: the server has every byte written before the session went to sleep');
    ok($has_tail->("$second_dir/held.bin", $returned), 'fuse_held: the last of them as they were written');
    is(system('afpc', 'fs', 'unmount', $second_dir), 0, 'fuse_held: the second mount unmounts');
    rmdir $second_dir;
    is(system('afpc', 'fs', 'resume', $mnt_dir), 0, 'fuse_held: a resume succeeds');
    $written = $writer_of->("$mnt_dir/held.more");
    ok(within(5, sub { (-s "$mnt_dir/held.more" // 0) > $piece }), 'fuse_held: a process writes a second file');
    is(system('afpc', 'fs', 'unmount', $mnt_dir), 0, 'fuse_held: an unmount under the writes succeeds');
    $returned = $written->();
    ok($returned > $piece && $returned < $cap, "fuse_held: the writes returned for $returned bytes before one failed");
    mount_or_bail('fuse_held: the volume mounts again', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    cmp_ok(-s "$mnt_dir/held.more", '>=', $returned, 'fuse_held: the server has every byte written before the unmount');
    ok($has_tail->("$mnt_dir/held.more", $returned), 'fuse_held: the last of them as they were written');
    # The share has room for the third file.
    unlink "$mnt_dir/held.bin", "$mnt_dir/held.more";
    $written = $writer_of->("$mnt_dir/held.exit");
    ok(within(5, sub { (-s "$mnt_dir/held.exit" // 0) > $piece }), 'fuse_held: a process writes a third file');
    my ($status) = exit_answer(exit_in_background(), 60);
    is($status, 0, 'fuse_held: an exit under the writes succeeds');
    manager_ends('fuse_held: the manager ends', 20, mount_daemons());
    # A daemon that outlived its manager would hold the writer.
    kill 'KILL', mount_daemons();
    $returned = $written->();
    ok($returned > $piece && $returned < $cap, "fuse_held: the writes returned for $returned bytes before one failed");

  SKIP: {
        skip 'the mount table is read from /proc/self/mounts', 1 unless -r '/proc/self/mounts';
        ok(within(5, sub { !fuse_mounted() }), 'fuse_held: the exit releases the mount');
    }

    clear_mnt_dir();
    start_afpfsd_manager();
    mount_or_bail('fuse_held: the volume mounts after the exit', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    cmp_ok(-s "$mnt_dir/held.exit", '>=', $returned, 'fuse_held: the server has every byte written before the exit');
    ok($has_tail->("$mnt_dir/held.exit", $returned), 'fuse_held: the last of them as they were written');
    unlink "$mnt_dir/held.exit";
    unmount_or_bail('fuse_held: unmount succeeds');
}

# -----------------------------------------------------------------------
# fuse_exit_direct: the manager ends at an exit, and so does a daemon that
# serves the manager's socket itself.
# -----------------------------------------------------------------------
{
    my $socket = sprintf('/tmp/afp_server-%d', $>);
    my ($status) = exit_answer(exit_in_background(), 20);
    is($status, 0, 'fuse_exit_direct: the manager takes an exit');
    manager_ends('fuse_exit_direct: and ends', 20);
    my $pid = fork();
    BAIL_OUT("Cannot fork afpfsd: $!") unless defined $pid;

    if ($pid == 0) {
        setsid()                                 or die "setsid: $!";
        open(STDOUT, '>', File::Spec->devnull()) or die "stdout: $!";
        open(STDERR, '>&', \*STDOUT)             or die "stderr: $!";
        exec('afpfsd', '--foreground')           or die "exec afpfsd: $!";
    }

    ok(within(5, sub { -S $socket }), 'fuse_exit_direct: a daemon without a manager listens on its socket');
    ($status) = exit_answer(exit_in_background(), 20);
    is($status, 0, 'fuse_exit_direct: afpc fs exit succeeds');
    my $ended = within(10, sub { waitpid($pid, WNOHANG) == $pid });
    ok($ended, 'fuse_exit_direct: and the daemon ends');

    if (!$ended) {
        kill 'KILL', $pid;
        waitpid($pid, 0);
    }

    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_read_ahead: a file read in order comes a quantum a request, and its first
# 256 KiB in six quanta at most; a reader back later reads another's change.
# -----------------------------------------------------------------------
{
    my $local  = tempdir(CLEANUP => 1);
    my $source = "$local/ahead.src";
    my $other  = "$mnt_dir.other";
    my $file   = "$mnt_dir/ahead.bin";
    mount_or_bail('fuse_read_ahead: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $quantum = server_quantum();
    write_bytes($source, 8 << 20);
    is(system('cp', $source, $file), 0, 'fuse_read_ahead: a file of 8 MiB is written');
    # A new mount has none of the file's pages.
    unmount_or_bail('fuse_read_ahead: unmount succeeds');
    mount_or_bail('fuse_read_ahead: the volume mounts again', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $before = request_counts();
    is(system('cmp', '-s', $source, $file), 0, 'fuse_read_ahead: the file reads back whole');
    received_after_release($before);
    my $reads = request_delta($before, request_counts(), 'afpReadExt');
    # The kernel's reads of 128 KiB are 64 requests without the window, and
    # one per quantum with it, after the few a program's first small reads take.
    cmp_ok($reads, '<=', (8 << 20) / $quantum + 4, "fuse_read_ahead: 8 MiB read in order are $reads requests");
    unmount_or_bail('fuse_read_ahead: unmount succeeds');
    mount_or_bail('fuse_read_ahead: the volume mounts once more', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my ($rx_before) = status_text() =~ /transfer: (\d+)\(rx\)/;
    $before = request_counts();
    is(system('dd', "if=$file", 'of=/dev/null', 'bs=4k', 'count=2', 'status=none'), 0,
       'fuse_read_ahead: a program reads the first 8 KiB of the file');
    my $rx_after = received_after_release($before);
    cmp_ok($rx_after - $rx_before, '<', $quantum, 'fuse_read_ahead: which is sent less than a quantum');
    unmount_or_bail('fuse_read_ahead: unmount succeeds');
    mount_or_bail('fuse_read_ahead: the volume mounts for a short read', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    ($rx_before) = status_text() =~ /transfer: (\d+)\(rx\)/;
    $before = request_counts();
    is(system('dd', "if=$file", 'of=/dev/null', 'bs=64k', 'count=4', 'status=none'), 0,
       'fuse_read_ahead: a program reads the first 256 KiB of the file');
    $rx_after = received_after_release($before);
    cmp_ok($rx_after - $rx_before, '<', 13 * $quantum / 2, 'fuse_read_ahead: which is sent no more than six quanta');
    unmount_or_bail('fuse_read_ahead: unmount succeeds');

    # AFP dates count seconds: the second mount's rewrite, a byte longer, tells
    # the change by its length.
    mount_or_bail('fuse_read_ahead: the volume mounts for a reader', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    mkdir $other unless -d $other;
    sysopen(my $reader, $file, O_RDONLY) or BAIL_OUT("Cannot open $file: $!");
    my $piece;

    for (1 .. 16) {
        sysread($reader, $piece, 131072) == 131072 or BAIL_OUT("Cannot read $file: $!");
    }

    mount_or_bail('fuse_read_ahead: the volume mounts a second time', 'mount_afpfs', $AFP_AUTH_URL, $other);
    sysopen(my $writer, "$other/ahead.bin", O_WRONLY) or BAIL_OUT("Cannot open $other/ahead.bin: $!");

    for (1 .. 8) {
        syswrite($writer, "\xab" x (1 << 20)) == 1 << 20 or BAIL_OUT("Cannot write to $other/ahead.bin: $!");
    }

    syswrite($writer, "\xab") == 1 or BAIL_OUT("Cannot write to $other/ahead.bin: $!");
    close $writer;
    is(system('afpc', 'fs', 'unmount', $other), 0, 'fuse_read_ahead: the second mount unmounts');
    rmdir $other;
    # An open asks date and length; the new length closes the reader's window.
    sysopen(my $opener, $file, O_RDONLY) or BAIL_OUT("Cannot open $file: $!");
    close $opener;
    my $read_on = '';

    for (1 .. 32) {
        sysread($reader, $piece, 131072) == 131072 or BAIL_OUT("Cannot read $file: $!");
        $read_on .= $piece;
    }

    close $reader;
    # The kernel had read a little past the reader before the rewrite.
    ok(substr($read_on, 1 << 19) eq "\xab" x ((4 << 20) - (1 << 19)),
       'fuse_read_ahead: the reader reads what another client wrote');
    unlink $file;
    unmount_or_bail('fuse_read_ahead: unmount succeeds');
}

# Read $path whole, the bytes dropped.
sub read_through {
    my ($path) = @_;
    my ($piece, $n);
    sysopen(my $fh, $path, O_RDONLY) or BAIL_OUT("Cannot open $path: $!");
    while ($n = sysread($fh, $piece, 1 << 20)) { }
    defined $n or BAIL_OUT("Cannot read $path: $!");
    close $fh;
}

# Read $len bytes from a handle, the bytes dropped.
sub read_on {
    my ($fh, $len) = @_;
    my $done = 0;
    my $piece;

    while ($done < $len) {
        my $n = sysread($fh, $piece, $len - $done);
        BAIL_OUT("Cannot read: $!") unless $n;
        $done += $n;
    }
}

# Write $len bytes of 'Z', which write_bytes() puts at none of these offsets,
# into $path from $at, opened with O_CREAT and $flags.
sub fill_at {
    my ($path, $at, $len, $flags) = @_;
    my ($run, $done) = ('Z' x (1 << 20), 0);
    sysopen(my $fh, $path, O_WRONLY | O_CREAT | ($flags // 0)) or BAIL_OUT("Cannot open $path: $!");
    sysseek($fh, $at, 0)                                       or BAIL_OUT("Cannot seek in $path: $!");

    while ($done < $len) {
        my $piece = $len - $done < 1 << 20 ? $len - $done : 1 << 20;
        (syswrite($fh, $run, $piece) // -1) == $piece or BAIL_OUT("Cannot write to $path: $!");
        $done += $piece;
    }

    close $fh or BAIL_OUT("Cannot close $path: $!");
}

# Change a fuse_kept_fresh case's file: on the server rename a file over it or
# truncate it, else write over it through the mount or on the server's disk.
sub change_case {
    my ($case, $name) = @_;
    my $server = "$SHARE_DIR/$name";
    my $mount  = "$mnt_dir/$name";

    if ($case eq 'renameover') {
        rename("$server.new", $server) or BAIL_OUT("Cannot rename over $name: $!");
    } elsif ($case eq 'truncate') {
        truncate($server, 1 << 19) or BAIL_OUT("Cannot truncate $name: $!");
    } elsif ($case eq 'otrunc') {
        fill_at($mount, 0, 1 << 20, O_TRUNC);
    } elsif ($case =~ /^ownwrite/) {
        fill_at($mount, 0, 1 << 20);
    } else {
        fill_at($server, 0, 1 << 20);
        sleep 2 if $case eq 'after2s';
    }
}

# Wait until just after the clock's next whole second.
sub at_a_second_start {
    my $now = Time::HiRes::time();
    Time::HiRes::sleep(1 - ($now - int($now)) + 0.01);
}

# Test whether the mount reads $name as the server's disk holds it.
sub same_as_server {
    my ($name) = @_;
    return system('cmp', '-s', "$SHARE_DIR/$name", "$mnt_dir/$name") == 0;
}

# Read $path whole by $n readers at once; return how many failed.
sub readers_at_once {
    my ($path, $n) = @_;
    my @pids;
    my $failed = 0;

    for (1 .. $n) {
        my $pid = fork() // BAIL_OUT("Cannot fork: $!");

        if ($pid == 0) {
            my ($piece, $got);
            sysopen(my $fh, $path, O_RDONLY) or POSIX::_exit(1);
            while ($got = sysread($fh, $piece, 1 << 20)) { }
            POSIX::_exit(defined $got ? 0 : 1);
        }

        push @pids, $pid;
    }

    for my $pid (@pids) {
        waitpid($pid, 0);
        $failed++ if $? != 0;
    }

    return $failed;
}

# -----------------------------------------------------------------------
# fuse_kept_fresh: the pages a file keeps across opens never serve bytes the
# server has changed, whichever way the file changes after the mount read it.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 13 unless -d $SHARE_DIR && -w $SHARE_DIR;
    mount_or_bail('fuse_kept_fresh: authenticated mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @old = qw(old ownwrite_old renameover truncate otrunc);
    write_bytes("$SHARE_DIR/kept_$_", 1 << 20) for @old;
    fill_at("$SHARE_DIR/kept_renameover.new", 0, 1 << 20);
    sleep 3;

    for my $case (@old, qw(now after2s ownwrite)) {
        my $name = "kept_$case";
        # now and after2s change the file within its write's second
        at_a_second_start() if $case eq 'now' || $case eq 'after2s';
        write_bytes("$SHARE_DIR/$name", 1 << 20) unless -e "$SHARE_DIR/$name";
        read_through("$mnt_dir/$name") for 1 .. 2;
        settled_counts();
        change_case($case, $name);
        # A write through the mount reaches the server at its release.
        settled_counts();
        ok(same_as_server($name), "fuse_kept_fresh: $case reads the server's bytes");
        unlink "$SHARE_DIR/$name";
    }

    for my $case (qw(overlap_same stale_overlap overlap)) {
        my $name = "kept_$case";
        my $path = "$mnt_dir/$name";
        write_bytes("$SHARE_DIR/$name", 16 << 20);

        if ($case ne 'overlap_same') {
            sleep 3;
        }

        if ($case eq 'stale_overlap') {
            read_through($path);
            settled_counts();
            write_bytes("$SHARE_DIR/$name", 17 << 20);
        }

        # A's open, with the date put back, models a change in its date's
        # second only while it is unsettled: the date starts a second.
        if ($case ne 'overlap') {
            at_a_second_start();
            my $now = time();
            utime($now, $now, "$SHARE_DIR/$name") or BAIL_OUT("Cannot date $name: $!");
        }

        my $date = (stat "$SHARE_DIR/$name")[9];
        sysopen(my $reader_a, $path, O_RDONLY) or BAIL_OUT("Cannot open $path: $!");
        read_on($reader_a, 2 << 20);

        if ($case eq 'stale_overlap') {
            fill_at("$SHARE_DIR/$name", 2 << 20, 15 << 20);
        } else {
            fill_at("$SHARE_DIR/$name", 0, 16 << 20);
        }

        utime($date, $date, "$SHARE_DIR/$name") or BAIL_OUT("Cannot date $name: $!") if $case ne 'overlap';
        sleep 3;
        sysopen(my $reader_c, $path, O_RDONLY) or BAIL_OUT("Cannot open $path: $!");

        # A reader that reads straight on closes its own window; one that
        # skips forward reads into it.
        if ($case ne 'overlap') {
            sysseek($reader_a, 6 << 20, 0) or BAIL_OUT("Cannot seek in $path: $!");
        }

        read_on($reader_a, $case eq 'overlap' ? 2 << 20 : 4 << 20);
        close $reader_a;
        settled_counts();
        close $reader_c;
        settled_counts();
        ok(same_as_server($name), "fuse_kept_fresh: $case reads the server's bytes");
        unlink "$SHARE_DIR/$name";
    }

    unmount_or_bail('fuse_kept_fresh: unmount succeeds');
}

# -----------------------------------------------------------------------
# fuse_kept_rereads: a file read again unchanged comes from the kernel's pages
# with no FPReadExt, and with keepcache=0 sends what its first read sent.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 17 unless -d $SHARE_DIR && -w $SHARE_DIR;
    my @names  = map {"kept_reread_$_"} 1 .. 3;
    my @paths  = map {"$mnt_dir/$_"} @names;
    my @afpc   = ('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS);
    my $volume = "$AFP_HOST:$AFP_VOL";
    write_bytes("$SHARE_DIR/$_", 2 << 20) for @names;
    sleep 3;

    # Each mount: its name, whether it keeps pages, whether it reads back to
    # back and eight at once too, its command
    for my $leg (
                 ['at the defaults',            1, 1, 'mount_afpfs', $AFP_AUTH_URL],
                 ['at readahead=0',             1, 0, 'mount_afpfs', '-o', 'readahead=0',             $AFP_AUTH_URL],
                 ['at readahead=0,keepcache=0', 0, 0, 'mount_afpfs', '-o', 'readahead=0,keepcache=0', $AFP_AUTH_URL],
                 ['by afpc at the defaults',    1, 0, @afpc,         $volume],
                 ['by afpc at --keepcache 0',   0, 0, @afpc,         '--keepcache', '0', $volume]
    ) {
        my ($at, $keeps, $more, @mount) = @$leg;
        mount_or_bail("fuse_kept_rereads: a mount $at succeeds", @mount, $mnt_dir);
        my $before = settled_counts();
        read_through($paths[0]);
        my $after = settled_counts();
        my $first = request_delta($before, $after, 'afpReadExt');
        read_through($paths[0]);
        $before = $after;
        $after  = settled_counts();
        my $again = request_delta($before, $after, 'afpReadExt');

        if ($keeps) {
            is($again, 0, "fuse_kept_rereads: $at a re-read sends no FPReadExt");
        } else {
            is($again, $first, "fuse_kept_rereads: $at a re-read sends the first read's $first FPReadExt");
        }

        if ($more) {
            read_through($paths[1]) for 1 .. 2;
            $before = $after;
            $after  = settled_counts();
            is(request_delta($before, $after, 'afpReadExt'),
               $first, 'fuse_kept_rereads: two reads back to back send what one read sends');
            readers_at_once($paths[2], 8) == 0 or BAIL_OUT("A reader of $paths[2] failed");
            $before = settled_counts();
            readers_at_once($paths[2], 8) == 0 or BAIL_OUT("A reader of $paths[2] failed");
            is(request_delta($before, settled_counts(), 'afpReadExt'),
               0, 'fuse_kept_rereads: eight readers after eight send no FPReadExt');
        }

        unmount_or_bail("fuse_kept_rereads: the mount $at unmounts");
    }

    unlink "$SHARE_DIR/$_" for @names;
}

# Return whether the last mount writes past the page cache, from the "fuse
# init" line logged after byte $offset, or undef; the stat waits out the init.
sub fuse_init_directwrite {
    my ($offset) = @_;
    stat $mnt_dir;
    my ($direct) = daemon_log_since($offset) =~ /\*\*\* fuse init .* directwrite=(\d)/;
    return $direct;
}

# -----------------------------------------------------------------------
# fuse_direct_writes: files written through write-only handles hold the bytes
# written, on the mount and in the server's share: new ones by cp, an
# overwrite that starts and ends inside a page, and an append. A reader that
# holds the file open and its pages cached reads the overwrite, while the
# writer still has the file open and after. The same with directwrite=0, by
# both mount commands.
# -----------------------------------------------------------------------
SKIP: {
    skip $SHARE_SKIP, 41 unless -d $SHARE_DIR && -w $SHARE_DIR;
    refused_mount("fuse_direct_writes: mount_afpfs -o refuses $_", 'mount_afpfs', '-o', $_, $AFP_AUTH_URL)
      for 'directwrite=2', 'directwrite';
    my $dir      = tempdir(CLEANUP => 1);
    my $volume   = "$AFP_HOST:$AFP_VOL";
    my @afpc     = ('afpc', 'fs', 'mount', '-u', $AFP_USER, '-p', $AFP_PASS);
    my ($kernel) = $^O eq 'linux' ? (POSIX::uname())[2] =~ /^(\d+\.\d+)/ : ();
    my ($major, $minor) = split /\./, $kernel // '0.0';
    my $holds = $major > 6 || ($major == 6 && $minor >= 19) ? 1 : 0;
    my @sizes = (1, 4095, 4097, (1 << 20) - 1, (3 << 20) + (1 << 19));
    write_bytes("$dir/$_", $_) for @sizes;

    for my $leg (
                 ['by default',               $holds, 'mount_afpfs', $AFP_AUTH_URL],
                 ['at directwrite=0',         0,      'mount_afpfs', '-o', 'directwrite=0', $AFP_AUTH_URL],
                 ['by afpc -O directwrite=0', 0,      @afpc,         '-O', 'directwrite=0', $volume]
    ) {
        my ($at, $direct, @mount) = @$leg;
        my $offset = $AFP_FUSE_DEBUG_LOG ? -s $AFP_FUSE_DEBUG_LOG : 0;
        mount_or_bail("fuse_direct_writes: a mount $at succeeds", @mount, $mnt_dir);

      SKIP: {
            skip $DEBUG_LOG_SKIP,             1 unless $AFP_FUSE_DEBUG_LOG;
            skip 'the gate is read on Linux', 1 unless $^O eq 'linux';
            is(fuse_init_directwrite($offset), $direct, "fuse_direct_writes: $at the mount says directwrite=$direct");
        }

        for my $size (@sizes) {
            my $name = "direct.$size";
            system('cp', "$dir/$size", "$mnt_dir/$name") == 0 or BAIL_OUT("cp to $name failed");
            ok(
                  same_bytes("$dir/$size", "$mnt_dir/$name", $size)
               && same_bytes("$dir/$size", "$SHARE_DIR/$name", $size)
               && -s "$SHARE_DIR/$name" == $size,
               "fuse_direct_writes: $at cp writes a file of $size bytes"
            );
        }

        # 100,000 bytes over a file of 3.5 MiB, from inside a page to inside one
        my $path = "$mnt_dir/direct.$sizes[-1]";
        my $new  = 'x' x 100_000;
        my ($start, $got) = (1_044_477, '');
        sysopen(my $writer, $path, O_WRONLY) or BAIL_OUT("Cannot open $path to write: $!");
        sysopen(my $reader, $path, O_RDONLY) or BAIL_OUT("Cannot open $path to read: $!");
        sysread($reader, $got, 2 << 20) for 1 .. 2;
        sysseek($writer, $start, 0);
        is(syswrite($writer, $new), length $new, "fuse_direct_writes: $at an overwrite writes its bytes");
        sysseek($reader, $start, 0);
        sysread($reader, $got, length $new);
        ok($got eq $new, "fuse_direct_writes: $at a reader with the pages cached reads them before the writer closes");
        close $writer or BAIL_OUT("Cannot close $path: $!");
        sysseek($reader, $start - 1, 0);
        sysread($reader, $got, 2 + length $new);
        close $reader;
        sysopen(my $before, "$dir/$sizes[-1]", O_RDONLY) or BAIL_OUT("Cannot open $dir/$sizes[-1]: $!");
        sysseek($before, $start - 1, 0);
        sysread($before, my $want, 2 + length $new);
        close $before;
        substr($want, 1, length $new) = $new;
        ok($got eq $want, "fuse_direct_writes: $at and after, with the bytes on either side as they were");
        ok(same_bytes($path, "$SHARE_DIR/direct.$sizes[-1]", $sizes[-1]),
           "fuse_direct_writes: $at the share's file is the mount's");

        $path = "$mnt_dir/direct.4097";
        system("cat $dir/4095 >> $path") == 0 or BAIL_OUT("An append to $path failed");
        ok(
              -s "$SHARE_DIR/direct.4097" == 8192
           && same_bytes("$dir/4095", $path,                    4095, 0, 4097)
           && same_bytes("$dir/4095", "$SHARE_DIR/direct.4097", 4095, 0, 4097),
           "fuse_direct_writes: $at an append lands at the end"
        );
        unlink "$mnt_dir/direct.$_" for @sizes;
        unmount_or_bail("fuse_direct_writes: the mount $at unmounts");
    }
}

# -----------------------------------------------------------------------
# fuse_exit_refused, fuse_exit_no_socket: at the 2 s limit the exit kills the
# manager's daemon whose socket refuses or is gone, naming it by its signal.
# -----------------------------------------------------------------------
for my $case (['fuse_exit_refused', 1], ['fuse_exit_no_socket', 0]) {
  SKIP: {
        my ($name, $deaf_socket) = @$case;
        skip 'the mount table is read from /proc/self/mounts', 5 unless -r '/proc/self/mounts';
        mount_or_bail("$name: a mount succeeds", 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
        # The daemon listens on under a name the manager does not look for.
        my $path  = mount_socket($mnt_dir);
        my $aside = sprintf('/tmp/afp_aside-%d', $$);
        rename($path, $aside) or BAIL_OUT("Cannot rename $path: $!");
        my $deaf = $deaf_socket ? IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $path) : undef;
        BAIL_OUT("Cannot bind $path: $!") if $deaf_socket && !$deaf;
        my ($status, $said) = exit_answer(exit_in_background(), 20);
        is($status, 1, "$name: afpc fs exit fails");
        like($said, qr/The daemon of \Q$mnt_dir\E ended with signal 9/, "$name: naming the daemon by its signal");
        manager_ends("$name: the manager ends", 5);
        close $deaf if $deaf;
        unlink $path, $aside;
        clear_mnt_dir();
        start_afpfsd_manager();
    }
}

# -----------------------------------------------------------------------
# fuse_exit_killed: a daemon a signal ends while the exit waits for it is
# named by its signal.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 6 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_exit_killed: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my @daemons = mount_daemons();
    my $path    = mount_socket($mnt_dir);
    my $aside   = sprintf('/tmp/afp_aside-%d', $$);
    rename($path, $aside) or BAIL_OUT("Cannot rename $path: $!");
    my $listener = IO::Socket::UNIX->new(Type => SOCK_STREAM, Local => $path, Listen => 5)
      or BAIL_OUT("Cannot listen on $path: $!");
    my @exit = exit_in_background();
    ok(IO::Select->new($listener)->can_read(5), 'fuse_exit_killed: the exit tells the daemon');
    kill 'KILL', @daemons;
    my ($status, $said) = exit_answer(@exit, 10);
    is($status, 1, 'fuse_exit_killed: afpc fs exit fails');
    like( $said, qr/The daemon of \Q$mnt_dir\E ended with signal 9/,
          'fuse_exit_killed: naming the daemon by its signal');
    manager_ends('fuse_exit_killed: the manager ends', 5);
    close $listener;
    unlink $path, $aside;
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_exit_abandoned: an exit whose asker goes before the answer still ends
# the daemons it told, and the manager with them.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 4 unless -r '/proc/self/mounts';
    mount_or_bail('fuse_exit_abandoned: a mount succeeds', 'mount_afpfs', $AFP_AUTH_URL, $mnt_dir);
    my $manager = IO::Socket::UNIX->new(Type => SOCK_STREAM, Peer => sprintf('/tmp/afp_server-%d', $>))
      or BAIL_OUT("Cannot connect to the manager: $!");
    syswrite($manager, pack('C', $EXIT_BYTE));
    close $manager;
    manager_ends('fuse_exit_abandoned: the manager ends', 10);
    ok(within(5, sub { !fuse_mounted() }), 'fuse_exit_abandoned: the mount is released');
    clear_mnt_dir();
    start_afpfsd_manager();
}

# -----------------------------------------------------------------------
# fuse_foreground_slow_unmount: a foreground afpc whose daemon is stopped at
# its stop's unmount asks for it once, and ends with the daemon's status.
# -----------------------------------------------------------------------
SKIP: {
    skip 'the mount table is read from /proc/self/mounts', 5 unless -r '/proc/self/mounts';
    my $said_at = tempdir(CLEANUP => 1) . '/said';
    my $afpc    = foreground_mount($mnt_dir, $said_at);
    ok(within(10, sub { fuse_mounted() && opendir(my $dh, $mnt_dir) }),
       'fuse_foreground_slow_unmount: a foreground mount runs');
    chomp(my @daemons = `pgrep -P $afpc afpfsd`);
    kill 'STOP', @daemons;
    kill 'INT',  $afpc;
    # A timer's absence has no event: the stop lasts 5 s.
    sleep 5;
    ok(waitpid($afpc, WNOHANG) == 0, 'fuse_foreground_slow_unmount: afpc waits for the daemon');
    kill 'CONT', @daemons;
    ok(within(30, sub { waitpid($afpc, WNOHANG) == $afpc }) && $? == 0,
       'fuse_foreground_slow_unmount: afpc ends with the daemon\'s status 0 once it runs');
    open(my $said_fh, '<', $said_at) or BAIL_OUT("Cannot read $said_at: $!");
    my $said = do { local $/; <$said_fh> };
    close $said_fh;
    my $unmounted = () = $said =~ /Volume \Q$mnt_dir\E unmounted/g;
    ok($unmounted == 1 && $said !~ /was not mounted|is still unmounting|Failed to read response/,
       'fuse_foreground_slow_unmount: having asked for the unmount once');
    ok(!fuse_mounted(), 'fuse_foreground_slow_unmount: the mount is released');

    if (waitpid($afpc, WNOHANG) == 0) {
        kill 'KILL', $afpc, @daemons;
        waitpid($afpc, 0);
    }

    clear_mnt_dir();
}

done_testing;
