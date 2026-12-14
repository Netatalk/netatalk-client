#!/usr/bin/perl

# The helper of netatalk-client-diag: the reports of a run with every name
# and address taken out, the check for those, and the commands of $USAGE. The
# reading of a capture is a copy of Netatalk's netatalk_diag.pl. Needs Perl
# 5.14 and no module beyond Perl's own.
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

# root runs this, and a perl before 5.26 looks for modules in the working folder
BEGIN {
    @INC = grep { $_ ne '.' } @INC;
}

package NetatalkClientDiag;

use strict;
use warnings;
use feature 'unicode_strings';
use sort 'stable';

use Config       qw(%Config);
use Digest::SHA  ();
use Encode       ();
use Fcntl        ();
use Getopt::Long ();
use List::Util   qw(first max min sum);
use POSIX        ();
use Scalar::Util qw(looks_like_number);
use Time::HiRes  ();

use constant {
              SYN       => 0x02,
              RST       => 0x04,
              ACK       => 0x10,
              SEQ_SPACE => 4294967296,

              # segments that may wait behind a lost one before filler takes its place
              HOLE_SEGMENTS => 256,

              # the largest DSI frame: netatalk's largest server quantum
              MAX_FRAME => 256 * 1024 * 1024,

              # the bytes of a payload the reports read
              HEAD => 65536,

              # seconds a capture's time may lie before a trace's for one event: the two clocks are read apart
              CLOCK_SLACK => 0.001,
};

my %AFP_CMDS = map { split /:/ } qw(
    1:FPByteRangeLock 2:FPCloseVol 3:FPCloseDir 4:FPCloseFork 5:FPCopyFile 6:FPCreateDir 7:FPCreateFile
    8:FPDelete 9:FPEnumerate 10:FPFlush 11:FPFlushFork 14:FPGetForkParms 15:FPGetSrvrInfo 16:FPGetSrvrParms
    17:FPGetVolParms 18:FPLogin 19:FPLoginCont 20:FPLogout 21:FPMapID 22:FPMapName 23:FPMoveAndRename
    24:FPOpenVol 25:FPOpenDir 26:FPOpenFork 27:FPRead 28:FPRename 29:FPSetDirParms 30:FPSetFileParms
    31:FPSetForkParms 32:FPSetVolParms 33:FPWrite 34:FPGetFileDirParms 35:FPSetFileDirParms
    36:FPChangePassword 37:FPGetUserInfo 38:FPGetSrvrMsg 39:FPCreateID 40:FPDeleteID 41:FPResolveID
    42:FPExchangeFiles 43:FPCatSearch 48:FPOpenDT 49:FPCloseDT 51:FPGetIcon 52:FPGetIconInfo 53:FPAddAPPL
    54:FPRemoveAPPL 55:FPGetAPPL 56:FPAddComment 57:FPRemoveComment 58:FPGetComment 59:FPByteRangeLockExt
    60:FPReadExt 61:FPWriteExt 62:FPGetAuthMethods 63:FPLoginExt 64:FPGetSessionToken
    65:FPDisconnectOldSession 66:FPEnumerateExt 67:FPCatSearchExt 68:FPEnumerateExt2 69:FPGetExtAttr
    70:FPSetExtAttr 71:FPRemoveExtAttr 72:FPListExtAttrs 73:FPGetACL 74:FPSetACL 75:FPAccess
    76:FPSpotlightRPC 78:FPSyncDir 79:FPSyncFork 122:FPZzzzz 192:FPAddIcon
);

my %DSI_CMDS = map { split /:/ } qw(
    1:DSICloseSession 2:DSICommand 3:DSIGetStatus 4:DSIOpenSession 5:DSITickle 6:DSIWrite 8:DSIAttention
);

# the requests a client sends in DSI frames of their own
my %DSI_REQUESTS = map { $_ => $DSI_CMDS{$_} } 1, 3, 4;

# names the Finder makes itself, which no token needs to hide
my %KEEP_NAMES = map { $_ => 1 } (
                                  "Icon\r",                              '.DS_Store',
                                  '.Trashes',                            '.TemporaryItems',
                                  'Temporary Items',                     'Network Trash Folder',
                                  '.Spotlight-V100',                     '.fseventsd',
                                  '.metadata_never_index',               '.VolumeIcon.icns',
                                  '.com.apple.timemachine.donotpresent', '.localized',
);

# AFP command => offset of its path's type byte, undef for none; the volume is at 2, the DID at 4
my %PATH_AT = (
               3  => undef, 6  => 8,  7  => 8,  8  => 8,  9  => 18, 23 => undef, 25 => 8,  26 => 12, 28 => 8,
               29 => 10,    30 => 10, 34 => 12, 35 => 10, 66 => 18, 68 => 22,    69 => 30, 72 => 20, 73 => 14,
               75 => 30,    78 => undef,
);

# requests with a file bitmap at offset 8 and a directory bitmap at 10
my %BITMAPS_AT = map { $_ => 1 } 9, 34, 66, 68;

# requests whose fork reference number follows the command and flag bytes
my %FORK_AT = map { $_ => 1 } 1,  4,  11, 14, 27, 31, 33, 59, 60, 61, 79;
my %LOGINS  = map { $_ => 1 } 18, 19, 63;
my @SIZES   = ([4096, '<4K'], [65536, '<64K'], [262144, '<256K'], [1048576, '<1M'], [undef, '>=1M']);

# ---- text, files and tallies ----

sub dec {
    my ($bytes) = @_;
    return Encode::decode('UTF-8', $bytes);
}

sub enc {
    my ($text) = @_;
    return Encode::encode('UTF-8', $text);
}

# a file's text, or undef; bytes that are not UTF-8 read U+FFFD
sub read_text {
    my ($path) = @_;
    return undef if -d $path;
    open(my $fh, '<:raw', $path) or return undef;
    my $bytes = do { local $/; <$fh> };
    close $fh;
    return dec($bytes // '');
}

sub write_text {
    my ($path, $text) = @_;
    open(my $fh, '>:raw', $path) or die "netatalk-client-diag: $path: $!\n";
    print {$fh} enc($text);
    close $fh or die "netatalk-client-diag: $path: $!\n";
    return;
}

sub list_dir {
    my ($dir) = @_;
    opendir(my $dh, $dir) or return ();
    my @names = grep { $_ ne '.' && $_ ne '..' } readdir $dh;
    closedir $dh;
    return sort @names;
}

sub trim {
    my ($s) = @_;
    $s =~ s/\A\s+|\s+\z//g;
    return $s;
}

# s from offset from to offset to, both clamped to the string
sub sl {
    my ($s, $from, $to) = @_;
    my $n = length $s;
    $to = $n if !defined $to || $to > $n;
    return $from < $to ? substr($s, $from, $to - $from) : '';
}

# the lines of a text, split at every Unicode line break
sub lines {
    my ($text) = @_;
    return () if !defined $text || $text eq '';
    my @lines = split /\r\n|[\n\r\x0b\x0c\x1c-\x1e\x{85}\x{2028}\x{2029}]/, $text, -1;
    pop @lines if $lines[-1] eq '';
    return @lines;
}

# the nearest-rank p-th percentile of values, 0 < p <= 100, or undef
sub pct {
    my ($values, $p) = @_;
    return undef unless @{$values};
    my @v = sort { $a <=> $b } @{$values};
    return $v[POSIX::ceil($p / 100 * @v) - 1];
}

# a tally that keeps the order its keys first came in, for most_common()
sub counter {
    return {n => {}, order => []};
}

sub bump {
    my ($c, $key, $by) = @_;
    push @{$c->{order}}, $key unless exists $c->{n}{$key};
    $c->{n}{$key} += $by // 1;
    return;
}

# the keys by count, the highest first, ties in the order they first came
sub most_common {
    my ($c, $limit) = @_;
    my @keys = sort { $c->{n}{$b} <=> $c->{n}{$a} } @{$c->{order}};
    splice(@keys, $limit) if defined $limit && @keys > $limit;
    return @keys;
}

# [key, [items]] for each key, in the order each key first comes
sub group_by {
    my ($key_of, @items) = @_;
    my (@groups, %at);
    for my $item (@items) {
        my $k = $key_of->($item);
        $at{$k} //= push(@groups, [$k, []]) - 1;
        push @{$groups[$at{$k}][1]}, $item;
    }
    return @groups;
}

# per-run tokens for names; seen holds every name replaced, for the leak check
sub new_names {
    my ($keep) = @_;
    return {keep => $keep, key => random_key(), seen => {}};
}

sub token {
    my ($names, $name) = @_;
    return $name if $names->{keep} || $KEEP_NAMES{$name};
    $names->{seen}{$name} = 1;
    return 'n' . substr(Digest::SHA::hmac_sha256_hex(enc($name), $names->{key}), 0, 10);
}

sub random_key {
    open(my $fh, '<:raw', '/dev/urandom') or die "netatalk-client-diag: /dev/urandom: $!\n";
    my $n = read($fh, my $key, 16);
    close $fh;
    die "netatalk-client-diag: /dev/urandom gave no key\n" unless ($n // 0) == 16;
    return $key;
}

# numbered labels: the prefix and a number, in the order the values come
sub new_labels {
    my ($prefix) = @_;
    return {prefix => $prefix, map => {}};
}

sub label {
    my ($labels, $value) = @_;
    my $map = $labels->{map};
    if (!exists $map->{$value}) {
        my $n = 1 + keys %{$map};
        $map->{$value} = $labels->{prefix} . $n;
    }
    return $map->{$value};
}

# ---- the capture ----

# call each(link type, timestamp, frame) for each record of a classic pcap file
sub read_pcap {
    my ($path, $each) = @_;
    open(my $fh, '<:raw', $path) or die "netatalk-client-diag: $path: $!\n";
    return if (read($fh, my $hdr, 24) // 0) < 24;
    my $magic = unpack('V', $hdr);
    my $u32;
    if ($magic == 0xa1b2c3d4 || $magic == 0xa1b23c4d) {
        $u32 = 'V';
    } elsif ($magic == 0xd4c3b2a1 || $magic == 0x4d3cb2a1) {
        $u32 = 'N';
    } else {
        die "not a classic pcap file (pcapng? convert with 'tcpdump -r in -w out')\n";
    }
    my $frac     = ($magic == 0xa1b23c4d || $magic == 0x4d3cb2a1) ? 1e9 : 1e6;
    my $linktype = unpack($u32, substr($hdr, 20, 4));
    while ((read($fh, my $rec, 16) // 0) == 16) {
        my ($sec, $sub, $incl) = unpack("$u32$u32$u32", $rec);

        # the capture was cut off
        last if (read($fh, my $data, $incl) // 0) < $incl;
        $each->($linktype, $sec + $sub / $frac, $data);
    }
    close $fh;
    return;
}

# the address families of IPv4 and of IPv6 on the BSDs, in a loopback header
my %INET = map { $_ => 1 } 2, 24, 28, 30;

# the IP packet inside a link-layer frame, or undef
sub ip_payload {
    my ($linktype, $data) = @_;
    my $len = length $data;
    if ($linktype == 1) {    # Ethernet
        return undef if $len < 14;
        my ($off, $etype) = (14, unpack('n', substr($data, 12, 2)));
        while ($etype == 0x8100 || $etype == 0x88a8) {    # VLAN tags
            return undef if $len < $off + 4;
            $etype = unpack('n', substr($data, $off + 2, 2));
            $off += 4;
        }
        return ($etype == 0x0800 || $etype == 0x86dd) ? sl($data, $off) : undef;
    }
    if ($linktype == 0) {    # BSD loopback
        return undef if $len < 4;
        my $family = unpack('V', $data);
        $family = unpack('N', $data) unless $INET{$family};
        return $INET{$family} ? sl($data, 4) : undef;
    }
    return sl($data, 16) if $linktype == 113;                                  # Linux cooked
    return sl($data, 20) if $linktype == 276;                                  # Linux cooked v2
    return $data if $linktype == 101 || $linktype == 12 || $linktype == 14;    # raw IP
    return undef;
}

# the MSS and window scale a SYN offers
sub tcp_options {
    my ($buf) = @_;
    my ($n, $i, %opts) = (length $buf, 0);
    while ($i < $n) {
        my $kind = ord substr($buf, $i, 1);
        last if $kind == 0;
        if ($kind == 1) {
            $i++;
            next;
        }
        last if $i + 1 >= $n;
        my $len = ord substr($buf, $i + 1, 1);
        last if $len < 2;
        if ($kind == 2 && $len == 4 && $i + 4 <= $n) {
            $opts{mss} = unpack('n', substr($buf, $i + 2, 2));
        } elsif ($kind == 3 && $len == 3 && $i + 3 <= $n) {
            $opts{wscale} = min(ord substr($buf, $i + 2, 1), 14);
        }
        $i += $len;
    }
    return \%opts;
}

# the TCP segment of an IP packet, or undef
sub tcp_segment {
    my ($ip) = @_;
    return undef if !defined $ip || $ip eq '';
    my $version = ord($ip) >> 4;
    my ($src, $dst, $tcp);
    if ($version == 4) {
        my $ihl = (ord($ip) & 0x0f) * 4;
        return undef if length($ip) < 20 || $ihl < 20 || ord(substr($ip, 9, 1)) != 6;
        my $total = unpack('n', substr($ip, 2, 2));
        ($src, $dst) = (substr($ip, 12, 4), substr($ip, 16, 4));
        $tcp = $total >= $ihl ? sl($ip, $ihl, $total) : sl($ip, $ihl);
    } elsif ($version == 6) {
        return undef if length($ip) < 40;
        my $plen = unpack('n', substr($ip, 4, 2));
        ($src, $dst) = (substr($ip, 8, 16), substr($ip, 24, 16));
        my ($nxt, $off) = (ord(substr($ip, 6, 1)), 40);

        # an extension header carries its length; a fragment header is eight bytes
        while ($nxt == 0 || $nxt == 43 || $nxt == 44 || $nxt == 60) {
            return undef if length($ip) < $off + 2;
            my $step = $nxt == 44 ? 8 : (ord(substr($ip, $off + 1, 1)) + 1) * 8;
            ($nxt, $off) = (ord(substr($ip, $off, 1)), $off + $step);
        }
        return undef if $nxt != 6;
        $tcp = sl($ip, $off, 40 + $plen);
    } else {
        return undef;
    }
    return undef if length($tcp) < 20;
    my ($sport, $dport, $seq, $ack, $doff, $flags, $window) = unpack('n n N N C C n', $tcp);
    $doff = ($doff >> 4) * 4;
    return {
            src     => $src,
            dst     => $dst,
            sport   => $sport,
            dport   => $dport,
            seq     => $seq,
            ack     => $ack,
            flags   => $flags,
            window  => $window,
            opts    => ($flags & SYN) ? tcp_options(sl($tcp, 20, $doff)) : {},
            payload => sl($tcp, $doff),
    };
}

# the offset of seq in a stream that began at base, the one nearest to offset
# near as sequence numbers wrap at 2^32; below 0 before the stream's start
sub seq_at {
    my ($seq, $base, $near) = @_;
    my $ahead = ($seq - $base - $near) % SEQ_SPACE;
    return $near + ($ahead > 0x7fffffff ? $ahead - SEQ_SPACE : $ahead);
}

# one direction of a connection in order: ends and times are each segment's
# end offset and timestamp, holes the filler for lost bytes, offset => length
sub new_stream {
    return {data => '', base => undef, ends => [], times => [], pending => {}, gaps => 0, holes => {}};
}

sub stream_add {
    my ($st, $seq, $flags, $payload, $ts) = @_;
    if (!defined $st->{base} && ($flags & SYN)) {

        # a stream seen from its SYN on begins at a frame's first byte
        @{$st}{qw(base origin)} = (($seq + 1) % SEQ_SPACE, 1);
        return;
    }
    $st->{base} //= $seq;
    return if $payload eq '';
    my $off = seq_at($seq, $st->{base}, length $st->{data});

    # before the stream's start: a retransmission
    return if $off < 0;

    # behind a hole there is nothing to drain until enough segments wait
    my $blocked = %{$st->{pending}};
    stream_wait($st, $off, $payload, $ts);
    return if $blocked && $off > length $st->{data} && keys %{$st->{pending}} < HOLE_SEGMENTS;
    stream_drain($st, 0);
    return;
}

# keep a segment until its turn; of two at one offset the first stays, and a
# longer one's further bytes wait behind it with their own time
sub stream_wait {
    my ($st, $off, $payload, $ts) = @_;
    my $pending = $st->{pending};
    while ($payload ne '') {
        my $there = $pending->{$off};
        if (!$there) {
            $pending->{$off} = [$payload, $ts];
            last;
        }
        my $n = length $there->[0];
        last if length($payload) <= $n;
        $off += $n;
        $payload = substr($payload, $n);
    }
    return;
}

sub stream_drain {
    my ($st, $fill) = @_;
    my $pending = $st->{pending};
    while (%{$pending}) {
        my $have  = length $st->{data};
        my @ready = grep { $_ <= $have } keys %{$pending};
        if (!@ready) {

            # a lost segment: 0xff filler keeps the later offsets, and no DSI
            # header starts with 0xff, so resync() passes it in a few steps
            return if !$fill && keys %{$pending} < HOLE_SEGMENTS;
            my $nxt = min(keys %{$pending});
            if ($nxt - $have > MAX_FRAME) {

                # a jump no frame spans: the stream is lost from here
                %{$pending} = ();
                $st->{gaps}++;
                return;
            }
            $st->{holes}{$have} = $nxt - $have;
            $st->{data} .= "\xff" x ($nxt - $have);
            push @{$st->{ends}},  length $st->{data};
            push @{$st->{times}}, $pending->{$nxt}[1];
            $st->{gaps}++;
            next;
        }
        for my $o (sort { $a <=> $b } @ready) {
            my ($payload, $ts) = @{delete $pending->{$o}};
            my $tail = $o < $have ? sl($payload, $have - $o) : $payload;
            if ($tail ne '') {
                $st->{data} .= $tail;
                push @{$st->{ends}},  length $st->{data};
                push @{$st->{times}}, $ts;
            }
            $have = length $st->{data};
        }
    }
    return;
}

sub stream_finish {
    my ($st) = @_;
    stream_drain($st, 1);

    # TCP hands bytes over in order: one can be read once every segment before it is there
    my $latest;
    $st->{ready} = [map { $latest = $_ if !defined $latest || $_ > $latest; $latest } @{$st->{times}}];
    return;
}

# the timestamp of the segment that carried byte offset, or with which
# "ready" when that byte could be read; searched from the last answer on
sub time_at {
    my ($st, $offset, $which) = @_;
    my ($ends, $times) = ($st->{ends}, $st->{$which // 'times'});
    my $i = $st->{at} // 0;
    if ($i > 0 && $ends->[$i - 1] > $offset) {
        my $lo = 0;
        while ($lo < $i) {
            my $mid = int(($lo + $i) / 2);
            if ($ends->[$mid] <= $offset) {
                $lo = $mid + 1;
            } else {
                $i = $mid;
            }
        }
    } else {
        $i++ while $i < @{$ends} && $ends->[$i] <= $offset;
    }
    $st->{at} = $i;
    return $times->[min($i, $#{$times})];
}

# when the bytes from offset from to offset to were all there: the latest timestamp of their segments
sub time_whole {
    my ($st, $from, $to) = @_;
    my $latest = time_at($st, $from);
    my ($ends, $times) = ($st->{ends}, $st->{times});
    for my $i ($st->{at} .. $#{$ends}) {
        $latest = $times->[$i] if $times->[$i] > $latest;
        last                   if $ends->[$i] >= $to;
    }
    return $latest;
}

# one end's TCP figures, offsets from base: top past its highest byte, unacked
# [end, time] of new data, rtts the delays from new data to its first ACK
sub new_side {
    return {
            base         => undef,
            top          => 0,
            acked        => 0,
            segments     => 0,
            bytes        => 0,
            retrans      => 0,
            zero_windows => 0,
            window       => undef,
            window_shift => undef,
            mss          => undef,
            wscale       => undef,
            syn          => undef,
            syn_again    => 0,
            unacked      => [],
            rtts         => [],
            sends        => 0,
            at_window    => 0,
    };
}

# count a segment me sent, and the ACK it carries for peer's data
sub account {
    my ($me, $peer, $seg, $ts) = @_;
    my $flags = $seg->{flags};
    if ($flags & SYN) {

        # the first SYN starts the session; one sent again leaves the handshake's round trip unknown
        $me->{syn_again} = 1 if defined $me->{syn};
        $me->{syn} //= $ts;
        $me->{mss}    = $seg->{opts}{mss};
        $me->{wscale} = $seg->{opts}{wscale};
        $me->{base}   = ($seg->{seq} + 1) % SEQ_SPACE;
    } elsif (!defined $me->{base}) {
        $me->{base} = $seg->{seq};
    }
    if (!($flags & RST)) {

        # the window of a SYN is never scaled
        $me->{window}       = $seg->{window};
        $me->{window_shift} = ($flags & SYN) ? 0 : $me->{wscale};
        $me->{zero_windows}++ if $seg->{window} == 0 && !($flags & SYN);
    }
    if (($flags & ACK) && defined $peer->{base}) {
        my $acked = seq_at($seg->{ack}, $peer->{base}, $peer->{acked});
        if ($acked > $peer->{acked}) {
            $peer->{acked} = $acked;
            my $unacked = $peer->{unacked};
            my $last;
            $last = shift @{$unacked} while @{$unacked} && $unacked->[0][0] <= $acked;

            # an ACK stamped before its data, by a clock set back, times no round trip
            push @{$peer->{rtts}}, $ts - $last->[1] if $last && $ts > $last->[1];
        }
    }
    my $n = length $seg->{payload};
    return if !$n || ($flags & SYN);
    my $off = seq_at($seg->{seq}, $me->{base}, $me->{top});
    $me->{segments}++;
    $me->{bytes} += $n;
    if ($off + $n <= $me->{top}) {

        # sent before: an ACK after a resend times neither copy
        $me->{retrans}++;
        $me->{unacked} = [grep { $_->[0] <= $off } @{$me->{unacked}}];
        return;
    }
    $me->{top} = $off + $n;
    push @{$me->{unacked}}, [$me->{top}, $ts];
    $me->{sends}++;

    # window scaling holds only when both SYNs offered it
    if (defined $peer->{window} && defined $peer->{wscale} && defined $me->{wscale}) {
        my $room = ($peer->{window} << $peer->{window_shift}) - ($me->{top} - $me->{acked});
        $me->{at_window}++ if $room < ($peer->{mss} || 1460);
    }
    return;
}

# the DSI header fields at pos, or undef where no header can start; $lost
# says the capture lost the byte after the header
sub frame_at {
    my ($data, $pos, $lost) = @_;
    my $len = length ${$data};
    return undef if $pos + 16 > $len;
    my ($flags, $cmd, $reqid, $code, $length, $reserved) = unpack('C C n l> N N', substr(${$data}, $pos, 16));
    return undef if $flags > 1 || !$DSI_CMDS{$cmd} || $reserved != 0 || $length > MAX_FRAME;

    # a request's payload starts with an AFP command, where the capture has it
    return undef
      if $flags == 0
      && ($cmd == 2    || $cmd == 6)
      && ($length == 0 || (!$lost && $pos + 16 < $len && !$AFP_CMDS{ord substr(${$data}, $pos + 16, 1)}));
    return [$flags, $cmd, $reqid, $code, $length];
}

# a candidate DSI header, which the regex engine finds by its reserved word of NULs
my $HEADER = qr/[\x00\x01][\x01-\x06\x08][\x00-\xff]{6}[\x00-\x10][\x00-\xff]{3}\x00{4}/;

# whether bytes cut short of a header's 16 can begin one: each field they
# reach must fit, a missing byte read as NUL, the least a length can be
sub header_begins {
    my ($bytes) = @_;
    my ($flags, $cmd, $length, $reserved) = unpack('C C x6 N N', $bytes . ("\0" x 16));
    return 0 if $flags > 1 || (length($bytes) > 1 && !$DSI_CMDS{$cmd});
    return $length <= MAX_FRAME && $reserved == 0 ? 1 : 0;
}

# the first offset from pos where three frames line up, or fewer that reach
# the data's end, a header the capture cut, or a hole
sub resync {
    my ($data, $pos, $holes) = @_;
    my $len = length ${$data};
    my $end = min($len, $pos + MAX_FRAME);
    pos(${$data}) = $pos;
    while (${$data} =~ /$HEADER/g) {
        my $start = $-[0];
        last if $start + 16 > $end;

        # headers may overlap: the next search starts one byte on
        pos(${$data}) = $start + 1;
        my ($p, $whole) = ($start, 0);
        while ($whole < 3) {
            my $f = frame_at($data, $p);
            if (!$f) {

                # the capture ended in the header after a whole frame
                $whole = 3 if $whole && $p < $len && $len - $p < 16 && header_begins(substr(${$data}, $p));
                last;
            }
            $p += 16 + $f->[4];
            if ($p > $len) {
                $whole = 3 if $whole;
                last;
            }
            $whole++;
            $whole = 3 if $p == $len || $holes->{$p};
        }
        return $start if $whole >= 3;
    }
    return undef;
}

# call each(start, end, flags, command, reqid, code, payload, hole) per frame:
# payload is its first HEAD bytes, hole the offset in them of the first filler
sub dsi_frames {
    my ($st, $each) = @_;
    my $data  = \$st->{data};
    my $len   = length ${$data};
    my $pos   = $st->{origin} ? 0 : resync($data, 0, $st->{holes});
    my @holes = sort { $a <=> $b } keys %{$st->{holes}};
    while (defined $pos && $pos + 16 <= $len) {

        # at a frame's start, filler from its first payload byte on is a lost command, not a wrong one
        my $f = frame_at($data, $pos, exists $st->{holes}{$pos + 16});
        if (!$f) {
            $st->{gaps}++;
            $pos = resync($data, $pos + 1, $st->{holes});
            next;
        }
        my ($flags, $cmd, $reqid, $code, $length) = @{$f};
        my $end = $pos + 16 + $length;

        # the frames come in order: the holes before this one are done with
        shift @holes while @holes && $holes[0] + $st->{holes}{$holes[0]} <= $pos;
        my $k = 0;
        $k++ while $k < @holes && $holes[$k] < $pos + 16;
        if ($k) {

            # filler in a header is no field: the frame is passed by, at its
            # own length where the filler lies in its ID and code alone
            my @in     = @holes[0 .. $k - 1];
            my $framed = !grep { $_ < $pos + 2 || $_ + $st->{holes}{$_} > $pos + 8 } @in;
            $pos = $framed && $end <= $len ? $end : resync($data, $in[-1] + $st->{holes}{$in[-1]}, $st->{holes});
            next;
        }

        # the capture ended inside the frame
        return if $end > $len;
        my $read = $pos + 16 + min($length, HEAD);
        my $hole = @holes && $holes[0] < $read ? max(0, $holes[0] - $pos - 16) : undef;
        $each->($pos, $end, $flags, $cmd, $reqid, $code, substr(${$data}, $pos + 16, min($length, HEAD)), $hole);
        $pos = $end;
    }
    return;
}

# (names, hops, text) of the AFP path whose type byte is at offset at: a NUL
# separates two names and each further NUL of a run climbs to the parent
sub decode_path {
    my ($buf, $at, $tokens) = @_;
    return (0, 0, '') if !defined $at || $at >= length $buf;
    my $ptype = ord substr($buf, $at, 1);
    my $raw;
    if ($ptype == 3 && $at + 7 <= length $buf) {
        $raw = sl($buf, $at + 7, $at + 7 + unpack('n', substr($buf, $at + 5, 2)));
    } elsif (($ptype == 1 || $ptype == 2) && $at + 2 <= length $buf) {
        $raw = sl($buf, $at + 2, $at + 2 + ord substr($buf, $at + 1, 1));
    } else {
        return (0, 0, '');
    }
    my ($names, $hops, $i, $n, @out) = (0, 0, 0, length $raw);
    while ($i < $n) {
        if (substr($raw, $i, 1) eq "\0") {
            my $run = 0;
            while ($i < $n && substr($raw, $i, 1) eq "\0") {
                $run++;
                $i++;
            }
            $hops += $run - 1;
            push @out, ('..') x ($run - 1);
            next;
        }
        my $j = index($raw, "\0", $i);
        $j = $n if $j < 0;
        (my $name = token($tokens, dec(substr($raw, $i, $j - $i)))) =~ s/\r/\\r/g;
        push @out, $name;
        $names++;
        $i = $j;
    }
    return ($names, $hops, join('/', @out));
}

# each TCP connection to port, in the order of its first packet
sub read_connections {
    my ($path, $port) = @_;
    my (%conns, @order);
    my $each = sub {
        my ($linktype, $ts, $data) = @_;
        my $seg = tcp_segment(ip_payload($linktype, $data)) or return;
        my $c2s = $seg->{dport} == $port;
        return unless $c2s || $seg->{sport} == $port;
        my $side = $c2s ? 'c2s' : 's2c';

        # the client's address and port, then the server's
        my @ends = ([@{$seg}{qw(src sport)}], [@{$seg}{qw(dst dport)}]);
        my $key  = join('|', map { unpack('H*', $_->[0]), $_->[1] } $c2s ? @ends : reverse @ends);

        # a client SYN with another sequence number starts a new connection on
        # the four-tuple; the connection's own SYN sent again does not
        if (    $c2s
             && ($seg->{flags} & SYN)
             && !($seg->{flags} & ACK)
             && $conns{$key}
             && defined $conns{$key}{c2s}{base}
             && $conns{$key}{c2s}{base} != ($seg->{seq} + 1) % SEQ_SPACE) {
            my $old = "$key|" . scalar @order;
            $conns{$old} = delete $conns{$key};
            @order = map { $_ eq $key ? $old : $_ } @order;
        }
        my $conn = $conns{$key};
        if (!$conn) {
            $conn = $conns{$key} = {
                                    c2s    => new_stream(),
                                    s2c    => new_stream(),
                                    client => new_side(),
                                    server => new_side(),
                                    label  => 'c' . (@order + 1),
            };
            push @order, $key;
        }
        if ($c2s) {
            account($conn->{client}, $conn->{server}, $seg, $ts);
        } else {
            account($conn->{server}, $conn->{client}, $seg, $ts);
        }
        stream_add($conn->{$side}, $seg->{seq}, $seg->{flags}, $seg->{payload}, $ts);
    };
    read_pcap($path, $each);
    my @conns = map { $conns{$_} } @order;
    for my $conn (@conns) {
        stream_finish($conn->{c2s});
        stream_finish($conn->{s2c});
    }
    return \@conns;
}

sub new_row {
    my ($cmd) = @_;
    return {
            cmd         => $cmd,
            afp         => undef,
            vol         => undef,
            did         => undef,
            names       => 0,
            hops        => 0,
            path        => '',
            bitmaps     => '',
            refnum      => undef,
            fork        => undef,
            offset      => undef,
            count       => undef,
            data_bytes  => 0,
            t_reply     => undef,
            t_reply_end => undef,
            result      => undef,
            reply_bytes => undef,
    };
}

# a signed 64-bit big-endian integer, which a 32-bit perl reads too
sub s64 {
    my ($bytes) = @_;
    my ($hi, $lo) = unpack('l> N', $bytes);
    return $hi * 4294967296 + $lo;
}

# a row for the AFP request in payload, of length bytes in all
sub afp_request {
    my ($payload, $length, $cmd, $code, $tokens) = @_;
    my $afp = ord $payload;
    my $n   = length $payload;
    my $row = new_row($AFP_CMDS{$afp} // "AFP$afp");
    $row->{afp} = $afp;
    @{$row}{qw(vol did)}         = unpack('n N', substr($payload, 2, 6)) if exists $PATH_AT{$afp} && $n >= 8;
    @{$row}{qw(names hops path)} = decode_path($payload, $PATH_AT{$afp}, $tokens);
    $row->{bitmaps} = sprintf('f%04x d%04x', unpack('n n', substr($payload, 8, 4))) if $BITMAPS_AT{$afp} && $n >= 12;
    $row->{refnum}  = unpack('n', substr($payload, 2, 2))                           if $FORK_AT{$afp}    && $n >= 4;
    $row->{fork}    = (ord(substr($payload, 1, 1)) & 0x80) ? 'rsrc' : 'data'        if $afp == 26        && $n >= 2;

    if (($afp == 60 || $afp == 61) && $n >= 20) {
        @{$row}{qw(offset count)} = (s64(substr($payload, 4, 8)), s64(substr($payload, 12, 8)));
    } elsif (($afp == 27 || $afp == 33) && $n >= 12) {
        @{$row}{qw(offset count)} = unpack('l> l>', substr($payload, 4, 8));
    }

    # a DSIWrite's code is where its data starts
    $row->{data_bytes} = max(0, $length - $code) if $cmd == 6;
    return $row;
}

# the requests of one connection, each with its reply
sub connection_requests {
    my ($conn,    $tokens) = @_;
    my ($s2c,     $c2s)    = @{$conn}{qw(s2c c2s)};
    my (%replies, @rows);
    $conn->{server_requests} = {};
    my $reply = sub {
        my ($start, $end, $flags, $cmd, $reqid, $code, $payload, $hole) = @_;
        if ($flags == 1) {

            # filler in a reply's first fields leaves it its header's times and result
            my $partial = defined $hole && $hole < 4;
            push @{$replies{$reqid}},
              [
               time_at($s2c, $start, 'ready'), time_at($s2c, $end - 1, 'ready'),
               $code, $end - $start - 16, $partial ? '' : substr($payload, 0, 4), $partial
              ];
        } else {
            $conn->{server_requests}{$DSI_CMDS{$cmd} // "DSI$cmd"}++;
        }
    };
    my $request = sub {
        my ($start, $end, $flags, $cmd, $reqid, $code, $payload, $hole) = @_;
        return if $flags != 0;
        my $row;
        if (($cmd == 2 || $cmd == 6) && $payload ne '' && defined $hole) {

            # filler is no command, fork or path: the request goes by its frame's name
            $row = new_row($DSI_CMDS{$cmd});
            $row->{partial} = 1;
        } elsif (($cmd == 2 || $cmd == 6) && $payload ne '') {
            $row = afp_request($payload, $end - $start - 16, $cmd, $code, $tokens);
        } elsif ($DSI_REQUESTS{$cmd}) {
            $row = new_row($DSI_REQUESTS{$cmd});
        } else {
            return;
        }
        my $t     = time_at($c2s, $start);
        my $t_req = time_whole($c2s, $start, $end);
        @{$row}{qw(conn t t_req_end)} = ($conn->{label}, $t, $t_req);
        my $list = $replies{$reqid} || [];
        for my $i (0 .. $#{$list}) {
            next if $list->[$i][0] < $t_req;
            my $holed;
            (@{$row}{qw(t_reply t_reply_end result reply_bytes head)}, $holed) = @{splice(@{$list}, $i, 1)};
            $row->{partial} = 1 if $holed;
            last;
        }
        push @rows, $row;
    };
    dsi_frames($s2c, $reply);
    dsi_frames($c2s, $request);

    # a fork's reads and writes name it by the reference its open returned
    my %forks;
    for my $row (@rows) {
        if (    defined $row->{afp}
             && $row->{afp} == 26
             && defined $row->{result}
             && $row->{result} == 0
             && length($row->{head} // '') >= 4) {
            $forks{unpack('n', substr($row->{head}, 2, 2))} = $row->{fork};
        } elsif (defined $row->{refnum}) {
            $row->{fork} = $forks{$row->{refnum}};
            delete $forks{$row->{refnum}} if $row->{afp} == 4;
        }
    }
    return \@rows;
}

# a run's marks, [time, label] in time order, from "<seconds> <label>" lines
sub read_marks {
    my ($text) = @_;
    my @marks;
    for my $line (lines($text)) {
        my ($t, $label) = split ' ', $line, 2;
        next unless defined $label && looks_like_number($t) && $label =~ /\A[A-Za-z0-9_-]+\z/;
        push @marks, [0 + $t, $label];
    }
    return [sort { $a->[0] <=> $b->[0] } @marks];
}

# (connections, requests) of a capture taken at the client, the requests in time
# order with their phase, wait, client gap and requests ahead; a mark starts a phase
sub analyse_capture {
    my ($path, $port, $tokens, $marks) = @_;
    my $conns = read_connections($path, $port);
    my @rows;
    for my $conn (@{$conns}) {

        # in the order of the stream: a request's first bytes may be captured
        # after the next request's, so a later row can have left earlier
        my @list = @{connection_requests($conn, $tokens)};
        my ($least, @floor);
        for my $i (reverse 0 .. $#list) {
            $least = $list[$i]{t} if !defined $least || $list[$i]{t} < $least;
            $floor[$i] = $least;
        }
        my ($prev, @open, @unknown);
        for my $i (0 .. $#list) {
            my $r = $list[$i];
            $r->{client_gap_us} = defined $prev && $r->{t} >= $prev ? ($r->{t} - $prev) * 1e6 : undef;

            # ahead: the earlier requests whose reply ends after this one left, and those with
            # none yet; @open, by reply end, drops one only when no row to come left before it ended
            shift @open while @open && $open[0]{t_done} <= $floor[$i];
            my ($past, $end) = (0, scalar @open);
            while ($past < $end) {
                my $mid = ($past + $end) >> 1;
                ($past, $end) = $open[$mid]{t_done} > $r->{t} ? ($past, $mid) : ($mid + 1, $end);
            }
            $r->{ahead}  = @open - $past + @unknown;
            $r->{t_done} = $r->{t_reply_end};
            if (defined $r->{t_reply_end}) {

                # one with no reply is done when a later reply ends; replies
                # end in the order of their requests, or the list is sorted
                $_->{t_done} = $r->{t_reply_end} for @unknown;
                my $late = @open && $open[-1]{t_done} > $r->{t_reply_end};
                push @open, splice(@unknown), $r;
                @open = sort { $a->{t_done} <=> $b->{t_done} } @open if $late;
                $prev = $r->{t_reply_end};
            } else {
                push @unknown, $r;
            }
            push @rows, $r;
        }

        # a wait starts no sooner than the reply before it ends, in the order
        # the replies arrive: a server may answer a later request first
        my $before;
        my @answered = grep { defined $list[$_]{t_reply} } 0 .. $#list;
        for my $r (@list[sort { $list[$a]{t_reply} <=> $list[$b]{t_reply} || $a <=> $b } @answered]) {
            $r->{start}   = defined $before ? max($r->{t_req_end}, $before) : $r->{t_req_end};
            $r->{wait_us} = ($r->{t_reply} - $r->{start}) * 1e6;
            $before       = $r->{t_reply_end} if defined $r->{t_reply_end};
        }
    }
    @rows = sort { $a->{t} <=> $b->{t} } @rows;
    my @marks = @{$marks || []};
    my $phase = 'all';
    for my $r (@rows) {
        $phase = (shift @marks)->[1] while @marks && $marks[0][0] <= $r->{t};
        $r->{phase} = $phase;
    }
    return ($conns, \@rows);
}

sub csv_field {
    my ($v) = @_;
    return '' unless defined $v;
    return $v unless $v =~ /[",\r\n]/;
    $v =~ s/"/""/g;
    return qq{"$v"};
}

sub csv_lines {
    my (@rows) = @_;
    return
      join(
           '',
           map {
               join(',', map { csv_field($_) } @{$_}) . "\r\n"
           } @rows
      );
}

sub write_csv {
    my ($rows, $path) = @_;
    my $opt = sub { defined $_[0] ? sprintf('%.0f', $_[0]) : '' };
    my @lines = (
                 [
                  qw(t phase conn cmd result vol did names hops path wait_us client_gap_us ahead bitmaps reply_bytes),
                  qw(fork offset count)
                 ]
    );
    for my $r (@{$rows}) {
        push @lines,
          [
           map { $_ // '' } sprintf('%.6f', $r->{t}),
           @{$r}{qw(phase conn cmd result vol did names hops path)},
           $opt->($r->{wait_us}),
           $opt->($r->{client_gap_us}),
           @{$r}{qw(ahead bitmaps reply_bytes fork)},
           $opt->($r->{offset}),
           $opt->($r->{count})
          ];
    }
    write_text($path, csv_lines(@lines));
    return;
}

sub phases_of {
    my ($rows) = @_;
    return group_by(sub { $_[0]{phase} }, @{$rows});
}

sub phase_wall {
    my ($rs) = @_;
    return max(map { $_->{t_reply_end} || $_->{t} } @{$rs}) - $rs->[0]{t};
}

sub wait_time {
    my ($rs) = @_;
    return sum(0, map { $_->{wait_us} || 0 } @{$rs});
}

# the requests that left with none of their connection's unanswered: each waits a round trip
sub flights {
    my ($rs) = @_;
    return scalar grep { !$_->{ahead} } @{$rs};
}

# (seconds, exact) of a connection's round trip: SYN to SYN where the client
# sent one, else the fastest ACK of its data as an upper bound, or no seconds
sub round_trip {
    my ($conn) = @_;
    my ($c, $s) = @{$conn}{qw(client server)};
    return ($s->{syn} - $c->{syn}, 1)
      if defined $c->{syn} && defined $s->{syn} && $s->{syn} >= $c->{syn} && !$c->{syn_again};
    return (@{$c->{rtts}} ? min(@{$c->{rtts}}) : undef, 0);
}

# per phase: the requests and waits per AFP command, path shapes, top DIDs and slowest requests
sub report_requests {
    my ($rows, $out) = @_;
    my @phases = phases_of($rows);
    push @{$out}, 'no AFP requests found' unless @phases;
    for my $ph (@phases) {
        my ($phase, $rs) = @{$ph};

        # a connection's first gap of the phase lies before the phase
        my ($gaps, %began) = (0);
        for my $r (@{$rs}) {
            $gaps += $r->{client_gap_us} || 0 if $began{$r->{conn}}++;
        }
        push @{$out},
          sprintf(
                    '== phase %s: %d requests in %d flights, %.3f s wall, %.3f s waiting for replies, %.3f s client '
                  . 'gaps, %d unanswered',
                  $phase,
                  scalar @{$rs},
                  flights($rs),
                  phase_wall($rs),
                  wait_time($rs) / 1e6,
                  $gaps / 1e6,
                  scalar grep { !defined $_->{wait_us} } @{$rs}
          );
        push @{$out}, sprintf('   %-20s %6s %10s %9s %9s %7s %7s', qw(command n wait_ms mean_us max_us flights errors));
        my @by = group_by(sub { $_[0]{cmd} }, @{$rs});
        for my $g (sort { wait_time($b->[1]) <=> wait_time($a->[1]) } @by) {
            my ($cmd, $cr) = @{$g};
            my @lat  = grep {defined} map { $_->{wait_us} } @{$cr};
            my $errs = grep { defined $_->{result} && $_->{result} != 0 } @{$cr};
            push @{$out},
              sprintf(
                      '   %-20s %6d %10.1f %9.0f %9.0f %7d %7d',
                      $cmd,
                      scalar @{$cr},
                      sum(0, @lat) / 1e3,
                      @lat ? sum(@lat) / @lat : 0,
                      @lat ? max(@lat)        : 0,
                      flights($cr), $errs
              );
        }
        my $hist = counter();
        bump($hist, "$_->{names} $_->{hops}") for grep { $_->{path} ne '' || defined $_->{did} } @{$rs};
        if (@{$hist->{order}}) {
            my @shapes = map { [split ' ', $_] } @{$hist->{order}};
            push @{$out},
              '   path shape (names, parent hops): '
              . join(
                     ', ',
                     map  { sprintf('(%d, %d) x%d', @{$_}, $hist->{n}{"@{$_}"}) }
                     sort { $a->[0] <=> $b->[0] || $a->[1] <=> $b->[1] } @shapes
              );
        }
        my $dids = counter();
        bump($dids, $_->{did}) for grep { defined $_->{did} } @{$rs};
        if (@{$dids->{order}}) {
            push @{$out},
              '   most requested DIDs: '
              . join(', ', map { sprintf('%d x%d', $_, $dids->{n}{$_}) } most_common($dids, 8));
        }
        my @slow = sort { $b->{wait_us} <=> $a->{wait_us} } grep { defined $_->{wait_us} } @{$rs};
        splice(@slow, 5) if @slow > 5;
        for my $r (@slow) {
            push @{$out},
              sprintf(
                      "   slow: %8.0f us %-18s did %s path '%s'%s%s",
                      $r->{wait_us}, $r->{cmd}, $r->{did} // '-', $r->{path},
                      $r->{bitmaps} ne '' ? " bitmaps $r->{bitmaps}"    : '',
                      $r->{ahead}         ? ", $r->{ahead} ahead of it" : ''
              );
        }
    }
    return;
}

my @PARTS = (
             'waiting for replies',
             'replies arriving',
             'written data leaving',
             'the client between a reply and its next request',
);
my @VERDICTS = (
      'the server and the network set the pace: the client waited for replies %.0f%% of the time; the round trips line '
    . 'says how much of that is the link',
    'receiving set the pace: replies were arriving %.0f%% of the time; see the TCP section',
    "the client's writes set the pace: written data was leaving %.0f%% of the time; see the TCP section",
    'the client set the pace: it took %.0f%% of the time between a reply and its next request; a -t trace shows '
    . 'where',
);

# per phase and connection: [phase, connection, requests, wall, the four @PARTS,
# flights, round trip seconds or undef, exact, sum of the waits], in seconds
sub phase_figures {
    my ($conns, $rows) = @_;
    my %rt = map { $_->{label} => [round_trip($_)] } @{$conns};
    my @figures;
    for my $ph (phases_of($rows)) {
        for my $g (group_by(sub { $_[0]{conn} }, @{$ph->[1]})) {
            my ($conn, $cr) = @{$g};
            my @done = grep { defined $_->{t_reply_end} } @{$cr};
            next unless @done;
            my ($from, $to) = ($cr->[0]{t}, max(map { $_->{t_reply_end} } @done));
            my $wall  = $to - $from;
            my $spans = sub {
                return merge_ranges(map { [max($from, $_->[0]), min($to, $_->[1])] } @_);
            };
            my @leaving  = $spans->(map { [$_->{t},       $_->{t_req_end}] } grep { $_->{data_bytes} } @{$cr});
            my @arriving = $spans->(map { [$_->{t_reply}, $_->{t_reply_end}] } @done);
            my @waiting  = $spans->(map { [$_->{start},   $_->{t_reply}] } @done);

            # the parts share the wall out: an instant is leaving, else arriving, else waiting
            my @secs = (
                        ranges_minus(\@waiting,  [merge_ranges(@leaving, @arriving)]),
                        ranges_minus(\@arriving, \@leaving),
                        ranges_minus(\@leaving,  []),
            );
            push @secs, max(0, $wall - sum(@secs));

            # the round trips of the requests whose waits are counted
            my $n = flights(\@done);
            my ($rt, $exact) = @{$rt{$conn}};
            push @figures,
              [
               $ph->[0], $conn, scalar @{$cr}, $wall, @secs, $n,
               defined $rt ? $n * $rt : undef,
               $exact, sum(0, map { $_->{wait_us} } @done) / 1e6
              ];
        }
    }
    return @figures;
}

# each phase's row for the connection "all": its own wall time and the sums of
# the rest, the round trips only where every connection has a round trip
sub phase_totals {
    my ($rows, @figures) = @_;
    my @totals;
    for my $ph (phases_of($rows)) {
        my @f   = grep { $_->[0] eq $ph->[0] } @figures or next;
        my $col = sub {
            my ($i) = @_;
            return sum(0, map { $_->[$i] // 0 } @f);
        };
        push @totals,
          [
           $ph->[0], 'all', scalar @{$ph->[1]}, phase_wall($ph->[1]), (map { $col->($_) } 4 .. 8),
           (grep { !defined $_->[9] } @f) ? undef : $col->(9),
           (grep { !$_->[10] } @f)        ? 0     : 1
          ];
    }
    return @totals;
}

# per phase and connection: where the time went, its round trips and what set the pace
sub verdicts {
    my ($conns, $rows, $out) = @_;
    my %why = map {
        $_->{label} => $_->{client}{syn_again}
          ? 'the client sent its SYN again'
          : 'the connection began before the capture'
    } @{$conns};
    for my $f (phase_figures($conns, $rows)) {
        my ($phase, $conn, $n, $wall, @secs) = @{$f};
        my ($flights, $net, $exact, $waits) = splice(@secs, 4);
        push @{$out}, sprintf('== phase %s, connection %s: %d requests in %.3f s', $phase, $conn, $n, $wall);
        my $share = sub { $wall > 0 ? 100 * $_[0] / $wall : 0 };
        push @{$out}, sprintf('   %-48s %9.3f s %4.0f%%', $PARTS[$_], $secs[$_], $share->($secs[$_])) for 0 .. $#PARTS;
        if (defined $net) {

            my $most = $exact ? '' : 'at most ';
            push @{$out},
              sprintf(
                      '   round trips: %d flights of requests, %s%.2f ms each: %s%.3f s, %.0f%% of the waiting%s',
                      $flights, $most,
                      $flights ? 1e3 * $net / $flights : 0,
                      $most, $net,
                      $waits > 0 ? min(100, 100 * $net / $waits) : 0,
                      $exact     ? '' : " (the fastest ACK of the client's data; $why{$conn})"
              );
        } else {
            push @{$out},
              sprintf(
                      "   round trips: %d flights of requests; the link's round trip is unknown, as %s",
                      $flights, $why{$conn}
              );
        }
        my $top = 0;
        for my $i (1 .. $#secs) {
            $top = $i if $secs[$i] > $secs[$top];
        }
        push @{$out}, '   verdict: ' . sprintf($VERDICTS[$top], $share->($secs[$top]));
    }
    return;
}

# per connection: what each end sent, its windows and the link's round trip
sub tcp_health {
    my ($conns, $out) = @_;
    for my $conn (@{$conns}) {
        my ($c, $s) = @{$conn}{qw(client server)};
        next unless $c->{segments} || $s->{segments};
        push @{$out}, "== TCP, connection $conn->{label}";
        for my $side (['client', $c, 'resent'], ['server', $s, 'arrived late or twice']) {
            my ($name, $x, $again) = @{$side};
            push @{$out},
              sprintf(
                      '   %s sent %.2f MiB in %d data segments, %d %s (%.2f%%), %d zero windows advertised',
                      $name, $x->{bytes} / 1048576,
                      $x->{segments}, $x->{retrans}, $again, $x->{segments} ? 100 * $x->{retrans} / $x->{segments} : 0,
                      $x->{zero_windows}
              );
        }
        if (@{$c->{rtts}}) {
            push @{$out},
              sprintf(
                      "   round trip, client data to the server's ACK: smallest %.2f ms, median %.2f ms, %d samples",
                      min(@{$c->{rtts}}) * 1e3,
                      pct($c->{rtts}, 50) * 1e3,
                      scalar @{$c->{rtts}}
              );
        }
        my ($rt, $exact) = round_trip($conn);
        push @{$out}, sprintf('   handshake round trip: %.2f ms', $rt * 1e3)                if $exact;
        push @{$out}, '   the client sent its SYN again: the handshake gives no round trip' if $c->{syn_again};
        if (defined $c->{wscale} && defined $s->{wscale}) {
            push @{$out},
              sprintf(
                      '   MSS: client %s, server %s; window scale: client %d, server %d',
                      $c->{mss} // 'unknown',
                      $s->{mss} // 'unknown',
                      $c->{wscale}, $s->{wscale}
              );
            push @{$out},
              sprintf(
                      "   client sends that filled the server's window, an estimate: %d of %d",
                      $c->{at_window}, $c->{sends}
              );
        } else {
            push @{$out},
              '   the connection began before the capture: window sizes unknown (start the capture before the '
              . 'mount, -l, to see them)';
        }
    }
    return;
}

# per connection: what the server asked of the client, its tickles aside
sub server_asks {
    my ($conns, $out) = @_;
    my @lines;
    for my $conn (@{$conns}) {
        my $asked = $conn->{server_requests} || {};
        my @names = grep { $_ ne 'DSITickle' } sort keys %{$asked};
        push @lines, "   $conn->{label}: " . join(', ', map {"$_ $asked->{$_}"} @names) if @names;
    }
    push @{$out}, "== the server's requests to the client", @lines if @lines;
    return;
}

# per phase: the reads and writes by size, order and fork, and the requests in flight
sub transfers {
    my ($rows, $out) = @_;
    for my $ph (phases_of($rows)) {
        my ($phase, $rs) = @{$ph};
        push @{$out}, "== transfers, phase $phase";
        my $wall = phase_wall($rs);
        for my $kind (['reads', 27, 60], ['writes', 33, 61]) {
            my ($name, @cmds) = @{$kind};
            my %is = map  { $_ => 1 } @cmds;
            my @xs = grep { defined $_->{afp} && $is{$_->{afp}} } @{$rs};
            if (!@xs) {
                push @{$out}, "   $name: none";
                next;
            }
            my @sizes = map { $name eq 'reads' ? $_->{reply_bytes} || 0 : $_->{data_bytes} } @xs;
            my %hist;
            for my $n (@sizes) {
                $hist{(first { !defined $_->[0] || $n < $_->[0] } @SIZES)->[1]}++;
            }

            # a fork's first transfer has nothing to follow
            my ($seq, $later, %last) = (0, 0);
            for my $i (0 .. $#xs) {
                my $r = $xs[$i];
                next unless defined $r->{offset};
                my $key = join(' ', $r->{conn}, $r->{refnum} // '');
                if (exists $last{$key}) {
                    $later++;
                    $seq++ if $last{$key} == $r->{offset};
                }
                $last{$key} = $r->{offset} + $sizes[$i];
            }
            my %forks;
            $forks{$_->{fork} || 'unknown'}++ for @xs;
            my $nforks = keys %last;
            my $mib    = sum(0, @sizes) / 1048576;
            push @{$out},
              sprintf(
                     '   %s: %d on %d fork%s, %.2f MiB, %.1f MiB/s over the phase; sizes %s; sequential %d of %d later '
                   . '%s on a fork; forks %s',
                   $name,
                   scalar @xs,
                   $nforks,
                   $nforks == 1 ? '' : 's',
                   $mib,
                   $wall > 0 ? $mib / $wall : 0,
                   join(', ', map {"$_->[1] $hist{$_->[1]}"} grep { $hist{$_->[1]} } @SIZES),
                   $seq, $later, $name,
                   join(', ', map {"$_ $forks{$_}"} sort keys %forks)
              );
        }
        my @events =
          sort { $a->[0] <=> $b->[0] || $a->[1] <=> $b->[1] }
          map { ([$_->{t}, 1], [$_->{t_done} || $_->{t_reply_end} || $_->{t}, -1]) } @{$rs};
        my ($depth, $top, $busy, $weighted, $prev) = (0, 0, 0, 0);
        for my $e (@events) {
            my ($t, $step) = @{$e};
            if (defined $prev && $depth > 0) {
                $busy     += $t - $prev;
                $weighted += $depth * ($t - $prev);
            }
            $depth += $step;
            $top  = max($top, $depth);
            $prev = $t;
        }
        push @{$out},
          sprintf('   requests in flight: at most %d, %.1f on average while any was', $top,
                  $busy ? $weighted / $busy : 0);
    }
    return;
}

# per connection the capture saw start: the times to its session, login and volume opens
sub logins {
    my ($conns, $rows, $out) = @_;
    my %by;
    push @{$by{$_->{conn}}}, $_ for @{$rows};
    for my $conn (@{$conns}) {
        my @rs     = @{$by{$conn->{label}} || []};
        my @opened = grep { $_->{cmd} eq 'DSIOpenSession' && defined $_->{t_reply} } @rs;
        next unless @opened;
        my $t0    = $conn->{client}{syn} || $opened[0]{t};
        my @parts = (sprintf('session open %.1f ms', ($opened[0]{t_reply} - $t0) * 1e3));
        my @ls    = grep { defined $_->{afp} && $LOGINS{$_->{afp}} } @rs;
        if (@ls) {
            push @parts,
              sprintf(
                      'login %.1f ms in %d request%s, result %s',
                      (($ls[-1]{t_reply_end} || $ls[-1]{t}) - $ls[0]{t}) * 1e3,
                      scalar @ls, @ls == 1 ? '' : 's', $ls[-1]{result} // 'none'
              );
        }
        my @vols = grep { defined $_->{afp} && $_->{afp} == 24 && defined $_->{t_reply} } @rs;
        push @parts,  sprintf('first volume open %.1f ms', ($vols[0]{t_reply} - $t0) * 1e3) if @vols;
        push @{$out}, "   $conn->{label}, from its first packet: " . join('; ', @parts);
    }
    return;
}

# ---- counters ----

sub is_count {
    my ($s) = @_;
    return defined $s && $s =~ /\A\d+\z/a;
}

my %ONE_VALUE = map { $_ => 1 } qw(pid.status pid.io vmstat if);

# the /proc files of a snapshot, each after its '== FILE' line, as integers by prefixed name
sub load_linux {
    my ($text) = @_;
    my (%v, $prefix, %header);
    for my $line (lines($text)) {
        if (substr($line, 0, 3) eq '== ') {
            $prefix = trim(substr($line, 3));
            next;
        }
        my @f = split ' ', $line;
        next if !@f || !defined $prefix;
        if ($prefix eq 'snmp' || $prefix eq 'netstat') {

            # a header line, then its values, each led by the protocol
            if (!$header{$f[0]} || @{$header{$f[0]}} != @f) {
                $header{$f[0]} = \@f;
                next;
            }
            my $head = delete $header{$f[0]};
            for my $i (1 .. $#f) {
                $v{"$f[0]$head->[$i]"} = 0 + $f[$i] if $f[$i] =~ /\A-?\d+\z/a;
            }
        } elsif (index($prefix, 'pressure.') == 0) {
            for my $kv (@f[1 .. $#f]) {
                my ($k, $val) = split /=/, $kv, 2;
                $v{"$prefix.$f[0].total_us"} = 0 + $val if $k eq 'total' && is_count($val);
            }
        } elsif ($prefix eq 'pid.stat') {

            # comm may hold spaces: the fields after it count from ")"
            my @rest = split ' ', substr($line, rindex($line, ')') + 1);
            if (@rest > 12 && is_count($rest[11]) && is_count($rest[12])) {
                $v{'pid.utime_ticks'} = 0 + $rest[11];
                $v{'pid.stime_ticks'} = 0 + $rest[12];
            }
        } elsif ($prefix eq 'pid.threads') {

            # a thread's ID, then its voluntary and its other switches
            if (@f == 3 && !grep { !is_count($_) } @f) {
                $v{"thread.$f[0].voluntary"}    = 0 + $f[1];
                $v{"thread.$f[0].nonvoluntary"} = 0 + $f[2];
            }
        } elsif ($ONE_VALUE{$prefix} && @f >= 2) {
            (my $k = $f[0]) =~ s/:+\z//;
            $v{"$prefix.$k"} = 0 + $f[1] if is_count($f[1]);
        } elsif ($prefix eq 'pid.fds' && is_count($f[0])) {
            $v{'pid.fds'} = 0 + $f[0];
        }
    }
    return \%v;
}

# FreeBSD netstat -s lines, by their wording with digits as N
sub load_netstat_s {
    my ($text) = @_;
    my %v;
    for my $line (lines($text)) {
        my $s = trim($line);
        next unless $s =~ /\A(\d+)/a;
        my $n = $1;
        $s =~ s/\d+/N/ga;
        $v{"tcp $s"} = 0 + $n;
    }
    return \%v;
}

# the numeric columns, counted from the right, of the table row whose first field is key_col
sub load_table {
    my ($text, $key_col) = @_;
    my @lines = map { [split ' ', $_] } grep {/\S/} lines($text);
    return {} if @lines < 2;
    my @head = @{shift @lines};

    # the link-level row counts every address family
    my @rows = sort { link_row($b) <=> link_row($a) } grep { $_->[0] eq $key_col } @lines;
    return {} unless @rows;
    my @f = @{$rows[0]};
    my %v;
    for my $i (1 .. min(scalar @head, scalar @f)) {
        last unless is_count($f[-$i]);
        $v{"if.$head[-$i]"} = 0 + $f[-$i];
    }
    return \%v;
}

sub link_row {
    my ($f) = @_;
    return @{$f} > 2 && index($f->[2], '<Link') == 0 ? 1 : 0;
}

# FreeBSD procstat -r lines: times in seconds, counts as integers
sub load_rusage {
    my ($text) = @_;
    my %v;
    for my $line (lines($text)) {
        next unless $line =~ /^\s*\d+\s+\S+\s+(.+?)\s{2,}(\S+)(?:\s+KB)?\s*$/;
        my ($name, $val) = (trim($1), $2);
        if ($val =~ /\A(\d+):(\d+):(\d+(?:\.\d+)?)\z/a) {
            $v{"rusage.$name s"} = $1 * 3600 + $2 * 60 + $3;
        } elsif (is_count($val)) {
            $v{"rusage.$name"} = 0 + $val;
        }
    }
    return \%v;
}

my @WATCH = (
             ['Tcp',         'TCP, system-wide'],
             ['tcp ',        'TCP, system-wide'],
             ['if.',         'the interface'],
             ['vmstat.pg',   'memory'],
             ['vmstat.pswp', 'memory'],
             ['pressure.',   'pressure stalls'],
             ['pid.',        'the followed daemon'],
             ['rusage.',     'the followed daemon'],
);
my %LEVELS = map { $_ => 1 } qw(pid.status.VmRSS pid.status.Threads pid.fds), 'rusage.maximum RSS';
my @TCP_WORDS = (
                 'retrans', 'persist', 'window probe', 'zero window', 'duplicate ack', 'out-of-order',
                 'timeout', 'drop',    'Retrans',      'ZeroWindow',  'Timeouts',      'LossProbe',
                 'Drop',    'OFO',     'InErrs',       'OutSegs',     'InSegs',        'DelayedACK',
);

# changes over the run, grouped; levels show before and after
sub counter_report {
    my ($before, $after, $out) = @_;
    my @rows;
    for my $name (sort grep { exists $after->{$_} } keys %{$before}) {
        my $w = first { index($name, $_->[0]) == 0 } @WATCH or next;
        next if $w->[1] eq 'TCP, system-wide' && !grep { index($name, $_) >= 0 } @TCP_WORDS;
        my $delta = $after->{$name} - $before->{$name};
        if ($LEVELS{$name}) {
            push @rows, [$w->[1], $name, "$before->{$name} -> $after->{$name}"];
        } elsif ($delta) {

            # the only fractional counters are times, named "... s"
            push @rows, [$w->[1], $name, sprintf($name =~ / s\z/ ? '%+.3f' : '%+d', $delta)];
        }
    }
    my %done;
    for my $group (grep { !$done{$_}++ } map { $_->[1] } @WATCH) {
        my @lines = grep { $_->[0] eq $group } @rows;
        next unless @lines;
        push @{$out}, "== $group", map { sprintf('   %-52s %s', $_->[1], $_->[2]) } @lines;
    }

    # a process that ended has no figures after the run
    my $d = sub {
        my $n = 0;
        $n += exists $before->{$_} && exists $after->{$_} ? $after->{$_} - $before->{$_} : 0 for @_;
        return $n;
    };
    my $cpu_line = 'the followed daemon: %.2f s on CPU (%.2f s user, %.2f s system), %d voluntary and %d involuntary '
      . 'context switches';

    # Linux counts switches per thread: one that began in the run counts from
    # nothing, and one that ended took its count with it
    my $switches = sub {
        my ($kind) = @_;
        return sum(0, map { $after->{$_} - ($before->{$_} // 0) } grep {/\Athread\.\d+\.\Q$kind\E\z/} keys %{$after});
    };
    if (my $ticks = $d->('pid.utime_ticks', 'pid.stime_ticks')) {
        my $hz = POSIX::sysconf(POSIX::_SC_CLK_TCK()) || 100;
        push @{$out},
          sprintf(
                  "$cpu_line of its threads",
                  $ticks / $hz,
                  $d->('pid.utime_ticks') / $hz,
                  $d->('pid.stime_ticks') / $hz,
                  $switches->('voluntary'), $switches->('nonvoluntary')
          );
    }
    if (my $cpu = $d->('rusage.user time s', 'rusage.system time s')) {
        push @{$out},
          sprintf(
                  $cpu_line,
                  $cpu,
                  $d->('rusage.user time s'),
                  $d->('rusage.system time s'),
                  $d->('rusage.voluntary context switches'),
                  $d->('rusage.involuntary context switches')
          );
    }
    return;
}

# ---- traces ----

# the sum of the numbers re captures; re carries its own /m
sub map_sum {
    my ($text, $re) = @_;
    my $n = 0;
    $n += $1 while $text =~ /$re/g;
    return $n;
}

# what DTrace's messages say it dropped: "dtrace: N drops on CPU C" and the
# like, on its error stream
sub trace_drops {
    my ($messages, $out) = @_;
    my $n = map_sum($messages // '', qr/^dtrace: (\d+) (?:[a-z ]+ )?drops?\b/m);
    push @{$out}, "   the trace dropped $n records for want of room: its calls, requests and totals miss some" if $n;
    return $n;
}

# the events bpftrace's text says it lost
sub lost_events {
    my ($text) = @_;
    return map_sum($text // '', qr/^Lost (\d+) events/m);
}

# a -t trace's operations: the calls, the time and where it went per operation,
# and the slowest ones; from bpftrace's maps or DTrace's OPT lines
sub operations_report {
    my ($text, $out, $kind) = @_;
    $text //= '';
    my @names = qw(n ns waitns oncpu asleep runnable);
    my %at;
    @at{@names} = 0 .. $#names;
    my %op;
    $op{$2}[$at{$1}] += $3 while $text =~ /^\@(n|ns|waitns|oncpu|asleep|runnable)\[([^\]]*)\]: (\d+)$/mg;
    my @fields = map { [split ' ', $_] } grep {/\A\s*(?:OPT|SLOW)\s/} lines($text);

    for my $f (grep { @{$_} == 8 && $_->[0] eq 'OPT' } @fields) {
        $op{$f->[1]}[$_ - 2] += $f->[$_] for 2 .. 7;
    }
    return unless %op;
    my $of  = sub { $op{$_[0]}[$_[1]] // 0 };
    my @ops = sort { $of->($b, 1) <=> $of->($a, 1) || $a cmp $b } keys %op;
    push @{$out},
      sprintf(
              "== %s trace of the daemon's operations: %d operations, %.3f s in them",
              $kind,
              sum(0, map { $of->($_, 0) } @ops),
              sum(0, map { $of->($_, 1) } @ops) / 1e9
      ),
      sprintf(
              '   %-22s %7s %10s %12s %10s %10s %12s',
              qw(operation calls time_ms in_waits_ms on_cpu_ms asleep_ms runnable_ms)
      );
    for my $name (@ops) {
        push @{$out},
          sprintf(
                  '   %-22s %7d %10.1f %12.1f %10.1f %10.1f %12.1f',
                  $name, $of->($name, 0), map { $of->($name, $_) / 1e6 } 1 .. 5
          );
    }
    if (my $lost = lost_events($text)) {
        push @{$out}, "   the trace lost $lost events: its records of calls miss some; the totals do not";
    }
    my @slow = sort { $b->[3] <=> $a->[3] } grep { @{$_} == 8 && $_->[0] eq 'SLOW' } @fields;
    splice(@slow, 5) if @slow > 5;
    push @{$out},
      map {
          sprintf(
                  '   slow: %8.0f us %-18s %d us in waits for replies, %d on CPU, %d asleep, %d runnable',
                  @{$_}[3, 2, 4 .. 7]
          )
      } @slow;
    return;
}

# a -s trace's system calls: their count and time, the longest first
sub syscall_totals {
    my ($text, $out, $kind) = @_;
    $text //= '';
    my ($calls, $ns) = (counter(), counter());
    for my $line (lines($text)) {
        my @f = split ' ', $line;
        next unless @f == 4 && $f[0] eq 'SYS';
        bump($calls, $f[1], $f[2]);
        bump($ns,    $f[1], $f[3]);
    }
    while ($text =~ /^\@(n|ns)\[tracepoint:syscalls:sys_exit_(\w+)\]: (\d+)$/mg) {
        bump($1 eq 'n' ? $calls : $ns, $2, $3);
    }
    return unless @{$calls->{order}};
    push @{$out},
      sprintf(
              '== %s system calls of the traced daemon: %d calls, %.3f s',
              $kind, sum(0, values %{$calls->{n}}), sum(0, values %{$ns->{n}}) / 1e9
      );
    for my $name (most_common($ns, 8)) {
        push @{$out}, sprintf('   %-24s %9d calls %9.3f s', $name, $calls->{n}{$name} // 0, $ns->{n}{$name} / 1e9);
    }
    return;
}

# ---- the mount's transfers, from a trace's records ----

# the union of [from, to) ranges: sorted, none touching another
sub merge_ranges {
    my @merged;
    for my $r (sort { $a->[0] <=> $b->[0] } grep { $_->[1] > $_->[0] } @_) {
        if (@merged && $r->[0] <= $merged[-1][1]) {
            $merged[-1][1] = max($merged[-1][1], $r->[1]);
        } else {
            push @merged, [@{$r}];
        }
    }
    return @merged;
}

# the bytes of the merged ranges $have that the merged ranges $taken lack
sub ranges_minus {
    my ($have, $taken) = @_;
    my ($n,    $i)     = (0, 0);
    for my $h (@{$have}) {
        $n += $h->[1] - $h->[0];

        # both are in order: what ends before this range ends before the next ones too
        $i++ while $i < @{$taken} && $taken->[$i][1] <= $h->[0];
        for (my $j = $i ; $j < @{$taken} && $taken->[$j][0] < $h->[1] ; $j++) {
            $n -= min($h->[1], $taken->[$j][1]) - max($h->[0], $taken->[$j][0]);
        }
    }
    return $n;
}

# (calls, requests, offset) of a -t trace's CALL, SEND and CLOCK lines: times
# in seconds, offset what the trace's clock lacks of the capture's, or undef
sub read_events {
    my (@texts) = @_;
    my (@calls, @sends, $offset);
    for my $line (map { lines($_) } @texts) {
        my $f = [split ' ', $line];
        next unless @{$f};
        my @n = grep { looks_like_number($_) } @{$f};
        if ($f->[0] eq 'CALL' && @{$f} == 9 && @n >= 6 && $f->[5] =~ /\A[0-9a-fA-F]+\z/) {
            push @calls,
              {
               op     => $f->[1],
               t0     => $f->[2] / 1e9,
               t1     => $f->[3] / 1e9,
               tid    => $f->[4],
               fp     => lc $f->[5],
               offset => 0 + $f->[6],
               size   => 0 + $f->[7],
               ret    => 0 + $f->[8]
              };
        } elsif ($f->[0] eq 'SEND' && @{$f} == 7 && @n == 5) {
            push @sends,
              {
               kind  => $f->[1], t => $f->[2] / 1e9, tid => $f->[3], fork => 0 + $f->[4], offset => 0 + $f->[5],
               count => 0 + $f->[6]
              };
        } elsif ($f->[0] eq 'CLOCK' && @{$f} == 3 && @n == 2 && !defined $offset) {
            $offset = ($f->[2] - $f->[1]) / 1e9;
        }
    }
    @calls = sort { $a->{t0} <=> $b->{t0} } @calls;
    @sends = sort { $a->{t}  <=> $b->{t} } @sends;
    return (\@calls, \@sends, $offset);
}

# give each call and request its file: a call's by its handle and the closes
# before it, a request's by the call around it, its fork or the bytes it carries
sub tie_events {
    my ($calls, $sends) = @_;
    my (%closes, %by_tid, %life, %forks, %gen, %paired);
    push @{$closes{$_->{fp}}}, $_->{t1} for grep { $_->{op} eq 'close' } @{$calls};
    @{$_} = sort { $a <=> $b } @{$_} for values %closes;
    for my $c (@{$calls}) {

        # the calls come by start time: a handle's closes before one only grow
        my ($ends, $gen) = ($closes{$c->{fp}} || [], $gen{$c->{fp}} // 0);
        $gen++ while $gen < @{$ends} && $ends->[$gen] <= $c->{t0};
        $c->{file} = "$c->{fp}." . ($gen{$c->{fp}} = $gen);
        push @{$by_tid{$c->{tid}}}, $c;
        my $l = $life{$c->{file}} ||= [$c->{t0}, 9**9**9];
        $l->[1] = $c->{t1} if $c->{op} eq 'close';
    }
    my %at;
    for my $s (@{$sends}) {
        my $list = $by_tid{$s->{tid}} || [];
        my $i    = $at{$s->{tid}} // 0;
        $i++ while $i < $#{$list} && $list->[$i + 1]{t0} <= $s->{t};
        $at{$s->{tid}} = $i;

        # the innermost call around the request: a close flushes inside itself
        for my $j (reverse(max(0, $i - 8) .. min($i, $#{$list}))) {
            my $c = $list->[$j];
            next unless $c->{t0} <= $s->{t} && $s->{t} <= $c->{t1};
            $s->{file} = $c->{file};
            $s->{call} = $c;
            push @{$forks{$s->{fork}}}, $c->{file} unless $paired{"$s->{fork} $c->{file}"}++;
            last;
        }
    }
    my %tied = map { $_ => 1 } map { @{$_} } values %forks;
    for my $s (grep { !defined $_->{file} } @{$sends}) {
        my @files = grep { $life{$_}[0] <= $s->{t} && $s->{t} <= $life{$_}[1] } @{$forks{$s->{fork}} || []};
        if (!@files && $s->{kind} eq 'write') {
            my %carried = map { $_->{file} => 1 }
              grep {
                     $_->{op} eq 'write'
                  && !$tied{$_->{file}}
                  && $_->{t1} <= $s->{t}
                  && $s->{t} <= $life{$_->{file}}[1]
                  && $_->{offset} <= $s->{offset}
                  && $s->{offset} < $_->{offset} +
                  $_->{ret}
              } @{$calls};
            @files = keys %carried;
            next unless @files == 1;
            push @{$forks{$s->{fork}}}, $files[0];
            $tied{$files[0]} = 1;
        }
        $s->{file} = (sort { $life{$b}[0] <=> $life{$a}[0] } @files)[0] if @files;
    }
    return;
}

sub spread {
    my ($values, $scale, $unit) = @_;
    return
      sprintf(
              'median %.1f %s, 90th percentile %.1f %s, longest %.1f %s',
              map { ($_ * $scale, $unit) } pct($values, 50), pct($values, 90), max(@{$values})
      );
}

# per phase, the mount's calls beside the requests sent for them: how long
# written bytes waited in the daemon, and which reads needed no request
sub mount_transfers {
    my ($calls, $sends, $offset, $rows, $out, $marks, $unsure) = @_;
    return unless @{$calls} || @{$sends};
    tie_events($calls, $sends);

    # the phases' starts on the trace's clock, and the capture's rows by the trace's key
    my (@starts, %queue, %conns);
    if (defined $offset) {
        @starts = map { [$_->[0] - $offset, $_->[1]] } @{$marks || []};
        for my $r (@{$rows}) {
            next
              unless defined $r->{afp}
              && defined $r->{refnum}
              && defined $r->{offset}
              && $r->{afp} =~ /\A(27|33|60|61)\z/;
            my $kind = $r->{afp} == 27 || $r->{afp} == 60 ? 'read' : 'write';
            my $key  = join(' ', $kind, $r->{refnum}, $r->{offset}, $r->{count});
            push @{$queue{$key}}, $r;
            $conns{$key}{$r->{conn}} = 1;
        }
    }
    my $phase_at = sub {
        my ($t) = @_;
        my $phase = 'all';
        for my $s (@starts) {
            last if $s->[0] > $t;
            $phase = $s->[1];
        }
        return $phase;
    };

    # the capture and the trace may each lack what the other holds: a send is
    # given a request only where matching forwards and backwards agree on it
    my (%sent, %row);
    push @{$sent{join(' ', @{$_}{qw(kind fork offset count)})}}, $_ for @{$sends};
    my @both = grep { $sent{$_} } keys %queue;

    # where both lost records, a pair the two passes agree on may be wrong: none is made
    for my $key ($unsure ? () : @both) {
        my ($list, $left) = ($sent{$key}, $queue{$key});
        my $before = sub { $list->[$_[0]]{t} <= $left->[$_[1]]{t} - $offset + CLOCK_SLACK };
        my ($i, @first) = (0);
        for my $j (0 .. $#{$left}) {
            $first[$j] = $i++ if $i <= $#{$list} && $before->($i, $j);
        }
        $i = $#{$list};
        for my $j (reverse 0 .. $#{$left}) {
            $i-- while $i >= 0 && !$before->($i, $j);
            last if $i < 0;

            $row{$list->[$i]} = $left->[$j] if defined $first[$j] && $first[$j] == $i;
            $i--;
        }
    }
    my $alike = 0;
    for my $s (@{$sends}) {
        $s->{phase} = $phase_at->($s->{t});
        my $key = join(' ', $s->{kind}, $s->{fork}, $s->{offset}, $s->{count});

        # the capture holds every connection, the trace one daemon's: a
        # request that two connections sent alike takes neither one's reply
        if (keys %{$conns{$key} || {}} > 1) {
            $alike++;
            next;
        }
        my $r = $row{$s} or next;
        $s->{replied} = $r->{t_reply} - $offset if defined $r->{t_reply};

        # a read's reply holds the bytes it got, which may be fewer
        $s->{got} = min($s->{count}, $r->{reply_bytes}) if $s->{kind} eq 'read' && defined $r->{reply_bytes};
    }
    $_->{phase} = $phase_at->($_->{t0}) for @{$calls};

    my (%wrote, %asked, %took);
    push @{$wrote{$_->{file}}}, $_ for grep { $_->{op} eq 'write'  && $_->{ret} > 0 } @{$calls};
    push @{$asked{$_->{file}}}, $_ for grep { $_->{kind} eq 'read' && defined $_->{file} } @{$sends};
    push @{$took{$_->{file}}}, [$_->{offset}, $_->{offset} + $_->{ret}]
      for grep { $_->{op} eq 'read' && $_->{ret} > 0 } @{$calls};

    my %seen;
    for my $phase (
                   grep { !$seen{$_}++ }
                   map { $_->{phase} } sort { ($a->{t0} // $a->{t}) <=> ($b->{t0} // $b->{t}) } @{$calls}, @{$sends}
    ) {
        push @{$out}, "== the mount's transfers, phase $phase";
        my @w  = grep { $_->{phase} eq $phase && $_->{op} eq 'write' && $_->{ret} > 0 } @{$calls};
        my @ws = grep { $_->{phase} eq $phase && $_->{kind} eq 'write' } @{$sends};
        if (!@w && !@ws) {
            push @{$out}, '   writes: none';
        } else {
            my @sizes = map { $_->{count} } @ws;
            push @{$out},
              sprintf(
                      '   writes: %d calls for %d bytes; %d requests%s',
                      scalar @w,
                      sum(0, map { $_->{ret} } @w),
                      scalar @ws,
                      @sizes
                      ? sprintf(' of %d bytes at the median, %d to %d', pct(\@sizes, 50), min(@sizes), max(@sizes))
                      : ''
              );
            my (@held, @until_reply, $loose);
            for my $s (@ws) {
                my $c = defined $s->{file}
                  ? first {
                      $_->{t0} <= $s->{t} && $_->{offset} <= $s->{offset} && $s->{offset} < $_->{offset} + $_->{ret}
                  }
                  reverse @{$wrote{$s->{file}} || []}
                  : undef;
                # an append leaves with an offset from the fork's end: the
                # write it left inside is its own
                my $in = $s->{call};
                $c ||= $in if $in && $in->{op} eq 'write' && $in->{ret} > 0;
                if (!$c) {
                    $loose++;
                    next;
                }
                next if $s->{t} <= $c->{t1};
                push @held,        $s->{t} - $c->{t1};
                push @until_reply, $s->{replied} - $c->{t1} if defined $s->{replied};
            }
            push @{$out},
              sprintf(
                      '   %d of the requests left after the call that brought their first byte had returned',
                      scalar @held
              );
            push @{$out}, '   that byte waited in the daemon: ' . spread(\@held, 1e3, 'ms')     if @held;
            push @{$out}, '   and until its reply arrived: ' . spread(\@until_reply, 1e3, 'ms') if @until_reply;
            push @{$out}, "   $loose requests carried bytes of no call the trace recorded"      if $loose;
        }
        my @r  = grep { $_->{phase} eq $phase && $_->{op} eq 'read' && $_->{ret} > 0 } @{$calls};
        my @rs = grep { $_->{phase} eq $phase && $_->{kind} eq 'read' } @{$sends};
        if (!@r && !@rs) {
            push @{$out}, '   reads: none';
            next;
        }
        push @{$out},
          sprintf(
                  '   reads: %d calls, %d bytes delivered; %d requests for %d bytes',
                  scalar @r,
                  sum(0, map { $_->{ret} } @r),
                  scalar @rs,
                  sum(0, map { $_->{count} } @rs)
          );

        # a call that asked for bytes of its own was not answered by earlier requests
        my %own;
        for my $s (grep { $_->{call} } @rs) {
            my $c = $s->{call};
            $own{$c} = 1 if $s->{offset} < $c->{offset} + $c->{ret} && $c->{offset} < $s->{offset} + $s->{count};
        }
        my ($ahead, %ranges, %next) = (0);
        for my $c (@r) {
            my $list = $asked{$c->{file}} || [];
            my $i    = $next{$c->{file}} // 0;
            my @new;
            push @new, $list->[$i++] while $i < @{$list} && $list->[$i]{t} < $c->{t0};
            $next{$c->{file}} = $i;
            # a reply that brought fewer bytes than asked answers no call past them
            $ranges{$c->{file}} = [
                                   merge_ranges(@{$ranges{$c->{file}} || []},
                                                map { [$_->{offset}, $_->{offset} + ($_->{got} // $_->{count})] } @new)
              ]
              if @new;
            next if $own{$c};
            $ahead++
              if first { $_->[0] <= $c->{offset} && $c->{offset} + $c->{ret} <= $_->[1] } @{$ranges{$c->{file}} || []};
        }
        push @{$out}, "   $ahead of the calls were answered by bytes asked for before they began";
        my $unread = 0;
        my %files  = map { $_->{file} => 1 } grep { defined $_->{file} } @rs;
        for my $file (sort keys %files) {
            my @have = merge_ranges(map  { [$_->{offset}, $_->{offset} + ($_->{got} // $_->{count})] }
                                    grep { $_->{phase} eq $phase } @{$asked{$file}});
            my @taken = merge_ranges(@{$took{$file} || []});
            $unread += ranges_minus(\@have, \@taken);
        }
        push @{$out}, "   $unread bytes were asked for and taken by no call";
    }
    push @{$out},
      "   $alike of the trace's requests were sent alike on more than one connection: no reply's time is theirs"
      if $alike;
    push @{$out}, '   the trace and the capture each lost records: no request is sure of its reply, and none is timed'
      if $unsure && @both;
    return;
}

my %STATE_NAMES = (
                   R => 'running or runnable',
                   S => 'asleep',
                   D => 'in uninterruptible sleep, mostly disk',
                   Z => 'exited',
                   T => 'stopped',
);

# the Linux sampler's counts: the share of each state and the commonest wait channels
sub samples_report {
    my ($text, $out) = @_;
    my @rows = map { [@{$_}[1, 2], 0 + $_->[3]] }
      grep { @{$_} == 4 && $_->[0] eq 'SAMPLE' && is_count($_->[3]) } map { [split ' ', $_] } lines($text);
    my $total = sum(0, map { $_->[2] } @rows) or return;
    push @{$out}, "== samples of the followed daemon's threads: $total";
    my $states = counter();
    bump($states, $_->[0], $_->[2]) for @rows;
    for my $state (most_common($states)) {
        push @{$out}, sprintf('   %-40s %5.1f%%', $STATE_NAMES{$state} // $state, 100 * $states->{n}{$state} / $total);
    }
    my @top = sort { $b->[2] <=> $a->[2] } @rows;
    splice(@top, 8) if @top > 8;
    push @{$out},
      map { sprintf('   %s on %-30s %5.1f%%', @{$_}[0, 1], 100 * $_->[2] / $total) } grep { $_->[0] ne 'R' } @top;
    return;
}

# ---- the client's daemons, mounts and status ----

# a mount daemon's socket as the client names it: the user's ID and a hash of the mount point
sub mount_socket {
    my ($uid, $mountpoint) = @_;
    require Math::BigInt;
    my $hash = Math::BigInt->new(5381);
    my $mask = Math::BigInt->from_hex('f' x (2 * ($Config{longsize} || 8)));

    # the client hashes the path's UTF-8 bytes in its unsigned long
    for my $byte (unpack('C*', enc($mountpoint))) {
        $hash = ((($hash << 5) + $hash) & $mask) ^ $byte;
    }
    return sprintf('/tmp/afp_server-%d-%s', $uid, substr($hash->as_hex(), 2));
}

sub unescape_octal {
    my ($s) = @_;
    $s =~ s/\\([0-7]{3})/chr oct $1/ge;
    return $s;
}

# the AFP mounts of a Linux mountinfo or a "mount -p" table, each
# [mount point, type, source, options]
sub read_mounts {
    my ($text) = @_;
    my @mounts;
    for my $line (lines($text)) {
        my @f = split ' ', $line;
        my ($dir, $type, $source, $opts);
        my $dash = first { $f[$_] eq '-' } 6 .. $#f;
        if (defined $dash && @f >= $dash + 3) {
            ($dir, $type, $source, $opts) = (@f[4, $dash + 1, $dash + 2], $f[5]);
        } elsif (@f >= 4) {
            ($source, $dir, $type, $opts) = @f[0 .. 3];
        } else {
            next;
        }
        next unless $type =~ /\Afuse(fs)?\.afpfs\z/ || ($type =~ /\Afuse(fs)?\z/ && $source =~ /\A[^@\s]*@[^:\s]+:./);
        push @mounts, [map { unescape_octal($_) } $dir, $type, $source, $opts];
    }
    return \@mounts;
}

# the client's daemons in a "pid uid command line" listing, each
# [pid, uid, role, socket, mount point]; a role is manager, mount or stateless
sub find_daemons {
    my ($ps, $mounts) = @_;
    my @daemons;
    for my $line (lines($ps)) {
        my ($pid, $uid, @argv) = split ' ', $line;
        next unless is_count($pid) && is_count($uid) && @argv;
        my $name = $argv[0] =~ s{.*/}{}r;
        if ($name eq 'afpsld') {
            push @daemons, [$pid, $uid, 'stateless', "/tmp/afp_sl-$uid", ''];
            next;
        }
        next unless $name eq 'afpfsd';
        my $at = first { $argv[$_] eq '--socket-id' || $argv[$_] eq '-s' } 1 .. $#argv;
        if (!defined $at || !defined $argv[$at + 1]) {
            push @daemons, [$pid, $uid, 'manager', "/tmp/afp_server-$uid", ''];
            next;
        }
        my $socket = $argv[$at + 1];
        my $mount  = first { mount_socket($uid, $_->[0]) eq $socket } @{$mounts};
        push @daemons, [$pid, $uid, 'mount', $socket, $mount ? $mount->[0] : ''];
    }
    return @daemons;
}

# the status lines whose value is the server's or the user's own text
my %STATUS_TEXT = map { $_ => 1 } 'connection', 'login message', 'type', 'signature', 'mounted';

# (figures, facts, names, who) of a daemon's status text: every counter as
# "scope\tname" => integer, and who each "server N" or "volume N" scope is
sub parse_status {
    my ($text) = @_;
    my (%figures, %facts, %names, %signature, %above, @scopes, $scope, $server);
    my %n = (server => 0, volume => 0);
    for my $line (lines($text)) {
        if ($line =~ /\A(Server|Volume) "(.*)"\z/) {
            my $kind = lc $1;
            $scope = "$kind " . ++$n{$kind};
            $names{$scope} = $2;
            push @scopes, $scope;
            $server        = $scope  if $kind eq 'server';
            $above{$scope} = $server if $kind eq 'volume';
            next;
        }
        next unless defined $scope && $line =~ /\A\s+([^:]+): ?(.*)\z/;
        my ($name, $rest) = (trim($1), trim($2));
        my $set = sub { $figures{"$scope\t$_[0]"} = 0 + $_[1] };

        # a line of the server's or the user's own text holds no figure, digits or not
        my $count = $STATUS_TEXT{$name} ? '' : $rest;
        if ($count =~ /\A\d+\z/a) {
            $set->($name, $count);
        } elsif ($count =~ /\A(\d+) ([a-z ]+): (\d+)\z/a) {
            $set->($name, $1);
            $set->($2,    $3);
        } elsif ($count =~ /\A\d+\(\w+\)/a) {
            $set->("$name $2", $1) while $count =~ /(\d+)\((\w+)\)/ga;
        } elsif ($count =~ /\A\d+ [A-Za-z]/a) {
            $set->("$name $2", $1) while $count =~ /(\d+) ([A-Za-z][A-Za-z ]*)/ga;
        }
        if ($name eq 'using AFP version' || $name eq 'type') {
            $facts{"$scope\t$name"} = $rest;
        } elsif ($name eq 'server UAMs' && $rest =~ /([^,]+?) \(used\)/) {
            $facts{"$scope\tUAM"} = trim($1);
        } elsif ($name eq 'mounted') {
            $names{"$scope mounted"} = $rest =~ s/ \(read only\)\z//r;
        } elsif ($name eq 'connection' || $name eq 'login message') {
            $names{"$scope $name"} = $rest;
        } elsif ($name eq 'signature' && $rest !~ /\A0*\z/) {

            # the client prints zeroes for a server that gave none
            $signature{$scope} = $rest;
        }
    }

    # a server is one by its name and signature, or its address without one;
    # a volume by its server and name; two alike by their order
    my (%who, %seen);
    for my $s (@scopes) {
        my ($address) = split ' ', $names{"$s connection"} // '';
        my $id =
          $s =~ /\Aserver/
          ? join("\t", 'server', $names{$s}, $signature{$s} // $address // '')
          : join("\t", 'volume', $who{$above{$s} // ''} // '', $names{$s});
        $who{$s} = "$id\t" . ++$seen{$id};
    }
    return (\%figures, \%facts, \%names, \%who);
}

# scope => label of a status text's servers and volumes, numbered in name order as two runs must agree
sub scope_labels {
    my ($names, $labels, $who) = @_;
    my $id = sub { $who->{$_[0]} // $_[0] };
    my (%show, %first);
    for my $scope (
                   sort { $names->{$a} cmp $names->{$b} || $id->($a) cmp $id->($b) }
                   grep {/\A(server|volume) \d+\z/} keys %{$names}
    ) {
        my ($kind) = split ' ', $scope;
        my $name   = $names->{$scope};

        # the first of a name has the name's label, as a mount's server has; another of that name its own
        my $key = ($first{"$kind\t$name"} //= $id->($scope)) eq $id->($scope) ? $name : "$name\t" . $id->($scope);
        $show{$scope} = label($labels->{$kind}, $key);
    }
    return \%show;
}

# the figures whose value does not count up over a run
my $LEVEL = qr/\A(in\ queue|id|quantum|attribs|cache\ entries|window\ \w+|transmit\ delay
    |(?:read-ahead\ windows|write-behind\ entries)\ \w+|(?:readahead|writebehind)\ requests)\z/x;

# the machine types a report shows: fixed words and short numbers, which
# hold none of a server's own text
my $KNOWN_TYPE = qr/\A(?:
      Netatalk \d{1,2} (?:\.\d{1,3}){0,3} (?:-?(?:dev|alpha|beta|rc)\d{0,2})?
    | Macintosh
    | (?:TimeCapsule|AirPort|Xserve) (?:\d{1,2},\d{1,3})?
    )\z/x;

# a daemon's status over the run per server and volume, and [scope, name,
# change] rows; $was and $is pair the two texts' scopes, which a join renumbers
sub status_changes {
    my ($before, $after, $facts, $show, $out, $rows, $was, $is) = @_;

    # every scope the status names: a server that is connecting has no figure yet
    my %scopes = map { $_ => 1 } (map { (split /\t/)[0] } keys %{$after}), keys %{$is || {}};
    my %then   = reverse %{$was || {}};
    for my $key (sort { ($a =~ /\Aserver/ ? 0 : 1) <=> ($b =~ /\Aserver/ ? 0 : 1) || $a cmp $b } keys %scopes) {
        my $scope = $show->{$key} // $key;

        # a row with no figure says the scope is there: compare counts a run's servers by these
        push @{$rows}, [$scope, '', ''];
        my $old   = $is ? $then{$is->{$key} // ''} : $key;
        my $first = sub { defined $old ? $before->{"$old\t$_[0]"} // 0 : 0 };
        push @{$out}, "   $scope: not in the status at the start, so its figures count from nothing"
          if !defined $old && %{$before};
        my @negotiated =
          map { $facts->{"$key\t$_->[0]"} ? "$_->[1] " . $facts->{"$key\t$_->[0]"} : () }
          (['using AFP version', 'AFP version'], ['UAM', 'UAM']);
        my $type = $facts->{"$key\ttype"};
        push @negotiated, 'type ' . ($type =~ $KNOWN_TYPE ? $type : 'other') if $type;
        push @negotiated, 'quantum ' . $after->{"$key\tquantum"}             if defined $after->{"$key\tquantum"};
        push @{$out},     "   $scope: " . join(', ', @negotiated)            if @negotiated;
        my (@requests, @others);

        for my $figure (sort grep { index($_, "$key\t") == 0 } keys %{$after}) {
            my $name  = (split /\t/, $figure)[1];
            my $delta = $after->{$figure} - $first->($name);
            next unless $delta;
            push @{$rows}, [$scope, $name, $delta];
            if ($name =~ /\Aafp[A-Z]\w*\z/) {
                push @requests, [$name, $delta];
            } elsif ($name =~ $LEVEL) {
                push @others, sprintf('%s %d -> %d', $name, $first->($name), $after->{$figure});
            } else {
                push @others, sprintf('%s %+d', $name, $delta);
            }
        }
        if (@requests) {
            @requests = sort { $b->[1] <=> $a->[1] || $a->[0] cmp $b->[0] } @requests;
            push @{$out},
              sprintf(
                      '   %s: %d requests sent: %s',
                      $scope,
                      sum(map { $_->[1] } @requests),
                      join(', ', map {"$_->[0] $_->[1]"} @requests)
              );
        }
        push @{$out}, "   $scope: " . join(', ', @others) if @others;
    }
    return;
}

# the daemons' warning lines of a run, counted by kind; no line is copied
my @LOG_KINDS = (
                 [qr/Timed out waiting \d+ second\(s\) for request/, 'requests timed out'],
                 [qr/unanswered for \d+ s; the/,                     'requests timed out'],
                 [qr/did not end in \d+ s; the/,                     'logged-out sessions that did not end'],
                 [qr/Giving up the \d+ request\(s\) sent after/,     'requests given up behind one that timed out'],
                 [qr/No room in the server's replay cache/,          'requests that found no room in the replay cache'],
                 [qr/Continued the session on/,                      'sessions continued after a reconnect'],
                 [qr/New session on/,                                'new sessions, whose open files fail'],
                 [qr/Could not reconnect|Refusing to re(connect|sume)/, 'reconnects that failed'],
                 [qr/Not reconnecting to/,                              'reconnects that failed'],
                 [qr/Got a shutdown notice/,                            'shutdown notices from the server'],
                 [qr/Lost \d+ bytes written/,                           'files that lost written bytes'],
);

sub log_report {
    my ($text, $out) = @_;
    my @lines = grep {/\bafp(fsd|sld|cmd)\b/} lines($text);
    return unless @lines;
    my $kinds = counter();
    my $other = 0;
    for my $line (@lines) {
        my $kind = first { $line =~ $_->[0] } @LOG_KINDS;
        $kind ? bump($kinds, $kind->[1]) : $other++;
    }
    push @{$out}, sprintf("== the daemons' log lines of the run: %d", scalar @lines);
    push @{$out}, map { sprintf('   %-52s %d', $_, $kinds->{n}{$_}) } most_common($kinds);
    push @{$out}, sprintf('   %-52s %d', 'other lines', $other) if $other;
    return;
}

# ---- what to share ----

# paths keep their depth only: every component reads '+'
sub depth {
    my ($text) = @_;
    return join("\n", map {s{/[^/]*}{/+}gr} split(/\n/, $text, -1));
}

my $V4  = qr/\b[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+(:[0-9]+)?/;
my $V6  = qr/\[?([0-9a-fA-F]{0,4}:){2,8}[0-9a-fA-F]{0,4}\]?(:[0-9]+)?/;
my $MAC = qr/\b([0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}\b/;

# addresses read ADDR and hardware addresses MAC
sub addr {
    my ($text) = @_;
    $text =~ s/$MAC/MAC/g;
    $text =~ s/$V4/ADDR/g;
    $text =~ s/$V6/ADDR/g;
    return $text;
}

# path components and words too common to name anyone
my @GENERIC = qw(
    afp afpd netatalk srv data home homes mnt media var tmp usr local opt etc share shares export exports storage
    volume volumes vol users user time machine backup backups tank zroot pool zfs public private guest test nas server
    files documents desktop downloads music pictures movies library applications system root admin nobody icon default
    global network bin sbin lib lib64 libexec include man log logs run spool cache db mail boot dev proc sys
);

# the strings a shared file must not hold: a word counts whole, a phrase is
# found by its longest word, and an address counts anywhere
sub new_sensitive {
    return {words => {}, phrases => {}, by_key => {}, literals => [], generic => {map { $_ => 1 } @GENERIC}};
}

# never watch for these words, which the shared files hold by design
sub sens_allow {
    my ($s, @words) = @_;
    $s->{generic}{lc $_} = 1 for @words;
    return;
}

# an address, which must not appear anywhere, a port after it or not; one
# shorter than shortest, 3 unless given, is not watched
sub sens_add_literal {
    my ($s, $lit, $shortest) = @_;
    $lit = trim($lit // '');
    return if length $lit < ($shortest // 3) || grep { $_->[0] eq $lit } @{$s->{literals}};
    push @{$s->{literals}}, [$lit, qr/(?<![0-9A-Za-z.:])\Q$lit\E(?![0-9A-Za-z])/];
    return;
}

sub sens_add {
    my ($s, $str) = @_;
    $str = trim($str // '');
    return
         if length $str < 3
      || $str =~ /\A\d+\z/
      || $s->{generic}{lc $str}
      || $KEEP_NAMES{$str};
    if ($str =~ /\A\w+\z/) {
        $s->{words}{$str} = 1;
        return;
    }
    my @keys = grep { length($_) >= 3 } $str =~ /(\w+)/g;
    return if !@keys || $s->{phrases}{$str};

    # a line can hold the phrase only if it holds its longest word
    my $key = $keys[0];
    for my $k (@keys) {
        $key = $k if length($k) > length($key);
    }
    $s->{phrases}{$str} = qr/(?<!\w)\Q$str\E(?!\w)/;
    push @{$s->{by_key}{$key}}, $str;
    return;
}

sub sens_add_path {
    my ($s, $path) = @_;
    # the leak check reads a file line by line: each line of a name is watched
    sens_add($s, $_) for $path, split m{[/\r\n]}, $path;
    return;
}

sub sens_scan {
    my ($s, $line) = @_;
    my %words = map  { $_ => 1 } $line =~ /(\w+)/g;
    my @hits  = grep { $s->{words}{$_} } sort keys %words;
    for my $word (sort keys %words) {
        push @hits, grep { $line =~ $s->{phrases}{$_} } @{$s->{by_key}{$word} || []};
    }
    push @hits, map { $_->[0] } grep { index($line, $_->[0]) >= 0 && $line =~ $_->[1] } @{$s->{literals}};
    return @hits;
}

# files whose lines hold kernel counter names and numbers
my $COUNTER_FILES = qr/\A(counters-|report-counters)/;

sub leak_scan {
    my ($share, $s) = @_;
    my @hits;
    for my $name (list_dir($share)) {
        next if $name eq 'README.txt' || $name =~ $COUNTER_FILES;
        my $no = 0;
        for my $line (split /\n/, read_text("$share/$name") // '', -1) {
            $no++;
            push @hits, map { [$name, $no, $_] } sens_scan($s, $line);
        }
    }
    return @hits;
}

my $README = <<'EOF';
netatalk-client-diag report, %s

These files hold tokens and numbers in place of file, folder, volume,
server, user and host names and of addresses. A path keeps its depth as
/+/+, the request reports name files and folders by per-run tokens, and
servers, volumes, users and mounts are numbered.

%s

The capture was taken on the client. A request's wait is the time from its
leaving, or from the end of the reply before it, to its reply's arrival: a
request sent with none unanswered waits one round trip of the link and the
server's work, one sent behind others the server's work alone. A flight is
a request that left with none unanswered, so the flights of a phase are its
round trips. The gap before a request is the client's own time.

summary.txt         the command's time, where the time went, round trips,
                    TCP health, the server's own requests, transfers,
                    logins, the daemons' counters and log, and what was not
                    collected
report-pcap.txt     the AFP requests per phase and command
requests.csv        every request, with its wait, the client's gap before
                    it, the requests ahead of it, its sizes and fork
phases.csv          the figures of each phase and connection
report-status.txt   what each daemon's status showed over the run
status.csv          the same: a line for each server and volume, then one
                    for each figure
report-log.txt      the daemons' warning lines, counted by kind
report-trace.txt    the traced daemon's operations and the mount's
                    transfers (-t)
report-counters.txt kernel and daemon counter changes over the run
mounts.txt          the AFP mounts, numbered
daemons.txt         the client's daemons
network.txt         the interface and the TCP settings
ss-*                the AFP connections' TCP state before and after (Linux)
samples.txt         the followed daemon's thread states (Linux)
dtrace-syscalls.txt, bpftrace-syscalls.txt   the raw system call counts (-t -s)
system.txt, tcpdump.txt, counters-*, ps-*    the system and the snapshots
EOF

# the README's lines on the search for names: what it found, in how many
# lines, and whether those were packed all the same
sub search_note {
    my ($lines, $force) = @_;
    my $searched = "netatalk-client-diag searched these files for the names and addresses it\nsaw";
    return "$searched before it packed them, and found none." unless $lines;
    my $found = 'The search found ' . ($lines == 1 ? '1 line that holds' : "$lines lines that hold");
    return "$searched before it packed them.\n$found a name or an address, and -F packed\n"
      . 'them all the same: read them before you share this file.'
      if $force;
    return "$searched.\n$found a name or an address, and nothing\nwas packed: read these files before you share them.";
}

my %AS_IS     = map { $_ => 1 } qw(system.txt tcpdump.txt dtrace-syscalls.txt bpftrace-syscalls.txt samples.txt);
my %ADDRESSED = map { $_ => 1 } qw(network.txt ss-before.txt ss-after.txt);

# words the shared files hold by design
my @CLIENT_WORDS = qw(
    afpfsd afpsld afpc afpcmd afpfs fuse fusefs mount mounts daemon daemons manager stateless client clients
    server servers volume volumes user users cache window quantum request requests phase command traced followed
    other
);

# the names of a mount's source, "user@server:volume"
sub source_names {
    my ($source) = @_;
    return $source =~ /\A([^@]*)@([^:]+):(.*)\z/ ? ($1, $2, $3) : ('', $source, '');
}

# watch for what identity.txt, the mounts, the daemons and their status texts name
sub watch_identity {
    my ($s, $raw, $mounts, $daemons, $status) = @_;
    for my $line (lines($raw->('identity.txt'))) {
        my ($kind, $value) = split / /, $line, 2;
        next unless defined $value;
        if ($kind eq 'address' || $kind eq 'mac' || $kind eq 'server') {
            sens_add_literal($s, $value);
        } elsif ($kind eq 'host' || $kind eq 'user') {
            sens_add($s, $_) for $value, (split /\./, $value)[0];
        }
    }
    sens_allow($s, @CLIENT_WORDS);
    for my $m (@{$mounts}) {
        my ($user, $server, $volume) = source_names($m->[2]);
        sens_add($s, $_) for $user, $server, (split /\./, $server)[0], $volume;
        sens_add_path($s, $m->[0]);
    }
    sens_add($s, $_->[2]) for @{$daemons};
    for my $names (map { $_->[2] } map { values %{$_} } values %{$status}) {
        for my $key (keys %{$names}) {
            my $value = $names->{$key};
            if ($key =~ / connection\z/) {

                # "address:port (state)": the address, with its port and alone
                my ($end) = split ' ', $value;
                sens_add_literal($s, $_) for $end, $end =~ s/:\d+\z//r;
            } elsif ($key =~ / mounted\z/) {
                sens_add_path($s, $value) if index($value, '/') == 0;
            } else {
                sens_add($s, $_) for $value, (split /\./, $value)[0];
            }
        }
    }
    return;
}

# the capture's summary lines, CSV files and report-pcap.txt; returns its
# requests and the number of connections that lost bytes the client sent
sub capture_report {
    my ($path, $port, $share, $tokens, $marks, $write, $summary) = @_;
    my ($conns, $rows) = ([], []);
    if (!eval { ($conns, $rows) = analyse_capture($path, $port, $tokens, $marks); 1 }) {
        die $@ unless $@ =~ /\Anot a classic pcap file/;
        push @{$summary}, 'capture: ' . trim($@);
    }
    write_csv($rows, "$share/requests.csv");
    my @each    = phase_figures($conns, $rows);
    my @figures = map {
        my @f = @{$_};
        [@f[0 .. 2], (map { sprintf('%.6f', $_) } @f[3 .. 7]), $f[8], defined $f[9] ? sprintf('%.6f', $f[9]) : '']
    } @each, phase_totals($rows, @each);
    write_text(
             "$share/phases.csv",
             csv_lines(
                       [qw(phase conn requests wall_s waiting_s arriving_s leaving_s client_s flights round_trips_s)],
                       @figures
             )
    );
    my @lines;
    report_requests($rows, \@lines);
    $write->('report-pcap.txt', join("\n", @lines));
    push @{$summary}, 'Where the time went, from the capture at the client';
    push @{$summary}, '   no AFP requests in the capture' unless @{$rows};
    verdicts($conns, $rows, $summary);
    tcp_health($conns, $summary);
    server_asks($conns, $summary);
    transfers($rows, $summary);
    my @lost = map { $_->{label} } grep { $_->{c2s}{gaps} || $_->{s2c}{gaps} } @{$conns};
    push @{$summary}, '   the capture lost bytes of ' . join(', ', @lost) . ': frames after each loss are skipped'
      if @lost;
    my $partial = grep { $_->{partial} } @{$rows};
    push @{$summary},
      "   $partial requests or their replies hold bytes the capture lost: what those bytes said is not read"
      if $partial;
    my @log_in;
    logins($conns, $rows, \@log_in);
    push @{$summary}, '== logins', @log_in if @log_in;
    return ($rows, scalar grep { $_->{c2s}{gaps} } @{$conns});
}

# the kernel's and the followed daemon's counters before and after, by name
sub load_counters {
    my ($raw, $tag) = @_;
    return {
            %{load_linux($raw->("proc-$tag.txt"))},
            %{load_netstat_s($raw->("netstat-tcp-$tag.txt"))},
            %{load_rusage($raw->("rusage-$tag.txt"))},
            %{load_table($raw->("netstat-if-$tag.txt"), trim($raw->('iface.txt') // ''))},
    };
}

my %ROLES = (manager => 'manager', mount => 'mount daemon', stateless => 'stateless daemon');

# write FOLDER, which must not exist, from what OUTDIR holds: 0, or 3 when a
# shared file holds a name or address the run saw
sub report {
    my ($outdir, $share, $force, $port) = @_;
    mkdir $share or die "netatalk-client-diag: $share: $!\n";
    my $raw   = sub { read_text("$outdir/$_[0]") };
    my $write = sub {
        my ($name, $text) = @_;
        write_text("$share/$name", $text =~ /\n\z/ ? $text : "$text\n");
    };
    my $sensitive = new_sensitive();
    my %labels    = map { $_ => new_labels($_) } qw(user server volume mount);
    my $mounts    = read_mounts($raw->('mounts.txt'));

    # daemons.txt: pid, uid, user, role, socket and mount point between tabs
    my @daemons =
      grep { @{$_} >= 6 } map {
          [map { $_ eq '-' ? '' : $_ } split /\t/, $_, -1]
      } lines($raw->('daemons.txt'));
    my ($followed, $traced) = map { trim($raw->("$_.txt") // '') } qw(followed traced);
    my %status;
    for my $d (@daemons) {
        for my $tag (qw(before after)) {
            my $text = $raw->("status-$tag-$d->[0].txt") // next;
            $status{$d->[0]}{$tag} = [parse_status($text)];
        }
    }
    watch_identity($sensitive, $raw, $mounts, \@daemons, \%status);

    my @mount_lines;
    for my $m (@{$mounts}) {
        my ($user, $server, $volume) = source_names($m->[2]);
        push @mount_lines,
          sprintf(
                  '%s: %s%s%s on %s (%s), options %s',
                  label($labels{mount}, $m->[0]),
                  $user ne '' ? label($labels{user}, $user) . '@' : '',
                  label($labels{server}, $server),
                  $volume ne '' ? ':' . label($labels{volume}, $volume) : '',
                  $m->[0] =~ s{/[^/]*}{/+}gr,
                  $m->[1], $m->[3]
          );
    }
    $write->('mounts.txt', join("\n", @mount_lines)) if @mount_lines;

    my (@daemon_lines, %number);
    for my $d (@daemons) {
        my ($pid, $uid, $user, $role, $socket, $dir) = @{$d};
        $number{$pid} = 1 + keys %number;
        my $what = ($ROLES{$role} // $role) . ' of ' . label($labels{user}, $user ne '' ? $user : "uid $uid");
        $what .= ' for ' . label($labels{mount}, $dir) if $dir ne '';
        push @daemon_lines,
          sprintf(
                  'daemon %d: pid %s, %s%s%s',
                  $number{$pid}, $pid, $what,
                  $pid eq $followed ? ', followed' : '',
                  $pid eq $traced   ? ', traced'   : ''
          );
    }
    $write->('daemons.txt', join("\n", @daemon_lines)) if @daemon_lines;

    for my $name ('ps-before.txt', 'ps-after.txt') {
        my $text = $raw->($name) // next;
        my @lines;
        for my $line (lines($text)) {
            my @f = split ' ', $line;

            # a user whose daemon started during the run shows here alone
            if (@f >= 3 && is_count($f[0])) {
                sens_add($sensitive, $f[2]);
                $f[2] = label($labels{user}, $f[2]);
            }
            push @lines, join(' ', @f);
        }
        $write->($name, join("\n", @lines));
    }

    my @summary;
    my @command = split ' ', $raw->('command.txt') // '';
    push @summary, sprintf('the command ran for %.3f s and ended with status %d', @command)
      if @command == 2 && looks_like_number($command[0]) && looks_like_number($command[1]);
    my $tokens = new_names(0);
    my $marks  = read_marks($raw->('marks.txt'));
    my ($rows, $holed) = ([], 0);
    ($rows, $holed) = capture_report("$outdir/afp.pcap", $port, $share, $tokens, $marks, $write, \@summary)
      if -e "$outdir/afp.pcap";
    sens_add_path($sensitive, $_) for keys %{$tokens->{seen}};

    # a phase label is in every row of its phase: one that is a name the
    # capture saw is watched whatever its length
    my %named = map { $_ => 1 } map { $_, split m{[/\r\n]}, $_ } keys %{$tokens->{seen}};
    sens_add_literal($sensitive, $_, 1)
      for grep { $named{$_} && !$sensitive->{words}{$_} } map { $_->[1] } @{$marks || []};

    my @trace;
    for my $t (['DTrace', 'dtrace'], ['bpftrace', 'bpftrace']) {
        my $text = $raw->("$t->[1]-operations.txt") // next;
        operations_report($text, \@trace, $t->[0]);
        my $dropped = trace_drops($raw->("$t->[1]-operations.err"), \@trace) + lost_events($text);
        my ($calls, $sends, $offset) = read_events($text, $raw->('clock.txt'));
        mount_transfers($calls, $sends, $offset, $rows, \@trace, $marks, $dropped && $holed);
        push @trace,
          "   the trace's clock was not set against the capture's: its records have one phase and no reply times"
          if (@{$calls} || @{$sends}) && !defined $offset;
    }
    syscall_totals($raw->("$_->[1]-syscalls.txt"), \@trace, $_->[0]) for ['DTrace', 'dtrace'], ['bpftrace', 'bpftrace'];
    trace_drops($raw->('dtrace-syscalls.err'), \@trace);
    samples_report($raw->('samples.txt'), \@trace);
    if (@trace) {
        $write->('report-trace.txt', join("\n", @trace));
        push @summary, @trace;
    }

    my (@status_lines, @status_rows);
    for my $d (@daemons) {
        my $s = $status{$d->[0]} or next;
        my ($before, $after) = map { $s->{$_} || [{}, {}, {}] } qw(before after);
        my $show = scope_labels($after->[2], \%labels, $after->[3]);
        my (@lines, @rows);
        status_changes($before->[0], $after->[0], $after->[1], $show, \@lines, \@rows, $before->[3], $after->[3]);
        push @status_lines, "== daemon $number{$d->[0]}, a " . ($ROLES{$d->[3]} // $d->[3]),
          @lines ? @lines : ('   its status named no server, or nothing of it changed');
        push @status_rows, map { ["daemon $number{$d->[0]}", @{$_}] } @rows;
    }
    if (@status_lines) {
        $write->('report-status.txt', join("\n", @status_lines));
        write_text("$share/status.csv", csv_lines([qw(daemon scope name change)], @status_rows));
        push @summary, "== the daemons' status over the run", grep { !/\A== / } @status_lines;
    }

    my @log;
    log_report($raw->('journal.txt'), \@log);
    if (@log) {
        $write->('report-log.txt', join("\n", @log));
        push @summary, @log;
    }

    my ($before, $after) = (load_counters($raw, 'before'), load_counters($raw, 'after'));
    my @counters;
    counter_report($before, $after, \@counters);
    if (@counters) {
        $write->('report-counters.txt', join("\n", @counters));
        push @summary, '== counters', grep { !/\A(== |   )/ } @counters;
    }

    # every counter, by its kernel or proc name, and a number
    for my $c (['counters-before.txt', $before], ['counters-after.txt', $after]) {
        my ($name, $v) = @{$c};
        $write->($name, join("\n", map {"$_: $v->{$_}"} sort keys %{$v})) if %{$v};
    }

    my $collected = trim($raw->('notes.txt') // '');
    push @summary, '== collection notes', map {"   $_"} lines($collected) if $collected ne '';
    $write->('summary.txt', @summary ? join("\n", @summary) : 'nothing to report');

    my $prefix = dec($outdir) =~ s{/*\z}{/}r;
    for my $name (list_dir($outdir)) {
        my $text;
        if ($name =~ /\A(dtrace-.*\.err|bpftrace-.*\.err)\z/) {

            # a trace's messages name its program by its path in this folder
            $text = addr(depth(($raw->($name) // '') =~ s/\Q$prefix\E//gr));
        } elsif ($AS_IS{$name}) {
            $text = $raw->($name);
        } elsif ($ADDRESSED{$name}) {
            $text = addr($raw->($name) // '');
        }
        $write->($name, $text) if defined $text;
    }
    # one line per file and string: a phase label that is also a name of
    # the volume is in every row of its phase
    my @hits = leak_scan($share, $sensitive);
    my (%lines, @found, %flagged);
    for my $hit (@hits) {
        my $key = "$hit->[0]\t$hit->[2]";
        push @found,          $key unless $lines{$key};
        push @{$lines{$key}}, $hit->[1];
        $flagged{"$hit->[0]\t$hit->[1]"} = 1;
    }

    # the README, which the search passes by, says what the search found
    my $made = POSIX::strftime('%Y-%m-%dT%H:%MZ', gmtime);
    $write->('README.txt', sprintf($README, $made, search_note(scalar keys %flagged, $force)));
    my %labels_typed = map { $_->{phase} => 1 } @{$rows};
    for my $key (@found) {
        my ($file, $string) = split /\t/, $key, 2;
        my @at    = @{$lines{$key}};
        my $where = @at == 1 ? "line $at[0]" : sprintf('%d lines from line %d on', scalar @at, $at[0]);
        my $label =
          $labels_typed{$string} ? ', which is a phase label too: label a phase with a word that names nothing' : '';
        print STDERR enc("netatalk-client-diag: $file $where holds '$string'$label\n");
    }
    return @hits && !$force ? 3 : 0;
}

# ---- the Linux sampler ----

# count each thread's state and wait channel 100 times a second until
# SIGTERM, then write 'SAMPLE state wchan count' lines
sub sample {
    my ($pid, $path) = @_;
    my $stop = 0;
    local $SIG{TERM} = sub { $stop = 1 };
    local $SIG{INT}  = 'IGNORE';
    my $counts = counter();
    my $base   = "/proc/$pid/task";

    while (!$stop) {
        opendir(my $dh, $base) or last;
        my @tids = grep {/\A\d+\z/} readdir $dh;
        closedir $dh;
        for my $tid (@tids) {
            my $stat = read_text("$base/$tid/stat");
            next unless defined $stat && $stat =~ /\)\s+(\S+)[^)]*\z/;
            my $state = $1;

            # without a wait channel the state alone counts
            my $wchan = trim(read_text("$base/$tid/wchan") // '');
            bump($counts, "$state " . ($state eq 'R' || $wchan eq '0' || $wchan eq '' ? '-' : $wchan));
        }
        Time::HiRes::sleep(0.01);
    }
    write_text($path, join('', "hz 100\n", map {"SAMPLE $_ $counts->{n}{$_}\n"} most_common($counts)));
    return;
}

# ---- commands run for the front end ----

# set the effective group and the supplementary groups: an ID, then the list
sub set_groups {
    my ($ids) = @_;
    $) = $ids;
    return;
}

# become the user with this ID for good: its groups, its group, then itself
sub become {
    my ($uid) = @_;
    my ($name, undef, undef, $gid, undef, undef, undef, $home) = getpwuid($uid);
    die "netatalk-client-diag: no user has the ID $uid\n" unless defined $name;
    my %groups;
    setgrent();
    while (my @g = getgrent()) {
        $groups{$g[2]} = 1 if grep { $_ eq $name } split ' ', $g[3] // '';
    }
    endgrent();
    delete $groups{$gid};

    # the effective group, then the list for setgroups()
    set_groups(join(' ', $gid, $gid, sort { $a <=> $b } keys %groups));
    POSIX::setgid($gid);
    POSIX::setuid($uid);
    my ($real_gid) = split ' ', $(;
    my ($effective_gid, @others) = split ' ', $);

    # a system that refuses the group list still changes the IDs above
    my %wanted = map { $_ => 1 } $gid,           keys %groups;
    my %have   = map { $_ => 1 } $effective_gid, @others;
    die "netatalk-client-diag: cannot become $name\n"
      unless $< == $uid
      && $> == $uid
      && $real_gid == $gid
      && $effective_gid == $gid
      && !grep({ !$wanted{$_} } keys %have)
      && !grep({ !$have{$_} } keys %wanted);
    @ENV{qw(HOME USER LOGNAME)} = ($home // '/', $name, $name);
    return;
}

# the ID of a user given by name or by number
sub user_id {
    my ($user) = @_;
    my $uid = $user =~ /\A\d+\z/a ? $user : getpwnam($user);
    die "netatalk-client-diag: no user $user\n" unless defined $uid;
    return 0 + $uid;
}

# run a command as a user in place of this process; returns why it did not start
sub start_as {
    my ($uid, @command) = @_;
    become($uid) if $uid != $> || $uid != $<;

    # the reason is returned: Perl's own warning would say it twice
    no warnings 'exec';
    exec {$command[0]} @command or return "netatalk-client-diag: cannot run $command[0]: $!\n";
    return;
}

# run a command as a user and note its seconds and exit status, 128 + N for
# signal N, in the result file; an interrupt ends the command, not the run
sub run_command {
    my ($user, $result, @command) = @_;
    my $uid = user_id($user);

    # the child's end of the pipe closes as the command starts: what the
    # child writes there is why none did
    pipe(my $told, my $tell) or die "netatalk-client-diag: pipe: $!\n";
    my $t0  = Time::HiRes::time();
    my $pid = fork();
    die "netatalk-client-diag: fork: $!\n" unless defined $pid;
    if (!$pid) {
        close $told;
        syswrite($tell, eval { start_as($uid, @command) } // $@);
        POSIX::_exit(127);
    }
    close $tell;
    local $SIG{INT} = 'IGNORE';
    my $why = do { local $/; <$told> };
    waitpid($pid, 0);
    die $why if length $why;
    my $status = $? & 127 ? 128 + ($? & 127) : $? >> 8;
    write_text($result, sprintf("%.6f %d\n", Time::HiRes::time() - $t0, $status));
    return 0;
}

# "CLOCK <monotonic ns> <wall ns>", the bpftrace programs' clock beside the
# capture's, or nothing where Perl has no monotonic clock
sub clock_line {
    return '' unless Time::HiRes::d_clock_gettime();

    # the tightest of three readings: a process may be put aside between its two clocks
    my @best;
    for (1 .. 3) {
        my $before = Time::HiRes::time();
        my $mono   = Time::HiRes::clock_gettime(Time::HiRes::CLOCK_MONOTONIC());
        my $after  = Time::HiRes::time();
        @best = ($after - $before, $mono, ($before + $after) / 2) if !@best || $after - $before < $best[0];
    }
    return sprintf("CLOCK %.0f %.0f\n", $best[1] * 1e9, $best[2] * 1e9);
}

# the client's daemons for the front end: pid, uid, user, role, socket and
# mount point between tabs, "-" for none as a shell reads no empty field
sub daemon_lines {
    my ($ps, $mounts) = @_;
    return map {
        my ($pid, $uid, @rest) = @{$_};
        join("\t", map { $_ eq '' ? '-' : $_ } $pid, $uid, scalar(getpwuid($uid)) // '', @rest) . "\n"
    } find_daemons($ps, read_mounts($mounts));
}

# note the start of a phase in a run folder's marks: the time and the label
sub mark {
    my ($folder, $label) = @_;
    die "netatalk-client-diag: a label is letters, digits, - and _\n" unless $label =~ /\A[A-Za-z0-9_-]+\z/;
    die "netatalk-client-diag: the label all names the time before the first mark: give another\n"
      if $label eq 'all';
    my $path = "$folder/marks.txt";

    # root appends here: to no link, and to nothing that is no regular file
    die "netatalk-client-diag: $path is a link\n" if -l $path;
    my $flags = Fcntl::O_WRONLY() | Fcntl::O_APPEND() | Fcntl::O_CREAT() | Fcntl::O_NONBLOCK();
    $flags |= eval { Fcntl::O_NOFOLLOW() } // 0;
    sysopen(my $fh, $path, $flags, 0600) or die "netatalk-client-diag: $path: $!\n";
    die "netatalk-client-diag: $path is no regular file\n" unless -f $fh;
    printf {$fh} "%.6f %s\n", Time::HiRes::time(), $label;
    close $fh or die "netatalk-client-diag: $path: $!\n";
    return 0;
}

# ---- two runs side by side ----

# the files of a shared folder or of its archive: name => text
sub load_share {
    my ($path) = @_;
    my %files;
    if (-d $path) {
        $files{$_} = read_text("$path/$_") for list_dir($path);
        return \%files;
    }
    require Archive::Tar;
    my $tar = Archive::Tar->new($path) or die "netatalk-client-diag: $path: " . (Archive::Tar->error() || $!) . "\n";
    for my $f ($tar->get_files()) {
        next unless $f->is_file();
        $files{$f->name() =~ s{.*/}{}r} = dec($f->get_content());
    }
    return \%files;
}

# the rows of a CSV text as hashes by its header's names
sub read_csv {
    my ($text) = @_;
    my (@rows, @head);
    for my $line (lines($text)) {
        my @f;
        while ($line =~ /\G(?:"((?:[^"]|"")*)"|([^,]*))(,|\z)/g) {

            # the substitution is a match of its own, which would take $3
            my ($quoted, $plain, $end) = ($1, $2, $3);
            push @f, defined $quoted ? $quoted =~ s/""/"/gr : $plain;
            last if $end eq '';
        }
        if (!@head) {
            @head = @f;
            next;
        }
        my %row;
        @row{@head} = @f;
        push @rows, \%row;
    }
    return @rows;
}

sub ratio {
    my ($of_a, $of_b) = @_;

    # a figure read from a CSV is text, and '0.000000' is true as text
    return $of_a && $of_a != 0 ? sprintf('%.2f', $of_b / $of_a) : '-';
}

# two runs side by side: per phase the times and round trips, each command's
# requests and waiting, then the daemons' status figures
sub compare {
    my ($path_a, $path_b) = @_;

    # not $a and $b, which a sort's comparison reads
    my ($run_a, $run_b) = map { load_share($_) } $path_a, $path_b;
    my @out =
      ('A is ' . ($path_a =~ s{.*/}{}r), 'B is ' . ($path_b =~ s{.*/}{}r), 'B / A below 1: B is faster, or does less');
    my (@phases, %listed, %figures, %commands, %asked);
    for my $run (['A', $run_a], ['B', $run_b]) {
        my ($name, $files) = @{$run};

        # a phase none of whose requests was answered has requests and no figures
        for my $row (read_csv($files->{'requests.csv'})) {
            push @phases, $row->{phase} unless $listed{$row->{phase}}++;
            $asked{$row->{phase}}{$name} = 1;
            my $c = $commands{$row->{phase}}{$row->{cmd}}{$name} ||= [0, 0];
            $c->[0]++;
            $c->[1] += $row->{wait_us} || 0;
        }
        for my $row (grep { $_->{conn} eq 'all' } read_csv($files->{'phases.csv'})) {
            push @phases, $row->{phase} unless $listed{$row->{phase}}++;
            $figures{$row->{phase}}{$name} = $row;
        }
    }
    my @lines = (
                 ['wall, s',                  'wall_s'],
                 ['waiting for replies, s',   'waiting_s'],
                 ['of it round trips, s',     'round_trips_s'],
                 ["the client's own time, s", 'client_s'],
                 ['requests',                 'requests'],
                 ['flights (round trips)',    'flights'],
    );
    for my $phase (@phases) {
        my ($fa, $fb) = @{$figures{$phase} || {}}{qw(A B)};
        my @in = grep { $figures{$phase}{$_} || $asked{$phase}{$_} } qw(A B);
        if (@in < 2) {
            push @out, "== phase $phase: only in $in[0]";
            next;
        }
        push @out, "== phase $phase";
        push @out, sprintf('   %-28s %12s %12s %7s', '', 'A', 'B', 'B / A') if $fa || $fb;
        my @silent = grep { !$figures{$phase}{$_} } qw(A B);
        push @out, '   no request of the phase was answered in ' . join(' and ', @silent) . ': no times there'
          if @silent;
        for my $l (@lines) {
            my ($va, $vb) = map { $_ ? $_->{$l->[1]} // '' : '' } $fa, $fb;
            next if $va eq '' && $vb eq '';
            my $form = $l->[1] =~ /_s\z/ ? '%.3f' : '%d';
            push @out,
              sprintf(
                      '   %-28s %12s %12s %7s',
                      $l->[0], (map { $_ eq '' ? '-' : sprintf($form, $_) } $va, $vb),
                      $va ne '' && $vb ne '' ? ratio($va, $vb) : '-'
              );
        }
        my $cmds = $commands{$phase} || {};
        my $wait = sub {
            max(map { $_ ? $_->[1] : 0 } @{$cmds->{$_[0]}}{qw(A B)});
        };
        push @out, sprintf('   %-20s %8s %8s %11s %11s %7s', qw(command n_A n_B wait_ms_A wait_ms_B), 'B / A');
        for my $cmd (sort { $wait->($b) <=> $wait->($a) || $a cmp $b } keys %{$cmds}) {
            my ($ca, $cb) = map { $_ || [0, 0] } @{$cmds->{$cmd}}{qw(A B)};
            push @out,
              sprintf(
                      '   %-20s %8d %8d %11.1f %11.1f %7s',
                      $cmd, $ca->[0], $cb->[0], $ca->[1] / 1e3, $cb->[1] / 1e3, ratio($ca->[1], $cb->[1])
              );
        }
    }

    # a run numbers its servers and volumes for itself: where a daemon has
    # more than one, a number may be another's in the other run, so no ratio
    my (%status, @keys, %kinds, %several);
    for my $run (['A', $run_a], ['B', $run_b]) {
        my %scopes;
        for my $row (read_csv($run->[1]{'status.csv'})) {
            my $kind = join(', ', $row->{daemon}, $row->{scope} =~ s/\d+\z//r);
            $scopes{$kind}{$row->{scope}} = 1;
            next if $row->{name} eq '';
            my $key = join(', ', @{$row}{qw(daemon scope name)});
            push @keys, $key unless $status{$key};
            $status{$key}{$run->[0]} = $row->{change};
            $kinds{$key} = $kind;
        }
        $several{$_} ||= keys %{$scopes{$_}} > 1 for keys %scopes;
    }
    if (@keys) {
        push @out, "== the daemons' status figures that changed",
          sprintf('   %-52s %10s %10s %7s', '', 'A', 'B', 'B / A');
        push @out, map {
            my ($va, $vb) = map { $_ // 0 } @{$status{$_}}{qw(A B)};
            sprintf('   %-52s %10d %10d %7s', $_, $va, $vb, $several{$kinds{$_}} ? '?' : ratio($va, $vb))
        } @keys;
        push @out, '   ?: a run has more than one of these, numbered for itself: no ratio is taken'
          if grep { $several{$kinds{$_}} } @keys;
    }
    return @out;
}

# ---- the trace programs ----

# the library's calls that wait for a reply
my @WAIT_CALLS = qw(afpc_dsi_send afpc_dsi_send_with_reply afpc_dsi_send_data afpc_dsi_call_send afpc_dsi_call_wait
  afpc_dsi_wait afpc_dsi_wait_all);

# the calls a trace records: function, record word, and the arguments, from 0,
# of the open file, offset and size; ml_open writes the file through its own
my @IO_CALLS = (
                ['ml_open',  'open',  3, undef, undef],
                ['ml_read',  'read',  4, 3,     2],
                ['ml_write', 'write', 5, 3,     2],
                ['ml_fsync', 'fsync', 1, undef, undef],
                ['ml_flush', 'flush', 0, undef, undef],
                ['ml_close', 'close', 1, undef, undef],
);

# the requests it records: function, kind, the arguments of the fork, offset
# and count, and whether the last two are 32 bits wide
my @SEND_CALLS = (
                  ['afp_read',           'read',  1, 2, 3, 1],
                  ['afp_readext',        'read',  1, 2, 3, 0],
                  ['afp_readext_async',  'read',  2, 3, 4, 0],
                  ['afp_readext_ask',    'read',  1, 3, 4, 0],
                  ['afp_write',          'write', 1, 3, 4, 1],
                  ['afp_writeext',       'write', 1, 3, 4, 0],
                  ['afp_writeext_async', 'write', 2, 4, 5, 0],
                  ['afp_writeext_ask',   'write', 1, 3, 4, 0],
);

# what a library is taken to export when its symbols were not listed
my @MAIN_CALLS = qw(afpc_dsi_send afpc_dsi_send_with_reply afpc_dsi_send_data afpc_dsi_call_send afpc_dsi_call_wait
  afp_read afp_readext afp_write afp_writeext);

my $BT_OPERATIONS = <<'EOF';
/*
 * The operations of the client's daemons on Linux, by uprobes on the calls
 * libafpclient exports: totals per outermost ml_* operation, and SLOW, CALL
 * and SEND lines for netatalk_client_diag.pl. Maps are keyed by curtask->pid:
 * bpftrace's pid and tid are IDs in its own pid namespace. Every time is
 * nsecs(monotonic), the clock the front end reads: the default is the boot
 * clock.
 *
 * usage: bpftrace -q [-p <pid>] operations.bt > operations.txt
 */

BEGIN
{
	@begin = nsecs(monotonic);
	printf("STARTED\n");
}

uprobe:LIB:ml_*
FILTER{
	$k = curtask->pid;
	if (@depth[$k] == 0) {
		@name[$k] = func;
		@t0[$k] = nsecs(monotonic);
		@inwait[$k] = (uint64)0;
		@slept[$k] = (uint64)0;
		@waited[$k] = (uint64)0;
	}
	@depth[$k]++;
}

uretprobe:LIB:ml_*
/@depth[curtask->pid]/
{
	$k = curtask->pid;
	@depth[$k]--;
	if (@depth[$k] == 0) {
		$us = (uint64)1000;
		$now = nsecs(monotonic);
		$wall = $now - @t0[$k];
		$cpu = $wall - @slept[$k] - @waited[$k];
		if ($wall >= (uint64)50000000) {
			printf("SLOW %llu %s %llu %llu %llu %llu %llu\n",
			    ($now - @begin) / $us, @name[$k], $wall / $us,
			    @inwait[$k] / $us, $cpu / $us, @slept[$k] / $us,
			    @waited[$k] / $us);
		}
		@n[@name[$k]] = count();
		@ns[@name[$k]] = sum($wall);
		@waitns[@name[$k]] = sum(@inwait[$k]);
		@oncpu[@name[$k]] = sum($cpu);
		@asleep[@name[$k]] = sum(@slept[$k]);
		@runnable[@name[$k]] = sum(@waited[$k]);
		delete(@name[$k]);
		delete(@t0[$k]);
		delete(@inwait[$k]);
		delete(@slept[$k]);
		delete(@waited[$k]);
		delete(@depth[$k]);
	}
}

tracepoint:sched:sched_switch
/@depth[curtask->pid]/
{
	$k = curtask->pid;
	@off[$k] = nsecs(monotonic);
	@state[$k] = (args.prev_state & 0xff) == 0 ? 0 : 1;
}

tracepoint:sched:sched_wakeup
/@off[args.pid]/
{
	@woken[args.pid] = nsecs(monotonic);
}

tracepoint:sched:sched_switch
/@off[args.next_pid]/
{
	$t = args.next_pid;
	$now = nsecs(monotonic);
	$away = $now - @off[$t];
	/*
	 * Runnable: all the time away if it could run, else the time since its
	 * wakeup. No cast: bpftrace warns where one meets a library probe's value.
	 */
	$waited = $away;
	if (@state[$t] != 0) {
		$woke = $now;
		if (@woken[$t] > @off[$t]) {
			$woke = @woken[$t];
		}
		$waited = $now - $woke;
	}
	$slept = $away - $waited;
	@slept[$t] += $slept;
	@waited[$t] += $waited;
	delete(@off[$t]);
	delete(@woken[$t]);
	delete(@state[$t]);
}
EOF

my $BT_WAITS = <<'EOF';

ENTRIES
/@depth[curtask->pid]/
{
	$k = curtask->pid;
	if (@wdepth[$k] == 0) {
		@w0[$k] = nsecs(monotonic);
	}
	@wdepth[$k]++;
}

RETURNS
/@wdepth[curtask->pid]/
{
	$k = curtask->pid;
	@wdepth[$k]--;
	if (@wdepth[$k] == 0) {
		@inwait[$k] += nsecs(monotonic) - @w0[$k];
		delete(@w0[$k]);
		delete(@wdepth[$k]);
	}
}
EOF

my $BT_CALL = <<'EOF';

uprobe:LIB:FUNC
FILTER{
	$k = curtask->pid;
	@WORD_t[$k] = nsecs(monotonic);
	@WORD_f[$k] = argFP;
	@WORD_o[$k] = OFFSET;
	@WORD_s[$k] = SIZE;
}

uretprobe:LIB:FUNC
/@WORD_t[curtask->pid]/
{
	$k = curtask->pid;
	printf("CALL WORD %llu %llu %d %llx %lld %llu %d\n", @WORD_t[$k],
	    nsecs(monotonic), $k, HANDLE, @WORD_o[$k], @WORD_s[$k],
	    (int32)retval);
	delete(@WORD_t[$k]);
	delete(@WORD_f[$k]);
	delete(@WORD_o[$k]);
	delete(@WORD_s[$k]);
}
EOF

my $BT_SEND = <<'EOF';

uprobe:LIB:FUNC
FILTER{
	printf("SEND KIND %llu %d %llu %lld %llu\n", nsecs(monotonic),
	    curtask->pid, argFORK & 0xffff, OFFSET, COUNT);
}
EOF

my $BT_END = <<'EOF';

END
{
	clear(@begin);
	clear(@name);
	clear(@t0);
	clear(@inwait);
	clear(@slept);
	clear(@waited);
	clear(@depth);
	clear(@off);
	clear(@state);
	clear(@woken);
CLEARS}
EOF

my $BT_SYSCALLS = <<'EOF';
/*
 * The system calls of the client's daemons on Linux: count and total time per
 * call. The filter names the thread group's leader first: bpftrace's pid is
 * an ID in its own pid namespace, and a thread may carry its own name.
 *
 * usage: bpftrace -q [-p <pid>] syscalls.bt > syscalls.txt
 */

BEGIN
{
	printf("STARTED\n");
}

tracepoint:syscalls:sys_enter_*
/WHO/
{
	@s0[curtask->pid] = nsecs(monotonic);
}

tracepoint:syscalls:sys_exit_*
/@s0[curtask->pid]/
{
	@n[probe] = count();
	@ns[probe] = sum(nsecs(monotonic) - @s0[curtask->pid]);
	delete(@s0[curtask->pid]);
}

END
{
	clear(@s0);
}
EOF

my $D_OPERATIONS = <<'EOF';
/*
 * The operations of one client daemon on FreeBSD, by the pid provider on the
 * calls libafpclient exports: OPT totals per outermost ml_* operation, and
 * SLOW, CALL, SEND and CLOCK lines for netatalk_client_diag.pl.
 *
 * usage: dtrace -q -s operations.d -p <daemon pid> -o operations.txt
 */

#pragma D option quiet
#pragma D option dynvarsize=32m
#pragma D option bufsize=16m
#pragma D option aggsize=16m
/* a call this library lacks has no probe */
#pragma D option zdefs

inline int SLOW_NS = 50000000;

/* a predicate reads these before the clause that sets them */
self int depth;
self int wdepth;

BEGIN
{
	t_begin = timestamp;
	printf("CLOCK %d %d\n", timestamp, walltimestamp);
}

pid$target:libafpclient*:ml_*:entry
/self->depth == 0/
{
	self->name = probefunc;
	self->t0 = timestamp;
	self->v0 = vtimestamp;
	self->inwait = 0;
	self->slept = 0;
	self->waited = 0;
}

pid$target:libafpclient*:ml_*:entry
{
	self->depth++;
}

pid$target:libafpclient*:ml_*:return
/self->depth > 0/
{
	self->depth--;
}

pid$target:libafpclient*:ml_*:return
/self->t0 && self->depth == 0/
{
	this->wall = timestamp - self->t0;
	this->run = vtimestamp - self->v0;
	@n[self->name] = count();
	@ns[self->name] = sum(this->wall);
	@waitns[self->name] = sum(self->inwait);
	@oncpu[self->name] = sum(this->run);
	@asleep[self->name] = sum(self->slept);
	@runnable[self->name] = sum(self->waited);
}

pid$target:libafpclient*:ml_*:return
/self->t0 && self->depth == 0 && this->wall >= SLOW_NS/
{
	printf("SLOW %d %s %d %d %d %d %d\n", (timestamp - t_begin) / 1000,
	    self->name, this->wall / 1000, self->inwait / 1000,
	    this->run / 1000, self->slept / 1000, self->waited / 1000);
}

pid$target:libafpclient*:ml_*:return
/self->t0 && self->depth == 0/
{
	self->t0 = 0;
}

WAITS
/* a thread that leaves the CPU with no wait message and no lock name was preempted */
sched:::off-cpu
/pid == $target && self->t0/
{
	self->off = timestamp;
	self->preempted = curthread->td_wmesg == NULL &&
	    curthread->td_lockname == NULL &&
	    (curthread->td_inhibitors & 0x1) == 0;
}

/* a woken thread joins a run queue; a preempted one rejoins it unreported */
sched:::enqueue
/args[1]->p_pid == $target/
{
	woken[(int)args[0]->td_tid] = timestamp;
}

sched:::on-cpu
/pid == $target && self->off/
{
	this->away = timestamp - self->off;
	this->waited = self->preempted ? this->away :
	    woken[(int)tid] > self->off ? timestamp - woken[(int)tid] : 0;
	self->slept += this->away - this->waited;
	self->waited += this->waited;
	woken[(int)tid] = 0;
	self->off = 0;
}
RECORDS
END
{
	printf("\n== operations: calls, ns, ns in waits for replies, ");
	printf("ns on CPU, asleep, runnable\n");
	printa("OPT %-24s %@d %@d %@d %@d %@d %@d\n", @n, @ns, @waitns,
	    @oncpu, @asleep, @runnable);
}
EOF

my $D_WAITS = <<'EOF';
ENTRIES
/self->depth > 0 && self->wdepth == 0/
{
	self->w0 = timestamp;
}

ENTRIES
/self->depth > 0/
{
	self->wdepth++;
}

RETURNS
/self->wdepth > 0/
{
	self->wdepth--;
}

RETURNS
/self->w0 && self->wdepth == 0/
{
	self->inwait += timestamp - self->w0;
	self->w0 = 0;
}

EOF

my $D_CALL = <<'EOF';

pid$target:libafpclient*:FUNC:entry
{
	self->WORD_t = timestamp;
	self->WORD_f = argFP;
	self->WORD_o = OFFSET;
	self->WORD_s = SIZE;
}

pid$target:libafpclient*:FUNC:return
/self->WORD_t/
{
	printf("CALL WORD %d %d %d %x %d %d %d\n", self->WORD_t, timestamp,
	    tid, HANDLE, self->WORD_o, self->WORD_s, (int)arg1);
	self->WORD_t = 0;
}
EOF

my $D_SEND = <<'EOF';

pid$target:libafpclient*:FUNC:entry
{
	printf("SEND KIND %d %d %d %d %d\n", timestamp, tid, argFORK & 0xffff,
	    OFFSET, COUNT);
}
EOF

my $D_SYSCALLS = <<'EOF';
/*
 * The system calls of one client daemon on FreeBSD: count and total time per
 * call.
 *
 * usage: dtrace -q -s syscalls.d -p <daemon pid> -o syscalls.txt
 */

#pragma D option quiet
#pragma D option dynvarsize=16m

syscall:::entry
/pid == $target/
{
	self->s0 = timestamp;
}

syscall:::return
/pid == $target && self->s0/
{
	@n[probefunc] = count();
	@ns[probefunc] = sum(timestamp - self->s0);
	self->s0 = 0;
}

END
{
	printf("== system calls: count, total ns\n");
	printa("SYS %-24s %@10d %@16d\n", @n, @ns);
}
EOF

my %PROGRAMS = map { $_ => 1 } qw(operations.bt syscalls.bt operations.d syscalls.d);

# a program's text with its upper-case words replaced, the longest first
sub fill {
    my ($text, %with) = @_;
    my $words = join('|', map {quotemeta} sort { length $b <=> length $a } keys %with);
    $text =~ s/($words)/$with{$1}/g;
    return $text;
}

# a program's text; a bpftrace one probes only the calls the library exports,
# as bpftrace attaches no program that names a missing function
sub program {
    my ($name, %o) = @_;
    my %has = map { $_ => 1 } @{$o{symbols} || \@MAIN_CALLS};
    my $pid = $o{pid} || 0;
    if ($name eq 'syscalls.d') {
        return $D_SYSCALLS;
    } elsif ($name eq 'syscalls.bt') {
        my $name = 'curtask->group_leader->comm';
        my $comm = qq{($name == "afpfsd" || $name == "afpsld")};
        return fill($BT_SYSCALLS, WHO => $pid ? "$comm && (pid == $pid || tid == $pid)" : $comm);
    } elsif ($name eq 'operations.d') {
        my $probes = sub {
            my ($at) = @_;
            return join(",\n", map {"pid\$target:libafpclient*:$_:$at"} @WAIT_CALLS);
        };
        my $records = '';
        for my $c (@IO_CALLS) {
            my ($func, $word, $fp, $offset, $size) = @{$c};
            $records .= fill(
                             $D_CALL,
                             FUNC   => $func,
                             WORD   => $word,
                             FP     => $fp,
                             OFFSET => defined $offset ? "arg$offset" : 0,
                             SIZE   => defined $size   ? "arg$size"   : 0,
                             HANDLE => $word eq 'open'
                             ? "*(uintptr_t *)copyin(self->${word}_f, sizeof (uintptr_t))"
                             : "self->${word}_f"
            );
        }
        for my $c (@SEND_CALLS) {
            my ($func, $kind, $fork, $offset, $count, $narrow) = @{$c};
            my $arg = sub { $narrow ? "(arg$_[0] & 0xffffffff)" : "arg$_[0]" };
            $records .= fill($D_SEND, FUNC => $func, KIND => $kind, FORK => $fork, OFFSET => $arg->($offset),
                             COUNT => $arg->($count));
        }
        my $text = $D_OPERATIONS;
        $text =~ s/^WAITS\n/fill($D_WAITS, ENTRIES => $probes->('entry'), RETURNS => $probes->('return'))/me;
        $text =~ s/^RECORDS\n/$records\n/m;
        return $text;
    }
    my $lib = $o{lib} // '';

    # a thread of the daemon: bpftrace 0.23 in a pid namespace gives a
    # process's ID as tid and a thread's as pid
    my $filter = $pid ? "/pid == $pid || tid == $pid/\n" : '';
    my $text   = fill($BT_OPERATIONS, LIB => $lib);
    $text =~ s/^FILTER\{/$filter\{/mg;
    my @waits = grep { $has{$_} } @WAIT_CALLS;
    if (@waits) {
        $text .= fill(
                      $BT_WAITS,
                      ENTRIES => join(",\n", map {"uprobe:$lib:$_"} @waits),
                      RETURNS => join(",\n", map {"uretprobe:$lib:$_"} @waits)
        );
    }
    my @clears = @waits ? qw(w0 wdepth) : ();
    for my $c (@IO_CALLS) {
        my ($func, $word, $fp, $offset, $size) = @{$c};
        next unless $has{$func} || !$o{symbols};
        my $block = fill(
                         $BT_CALL,
                         LIB    => $lib,
                         FUNC   => $func,
                         WORD   => $word,
                         FP     => $fp,
                         OFFSET => defined $offset ? "arg$offset"                  : '(uint64)0',
                         SIZE   => defined $size   ? "arg$size"                    : '(uint64)0',
                         HANDLE => $word eq 'open' ? "*(uint64 *)\@${word}_f[\$k]" : "\@${word}_f[\$k]"
        );
        $block =~ s/^FILTER\{/$filter\{/mg;
        $text .= $block;
        push @clears, map {"${word}_$_"} qw(t f o s);
    }
    for my $c (@SEND_CALLS) {
        my ($func, $kind, $fork, $offset, $count, $narrow) = @{$c};
        next unless $has{$func};
        my $arg = sub { $narrow ? "(arg$_[0] & 0xffffffff)" : "arg$_[0]" };
        my $block = fill(
                         $BT_SEND,
                         LIB    => $lib,
                         FUNC   => $func,
                         KIND   => $kind,
                         FORK   => $fork,
                         OFFSET => $arg->($offset),
                         COUNT  => $arg->($count)
        );
        $block =~ s/^FILTER\{/$filter\{/mg;
        $text .= $block;
    }
    return $text . fill($BT_END, CLEARS => join('', map {"\tclear(\@$_);\n"} @clears));
}

# the calls the programs probe that a listing of a library's symbols names
sub library_calls {
    my ($listing) = @_;
    my %known = map { $_ => 1 } @WAIT_CALLS, (map { $_->[0] } @IO_CALLS, @SEND_CALLS);
    my %seen;
    return [grep { $known{$_} && !$seen{$_}++ } ($listing // '') =~ /(\w+)/g];
}

my $USAGE = <<'EOF';
usage: netatalk_client_diag.pl report OUTDIR FOLDER [--force] [--port N]
       netatalk_client_diag.pl compare A B
       netatalk_client_diag.pl daemons PS MOUNTS
       netatalk_client_diag.pl as-user UID COMMAND [ARGUMENT...]
       netatalk_client_diag.pl run USER RESULT COMMAND [ARGUMENT...]
       netatalk_client_diag.pl mark FOLDER LABEL
       netatalk_client_diag.pl clock
       netatalk_client_diag.pl sample PID FILE
       netatalk_client_diag.pl program NAME [--pid PID] [--lib PATH]
                               [--symbols FILE]
EOF

sub main {
    my ($command, @args) = @_;
    $command //= '';

    # a command to run keeps its own options
    if ($command eq 'as-user' && @args >= 2 && is_count($args[0])) {
        print STDERR start_as(@args);
        POSIX::_exit(127);
    }
    return run_command(@args) if $command eq 'run' && @args >= 3;
    my %o = (port => 548);
    Getopt::Long::GetOptionsFromArray(\@args, \%o, qw(force port=i pid=i lib=s symbols=s)) or return usage();
    binmode STDOUT, ':encoding(UTF-8)';
    my $n = @args;
    return report($args[0], $args[1], $o{force}, $o{port}) if $command eq 'report' && $n == 2;

    if ($command eq 'compare' && $n == 2) {
        print map {"$_\n"} compare(@args);
        return 0;
    }
    if ($command eq 'daemons' && $n == 2) {
        print daemon_lines(read_text($args[0]), read_text($args[1]));
        return 0;
    }
    if ($command eq 'clock' && $n == 0) {
        print clock_line();
        return 0;
    }
    return mark(@args) if $command eq 'mark' && $n == 2;
    if ($command eq 'sample' && $n == 2 && is_count($args[0])) {
        sample(@args);
        return 0;
    }
    if ($command eq 'program' && $n == 1 && $PROGRAMS{$args[0]}) {
        my $symbols = defined $o{symbols} ? library_calls(read_text($o{symbols})) : undef;

        # a listing that names none of the calls lists nothing
        $symbols = undef unless $symbols && @{$symbols};
        print program($args[0], pid => $o{pid}, lib => $o{lib}, symbols => $symbols);
        return 0;
    }
    return usage();
}

sub usage {
    print STDERR $USAGE;
    return 2;
}

package main;

exit NetatalkClientDiag::main(@ARGV) unless caller;

1;
