#!/usr/bin/perl

# Unit tests of netatalk_client_diag.pl: synthetic captures taken at the
# client's end, status texts, mount tables, trace records and report folders
# with known contents. The frame builders are those of Netatalk's test of
# netatalk_diag.pl.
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
# usage: perl test_netatalk_client_diag.t PATH/TO/netatalk_client_diag.pl

use strict;
use warnings;
use Cwd            ();
use File::Basename ();
use File::Spec     ();
use File::Temp     ();
use List::Util     qw(min sum);
use POSIX          ();
use Test::More;
use Time::HiRes ();

my $helper = shift @ARGV or BAIL_OUT('the path of netatalk_client_diag.pl is needed');

# a path that names no helper is a wrong call, which a skip would hide
BAIL_OUT("no helper to read at $helper") unless -f $helper && -r _;

# a Perl without one of the helper's modules cannot run the helper either
if (!eval { require File::Spec->rel2abs($helper); 1 }) {
    my ($why) = $@ =~ /(Can't locate \S+)/;
    BAIL_OUT("cannot load $helper: $@") unless defined $why;
    plan skip_all => "$why: this Perl lacks a module the helper needs";
}

my ($CLIENT, $SERVER) = (pack('C4', 10, 0, 0, 2), pack('C4', 10, 0, 0, 1));
my ($CPORT, $SPORT) = (50000, 548);

sub slurp {
    my ($path) = @_;
    open(my $fh, '<:raw', $path) or return '';
    local $/;
    return scalar <$fh>;
}

sub spew {
    my ($path, $bytes) = @_;
    open(my $fh, '>:raw', $path) or die "$path: $!";
    print {$fh} $bytes;
    close $fh;
    return;
}

sub has {
    my ($text, @parts) = @_;
    return !grep { index($text, $_) < 0 } @parts;
}

# a UTF-8 AFP path (type 3) from bytes with NUL separators
sub path3 {
    my ($names) = @_;
    return pack('C N n', 3, 0x08000103, length $names) . $names;
}

sub getfiledirparms {
    my ($did, $names) = @_;
    return pack('C C n N n n', 34, 0, 1, $did, 0x0001, 0x0100) . path3($names);
}

sub enumext2 {
    my ($did) = @_;
    return pack('C C n N n n n N N', 68, 0, 1, $did, 0x0001, 0x0100, 1000, 1, 65536) . path3('');
}

sub openfork {
    my ($did, $names, $rsrc) = @_;
    return pack('C C n N n n', 26, $rsrc ? 0x80 : 0, 1, $did, 0x0200, 1) . path3($names);
}

sub be64 {
    my ($v) = @_;
    return pack('N N', int($v / 4294967296), $v % 4294967296);
}

sub readext {
    my ($refnum, $offset, $count) = @_;
    return pack('C C n', 60, 0, $refnum) . be64($offset) . be64($count);
}

sub dsi {
    my ($flags, $cmd, $reqid, $payload, $code) = @_;
    return pack('C C n l> N N', $flags, $cmd, $reqid, $code // 0, length $payload, 0) . $payload;
}

sub frame {
    my ($src, $dst, $sport, $dport, $seq, $payload, $flags, $ack, $window, $opts) = @_;
    ($flags, $ack, $window, $opts) = ($flags // 0x18, $ack // 0, $window // 65535, $opts // '');
    my $tcp =
      pack('n n N N C C n n n', $sport, $dport, $seq, $ack, int((20 + length $opts) / 4) << 4, $flags, $window, 0, 0)
      . $opts;
    my $ip = pack('C C n n n C C n a4 a4', 0x45, 0, 20 + length($tcp) + length($payload), 0, 0, 64, 6, 0, $src, $dst);
    return ("\0" x 12) . "\x08\x00" . $ip . $tcp . $payload;
}

# an Ethernet capture of the records in time order
sub write_pcap {
    my ($path, $recs) = @_;
    write_pcap_as($path, [sort { $a->[0] <=> $b->[0] } @{$recs}], 1, 0, 0);
    return;
}

# both directions of one connection, with sequence and ACK numbers
sub capture {
    return {recs => [], cseq => 1000, sseq => 9000};
}

# a SYN's options: the MSS, a pad and the window scale
sub syn_options {
    my ($mss, $wscale) = @_;
    return pack('C C n C C C C', 2, 4, $mss, 1, 3, 3, $wscale // 0);
}

sub handshake {
    my ($c, $t, $cws, $sws) = @_;
    push @{$c->{recs}},
      [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} - 1, '', 0x02, 0, 65535, syn_options(1460, $cws // 6))],
      [
       $t + 0.0001,
       frame(
             $SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} - 1, '', 0x12, $c->{cseq}, 65535, syn_options(1460, $sws // 7)
       )
      ],
      [$t + 0.0003, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, '', 0x10, $c->{sseq})];
    return;
}

sub c2s {
    my ($c, $t, $payload, $window) = @_;
    push @{$c->{recs}},
      [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, $payload, 0x18, $c->{sseq}, $window // 1024)];
    $c->{cseq} += length $payload;
    return;
}

# payload in segments of mss, the first at t, 0.1 ms apart; the time the last
# went out
sub s2c {
    my ($c, $t, $payload, $mss) = @_;
    $mss //= 1448;
    for (my $i = 0 ; $i < length $payload ; $i += $mss) {
        my $part = substr($payload, $i, $mss);
        push @{$c->{recs}}, [$t, frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq}, $part, 0x18, $c->{cseq})];
        $c->{sseq} += length $part;
        $t += 0.0001;
    }
    return $t - 0.0001;
}

sub ack {
    my ($c, $t, $window) = @_;
    push @{$c->{recs}},
      [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, '', 0x10, $c->{sseq}, $window // 1024)];
    return;
}

sub analyse {
    my ($recs, $tmp, $name, $keep, $marks) = @_;
    my $path = "$tmp/$name.pcap";
    write_pcap($path, ref $recs eq 'HASH' ? $recs->{recs} : $recs);
    my $tokens = NetatalkClientDiag::new_names($keep // 1);
    my ($conns, $rows) = NetatalkClientDiag::analyse_capture($path, 548, $tokens, $marks);
    return ($conns, $rows, $tokens, $path);
}

sub csv_line {
    my ($line) = @_;
    my @f;
    while ($line =~ /\G(?:"((?:[^"]|"")*)"|([^,]*))(,|\z)/g) {

        # the substitution below is a match of its own
        my ($quoted, $plain, $end) = ($1, $2, $3);
        push @f, defined $quoted ? $quoted =~ s/""/"/gr : $plain;
        last if $end eq '';
    }
    return @f;
}

sub csv_rows {
    my ($rows, $tmp, $name) = @_;
    my $path = "$tmp/$name.csv";
    NetatalkClientDiag::write_csv($rows, $path);
    my @lines = split /\r\n/, slurp($path);
    my @head  = csv_line(shift @lines);
    return map {
        my %r;
        @r{@head} = csv_line($_);
        \%r
    } @lines;
}

sub writeext {
    my ($refnum, $offset, $data) = @_;
    return pack('C C n', 61, 0, $refnum) . be64($offset) . be64(length $data) . $data;
}

# a request at t answered after $wait seconds, on a capture's connection
sub exchange {
    my ($c, $t, $reqid, $request, $wait, $reply, $cmd) = @_;
    c2s($c, $t, dsi(0, $cmd // 2, $reqid, $request, ($cmd // 2) == 6 ? 20 : 0));
    return s2c($c, $t + $wait, dsi(1, $cmd // 2, $reqid, $reply // ("\0" x 20)));
}

sub test_requests {
    my ($tmp) = @_;
    my ($cseq, $sseq, $t, @recs) = (1000, 9000, 100.0);

    # the capture starts inside a request: half of a frame first
    my $stale = dsi(0, 2, 7, getfiledirparms(2, 'stale'));
    my $half  = int(length($stale) / 2);
    push @recs, [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $cseq, substr($stale, $half))];
    $cseq += length($stale) - $half;
    my @reqs = (
                getfiledirparms(2, 'navmark-down'),
                enumext2(17),
                getfiledirparms(17, "Icon\r"),
                getfiledirparms(2,  'navmark-up'),
                getfiledirparms(57, "a\0\0\0a"),
                enumext2(57),
    );
    for my $i (0 .. $#reqs) {
        $t += 0.010;
        my $req = dsi(0, 2, 100 + $i, $reqs[$i]);
        push @recs, [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $cseq, $req)];
        $cseq += length $req;
        my $rep = dsi(1, 2, 100 + $i, "\0" x 20, $i == 2 ? -5018 : 0);
        push @recs, [$t + 0.001, frame($SERVER, $CLIENT, $SPORT, $CPORT, $sseq, $rep)];
        $sseq += length $rep;
    }
    # two marks, each before a request; the two names that begin as the
    # marker files of the server's tool do are names as any other
    my @marks = ([100.005, 'down'], [100.035, 'up']);
    my (undef, $rows, undef, $cap) = analyse(\@recs, $tmp, 'requests', 1, \@marks);
    my @out;
    NetatalkClientDiag::report_requests($rows, \@out);
    my $text = join("\n", @out);
    my @got  = csv_rows($rows, $tmp, 'requests');
    ok(has($text, '== phase down:', '== phase up:') && !has($text, '== phase all:'), 'two phases from the marks');
    ok(has($text, 'phase down: 3 requests in 3 flights'), 'down holds three requests, each a flight');
    ok(has($text, 'phase up: 3 requests in 3 flights'),   'up holds three requests, a name like a marker among them');
    ok(!grep({ $_->{wait_us} ne '1000' } @got),           'a request sent alone waits the 1 ms to its reply');
    ok(
       !grep({ $_->{client_gap_us} ne '9000' } @got[1 .. $#got]),
       "the client's gap is the 9 ms between a reply and its next"
    );
    ok(!grep({ $_->{ahead} ne '0' } @got), 'no request left behind another');
    is_deeply([map { $_->{result} } grep { $_->{path} eq 'Icon\r' } @got], ['-5018'], 'the error reply keeps its code');
    is_deeply(
              [
               map  { [@{$_}{qw(names hops path)}] }
               grep { $_->{did} eq '57' && $_->{cmd} eq 'FPGetFileDirParms' } @got
              ],
              [['2', '2', 'a/../../a']],
              'two parent hops decoded'
    );
    ok(!grep({ index($_->{path}, 'stale') >= 0 } @got), 'a half frame at the start is skipped');
    is(scalar @got, 6, 'six requests in the CSV');
    ok(!grep({ $_->{conn} ne 'c1' } @got), 'the connection is numbered, not addressed');
    ok($text =~ /slow: .* bitmaps f0001 d0100$/m && !grep({ $_->{bitmaps} ne 'f0001 d0100' } @got),
       'the slow lines and the CSV carry the request bitmaps');

    # the same capture with the names replaced by tokens
    my (undef, $tok_rows, $tokens) = analyse(\@recs, $tmp, 'tokens', 0);
    my $paths = sub {
        my ($did) = @_;
        return map { $_->{path} } grep { ($_->{did} // -1) == $did && $_->{cmd} eq 'FPGetFileDirParms' } @{$tok_rows};
    };
    my @parts = split m{/}, ($paths->(57))[0] // '';
    ok(
          join('|', $paths->(17)) eq 'Icon\r'
       && @parts == 4
       && $parts[0] eq $parts[3]
       && $parts[0] =~ /\An[0-9a-f]{10}\z/
       && $tokens->{seen}{a},
       'names are tokens, Icon\r kept'
    );
    ok(
          !grep({ index($_->{path}, 'navmark') >= 0 } @{$tok_rows})
       && !grep({ $_->{phase} ne 'all' } @{$tok_rows})
       && $tokens->{seen}{'navmark-down'}
       && $tokens->{seen}{'navmark-up'},
       'a name that begins as a marker file does is a token too, names no phase and is watched for'
    );

    # the same capture cut off five bytes into its last record's frame
    my $whole = slurp($cap);
    my ($pos, $last) = (24, 24);
    while ($pos + 16 <= length $whole) {
        $last = $pos;
        $pos += 16 + unpack('V', substr($whole, $pos + 8, 4));
    }
    spew("$tmp/cut.pcap", substr($whole, 0, $last + 16 + 5));
    my (undef, $cut_rows) =
      NetatalkClientDiag::analyse_capture("$tmp/cut.pcap", 548, NetatalkClientDiag::new_names(1));
    is(
       scalar(@{$cut_rows}) . ' requests, ' . scalar(grep { defined $_->{t_reply} } @{$cut_rows}) . ' answered',
       '6 requests, 5 answered',
       'a capture cut inside its last record keeps every request, the last with no reply'
    );
    return;
}

sub test_pipelined_and_lost {
    my ($tmp) = @_;
    my @recs = (
          [
           200.0, frame($CLIENT, $SERVER, $CPORT, $SPORT, 1000, dsi(0, 2, 1, enumext2(17)) . dsi(0, 2, 2, enumext2(18)))
          ]
    );
    my $sseq = 9000;
    for my $r ([1, 200.001], [2, 200.003]) {
        my $rep = dsi(1, 2, $r->[0], "\0" x 20);
        push @recs, [$r->[1], frame($SERVER, $CLIENT, $SPORT, $CPORT, $sseq, $rep)];
        $sseq += length $rep;
    }
    my (undef, $rows) = analyse(\@recs, $tmp, 'piped');
    is_deeply([map { sprintf('%.0f', $_->{wait_us}) } @{$rows}],
              ['1000', '2000'], "a request sent behind another waits from the end of the reply before it");
    is_deeply([map { $_->{ahead} } @{$rows}], [0, 1], 'the second left with one ahead of it');
    is(NetatalkClientDiag::flights($rows), 1, 'the two are one flight');
    my @out;
    NetatalkClientDiag::transfers($rows, \@out);
    ok(scalar(grep { index($_, 'in flight: at most 2') >= 0 } @out), 'two requests were in flight at once');
    my $cseq = 1000;
    ($sseq, @recs) = (9000);
    for my $i (0 .. 4) {
        my $t   = 300.0 + $i * 0.010;
        my $req = dsi(0, 2, 1 + $i, enumext2(1 + $i));
        push @recs, [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $cseq, $req)] if $i != 1;
        $cseq += length $req;
        my $rep = dsi(1, 2, 1 + $i, "\0" x 20);
        push @recs, [$t + 0.001, frame($SERVER, $CLIENT, $SPORT, $CPORT, $sseq, $rep)];
        $sseq += length $rep;
    }
    my ($conns, $gap_rows) = analyse(\@recs, $tmp, 'gap');
    ok(join(',', sort { $a <=> $b } map { $_->{did} } @{$gap_rows}) eq '1,3,4,5' && grep({ $_->{c2s}{gaps} } @{$conns}),
       'requests after a lost client segment are parsed');

    # three requests with no reply, one that is answered, and one after its reply
    my $c = capture();
    handshake($c, 500);
    c2s($c, 500.010 + $_ * 0.010, dsi(0, 2, 1 + $_, enumext2(1 + $_))) for 0 .. 2;
    exchange($c, 500.040, 4, enumext2(4), 0.001);
    exchange($c, 500.050, 5, enumext2(5), 0.001);
    (undef, $rows) = analyse($c, $tmp, 'unanswered');
    is_deeply(
              [map { $_->{ahead} } @{$rows}],
              [0, 1, 2, 3, 0], 'requests with no reply are ahead until a later reply ends, each of them once'
    );

    # the fourth is answered late: two more leave before its reply ends, one after
    $c = capture();
    handshake($c, 510);
    c2s($c, 510.010 + $_ * 0.010, dsi(0, 2, 1 + $_, enumext2(1 + $_))) for 0 .. 5;
    s2c($c, 510.100 + $_ * 0.001, dsi(1, 2, 4 + $_, "\0" x 20)) for 0 .. 2;
    exchange($c, 510.110, 7, enumext2(7), 0.001);
    (undef, $rows) = analyse($c, $tmp, 'late-reply');
    is_deeply(
              [map { $_->{ahead} } @{$rows}],
              [0, 1, 2, 3, 4, 5, 0], 'a request that leaves before a late reply ends has all before it ahead'
    );

    # the second request's reply ends before the first's
    $c = capture();
    handshake($c, 520);
    c2s($c, 520.010, dsi(0, 2, 1, enumext2(1)));
    c2s($c, 520.011, dsi(0, 2, 2, enumext2(2)));
    s2c($c, 520.030, dsi(1, 2, 2, "\0" x 20));
    s2c($c, 520.050, dsi(1, 2, 1, "\0" x 20));
    exchange($c, 520.045, 3, enumext2(3), 0.025);
    exchange($c, 520.060, 4, enumext2(4), 0.011);
    (undef, $rows) = analyse($c, $tmp, 'reply-order');
    is_deeply(
              [map { $_->{ahead} } @{$rows}],
              [0, 1, 1, 1], "a reply that ends before an earlier request's is done with first"
    );

    # the second request's reply came 19 ms after it left, the first's 20 ms
    # after that reply's end, the third's 20 ms later and the last's 1 ms
    is_deeply(
              [map { sprintf('%.0f', $_->{wait_us}) } @{$rows}],
              ['20000', '19000', '20000', '1000'],
              'a wait starts at the end of the reply that arrived before its own, whichever request that answered'
    );
    return;
}

# a session's start, a resend of the client's, a segment of the server's that
# came twice, and the round trips a capture at the client's end holds
sub test_tcp {
    my ($tmp) = @_;
    my $c = capture();
    handshake($c, 400.0);
    exchange($c, 400.010, 1, '', 0.002, "\0" x 4, 4);
    my $login = pack('C', 18) . 'AFP3.4';
    exchange($c, 400.020, 2, $login,                             0.003);
    exchange($c, 400.030, 3, pack('C C n', 24, 0, 0x20) . 'vol', 0.004);
    my $again = dsi(0, 2, 4, enumext2(9));
    c2s($c, 400.040, $again);
    push @{$c->{recs}},
      [400.240, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} - length $again, $again, 0x18, $c->{sseq}, 1024)];
    my $reply = dsi(1, 2, 4, "\0" x 20);
    my $end   = s2c($c, 400.250, $reply);
    push @{$c->{recs}},
      [$end + 0.001, frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} - length $reply, $reply, 0x18, $c->{cseq})];
    my ($conns, $rows) = analyse($c, $tmp, 'tcp');
    my (@tcp,   @log_in);
    NetatalkClientDiag::tcp_health($conns, \@tcp);
    NetatalkClientDiag::logins($conns, $rows, \@log_in);
    my $text = join("\n", @tcp);
    ok(has($text, 'handshake round trip: 0.10 ms'),
       "the handshake's round trip runs from the client's SYN to the server's");
    ok(has($text, 'client sent', '1 resent'),                "the client's resend is counted as one");
    ok(has($text, 'server sent', '1 arrived late or twice'), "the server's repeated segment is named as it was seen");
    ok(
       $text =~ /client data to the server's ACK: smallest 2\.00 ms, median 3\.00 ms, 3 samples/,
       "the round trips are the client's data to the server's ACK, a resent segment's left out"
    ) or diag($text);
    ok(has($text, 'MSS: client 1460, server 1460; window scale: client 6, server 7'),
       'MSS and window scales from the SYNs');
    ok(has($text, "client sends that filled the server's window, an estimate: 0 of 4"),
       "the window filled is the server's, and the count is called an estimate");
    ok(
       has(join("\n", @log_in), 'session open 12.0 ms', 'login 3.0 ms in 1 request', 'first volume open 34.0 ms'),
       "the login's times run from the client's SYN"
    ) or diag(join("\n", @log_in));
    is_deeply([map { sprintf('%.4f', $_) } NetatalkClientDiag::round_trip($conns->[0])],
              ['0.0001', '1.0000'], "a connection's round trip is the handshake's, and exact");
    return;
}

sub test_verdicts {
    my ($tmp) = @_;
    for my $case (
                  [0.100, 0.001, 'the server and the network set the pace', 'slow server'],
                  [0.001, 0.100, 'the client set the pace',                 'slow client']
    ) {
        my ($wait, $gap, $verdict, $name) = @{$case};
        my $c = capture();
        handshake($c, 500.0);
        my $t = 500.010;
        for my $i (1 .. 5) {
            $t = exchange($c, $t, $i, enumext2($i), $wait) + $gap;
        }
        my ($conns, $rows) = analyse($c, $tmp, "verdict-$wait");
        my @out;
        NetatalkClientDiag::verdicts($conns, $rows, \@out);
        my $text = join("\n", @out);
        ok(has($text, "verdict: $verdict"), "$name: the verdict names what set the pace") or diag($text);
        ok(
           has($text, 'round trips: 5 flights of requests, 0.10 ms each: '),
           "$name: the flights are counted and priced at the link's round trip"
        ) or diag($text);
    }

    # a capture that began after the connection has no handshake to time:
    # the fastest ACK of the client's data bounds the round trip
    my $c = capture();
    exchange($c, 600.0,   1, enumext2(1), 0.010);
    exchange($c, 600.020, 2, enumext2(2), 0.004);
    my ($conns, $rows) = analyse($c, $tmp, 'no-handshake');
    my @out;
    NetatalkClientDiag::verdicts($conns, $rows, \@out);
    ok(
       has(
           join("\n", @out), 'round trips: 2 flights of requests, at most 4.00 ms each: at most 0.008 s',
           'began before the capture'
       ),
       'a connection older than the capture prices its flights at the fastest ACK, as a bound'
    ) or diag(join("\n", @out));

    # a capture whose clock was set back between a request and its reply:
    # the reply is stamped 30 ms before the request it answers
    my $back = capture();
    exchange($back, 700.0, 1, enumext2(1), 0.004);
    c2s($back, 700.020, dsi(0, 2, 2, enumext2(2)));
    s2c($back, 699.990, dsi(1, 2, 2, "\0" x 20));
    write_pcap_as("$tmp/back.pcap", $back->{recs}, 1, 0, 0);
    my ($stepped) = NetatalkClientDiag::analyse_capture("$tmp/back.pcap", 548, NetatalkClientDiag::new_names(1));
    is_deeply([map { sprintf('%.4f', $_) } NetatalkClientDiag::round_trip($stepped->[0])],
              ['0.0040', '0.0000'], 'an ACK stamped before its data gives no round trip');
    return;
}

# a line with the gaps between its words one space wide
sub words {
    my ($line) = @_;
    return $line =~ s/ +/ /gr;
}

# a row with its numbers rounded to four places
sub rounded {
    my ($row) = @_;
    return [map { defined && /\A-?[\d.]+(?:e-?\d+)?\z/ ? sprintf('%.4f', $_) + 0 : $_ } @{$row}];
}

# the lines of a report from the header that starts with $start to the next
# header
sub block {
    my ($lines, $start) = @_;
    my (@in, $on);
    for my $line (@{$lines}) {
        $on = index($line, $start) == 0 if index($line, '== ') == 0;
        push @in, words($line) if $on;
    }
    return \@in;
}

# a report's block holds these lines and no other: in this order, or with
# $any in any order
sub block_is {
    my ($lines, $start, $name, $any, @want) = @_;
    my @got = @{block($lines, $start)};
    @want = map { words($_) } @want;
    if ($any) {
        @got  = sort @got;
        @want = sort @want;
    }
    return is_deeply(\@got, \@want, $name) || diag(join("\n", @got));
}

# One session from its SYN on beside two connections older than the capture,
# with segments resent, late, out of order and lost; times are ms after the SYN
sub story {
    my $c    = capture();
    my $t0   = 1000;
    my $at   = sub { $t0 + $_[0] / 1000 };
    my $recs = $c->{recs};

    # a segment of the client's, of the server's, and the server's bare ACK
    # of the client's bytes up to $upto
    my $cs = sub { c2s($c, $at->($_[0]), $_[1], $_[2]) };
    my $ss = sub {
        my ($ms, $payload, $window, $upto) = @_;
        push @{$recs},
          [
           $at->($ms),
           frame(
                 $SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq}, $payload, $payload eq '' ? 0x10 : 0x18,
                 $upto // $c->{cseq}, $window
           )
          ];
        $c->{sseq} += length $payload;
    };
    push @{$recs},
      [$at->(0), frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} - 1, '', 0x02, 0, 65535, syn_options(1300, 7))],
      [
       $at->(4),
       frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} - 1, '', 0x12, $c->{cseq}, 65535, syn_options(1400, 2))
      ],
      [$at->(4.1), frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, '', 0x10, $c->{sseq})];

    # the session's open with its quantum option, the login and the volume's
    # open
    $cs->(10, dsi(0, 4, 1, pack('C C N', 1, 4, 1048576)));
    $ss->(16, dsi(1, 4, 1, "\0" x 4));
    $cs->(20, dsi(0, 2, 2, pack('C', 18) . 'AFP3.4'));
    $ss->(26, dsi(1, 2, 2, "\0" x 20));
    $cs->(30, dsi(0, 2, 3, pack('C C n', 24, 0, 0x20) . 'vol'));
    $ss->(38, dsi(1, 2, 3, "\0" x 20));

    # a listing whose reply of 3016 bytes comes in three segments
    $cs->(100, dsi(0, 2, 4, enumext2(17)));
    my $listing = dsi(1, 2, 4, 'L' x 3000);
    $ss->(110, substr($listing, 0,    1400));
    $ss->(112, substr($listing, 1400, 1400));
    $ss->(114, substr($listing, 2800));
    ack($c, $at->(114.1));

    # a second connection, whose sequence numbers pass 2**32: a stale reply
    # with the next request's DSI ID around that request, then its own reply
    my ($cseq2, $sseq2) = (4294967290, 4294967280);
    my $stale = dsi(1, 2, 9, "\0" x 20);
    my $other = dsi(0, 2, 9, getfiledirparms(2, 'x'));
    my $c2    = sub {
        my ($ms, $from_client, $seq, $payload, $upto) = @_;
        my @ends = $from_client ? ($CLIENT, $SERVER, $CPORT + 1, $SPORT) : ($SERVER, $CLIENT, $SPORT, $CPORT + 1);
        push @{$recs}, [$at->($ms), frame(@ends, $seq % 2**32, $payload, 0x18, $upto % 2**32)];
    };
    $c2->(104,   0, $sseq2,      substr($stale, 0, 20),   $cseq2);
    $c2->(105,   1, $cseq2,      substr($other, 0, 20),   $sseq2 + 20);
    $c2->(106,   1, $cseq2 + 20, substr($other, 20),      $sseq2 + 20);
    $c2->(106.5, 0, $sseq2 + 20, substr($stale, 20),      $cseq2);
    $c2->(108,   0, $sseq2 + 36, dsi(1, 2, 9, "\0" x 20), $cseq2 + length $other);

    # a fork's open, whose reply names it 256
    $cs->(120, dsi(0, 2, 5, openfork(17, 'f')));
    $ss->(125, dsi(1, 2, 5, pack('n n', 0, 256) . "\0" x 16));

    # into a window of 1000 << 2 bytes a write of 4036 leaves as 1300, 1300
    # (twice), 1300, 135 and 1; the server ACKs two with a window of 0, then all
    $ss->(126, '', 1000);
    my $write = dsi(0, 6, 6, writeext(256, 0, 'W' x 4000), 20);
    my $first = $c->{cseq};
    $cs->(130, substr($write, 0,    1300));
    $cs->(131, substr($write, 1300, 1300));
    push @{$recs},
      [
       $at->(131.5),
       frame($CLIENT, $SERVER, $CPORT, $SPORT, $first + 1300, substr($write, 1300, 1300), 0x18, $c->{sseq}, 1024)
      ];
    $cs->(132.5, substr($write, 2600, 1300));
    $cs->(132.8, substr($write, 3900, 135));
    $cs->(133,   substr($write, 4035));
    $ss->(131.9, '', 0, $first + 2600);
    $ss->(140,   '');
    $ss->(143,   dsi(1, 6, 6, "\0" x 8));

    # the window opens to 2000 << 2 bytes, which the next requests do not
    # fill
    $ss->(145, '', 2000);

    # two reads, the second sent while the first is unanswered; the first
    # reply ends in a segment of one byte, and the client's window closes once
    $cs->(150,   dsi(0, 2, 7, readext(256, 0,    2000)));
    $cs->(150.5, dsi(0, 2, 8, readext(256, 2000, 299984)));
    my $small = dsi(1, 2, 7, 'R' x 2000);
    $ss->(160,   substr($small, 0,    1400));
    $ss->(160.5, substr($small, 1400, 615));
    $ss->(161,   substr($small, 2015));
    ack($c, $at->(161.5), 0);
    ack($c, $at->(162));

    # the second reply: 215 segments, 0.1 ms apart from 163 to 184.4, the
    # hundred-and-first before the hundredth, and the last one twice
    my $large = dsi(1, 2, 8, 'S' x 299984);
    my $base  = $c->{sseq};
    for my $i (0 .. 214) {
        my $slot = $i == 99 ? 100 : $i == 100 ? 99 : $i;
        push @{$recs},
          [
           $at->(163 + $slot * 0.1),
           frame(
                 $SERVER, $CLIENT, $SPORT, $CPORT, $base + 1400 * $i, substr($large, 1400 * $i, 1400), 0x18, $c->{cseq}
           )
          ];
    }
    $c->{sseq} += length $large;
    push @{$recs},
      [$at->(184.5), frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} - 400, substr($large, -400), 0x18, $c->{cseq})];

    # a tickle each way, and the server's attention with the client's answer
    $ss->(190, dsi(0, 5, 0, ''));
    $cs->(191, dsi(0, 5, 0, ''));
    $ss->(192, dsi(0, 8, 0x8001, pack('n', 0x2000)));
    $cs->(192.5, dsi(1, 8, 0x8001, ''));
    $ss->(198, '');

    # the fork's close, and a request for a name that is not there and that
    # a CSV field must quote
    $cs->(200, dsi(0, 2, 9, pack('C C n', 4, 0, 256)));
    $ss->(204, dsi(1, 2, 9, ''));
    $cs->(210, dsi(0, 2, 10, getfiledirparms(2, 'a,b"c')));
    $ss->(213, dsi(1, 2, 10, '', -5018));

    # a second later: a request, one the capture has no reply to, and two
    # more that are answered; a third connection's one request has no reply
    $cs->(1000, dsi(0, 2, 11, getfiledirparms(17, 'f')));
    $ss->(1005, dsi(1, 2, 11, "\0" x 20));
    $cs->(1010, dsi(0, 2, 12, enumext2(18)));
    push @{$recs},
      [$at->(1015), frame($CLIENT, $SERVER, $CPORT + 2, $SPORT, 777, dsi(0, 2, 3, getfiledirparms(2, 'y')))];
    $cs->(1020, dsi(0, 2, 13, getfiledirparms(17, 'g')));
    $ss->(1026, dsi(1, 2, 13, "\0" x 20));
    $cs->(1030, dsi(0, 2, 14, getfiledirparms(17, 'h')));
    $ss->(1034, dsi(1, 2, 14, "\0" x 20));

    # another second later: a reply in half the handshake's round trip
    $cs->(2000, dsi(0, 2, 15, getfiledirparms(17, 'q')));
    $ss->(2002, dsi(1, 2, 15, "\0" x 20));
    return ($c, [[$at->(50), 'cold'], [$at->(900), 'warm'], [$at->(1900), 'quick']]);
}

sub test_story {
    my ($tmp) = @_;
    my ($c, $marks) = story();
    write_pcap("$tmp/story.pcap", $c->{recs});
    my ($conns, $rows) =
      NetatalkClientDiag::analyse_capture("$tmp/story.pcap", 548, NetatalkClientDiag::new_names(1), $marks);

    # t phase conn cmd result vol did names hops path wait_us client_gap_us
    # ahead bitmaps reply_bytes fork offset count
    my ($b, $get) = ('f0001 d0100', 'FPGetFileDirParms');
    my @want = (
                ['1000.010000', 'all', 'c1', 'DSIOpenSession', 0, '', '', 0, 0, '', 6000, '',   0, '', 4,  '', '', ''],
                ['1000.020000', 'all', 'c1', 'FPLogin',        0, '', '', 0, 0, '', 6000, 4000, 0, '', 20, '', '', ''],
                ['1000.030000', 'all', 'c1', 'FPOpenVol',      0, '', '', 0, 0, '', 8000, 4000, 0, '', 20, '', '', ''],
                [
                 '1000.100000', 'cold', 'c1', 'FPEnumerateExt2', 0, 1, 17, 0, 0, '', 10000, 62000, 0, $b, 3000, '', '',
                 ''
                ],
                ['1000.105000', 'cold', 'c2', $get,         0, 1, 2,  1, 0, 'x', 2000, '',   0, $b, 20, '',     '', ''],
                ['1000.120000', 'cold', 'c1', 'FPOpenFork', 0, 1, 17, 1, 0, 'f', 5000, 6000, 0, '', 20, 'data', '', ''],
                [
                 '1000.130000', 'cold', 'c1', 'FPWriteExt', 0, '', '', 0, 0, '', 10000, 5000, 0, '', 8, 'data', 0, 4000
                ],
                [
                 '1000.150000', 'cold', 'c1', 'FPReadExt', 0, '', '', 0, 0, '', 10000, 7000, 0, '', 2000, 'data', 0,
                 2000
                ],
                [
                 '1000.150500', 'cold', 'c1', 'FPReadExt', 0, '', '', 0, 0, '', 2000, '', 1, '', 299984, 'data', 2000,
                 299984
                ],
                [
                 '1000.200000', 'cold', 'c1', 'FPCloseFork', 0, '', '', 0, 0, '', 4000, 15600, 0, '', 0, 'data', '', ''
                ],
                ['1000.210000', 'cold', 'c1', $get, -5018, 1, 2,  1, 0, 'a,b"c', 3000, 6000,     0, $b, 0,  '', '', ''],
                ['1001.000000', 'warm', 'c1', $get,  0,    1, 17, 1, 0, 'f',     5000, 787000,   0, $b, 20, '', '', ''],
                ['1001.010000', 'warm', 'c1', 'FPEnumerateExt2', '', 1, 18, 0, 0, '',  '', 5000, 0, $b, '', '', '', ''],
                ['1001.015000', 'warm', 'c3', $get,              '', 1, 2,  1, 0, 'y', '', '',   0, $b, '', '', '', ''],
                ['1001.020000', 'warm',  'c1', $get, 0, 1, 17, 1, 0, 'g', 6000, 15000,           1, $b, 20, '', '', ''],
                ['1001.030000', 'warm',  'c1', $get, 0, 1, 17, 1, 0, 'h', 4000, 4000,            0, $b, 20, '', '', ''],
                ['1002.000000', 'quick', 'c1', $get, 0, 1, 17, 1, 0, 'q', 2000, 966000,          0, $b, 20, '', '', ''],
    );
    NetatalkClientDiag::write_csv($rows, "$tmp/story.csv");
    my @got = map { [csv_line($_)] } split /\r\n/, slurp("$tmp/story.csv");
    shift @got;
    is_deeply(\@got, \@want, "the story's requests: each one's time, phase, wait, gap, requests ahead and sizes")
      or diag(join("\n", map { join(',', @{$_}) } @got));

    my (@requests, @verdicts, @tcp, @asks, @moved, @log_in);
    NetatalkClientDiag::report_requests($rows, \@requests);
    NetatalkClientDiag::verdicts($conns, $rows, \@verdicts);
    NetatalkClientDiag::tcp_health($conns, \@tcp);
    NetatalkClientDiag::server_asks($conns, \@asks);
    NetatalkClientDiag::transfers($rows, \@moved);
    NetatalkClientDiag::logins($conns, $rows, \@log_in);

    # a phase's wall runs from its first request to its last reply or request;
    # its gaps are those between a connection's requests of the phase
    my $head = ' command n wait_ms mean_us max_us flights errors';
    block_is(
             \@requests, '== phase all:', "the story's requests before the first mark", 1,
             '== phase all: 3 requests in 3 flights, 0.028 s wall, 0.020 s waiting for replies, 0.008 s client gaps, '
             . '0 unanswered',
             $head,
             ' FPOpenVol 1 8.0 8000 8000 1 0',
             ' FPLogin 1 6.0 6000 6000 1 0',
             ' DSIOpenSession 1 6.0 6000 6000 1 0',
             " slow: 8000 us FPOpenVol did - path ''",
             " slow: 6000 us FPLogin did - path ''",
             " slow: 6000 us DSIOpenSession did - path ''",
    );
    block_is(
            \@requests, '== phase cold:', "the story's first phase: both connections' requests, its five longest waits",
            1,
            '== phase cold: 8 requests in 7 flights, 0.113 s wall, 0.046 s waiting for replies, 0.040 s client gaps, '
            . '0 unanswered',
            $head,
            ' FPReadExt 2 12.0 6000 10000 1 0',
            ' FPEnumerateExt2 1 10.0 10000 10000 1 0',
            ' FPWriteExt 1 10.0 10000 10000 1 0',
            ' FPGetFileDirParms 2 5.0 2500 3000 2 1',
            ' FPOpenFork 1 5.0 5000 5000 1 0',
            ' FPCloseFork 1 4.0 4000 4000 1 0',
            ' path shape (names, parent hops): (0, 0) x1, (1, 0) x3',
            ' most requested DIDs: 17 x2, 2 x2',
            " slow: 10000 us FPEnumerateExt2 did 17 path '' bitmaps f0001 d0100",
            " slow: 10000 us FPWriteExt did - path ''",
            " slow: 10000 us FPReadExt did - path ''",
            " slow: 5000 us FPOpenFork did 17 path 'f'",
            " slow: 4000 us FPCloseFork did - path ''",
    );
    block_is(
            \@requests, '== phase warm:', "the story's second phase: two requests have no reply", 1,
            '== phase warm: 5 requests in 4 flights, 0.034 s wall, 0.015 s waiting for replies, 0.024 s client gaps, '
            . '2 unanswered',
            $head,
            ' FPGetFileDirParms 4 15.0 5000 6000 3 0',
            ' FPEnumerateExt2 1 0.0 0 0 1 0',
            ' path shape (names, parent hops): (0, 0) x1, (1, 0) x4',
            ' most requested DIDs: 17 x3, 18 x1, 2 x1',
            " slow: 6000 us FPGetFileDirParms did 17 path 'g' bitmaps f0001 d0100, 1 ahead of it",
            " slow: 5000 us FPGetFileDirParms did 17 path 'f' bitmaps f0001 d0100",
            " slow: 4000 us FPGetFileDirParms did 17 path 'h' bitmaps f0001 d0100",
    );
    my @none;
    NetatalkClientDiag::report_requests([], \@none);
    is_deeply(\@none, ['no AFP requests found'], 'a capture with no request says so');
    is_deeply(
              [map { $_->{data_bytes} } grep { $_->{cmd} eq 'FPWriteExt' } @{$rows}],
              [4000], "a write's bytes are its frame's less the request before them"
    );
    my $link   = 'the round trips line says how much of that is the link';
    my $waited = ' verdict: the server and the network set the pace: the client waited for replies';
    block_is(
             \@verdicts, '== phase all, connection c1', "the story's time before the first mark", 0,
             '== phase all, connection c1: 3 requests in 0.028 s',
             ' waiting for replies 0.020 s 71%',
             ' replies arriving 0.000 s 0%',
             ' written data leaving 0.000 s 0%',
             ' the client between a reply and its next request 0.008 s 29%',
             ' round trips: 3 flights of requests, 4.00 ms each: 0.012 s, 60% of the waiting',
             "$waited 71% of the time; $link",
    );
    block_is(
             \@verdicts, '== phase cold, connection c1',
             "the story's first phase: replies in several segments and a write that left in three milliseconds", 0,
             '== phase cold, connection c1: 7 requests in 0.113 s',
             ' waiting for replies 0.044 s 39%',
             ' replies arriving 0.026 s 23%',
             ' written data leaving 0.003 s 3%',
             ' the client between a reply and its next request 0.040 s 35%',
             ' round trips: 6 flights of requests, 4.00 ms each: 0.024 s, 55% of the waiting',
             "$waited 39% of the time; $link",
    );
    block_is(
             \@verdicts, '== phase cold, connection c2',
             'a connection older than the capture: its round trip is a bound, from the request that left in two', 0,
             '== phase cold, connection c2: 1 requests in 0.003 s',
             ' waiting for replies 0.002 s 67%',
             ' replies arriving 0.000 s 0%',
             ' written data leaving 0.000 s 0%',
             ' the client between a reply and its next request 0.001 s 33%',
             ' round trips: 1 flights of requests, at most 2.00 ms each: at most 0.002 s, 100% of the waiting'
             . " (the fastest ACK of the client's data; the connection began before the capture)",
             "$waited 67% of the time; $link",
    );
    block_is(
             \@verdicts, '== phase warm, connection c1',
             'the round trips are those of the answered requests; the client took most of this phase', 0,
             '== phase warm, connection c1: 4 requests in 0.034 s',
             ' waiting for replies 0.015 s 44%',
             ' replies arriving 0.000 s 0%',
             ' written data leaving 0.000 s 0%',
             ' the client between a reply and its next request 0.019 s 56%',
             ' round trips: 2 flights of requests, 4.00 ms each: 0.008 s, 53% of the waiting',
             ' verdict: the client set the pace: it took 56% of the time between a reply and its next request; a -t '
             . 'trace shows where',
    );
    is_deeply(block(\@verdicts, '== phase warm, connection c3'),
              [], 'a connection with no answered request in a phase has no figures there');
    block_is(
             \@verdicts, '== phase quick, connection c1',
             'round trips that took longer than the waits are all of the waiting, no more', 0,
             '== phase quick, connection c1: 1 requests in 0.002 s',
             ' waiting for replies 0.002 s 100%',
             ' replies arriving 0.000 s 0%',
             ' written data leaving 0.000 s 0%',
             ' the client between a reply and its next request 0.000 s 0%',
             ' round trips: 1 flights of requests, 4.00 ms each: 0.004 s, 100% of the waiting',
             "$waited 100% of the time; $link",
    );
    my $before = ' the connection began before the capture: window sizes unknown (start the capture before the mount, '
      . '-l, to see them)';
    block_is(
             \@tcp, '== TCP, connection c1', "the story's TCP: segments, resends, windows and round trips of each end",
             0,
             '== TCP, connection c1',
             ' client sent 0.01 MiB in 22 data segments, 1 resent (4.55%), 1 zero windows advertised',
             ' server sent 0.29 MiB in 235 data segments, 2 arrived late or twice (0.85%), 1 zero windows advertised',
             " round trip, client data to the server's ACK: smallest 1.00 ms, median 5.00 ms, 16 samples",
             ' handshake round trip: 4.00 ms',
             ' MSS: client 1300, server 1400; window scale: client 7, server 2',
             " client sends that filled the server's window, an estimate: 3 of 21",
    );
    block_is(
             \@tcp, '== TCP, connection c2', 'sequence numbers that pass 2**32 count as any other', 0,
             '== TCP, connection c2',
             ' client sent 0.00 MiB in 2 data segments, 0 resent (0.00%), 0 zero windows advertised',
             ' server sent 0.00 MiB in 3 data segments, 0 arrived late or twice (0.00%), 0 zero windows advertised',
             " round trip, client data to the server's ACK: smallest 2.00 ms, median 2.00 ms, 1 samples",
             $before,
    );
    block_is(
             \@tcp, '== TCP, connection c3', 'a connection of which one end is silent has no round trip', 0,
             '== TCP, connection c3',
             ' client sent 0.00 MiB in 1 data segments, 0 resent (0.00%), 0 zero windows advertised',
             ' server sent 0.00 MiB in 0 data segments, 0 arrived late or twice (0.00%), 0 zero windows advertised',
             $before,
    );
    is_deeply(\@asks, ["== the server's requests to the client", '   c1: DSIAttention 1'],
              "the server's attention is named, its tickle is not");
    my @idle = (' reads: none', ' writes: none', ' requests in flight: at most 1, 1.0 on average while any was');
    block_is(
             \@moved, "== transfers, phase $_", "the story's phase $_ moves no file data", 0,
             "== transfers, phase $_", @idle
    ) for qw(all quick);

    # the request of 1010 ms has no reply: it is in flight until the reply to
    # the next one ends at 1026 ms, beside that one from 1020 ms on
    block_is(
             \@moved,                                                                        '== transfers, phase warm',
             'a request with no reply in the capture is in flight until a later reply ends', 0,
             '== transfers, phase warm',
             ' reads: none',
             ' writes: none',
             ' requests in flight: at most 2, 1.2 on average while any was',
    );
    block_is(
             \@moved, '== transfers, phase cold',
             "the story's transfers: sizes, rate, order and the requests in flight",
             0,
             '== transfers, phase cold',
             ' reads: 2 on 1 fork, 0.29 MiB, 2.5 MiB/s over the phase; sizes <4K 1, <1M 1; sequential 1 of 1 later '
             . 'reads on a fork; forks data 2',
             ' writes: 1 on 1 fork, 0.00 MiB, 0.0 MiB/s over the phase; sizes <4K 1; sequential 0 of 0 later writes '
             . 'on a fork; forks data 1',
             ' requests in flight: at most 2, 1.2 on average while any was',
    );
    is_deeply(
              \@log_in,
              [
                 '   c1, from its first packet: session open 16.0 ms; login 6.0 ms in 1 request, result 0; '
               . 'first volume open 38.0 ms'
              ],
              "the story's login runs from the SYN"
    );

    # [phase, connection, requests, wall, waiting, arriving, leaving, the client's
    # own, flights, their round trips, whether those are exact, the sum of the waits]
    my @each = NetatalkClientDiag::phase_figures($conns, $rows);
    is_deeply(
              [map { rounded($_) } @each],
              [
               ['all',   'c1', 3, 0.028, 0.02,  0,      0,     0.008,  3, 0.012, 1, 0.02],
               ['cold',  'c1', 7, 0.113, 0.044, 0.0264, 0.003, 0.0396, 6, 0.024, 1, 0.044],
               ['cold',  'c2', 1, 0.003, 0.002, 0,      0,     0.001,  1, 0.002, 0, 0.002],
               ['warm',  'c1', 4, 0.034, 0.015, 0,      0,     0.019,  2, 0.008, 1, 0.015],
               ['quick', 'c1', 1, 0.002, 0.002, 0,      0,     0,      1, 0.004, 1, 0.002],
              ],
              "the story's figures per phase and connection"
    ) or diag(explain([map { rounded($_) } @each]));
    my @totals = map { rounded($_) } NetatalkClientDiag::phase_totals($rows, @each);
    is_deeply(
              \@totals,
              [
               ['all',   'all', 3, 0.028, 0.02,  0,      0,     0.008,  3, 0.012, 1],
               ['cold',  'all', 8, 0.113, 0.046, 0.0264, 0.003, 0.0406, 7, 0.026, 0],
               ['warm',  'all', 5, 0.034, 0.015, 0,      0,     0.019,  2, 0.008, 1],
               ['quick', 'all', 1, 0.002, 0.002, 0,      0,     0,      1, 0.004, 1],
              ],
              "a phase's totals: its own wall, the sums of its connections, exact only where each is"
    ) or diag(explain(\@totals));
    return;
}

# a TCP segment, and the packets that carry one: IPv4 with header options,
# IPv6 behind extension headers given as [type, bytes after its two first]
sub tcp {
    my ($sport, $dport, $seq, $payload, $ack) = @_;
    return pack('n n N N C C n n n', $sport, $dport, $seq, $ack // 0, 5 << 4, 0x18, 65535, 0, 0) . $payload;
}

sub ip4 {
    my ($src, $dst, $tcp, $options) = @_;
    $options //= '';
    my $ihl = 20 + length $options;
    return
        pack('C C n n n C C n a4 a4', 0x40 | $ihl / 4, 0, $ihl + length $tcp, 0, 0, 64, 6, 0, $src, $dst)
      . $options
      . $tcp;
}

sub ip6 {
    my ($src, $dst, $tcp, @ext) = @_;
    my ($body, $next) = ($tcp, 6);
    for my $e (reverse @ext) {
        my ($type, $rest) = @{$e};
        $body = pack('C C', $next, $type == 44 ? 0 : (2 + length $rest) / 8 - 1) . $rest . $body;
        $next = $type;
    }
    return pack('N n C C a16 a16', 0x60000000, length $body, $next, 64, $src, $dst) . $body;
}

# a capture of the given link type, byte order and time unit
sub write_pcap_as {
    my ($path, $recs, $linktype, $big, $nano) = @_;
    my ($u32, $u16) = $big ? ('N', 'n') : ('V', 'v');
    my $pcap =
      pack("$u32 $u16 $u16 $u32 $u32 $u32 $u32", $nano ? 0xa1b23c4d : 0xa1b2c3d4, 2, 4, 0, 0, 262144, $linktype);
    for my $r (@{$recs}) {
        my ($ts, $data) = @{$r};
        my $sec = int $ts;
        $pcap .= pack(
                      "$u32 $u32 $u32 $u32",
                      $sec,         sprintf('%.0f', ($ts - $sec) * ($nano ? 1e9 : 1e6)),
                      length $data, length $data
        ) . $data;
    }
    spew($path, $pcap);
    return;
}

# one request and its reply a millisecond later, in every link layer, IP
# version, byte order and time unit the helper reads
sub test_encapsulations {
    my ($tmp) = @_;
    my ($c6, $s6) = (pack('n8', 0xfd00, 0, 0, 0, 0, 0, 0, 2), pack('n8', 0xfd00, 0, 0, 0, 0, 0, 0, 1));
    my $request = dsi(0, 2, 1, enumext2(7));
    my $reply   = dsi(1, 2, 1, "\0" x 20);
    my @v4 = (
              tcp($CPORT, $SPORT, 1000, $request),
              tcp($SPORT, $CPORT, 9000, $reply, 1000 + length $request)
    );
    my $four  = sub { (ip4($CLIENT, $SERVER, $v4[0], $_[0]), ip4($SERVER, $CLIENT, $v4[1], $_[0])) };
    my $six   = sub { (ip6($c6, $s6, $v4[0], @_), ip6($s6, $c6, $v4[1], @_)) };
    my $mac   = "\0" x 12;
    my $ext   = [[0, "\0" x 6], [60, "\0" x 14], [43, "\0" x 6], [44, "\0" x 6]];
    my @cases = (

                 # name, link type, the link header before an IP packet, the packets
                 ['Ethernet',            1, $mac . pack('n', 0x0800),                               $four->()],
                 ['Ethernet and IPv6',   1, $mac . pack('n', 0x86dd),                               $six->()],
                 ['a VLAN tag',          1, $mac . pack('n n n', 0x8100, 5, 0x0800),                $four->()],
                 ['two VLAN tags',       1, $mac . pack('n n n n n', 0x88a8, 5, 0x8100, 6, 0x86dd), $six->()],
                 ['IPv4 header options', 1, $mac . pack('n', 0x0800),                               $four->("\1" x 8)],
                 ['IPv6 extension headers',        1,   $mac . pack('n', 0x86dd),                   $six->(@{$ext})],
                 ['BSD loopback',                  0,   pack('V', 2),                               $four->()],
                 ['BSD loopback, the other order', 0,   pack('N', 2),                               $four->()],
                 ['BSD loopback and IPv6',         0,   pack('V', 28),                              $six->()],
                 ['Linux cooked',                  113, pack('n n n a8 n', 0, 1, 6, '', 0x0800),    $four->()],
                 ['Linux cooked, version 2',       276, pack('n n N n C C a8', 0x86dd, 0, 2, 1, 0, 6, ''), $six->()],
                 ['raw IP',                        101, '',                                                $four->()],
                 ['raw IP of the BSDs',            12,  '',                                                $six->()],
                 ['raw IP of OpenBSD',             14,  '',                                                $four->()],
    );
    my $rows_of = sub {
        my ($linktype, $recs, @how) = @_;
        write_pcap_as("$tmp/link.pcap", $recs, $linktype, @how);
        my (undef, $rows) =
          NetatalkClientDiag::analyse_capture("$tmp/link.pcap", 548, NetatalkClientDiag::new_names(1));
        return [map { [$_->{cmd}, $_->{did}, sprintf('%.6f %.0f', $_->{t}, $_->{wait_us} // -1)] } @{$rows}];
    };
    my $want = [['FPEnumerateExt2', 7, '10.250000 1000']];
    for my $case (@cases) {
        my ($name, $linktype, $link, @packets) = @{$case};

        # bytes after the IP packet, as a short Ethernet frame has, are not
        # the segment's
        my @recs = ([10.25, $link . $packets[0] . "\0" x 6], [10.251, $link . $packets[1] . "\0" x 6]);
        is_deeply($rows_of->($linktype, \@recs), $want, "a capture of $name is read");
    }
    my @plain = map { $mac . pack('n', 0x0800) . $_ } $four->();
    my @recs  = ([10.25, $plain[0]], [10.251, $plain[1]]);
    is_deeply($rows_of->(1, \@recs, 0, 1), $want, 'a capture with nanosecond times is read');
    is_deeply($rows_of->(1, \@recs, 1, 0), $want, "a capture in the other byte order is read");
    is_deeply($rows_of->(1, \@recs, 1, 1), $want, 'and so is one with nanosecond times in that order');

    # what is no TCP over IP, or no link layer the helper knows, is passed by
    my $udp = ip4($CLIENT, $SERVER, $v4[0]);
    substr($udp, 9, 1) = chr 17;
    my @other = (
                 [10.1, $mac . pack('n',   0x0806) . ("\0" x 28)],
                 [10.2, $mac . pack('n',   0x0800) . $udp],
                 [10.3, $mac . pack('n n', 0x8100, 5)],
                 [10.4, $mac . pack('n',   0x86dd) . substr(ip6($c6, $s6, $v4[0], [17, "\0" x 6]), 0, 48)],
                 [10.5, $mac . pack('n',   0x0800) . substr(ip4($CLIENT, $SERVER, $v4[0]),         0, 30)],
    );
    is_deeply($rows_of->(1,   [@other, @recs]), $want, 'frames that carry no TCP segment are passed by');
    is_deeply($rows_of->(105, \@recs),          [],    'a link layer the helper does not know yields no request');
    is_deeply(
              $rows_of->(0, [map { [$_->[0], pack('V', 7) . substr($_->[1], 14)] } @recs]),
              [],
              'a loopback frame of a family that is not IP is passed by'
    );
    ok(
       !eval {
           NetatalkClientDiag::read_pcap($0, sub { });
           1;
       } && $@ =~ /not a classic pcap file/,
       'a file that is no capture is refused by name'
    );

    # the MSS and the window scale of a SYN, among other options
    my $mss  = pack('C C n', 2, 4, 1460);
    my $wide = pack('C C C', 3, 3, 7);
    for my $case (
                  ['an MSS, a pad and a window scale', $mss . "\1" . $wide,              {mss => 1460, wscale => 7}],
                  ['an option before them',            pack('C C a8', 8, 10, '') . $mss, {mss => 1460}],
                  ['a window scale above 14',          pack('C C C', 3, 3, 15),          {wscale => 14}],
                  ['the end of the options',           "\0" . $mss,                      {}],
                  ['an MSS that is cut off',           pack('C C C', 2, 4, 5),           {}],
                  ['an option with no length',         $wide . pack('C', 2),             {wscale => 7}],
                  ['a length below two',               pack('C C', 9, 0) . $mss,         {}],
                  ['an MSS of the wrong length',       pack('C C C', 2, 3, 0) . $wide,   {wscale => 7}],
                  ['a window scale of the wrong one',  pack('C C n', 3, 4, 7) . $mss,    {mss => 1460}],
    ) {
        is_deeply(NetatalkClientDiag::tcp_options($case->[1]), $case->[2], "TCP options: $case->[0]");
    }
    return;
}

# the fields of single requests: each kind of path with bytes after it, the
# forks of an open, the transfers of AFP 2 and offsets above 4 GiB
sub test_decoding {
    my $names = NetatalkClientDiag::new_names(1);
    my $path  = sub { [NetatalkClientDiag::decode_path($_[0] . 'JUNK', $_[1] // 0, $names)] };
    is_deeply($path->(pack('C C', 2, 7) . "one\0two"), [2, 0, 'one/two'],   'a path of long names ends at its length');
    is_deeply($path->(pack('C C', 1, 3) . 'one'),      [1, 0, 'one'],       'and so does one of short names');
    is_deeply($path->(path3("a\0\0\0b")),              [2, 2, 'a/../../b'], 'a UTF-8 path ends at its length too');
    is_deeply($path->('xx' . path3("a\0\0"), 2),  [1, 1, 'a/..'], 'a path may end on its way up, and start anywhere');
    is_deeply($path->(pack('C C', 9, 3) . 'one'), [0, 0, ''],     'a path of an unknown kind is none');
    is_deeply([NetatalkClientDiag::decode_path("\3", 0, $names)],  [0, 0, ''], 'a path that is cut off is none');
    is_deeply([NetatalkClientDiag::decode_path('abc', 3, $names)], [0, 0, ''], 'nor is one past the end');
    my $row = sub {
        my ($payload, $cmd, $code) = @_;
        return NetatalkClientDiag::afp_request($payload, length $payload, $cmd // 2, $code // 0, $names);
    };
    is($row->(openfork(2, 'f', 1))->{fork}, 'rsrc', 'an open with the resource flag opens the resource fork');
    is($row->(openfork(2, 'f', 0))->{fork}, 'data', 'one without it the data fork');
    my $old = $row->(pack('C C n l> l> C C', 27, 0, 9, 4096, 512, 0, 0));
    is_deeply([@{$old}{qw(cmd refnum offset count)}], ['FPRead', 9, 4096, 512], 'a read of AFP 2 has 32-bit fields');
    $old = $row->(pack('C C n l> l>', 33, 0, 9, 100, 3) . 'abc', 6, 12);
    is_deeply(
              [@{$old}{qw(cmd refnum offset count data_bytes)}],
              ['FPWrite', 9, 100, 3, 3], 'and so has a write, whose data follows them'
    );
    my $far = $row->(readext(9, 5 * 2**32 + 7, 2**32 + 1));
    is_deeply([@{$far}{qw(offset count)}], [21474836487, 4294967297], 'an offset and a count above 4 GiB are read');
    is(NetatalkClientDiag::s64("\xff" x 8), -1, 'a 64-bit field is signed');
    my $short = $row->(pack('C C n N', 3, 0, 5, 77));
    is_deeply([@{$short}{qw(cmd vol did path)}], ['FPCloseDir', 5, 77, ''],
              'a request of eight bytes has its volume and DID');
    $short = $row->(pack('C C n N n n', 34, 0, 5, 77, 0x0003, 0x0140));
    is_deeply([@{$short}{qw(did bitmaps names)}], [77, 'f0003 d0140', 0], 'one of twelve its bitmaps, and no path');
    $short = $row->(pack('C C n', 34, 0, 5));
    is_deeply([@{$short}{qw(cmd vol did bitmaps)}], ['FPGetFileDirParms', undef, undef, ''],
              'a request cut before its DID has neither');
    return;
}

# the same DSI ID three times on one connection: each request takes the
# first reply with its ID that began after the request left
sub test_reused_id {
    my ($tmp) = @_;
    my $c = capture();
    exchange($c, 700.000, 7, enumext2(1), 0.001);
    exchange($c, 700.010, 7, enumext2(2), 0.002);
    exchange($c, 700.020, 7, enumext2(3), 0.003);
    my (undef, $rows) = analyse($c, $tmp, 'reused');
    is_deeply([map { sprintf('%d %.0f', $_->{did}, $_->{wait_us}) } @{$rows}],
              ['1 1000', '2 2000', '3 3000'], 'an ID the connection uses again pairs each request with its own reply');
    return;
}

# a direction longer than 4 GiB, a SYN sent again and a SYN that starts anew
sub test_sequence_numbers {
    my ($tmp) = @_;
    my $far = 5 * 2**30;
    is(NetatalkClientDiag::seq_at((1000 + $far + 7) % 2**32, 1000, $far),
       $far + 7, 'a sequence number is placed by the offset its stream stands at, past 4 GiB too');
    is(NetatalkClientDiag::seq_at((1000 + $far - 100) % 2**32, 1000, $far),
       $far - 100, 'and behind that offset for a byte sent again');
    is(NetatalkClientDiag::seq_at(990, 1000, 0), -10, "a byte before the stream's start is below 0");

    # six segments of the client's, 1 GiB apart, each acknowledged 2 ms later
    my @recs;
    for my $k (0 .. 5) {
        my ($t, $seq) = (900 + $k * 0.010, (1000 + $k * 2**30) % 2**32);
        push @recs, [$t, frame($CLIENT, $SERVER, $CPORT, $SPORT, $seq, 'x' x 100, 0x18, 9000)],
          [$t + 0.002, frame($SERVER, $CLIENT, $SPORT, $CPORT, 9000, '', 0x10, ($seq + 100) % 2**32)];
    }
    my ($conns) = analyse(\@recs, $tmp, 'far');
    my @tcp;
    NetatalkClientDiag::tcp_health($conns, \@tcp);
    ok(
       has(
           join("\n", map { words($_) } @tcp),
           ' client sent 0.00 MiB in 6 data segments, 0 resent',
           'median 2.00 ms, 6 samples'
       ),
       'segments and ACKs past 4 GiB are new data and its ACKs, none a resend'
    ) or diag(join("\n", @tcp));

    # the client's SYN sent again a second later, for want of an answer
    my $c      = capture();
    my $opts   = syn_options(1460, 6);
    my $syn    = sub { [$_[0], frame($CLIENT, $SERVER, $CPORT, $SPORT, $_[1], '', 0x02, 0,     65535, $opts)] };
    my $synack = sub { [$_[0], frame($SERVER, $CLIENT, $SPORT, $CPORT, $_[1], '', 0x12, $_[2], 65535, $opts)] };
    push @{$c->{recs}}, $syn->(950, $c->{cseq} - 1), $syn->(951, $c->{cseq} - 1),
      $synack->(951.0001, $c->{sseq} - 1, $c->{cseq});
    exchange($c, 951.005, 1, '', 0.002, "\0" x 4, 4);
    exchange($c, 951.010, 2, enumext2(1), 0.001);
    ($conns, my $rows) = analyse($c, $tmp, 'syn-again');
    is(join(' ', map { $_->{label} } @{$conns}) . ': ' . join(' ', map { $_->{conn} } @{$rows}),
       'c1: c1 c1', "a connection's own SYN sent again opens no second connection");

    # the SYN-ACK may answer either SYN: the session runs from the first, and
    # the round trip is the fastest ACK of the client's data, 1 ms, at most
    my (@log_in, @health, @said);
    NetatalkClientDiag::logins($conns, $rows, \@log_in);
    NetatalkClientDiag::tcp_health($conns, \@health);
    NetatalkClientDiag::verdicts($conns, $rows, \@said);
    ok(has("@log_in", 'session open 1007.0 ms'), "the session's open runs from the first SYN") or diag("@log_in");
    is_deeply([map { sprintf('%.4f', $_) } NetatalkClientDiag::round_trip($conns->[0])],
              ['0.0010', '0.0000'], 'a SYN sent again leaves the handshake no exact round trip');
    ok(
          has(join("\n",  @health), 'the client sent its SYN again: the handshake gives no round trip')
       && !has(join("\n", @health), 'handshake round trip:')
       && has(
              join("\n", @said),
              "at most 1.00 ms each: at most 0.002 s, 67% of the waiting (the fastest ACK of the client's data; "
              . 'the client sent its SYN again)'
       ),
       'and the reports say why the round trip is a bound'
    ) or diag(join("\n", @health, @said));

    # and a SYN with another sequence number on the same ports, which does
    @{$c}{qw(cseq sseq)} = (70001, 80001);
    push @{$c->{recs}}, $syn->(960, 70000), $synack->(960.0001, 80000, 70001);
    exchange($c, 960.010, 1, enumext2(2), 0.001);
    (undef, $rows) = analyse($c, $tmp, 'syn-anew');
    is_deeply(
              [map { [$_->{conn}, $_->{did} // '-'] } @{$rows}],
              [['c1', '-'], ['c1', 1], ['c2', 2]],
              'a SYN with another sequence number on the same ports starts the next connection'
    );

    # with a connection of another port opened between the two, the first
    # stays first
    my $between = sub { [$_[0], frame($CLIENT, $SERVER, $_[1], $SPORT, $_[2], '', 0x02, 0, 65535, $opts)] };
    ($conns) =
      analyse([$between->(970, $CPORT, 100), $between->(971, $CPORT + 1, 200), $between->(972, $CPORT, 300)],
              $tmp, 'syn-between');
    is(join(' ', map { $_->{label} } @{$conns}),
       'c1 c2 c3', 'a connection whose ports a later one takes keeps its place among the connections');

    # a server that takes segments of 1400 bytes has 1350 left of its window
    my $w = capture();
    push @{$w->{recs}},
      [410, frame($CLIENT, $SERVER, $CPORT, $SPORT, $w->{cseq} - 1, '', 0x02, 0, 65535, syn_options(1300))],
      [
       410.0001,
       frame($SERVER, $CLIENT, $SPORT, $CPORT, $w->{sseq} - 1, '', 0x12, $w->{cseq}, 2000, syn_options(1400))
      ];
    c2s($w, 410.010, 'x' x 650);
    ($conns) = analyse($w, $tmp, 'window');
    @health = ();
    NetatalkClientDiag::tcp_health($conns, \@health);
    ok(
       has(join("\n", @health), "client sends that filled the server's window, an estimate: 1 of 1"),
       "a send fills the window where less than the receiver's MSS is left"
    ) or diag(join("\n", @health));

    # with a scale of 2 offered by both, the SYN-ACK's 2000 are 2000 and a
    # later segment's 1000 are 4000: the first send fills, the second does not
    my $s = capture();
    push @{$s->{recs}},
      [411, frame($CLIENT, $SERVER, $CPORT, $SPORT, $s->{cseq} - 1, '', 0x02, 0, 65535, syn_options(1300, 2))],
      [
       411.0001,
       frame($SERVER, $CLIENT, $SPORT, $CPORT, $s->{sseq} - 1, '', 0x12, $s->{cseq}, 2000, syn_options(1400, 2))
      ];
    c2s($s, 411.010, 'x' x 650);
    push @{$s->{recs}}, [411.011, frame($SERVER, $CLIENT, $SPORT, $CPORT, $s->{sseq}, '', 0x10, $s->{cseq}, 1000)];
    c2s($s, 411.020, 'x' x 650);
    ($conns) = analyse($s, $tmp, 'window-scaled');
    @health = ();
    NetatalkClientDiag::tcp_health($conns, \@health);
    ok(
       has(join("\n", @health), "client sends that filled the server's window, an estimate: 1 of 2"),
       "a SYN-ACK's window counts as it stands, a later one by the scale"
    ) or diag(join("\n", @health));
    return;
}

# segments that overlap, that come out of order and that the capture lost
sub test_segments {
    my ($tmp) = @_;
    my $reply = dsi(1, 2, 1, "\0" x 20);
    my $c;
    my $part = sub {
        my ($t, $from, $to, $bytes) = @_;
        return [
                $t,
                frame(
                      $SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} + $from,
                      substr($bytes // $reply, $from, $to - $from),
                      0x18, $c->{cseq}
                )
        ];
    };

    # the reply's bytes 10 to 19, then 10 to 35 in one segment, then 0 to 9
    $c = capture();
    handshake($c, 970);
    c2s($c, 970.010, dsi(0, 2, 1, enumext2(1)));
    push @{$c->{recs}}, $part->(970.011, 10, 20), $part->(970.012, 10, 36), $part->(970.013, 0, 10);
    my (undef, $rows) = analyse($c, $tmp, 'overlap');
    is_deeply([map { sprintf('%.0f', $_->{wait_us} // -1) } @{$rows}],
              ['3000'], 'a longer segment at an offset that holds one adds its further bytes');

    # a reply whose last 26 bytes arrive 5 ms before its first 10
    $c = capture();
    handshake($c, 971);
    c2s($c, 971.010, dsi(0, 2, 1, enumext2(1)));
    push @{$c->{recs}}, $part->(971.011, 10, 36), $part->(971.016, 0, 10);
    (undef, $rows) = analyse($c, $tmp, 'tail-first');
    is_deeply(
              [map { sprintf('%.3f', ($_ // 0) - 971) } @{$rows->[0]}{qw(t_reply t_reply_end)}],
              ['0.016', '0.016'],
              'a reply is all there when its last segment to come is'
    );

    # two requests in flight: the first reply's head, the whole second reply,
    # then the first reply's tail, which the second cannot be read before
    $c = capture();
    handshake($c, 972);
    c2s($c, 972.010, dsi(0, 2, 1, enumext2(1)));
    c2s($c, 972.011, dsi(0, 2, 2, enumext2(2)));
    push @{$c->{recs}}, $part->(972.020, 0, 16),
      [972.030, frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} + 36, dsi(1, 2, 2, "\0" x 20), 0x18, $c->{cseq})],
      $part->(972.040, 16, 36);
    (undef, $rows) = analyse($c, $tmp, 'late-tail');
    is_deeply(
              [map { [sprintf('%.0f', $_->{wait_us} // -1), sprintf('%.3f', ($_->{t_reply} // 0) - 972)] } @{$rows}],
              [['10000', '0.020'], ['0', '0.040']],
              'a reply is there when the bytes before it are: no wait is below nothing'
    );

    # the capture lost the result code of the second reply's header
    $c = capture();
    handshake($c, 975);
    exchange($c, 975.010, 1, enumext2(1), 0.001);
    c2s($c, 975.020, dsi(0, 2, 2, enumext2(2)));
    my $second = dsi(1, 2, 2, "\0" x 20);
    push @{$c->{recs}}, $part->(975.021, 0, 4, $second), $part->(975.0212, 8, 36, $second);
    $c->{sseq} += length $second;
    exchange($c, 975.030, 3, enumext2(3), 0.001);
    (undef, $rows) = analyse($c, $tmp, 'lost-code');
    is_deeply(
              [map { [$_->{did}, $_->{result} // 'none', sprintf('%.0f', $_->{wait_us} // -1)] } @{$rows}],
              [[1, 0, '1000'], [2, 'none', '-1'], [3, 0, '1000']],
              'filler in a header is no result: that reply is passed by, and the next is read'
    );

    # the capture lost the path of a request and the first fields of an open's reply
    $c = capture();
    handshake($c, 980);
    exchange($c, 980.010, 1, enumext2(1), 0.001);
    my $request = dsi(0, 2, 2, getfiledirparms(2, 'a name the capture lost'));
    push @{$c->{recs}},
      [980.020, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, substr($request, 0, 28), 0x18, $c->{sseq})],
      [980.0202, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} + 40, substr($request, 40), 0x18, $c->{sseq})];
    $c->{cseq} += length $request;
    s2c($c, 980.021, dsi(1, 2, 2, "\0" x 20));
    c2s($c, 980.030, dsi(0, 2, 3, openfork(2, 'f')));
    my $opened = dsi(1, 2, 3, pack('n n', 0, 256) . "\0" x 16);
    push @{$c->{recs}},
      [980.031, frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq}, substr($opened, 0, 16), 0x18, $c->{cseq})],
      [980.0312, frame($SERVER, $CLIENT, $SPORT, $CPORT, $c->{sseq} + 20, substr($opened, 20), 0x18, $c->{cseq})];
    $c->{sseq} += length $opened;
    exchange($c, 980.040, 4, readext(256, 0, 100), 0.001, 'r' x 100);
    (undef, $rows, undef, my $path) = analyse($c, $tmp, 'lost');
    is_deeply(
              [
               map {
                   [
                    $_->{cmd}, $_->{partial} ? 'partial' : 'whole', $_->{fork} // '-',
                    sprintf('%.0f', $_->{wait_us} // -1)
                   ]
               } @{$rows}
              ],
              [
               ['FPEnumerateExt2', 'whole',   '-',    '1000'],
               ['DSICommand',      'partial', '-',    '800'],
               ['FPOpenFork',      'partial', 'data', '1000'],
               ['FPReadExt',       'whole',   '-',    '1000'],
              ],
              'filler is read as no field: a request goes by its frame, a reply keeps its times, a fork is not named'
    ) or diag(explain($rows));
    my @summary;
    mkdir "$tmp/lost-share" or die "$tmp/lost-share: $!";
    my (undef, $holed) =
      NetatalkClientDiag::capture_report($path, 548,     "$tmp/lost-share", NetatalkClientDiag::new_names(1),
                                         [],    sub { }, \@summary);
    ok(
       scalar(grep { index($_, '2 requests or their replies hold bytes the capture lost') >= 0 } @summary),
       'the summary counts the requests and replies with lost bytes'
    ) or diag(join("\n", @summary));
    is($holed, 1, 'and the connection that lost bytes the client sent is counted');

    # the capture ends eight bytes into the header after the session's open
    $c = capture();
    handshake($c, 985);
    c2s($c, 985.010, dsi(0, 4, 1, pack('C C N', 1, 4, 1048576)));
    c2s($c, 985.020, substr(dsi(0, 2, 2, enumext2(1)), 0, 8));
    (undef, $rows) = analyse($c, $tmp, 'cut-header');
    is_deeply(
              [map { $_->{cmd} } @{$rows}],
              ['DSIOpenSession'], 'a stream seen from its SYN on keeps the frame before a header the capture cut'
    );

    # and a stream the capture joined midway keeps it too
    $c = capture();
    c2s($c, 985.510, dsi(0, 4, 1, pack('C C N', 1, 4, 1048576)));
    c2s($c, 985.520, substr(dsi(0, 2, 2, enumext2(1)), 0, 8));
    (undef, $rows) = analyse($c, $tmp, 'cut-header-midway');
    is_deeply(
              [map { $_->{cmd} } @{$rows}],
              ['DSIOpenSession'], 'a stream joined midway keeps a whole frame before a header the capture cut'
    );

    # what follows the frame must be able to begin a header, as far as it goes
    my $next = dsi(0, 2, 2, enumext2(1));
    my @tails = (
                 ['one byte of flags',                substr($next, 0, 1),          1],
                 ['twelve bytes with a length',       substr($next, 0, 12),         1],
                 ['flags no header has',              "\x02" . substr($next, 1, 7), 0],
                 ['a command no header has',          "\x00\x09",                   0],
                 ['a length no frame has',            substr($next, 0, 8) . pack('N', 0x7fffffff), 0],
                 ['a length byte no frame has',       substr($next, 0, 8) . "\x11",                0],
                 ['thirteen bytes that end in a NUL', substr($next, 0, 13),                        1],
                 ['a reserved byte that is set',      substr($next, 0, 12) . "\x01",               0],
                 ['fifteen bytes whose last is set',  substr($next, 0, 14) . "\x01",               0],
                 ['sixteen bytes that are no header', substr($next, 0, 12) . pack('N', 1),         0],
    );
    for my $tail (@tails) {
        $c = capture();
        c2s($c, 985.610, dsi(0, 4, 1, pack('C C N', 1, 4, 1048576)));
        c2s($c, 985.620, $tail->[1]);
        (undef, $rows) = analyse($c, $tmp, 'cut-header-tail');
        is(scalar(@{$rows}), $tail->[2],
           "a stream joined midway: a frame before $tail->[0] is " . ($tail->[2] ? 'kept' : 'not trusted'));
    }

    # the first half of a request is captured 5 ms after the request behind it
    $c = capture();
    handshake($c, 986);
    my ($one, $two) = (dsi(0, 2, 1, enumext2(1)), dsi(0, 2, 2, enumext2(2)));
    my $half = int(length($one) / 2);
    my $sent = sub { [$_[0], frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} + $_[1], $_[2], 0x18, $c->{sseq})] };
    push @{$c->{recs}}, $sent->(986.008, $half, substr($one, $half)), $sent->(986.010, length $one, $two),
      $sent->(986.015, 0, substr($one, 0, $half));
    $c->{cseq} += length($one) + length($two);
    s2c($c, 986.020, dsi(1, 2, 1, "\0" x 20));
    s2c($c, 986.025, dsi(1, 2, 2, "\0" x 20));
    (undef, $rows) = analyse($c, $tmp, 'order');
    is_deeply(
              [map { [$_->{did}, sprintf('%.0f', $_->{wait_us} // -1), $_->{ahead}] } @{$rows}],
              [[2, '5000', 1], [1, '5000', 0]],
              "a connection's waits follow the order of its stream, not of each request's first bytes in the capture"
    ) or diag(explain($rows));

    # with a request before the two that is answered between their first
    # bytes: the one captured first left with both others unanswered
    $c = capture();
    handshake($c, 986.5);
    c2s($c, 986.501, dsi(0, 2, 9, enumext2(9)));
    push @{$c->{recs}}, $sent->(986.508, $half, substr($one, $half)), $sent->(986.510, length $one, $two),
      $sent->(986.515, 0, substr($one, 0, $half));
    $c->{cseq} += length($one) + length($two);
    s2c($c, 986.512, dsi(1, 2, 9, "\0" x 20));
    s2c($c, 986.520, dsi(1, 2, 1, "\0" x 20));
    s2c($c, 986.525, dsi(1, 2, 2, "\0" x 20));
    (undef, $rows) = analyse($c, $tmp, 'order-ahead');
    is_deeply(
              [map { [$_->{did}, sprintf('%.0f', $_->{wait_us} // -1), $_->{ahead}] } @{$rows}],
              [[9, '11000', 0], [2, '5000', 2], [1, '5000', 0]],
              'a request answered before a row left is still ahead of a row behind it that left earlier'
    ) or diag(explain($rows));

    # and with one before those that is answered last: as the request
    # captured late left, that one alone was unanswered
    $c = capture();
    handshake($c, 986.7);
    c2s($c, 986.7005, dsi(0, 2, 8, enumext2(8)));
    c2s($c, 986.701,  dsi(0, 2, 9, enumext2(9)));
    push @{$c->{recs}}, $sent->(986.708, $half, substr($one, $half)), $sent->(986.710, length $one, $two),
      $sent->(986.715, 0, substr($one, 0, $half));
    $c->{cseq} += length($one) + length($two);
    s2c($c, 986.712, dsi(1, 2, 9, "\0" x 20));
    s2c($c, 986.720, dsi(1, 2, 1, "\0" x 20));
    s2c($c, 986.725, dsi(1, 2, 2, "\0" x 20));
    s2c($c, 986.730, dsi(1, 2, 8, "\0" x 20));
    (undef, $rows) = analyse($c, $tmp, 'order-ahead-late');
    is_deeply(
              [map { [$_->{did}, sprintf('%.0f', $_->{wait_us} // -1), $_->{ahead}] } @{$rows}],
              [[8, '5000', 0], [9, '11000', 1], [2, '5000', 3], [1, '5000', 1]],
              'of several still unanswered, those answered before a row left are passed by and the rest counted'
    ) or diag(explain($rows));

    # the capture lost a request's bytes from its AFP command on
    $c = capture();
    handshake($c, 987);
    exchange($c, 987.010, 1, enumext2(1), 0.001);
    my $headed = dsi(0, 2, 2, getfiledirparms(2, 'a name the capture lost'));
    push @{$c->{recs}},
      [987.020, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, substr($headed, 0, 16), 0x18, $c->{sseq})],
      [987.0202, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} + 30, substr($headed, 30), 0x18, $c->{sseq})];
    $c->{cseq} += length $headed;
    s2c($c, 987.021, dsi(1, 2, 2, "\0" x 20));
    exchange($c, 987.030, 3, enumext2(3), 0.001);
    (undef, $rows) = analyse($c, $tmp, 'lost-command');
    is_deeply(
              [map { [$_->{cmd}, $_->{partial} ? 'partial' : 'whole'] } @{$rows}],
              [['FPEnumerateExt2', 'whole'], ['DSICommand', 'partial'], ['FPEnumerateExt2', 'whole']],
              "a request whose AFP command the capture lost is kept, by its frame's name"
    ) or diag(explain($rows));
    return;
}

# a write that leaves while a read is waited for and its reply arrives
sub test_time_shares {
    my ($tmp) = @_;
    my $c = capture();
    handshake($c, 990);
    my $at    = sub { 990.010 + $_[0] / 1000 };
    my $write = dsi(0, 6, 2, writeext(256, 0, 'W' x 4000), 20);
    my $reply = dsi(1, 2, 1, 'R' x 5000);

    # ms: the read leaves at 0, the write from 1 to 4, the read's reply
    # arrives from 3 to 8 and the write's at 12
    c2s($c, $at->(0), dsi(0, 2, 1, readext(256, 0, 5000)));
    c2s($c, $at->(1 + $_), substr($write, 1009 * $_, 1009)) for 0 .. 2;
    s2c($c, $at->(3), substr($reply, 0, 836));
    c2s($c, $at->(4), substr($write, 3027));
    s2c($c, $at->(3 + $_), substr($reply, 836 * $_, 836)) for 1 .. 5;
    s2c($c, $at->(12), dsi(1, 6, 2, "\0" x 8));
    my ($conns, $rows) = analyse($c, $tmp, 'shares');
    my ($f) = NetatalkClientDiag::phase_figures($conns, $rows);

    # leaving 1 to 4, arriving 4 to 8, waiting 0 to 1 and 8 to 12; the waits
    # are 0 to 3 and 8 to 12
    is_deeply(
              rounded($f),
              ['all', 'c1', 2, 0.012, 0.005, 0.004, 0.003, 0, 1, 0.0001, 1, 0.007],
              'each instant of a phase is one part: written data leaving, else a reply arriving, else waiting'
    ) or diag(explain($f));
    is(sprintf('%.6f', sum(@{$f}[4 .. 7])), sprintf('%.6f', $f->[3]), 'the four parts add up to the wall time');

    # the phase's row for all connections, of two alike and of two of which one has no round trip
    my @pair = ([@{$f}], [@{$f}]);
    my ($whole) = NetatalkClientDiag::phase_totals($rows, @pair);
    $pair[1][9] = undef;
    my ($part) = NetatalkClientDiag::phase_totals($rows, @pair);
    is(sprintf('%.4f', $whole->[9]), '0.0002', "a phase's round trips are the sum of its connections' round trips");
    ok(!defined $part->[9], 'and none where one of its connections has no round trip');
    is(NetatalkClientDiag::ranges_minus([[0, 10], [20, 30], [40, 50]], [[5, 22], [25, 45]]),
       13, 'ranges in order are taken from ranges in order, each where it overlaps');
    my @out;
    NetatalkClientDiag::verdicts($conns, $rows, \@out);
    block_is(
             \@out, '== phase all, connection c1',
             'the shares add up to the whole, and the round trips are a share of the waits', 0,
             '== phase all, connection c1: 2 requests in 0.012 s',
             ' waiting for replies 0.005 s 42%',
             ' replies arriving 0.004 s 33%',
             ' written data leaving 0.003 s 25%',
             ' the client between a reply and its next request 0.000 s 0%',
             ' round trips: 1 flights of requests, 0.10 ms each: 0.000 s, 1% of the waiting',
             ' verdict: the server and the network set the pace: the client waited for replies 42% of the time; the '
             . 'round trips line says how much of that is the link',
    );
    return;
}

# reads built as rows: every size class, a read with no offset, and a fork
# read out of order
sub test_transfer_sizes {
    my @rows;
    my $read = sub {
        my ($t, $offset, $bytes) = @_;
        push @rows,
          {
           phase       => 'all',
           conn        => 'c1',
           cmd         => 'FPReadExt',
           afp         => 60,
           refnum      => 5,
           fork        => 'data',
           offset      => $offset,
           reply_bytes => $bytes,
           t           => $t,
           t_reply_end => $t + 0.5
          };
    };
    $read->(1, 0,       4095);
    $read->(2, 4095,    4096);
    $read->(3, 8191,    65536);
    $read->(4, undef,   262144);
    $read->(5, 73727,   1048575);
    $read->(6, 0,       1048576);
    $read->(7, 1048576, 100);
    my @out;
    NetatalkClientDiag::transfers(\@rows, \@out);

    # 2433122 bytes in the 6.5 s from the first request to the last reply;
    # the read with no offset neither follows nor is followed
    is_deeply(
            [map { words($_) } @out],
            [
             '== transfers, phase all',
             ' reads: 7 on 1 fork, 2.32 MiB, 0.4 MiB/s over the phase; sizes <4K 2, <64K 1, <256K 1, <1M 2, >=1M 1; '
             . 'sequential 4 of 5 later reads on a fork; forks data 7',
             ' writes: none',
             ' requests in flight: at most 1, 1.0 on average while any was',
            ],
            'a size is in the class below its bound; a read follows another where it starts at its end'
    ) or diag(join("\n", @out));
    return;
}

my $STATUS = <<'EOF';
Server "hilltop.example"
    connection: 10.9.8.7:548 (active)
    using AFP version: AFP3.4
    server UAMs: Cleartxt Passwrd, DHX2 (used)
    login message: Welcome to Hilltop Farm
    type: Netatalk4.7.0dev
    signature: f33b7c70d0769d6636746a4e2860320d
    transmit delay: 11ms
    quantum: 1077248
    last request id: LASTID in queue: 0
    transfer: RX(rx) 1239(tx)
    runt packets: 0
    afpGetSrvrParms: 1
    afpEnumerateExt2: ENUMS
Volume "Shared Projects"
    id: 1
    attribs: 0x1a3
    mounted: /home/alice/afp mount
    cache: ENTRIES entries, HITS hits, 5 misses, 0 stat hits, 0 negative hits, 4 fetches, 12 inserts, 0 evictions, 0 invalidations
    uid/gid mapping: Common user directory (0/0)
    Unix permissions: Yes
EOF

sub status_text {
    my (%with) = @_;
    my $text = $STATUS . ($with{more} // '');
    $text =~ s/\b(LASTID|RX|ENUMS|ENTRIES|HITS)\b/$with{$1}/g;
    return $text;
}

sub test_status {
    my $before = status_text(LASTID => 21, RX => 540840, ENUMS => 12, ENTRIES => 12, HITS => 3);
    my $after = status_text(
                            LASTID  => 60,
                            RX      => 990840,
                            ENUMS   => 30,
                            ENTRIES => 40,
                            HITS    => 9,
                            more    => "    window: 4 quanta\n    writes behind: 7 requests, 2 held\n"
    );
    my ($b) = NetatalkClientDiag::parse_status($before);
    my ($a, $facts, $names) = NetatalkClientDiag::parse_status($after);
    is($a->{"server 1\tafpEnumerateExt2"},       30,     'a line that ends in a name and a number is a figure');
    is($a->{"server 1\ttransfer rx"},            990840, 'the bytes received are a figure');
    is($a->{"volume 1\tcache hits"},             9,      "the cache line's pairs are figures");
    is($a->{"volume 1\twrites behind requests"}, 7,      'a line the status text gains is read with no list of names');
    is($names->{'server 1'},                     'hilltop.example',       'the server is named for the leak check');
    is($names->{'volume 1 mounted'},             '/home/alice/afp mount', 'and the mount point');
    is($names->{'server 1 connection'},          '10.9.8.7:548 (active)', 'and the address');
    my (@out, @rows);
    NetatalkClientDiag::status_changes($b, $a, $facts, {'server 1' => 'server1', 'volume 1' => 'volume1'}, \@out,
                                       \@rows);
    my $text = join("\n", @out);
    ok(
       has($text, 'server1: AFP version AFP3.4, UAM DHX2, type Netatalk4.7.0dev, quantum 1077248'),
       'what the session negotiated heads the server'
    ) or diag($text);
    ok(has($text, 'server1: 18 requests sent: afpEnumerateExt2 18'), 'the requests of the run, by command');
    ok(has($text, 'last request id +39', 'transfer rx +450000'), 'the other figures by their change');
    ok(
       has(
           $text, 'volume1:', 'cache entries 12 -> 40', 'cache hits +6', 'writes behind requests +7',
           'writes behind held +2'
       ),
       "the volume's figures, a level with both its values and a new line's with no change here"
    ) or diag($text);
    ok(!has($text, 'hilltop') && !has($text, 'Shared') && !has($text, 'alice') && !has($text, '10.9.8.7'),
       'no name or address of the status text is in its report');
    ok((grep { $_->[0] eq 'volume1' && $_->[1] eq 'cache hits' && $_->[2] == 6 } @rows), 'the changes are rows too');

    # the rings' entries and a mount's counts, which the mount sets during the run
    my $rings = sub {
        return
            "Server \"s\"\n    read-ahead windows: $_[0] taken, $_[1] made\n"
          . "    write-behind entries: $_[0] taken, $_[1] made\n"
          . ($_[2] // '');
    };
    my ($was) = NetatalkClientDiag::parse_status($rings->(0, 1));
    my $counts = "Volume \"v\"\n    readahead: 16 requests\n    writebehind: 8 requests\n";
    my ($is, $is_facts) = NetatalkClientDiag::parse_status($rings->(2, 3, $counts));
    my @levels;
    NetatalkClientDiag::status_changes($was, $is, $is_facts, {}, \@levels, []);
    $text = join("\n", @levels);
    ok(
       has(
           $text, 'read-ahead windows made 1 -> 3', 'read-ahead windows taken 0 -> 2',
           'write-behind entries taken 0 -> 2', 'readahead requests 0 -> 16',
           'writebehind requests 0 -> 8'
       ),
       "the rings' entries and a mount's counts are levels, with both their values"
    ) or diag($text);

    # the daemon lists its newest server first: one that leaves or joins
    # renumbers the others; each is [name, requests, signature, connection]
    my $listed = sub {
        return
          join(
               '',
               map {
                     qq{Server "$_->[0]"\n}
                   . (defined $_->[2] ? "    signature: $_->[2]\n"        : '')
                   . (defined $_->[3] ? "    connection: $_->[3]\n"       : '')
                   . (defined $_->[1] ? "    afpEnumerateExt2: $_->[1]\n" : '')
               } @_
          );
    };
    my $changes = sub {
        my ($was,   $is) = map { [NetatalkClientDiag::parse_status($listed->(@{$_}))] } @_;
        my (@lines, @changed);
        NetatalkClientDiag::status_changes($was->[0], $is->[0], $is->[1], {}, \@lines, \@changed, $was->[3], $is->[3]);
        return (
                [grep { $_->[1] ne '' } @changed], join("\n", @lines),
                [map { $_->[0] } grep { $_->[1] eq '' } @changed]
        );
    };
    my ($left) = $changes->([['alpha', 100], ['beta', 10]], [['beta', 12]]);
    is_deeply($left, [['server 1', 'afpEnumerateExt2', 2]],
              'a server that moved up as another left counts from its own figures');
    my ($joined, $said) = $changes->([['alpha', 100]], [['beta', 5], ['alpha', 103]]);
    is_deeply(
              $joined,
              [['server 1', 'afpEnumerateExt2', 5], ['server 2', 'afpEnumerateExt2', 3]],
              'a server that joined counts from nothing, the one it moved down from its own figures'
    );
    ok(
       has($said, 'server 1: not in the status at the start, so its figures count from nothing'),
       'and the report says which server the start did not have'
    ) or diag($said);
    my ($alike) = $changes->([['nas', 100, 'f33b7c70'], ['nas', 10, 'a77c2e91']], [['nas', 12, 'a77c2e91']]);
    is_deeply($alike, [['server 1', 'afpEnumerateExt2', 2]],
              'two servers of one name are told apart by their signatures');
    my $none = '0' x 32;
    my ($unsigned) =
      $changes->([['nas', 100, $none, '10.0.0.5:548 (active)'], ['nas', 10, $none, '10.0.0.6:548 (active)']],
                 [['nas', 12,  $none, '10.0.0.6:548 (active)']]);
    is_deeply($unsigned, [['server 1', 'afpEnumerateExt2', 2]],
              'a signature of zeroes is none: two servers of one name are then told apart by their addresses');
    my ($busy, undef, $there) = $changes->([['alpha', 100], ['beta', 10]], [['alpha', 100], ['beta', 12]]);
    is_deeply([$busy, $there], [[['server 2', 'afpEnumerateExt2', 2]], ['server 1', 'server 2']],
              'a server is a row of its own, with a figure that changed or with none');
    my (undef, undef, $named) =
      $changes->([['alpha', 100]], [['beta', undef, undef, '10.0.0.7:548 (connecting)'], ['alpha', 103]]);
    is_deeply($named, ['server 1', 'server 2'], 'and so is a server that is connecting, which has no figure yet');

    # a machine type is the server's own text: a report shows the known ones alone
    my $typed = sub {
        my @is = NetatalkClientDiag::parse_status(qq{Server "nas"\n    type: $_[0]\n    afpEnumerateExt2: 4\n});
        my @lines;
        NetatalkClientDiag::status_changes({}, $is[0], $is[1], {}, \@lines, [], {}, $is[3]);
        return join("\n", @lines);
    };
    ok(has($typed->('TimeCapsule8,119'), 'server 1: type TimeCapsule8,119'), 'a known machine type is shown as given');
    my $own = $typed->('Orchid-Lab-Appliance-7731');
    ok(has($own, 'server 1: type other') && !has($own, 'Orchid'), "one of the server's own wording is not copied")
      or diag($own);
    ok(has($typed->('Netatalk1-private7731'), 'server 1: type other'),
       'nor is one that begins as a known type and goes on in its own words');

    # the server's own lines that begin with digits
    my $worded =
        qq{Server "nas"\n    login message: 2 new files in Shared\n    type: 1234 Orchid\n}
      . "    signature: "
      . ('12345678' x 4)
      . "\n    afpEnumerateExt2: 4\n";
    is_deeply(
              [sort keys %{(NetatalkClientDiag::parse_status($worded))[0]}],
              ["server 1\tafpEnumerateExt2"],
              "a line of the server's own text holds no figure, whatever digits it begins with"
    );
    my %labels = map { $_ => NetatalkClientDiag::new_labels($_) } qw(server volume);
    is_deeply(
              NetatalkClientDiag::scope_labels(
                                               {
                                                'server 1'         => 'zeta', 'server 2' => 'alpha', 'volume 1' => 'v',
                                                'server 1 mounted' => '/m'
                                               },
                                               \%labels
              ),
              {'server 2' => 'server1', 'server 1' => 'server2', 'volume 1' => 'volume1'},
              'servers and volumes are numbered in the order of their names, not in the order a status lists them'
    );

    # two servers of one name, each with a volume of one name
    my $twin  = sub {qq{Server "nas"\n    signature: $_[0]\n    afpEnumerateExt2: 1\nVolume "data"\n    id: 1\n}};
    my @twins = NetatalkClientDiag::parse_status($twin->('f33b7c70') . $twin->('a77c2e91'));
    %labels = map { $_ => NetatalkClientDiag::new_labels($_) } qw(server volume);
    is_deeply(
              NetatalkClientDiag::scope_labels($twins[2], \%labels, $twins[3]),
              {'server 1' => 'server2', 'server 2' => 'server1', 'volume 1' => 'volume2', 'volume 2' => 'volume1'},
              'servers of one name have a label each, in the order of their signatures, and so have their volumes'
    );
    return;
}

sub test_mounts_and_daemons {
    my $table =
      join(
          "\n",
          '23 28 0:21 / /sys rw,nosuid - sysfs sysfs rw',
          '64 160 0:52 / /mnt/x rw,nosuid,nodev,relatime - fuse.afpfs test_usr@bench:bench rw,user_id=0,group_id=0',
          '65 160 0:53 / /home/alice/afp\040mount rw,nosuid shared:7 - fuse.afpfs alice@hilltop:Shared\040Projects rw',
          '66 160 0:54 / /mnt/s rw - fuse.sshfs alice@other:/srv rw',
          'bob@hilltop:Media /mnt/y fusefs.afpfs rw 0 0',
          '/dev/ada0p2 / ufs rw 1 1'
      );
    my $mounts = NetatalkClientDiag::read_mounts($table);
    is_deeply(
              [map { [@{$_}[0, 2]] } @{$mounts}],
              [
               ['/mnt/x', 'test_usr@bench:bench'], ['/home/alice/afp mount', 'alice@hilltop:Shared Projects'],
               ['/mnt/y', 'bob@hilltop:Media']
              ],
              'the AFP mounts of a Linux and a BSD mount table, with their escapes undone'
    );
  SKIP: {
        skip 'the hash is of a 64-bit unsigned long', 3 unless $Config::Config{longsize} == 8;
        is(NetatalkClientDiag::mount_socket(0, '/mnt/x'), '/tmp/afp_server-0-651c6a20f0a',
           "a mount's socket is named as the client names it");
        is(
           NetatalkClientDiag::mount_socket(0, NetatalkClientDiag::dec("/mnt/caf\xc3\xa9")),
           '/tmp/afp_server-0-725ad1395855a77c',
           'a character beyond ASCII is hashed as its UTF-8 bytes'
        );
        my $ps = join(
                      "\n",
                      '5051 0 afpfsd --foreground --manager',
                      '5055 0 afpfsd --socket-id /tmp/afp_server-0-651c6a20f0a --logmethod stdout --foreground',
                      '6001 1000 /usr/local/bin/afpsld',
                      '6002 1000 afpfsd -s /tmp/afp_server-1000-ffff',
                      '7001 0 tcpdump -i eth0'
        );
        is_deeply(
                  [NetatalkClientDiag::find_daemons($ps, $mounts)],
                  [
                   [5051, 0,    'manager',   '/tmp/afp_server-0',             ''],
                   [5055, 0,    'mount',     '/tmp/afp_server-0-651c6a20f0a', '/mnt/x'],
                   [6001, 1000, 'stateless', '/tmp/afp_sl-1000',              ''],
                   [6002, 1000, 'mount',     '/tmp/afp_server-1000-ffff',     ''],
                  ],
                  'the daemons by their command lines, a mount daemon with its mount'
        );
    }
    return;
}

sub test_log {
    my $server = "host afpfsd[123]: Server 'hilltop':";

    my $text = join(
                    "\n",
                    "Nov 28 10:00:01 $server request 7 (afpReadExt) unanswered for 5 s; the connection ends",
                    'Nov 28 10:00:02 host afpsld[7]: Not reconnecting to hilltop: no password is held for its login',
                    'Nov 28 10:00:03 host afpsld[7]: Not reconnecting to hilltop: its session is ending or suspending',
                    "Nov 28 10:00:07 $server the logged-out session did not end in 5 s; the connection ends",
                    'Nov 28 10:00:08 host afpfsd[123]: New session on hilltop; open files fail until reopened',
                    'Nov 28 10:00:09 host afpfsd[123]: Mounted hilltop',
                    'Nov 28 10:00:09 host sshd[9]: Accepted publickey for alice'
    );
    my @out;
    NetatalkClientDiag::log_report($text, \@out);
    my $report = join("\n", @out);
    ok(has($report, "the daemons' log lines of the run: 6"), "the daemons' lines are counted, another program's not");
    ok(
          $report =~ /requests timed out\s+1$/m
       && $report =~ /logged-out sessions that did not end\s+1$/m
       && $report =~ /new sessions, whose open files fail\s+1$/m
       && $report =~ /reconnects that failed\s+2$/m
       && $report =~ /other lines\s+1$/m,
       'each kind has its count'
    ) or diag($report);
    ok(!has($report, 'hilltop') && !has($report, 'alice'), 'no line is copied');
    return;
}

# a run folder as the front end leaves it, with names to find
sub run_folder {
    my ($tmp, $name) = @_;
    my $out = "$tmp/$name";
    mkdir $out or die "$out: $!";
    my $c = capture();
    handshake($c, 700.0);
    exchange($c, 700.010, 1, getfiledirparms(2, 'Quarterly Report.docx'), 0.011);
    exchange($c, 700.030, 2, openfork(2, 'ledger.xlsx'), 0.011, pack('n n', 0, 77) . ("\0" x 16));
    exchange($c, 700.050, 3, writeext(77, 0, 'x' x 100), 0.012, "\0" x 8, 6);
    write_pcap("$out/afp.pcap", $c->{recs});
    spew(
          "$out/identity.txt",
          "host clienthost.example.org\naddress 10.0.0.2\nmac 02:00:00:aa:bb:cc\nserver 10.0.0.1\nuser alice\n"
    );
    spew(
        "$out/mounts.txt",
        "23 28 0:21 / /sys rw - sysfs sysfs rw\n"
          . "65 160 0:53 / /home/alice/afp\\040mount rw,nosuid - fuse.afpfs alice\@hilltop.example:Shared\\040Projects rw,user_id=1000\n"
    );
    spew(
        "$out/daemons.txt",
"5051\t1000\talice\tmanager\t/tmp/afp_server-1000\t\n5055\t1000\talice\tmount\t/tmp/afp_server-1000-abc\t/home/alice/afp mount\n"
    );
    spew("$out/$_.txt", "5055\n") for qw(followed traced);
    my %with = (LASTID => 21, RX => 540840, ENUMS => 12, ENTRIES => 12, HITS => 3);
    spew("$out/status-before-5055.txt", status_text(%with));
    spew("$out/status-after-5055.txt",  status_text(%with, LASTID => 24, ENUMS => 13));
    spew(
          "$out/ps-before.txt",
          "PID PPID USER %CPU %MEM RSS VSZ TIME COMMAND\n5055 1 alice 0.0 0.1 3888 20000 00:00:00 afpfsd\n"
    );
    spew(
          "$out/journal.txt",
          "Nov 28 10:00:01 clienthost afpfsd[5055]: Timed out waiting 5 second(s) for request 7, afpReadExt\n"
    );
    spew("$out/notes.txt",     "no trace: -t was not given\n");
    spew("$out/times.txt",     "700\n701\n");
    spew("$out/command.txt",   "1.234567 0\n");
    spew("$out/network.txt",   "interface eth0\ninet 10.0.0.2/24 brd 10.0.0.255\n");
    spew("$out/ss-before.txt", "ESTAB 0 0 10.0.0.2:50000 10.0.0.1:548\n\t cubic wscale:7,7 rto:204\n");
    spew("$out/tcpdump.txt",   "tcpdump: listening on eth0\n9 packets captured\n");
    return $out;
}

my @PRIVATE =
  ('alice', 'hilltop', 'Hilltop', 'Projects', 'clienthost', '10.0.0.1', '10.0.0.2', 'Quarterly', 'ledger', '02:00:00');

sub test_report {
    my ($tmp) = @_;
    my $out   = run_folder($tmp, 'run');
    my $share = "$out/share";
    {
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        is(NetatalkClientDiag::report($out, $share, 0, 548), 0, 'a run folder becomes a folder to share');
    }
    is(slurp("$tmp/leaks.txt"), '', 'and the leak check found nothing');
    ok(has(slurp("$share/README.txt"), 'saw before it packed them, and found none.'), 'which its README says');
    my @names = NetatalkClientDiag::list_dir($share);
    for my $want (
          qw(summary.txt report-pcap.txt requests.csv phases.csv report-status.txt status.csv report-log.txt mounts.txt
          daemons.txt ps-before.txt network.txt ss-before.txt tcpdump.txt README.txt)
    ) {
        ok(scalar(grep { $_ eq $want } @names), "$want is written");
    }
    ok(
       !(grep {/\A(afp\.pcap|identity|status-(before|after)|journal|followed|traced|notes|command|times)/} @names),
       'the raw capture, the status texts and the log stay in the run folder'
    );
    my $all   = join("\n", map { slurp("$share/$_") } grep { $_ ne 'README.txt' } @names);
    my @found = grep { index($all, $_) >= 0 } @PRIVATE;
    is("@found", '', 'no user, server, volume, host, address or file name is in a shared file');
    my $summary = slurp("$share/summary.txt");
    ok(has($summary, 'the command ran for 1.235 s and ended with status 0'),
       "the command's time and status head the summary");
    ok(has($summary, 'Where the time went, from the capture at the client', 'round trips: 3 flights of requests'),
       'the capture is read as taken at the client');
    ok(
       has(
           $summary, "== the daemons' status over the run", 'server1: 1 requests sent: afpEnumerateExt2 1',
           'last request id +3'
       ),
       "the daemon's counters are in the summary as changes"
    ) or diag($summary);
    ok(has($summary, 'requests timed out', '== collection notes', 'no trace: -t was not given'),
       'with the log and the notes');
    ok(
       has(slurp("$share/mounts.txt"), 'mount1: user1@server1:volume1 on /+/+/+ (fuse.afpfs), options rw,nosuid'),
       'the mount is numbered and its path keeps its depth'
    ) or diag(slurp("$share/mounts.txt"));
    ok(
       has(
           slurp("$share/daemons.txt"), 'daemon 1: pid 5051, manager of user1',
           'daemon 2: pid 5055, mount daemon of user1 for mount1, followed, traced'
       ),
       'the daemons are listed by role, the one the run followed and traced named so'
    ) or diag(slurp("$share/daemons.txt"));
    ok(has(slurp("$share/ps-before.txt"), '5055 1 user1'), "a daemon's user is numbered");
    ok(has(slurp("$share/ss-before.txt"), 'ADDR ADDR') && has(slurp("$share/network.txt"), 'inet ADDR'),
       'addresses read ADDR');
    is(
       NetatalkClientDiag::addr('ESTAB 0 0 [::1234:5678:9abc:def0:1111:2222:beef]:50000 [fe80::1]:548'),
       'ESTAB 0 0 ADDR ADDR',
       'an IPv6 address of a leading :: and seven groups is replaced whole'
    );
    my @phases = split /\r\n/, slurp("$share/phases.csv");
    ok(@phases == 3 && $phases[1] =~ /\Aall,c1,3,/ && $phases[2] =~ /\Aall,all,3,/,
       'the phase has a row for its connection and one for all');
    ok(!eval { NetatalkClientDiag::report($out, $share, 0, 548); 1 }, 'a second run into the same folder dies');

    # a name of the run in a file that is shared as it is stops the packing
    my $leaky = run_folder($tmp, 'leaky');
    spew("$leaky/tcpdump.txt", "tcpdump: listening on eth0 for alice\n");
    my ($status, $forced);
    {
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        $status = NetatalkClientDiag::report($leaky, "$leaky/share",  0, 548);
        $forced = NetatalkClientDiag::report($leaky, "$leaky/forced", 1, 548);
    }
    is($status, 3, 'a planted name returns 3');
    ok(has(slurp("$tmp/leaks.txt"), "tcpdump.txt line 1 holds 'alice'"), 'and says where it is');
    is($forced, 0, 'the same with --force returns 0');
    my $found = 'The search found 1 line that holds a name or an address, and ';
    ok(
       has(slurp("$leaky/share/README.txt"), "${found}nothing\nwas packed: read these files before you share them.")
       && has(
              slurp("$leaky/forced/README.txt"),
              "${found}-F packed\nthem all the same: read them before you share this file."
       ),
       'and the README of each says what the search found and what became of it'
    ) or diag(slurp("$leaky/forced/README.txt"));

    # a phase labelled with a name of the volume is in every row of the phase
    my $labelled = run_folder($tmp, 'labelled');
    spew("$labelled/marks.txt", "700.025 ledger\n");
    {
        my $c = capture();
        handshake($c, 700.0);
        exchange($c, 700.010, 1, getfiledirparms(2, 'ledger'), 0.001);
        exchange($c, 700.030, 2, enumext2(2),                  0.001);
        exchange($c, 700.040, 3, enumext2(3),                  0.001);
        write_pcap("$labelled/afp.pcap", $c->{recs});
    }
    {
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        $status = NetatalkClientDiag::report($labelled, "$labelled/share", 0, 548);
    }
    is($status, 3, 'a phase label that is a name of the volume stops the packing');
    ok(
       has(
           slurp("$tmp/leaks.txt"), "requests.csv 2 lines from line 3 on holds 'ledger', which is a phase label too"
       ),
       'in one line for a file, which says what to do'
    ) or diag(slurp("$tmp/leaks.txt"));

    # so is a label of two letters, a length the search of the text passes
    # by in a name; a label that names nothing of the volume is packed
    my %short;
    for my $label (qw(xy zz)) {
        my $run = run_folder($tmp, "label-$label");
        spew("$run/marks.txt", "700.025 $label\n");
        my $c = capture();
        handshake($c, 700.0);
        exchange($c, 700.010, 1, getfiledirparms(2, 'xy'), 0.001);
        exchange($c, 700.030, 2, enumext2(2),              0.001);
        write_pcap("$run/afp.pcap", $c->{recs});
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks-$label.txt") or die;
        $short{$label} = NetatalkClientDiag::report($run, "$run/share", 0, 548);
    }
    is("$short{xy} $short{zz}", '3 0', 'a label of two letters stops the packing where it is a name of the volume');
    ok(has(slurp("$tmp/leaks-xy.txt"), "holds 'xy', which is a phase label too"), 'and the line says so')
      or diag(slurp("$tmp/leaks-xy.txt"));

    # a traced run whose DTrace dropped records
    my $dropped = run_folder($tmp, 'dropped');
    spew("$dropped/dtrace-operations.txt", "OPT ml_write 3 9000000 1000000 500000 8000000 100000\n");
    spew("$dropped/dtrace-operations.err", "dtrace: 4 drops on CPU 0\n");
    {
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        NetatalkClientDiag::report($dropped, "$dropped/share", 0, 548);
    }
    ok(
       has(slurp("$dropped/share/report-trace.txt"), 'ml_write', 'the trace dropped 4 records for want of room'),
       "what a trace's messages say it dropped is in its report"
    ) or diag(slurp("$dropped/share/report-trace.txt"));

    # a capture that lost bytes the client sent, beside a trace that lost
    # nothing and one that lost events
    my @traces;
    for my $lost ('', 'Lost 3 events') {
        my $run = run_folder($tmp, 'lossy' . length $lost);
        my $c   = capture();
        handshake($c, 700.0);
        my $cut = dsi(0, 2, 1, getfiledirparms(2, 'a name the capture lost'));
        push @{$c->{recs}},
          [700.020, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq}, substr($cut, 0, 28), 0x18, $c->{sseq})],
          [700.0202, frame($CLIENT, $SERVER, $CPORT, $SPORT, $c->{cseq} + 40, substr($cut, 40), 0x18, $c->{sseq})];
        $c->{cseq} += length $cut;
        s2c($c, 700.021, dsi(1, 2, 1, "\0" x 20));
        exchange($c, 700.050, 2, writeext(77, 0, 'x' x 100), 0.012, "\0" x 8, 6);
        write_pcap("$run/afp.pcap", $c->{recs});
        spew("$run/clock.txt", "CLOCK 1000000000 700000000000\n");
        spew(
              "$run/bpftrace-operations.txt",
              join(
                   "\n",
                   'STARTED',                           'CALL write 1040000000 1040100000 11 aa00 0 100 100',
                   'SEND write 1049900000 99 77 0 100', '@n[ml_write]: 1',
                   '@ns[ml_write]: 100000',             $lost, ''
              )
        );
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        NetatalkClientDiag::report($run, "$run/share", 0, 548);
        push @traces, slurp("$run/share/report-trace.txt");
    }
    ok(
       has($traces[0], 'and until its reply arrived: median 21.9 ms') && !has($traces[0], 'each lost records'),
       'a capture that lost bytes beside a whole trace still gives a send its reply'
    ) or diag($traces[0]);
    ok(
       !has($traces[1], 'until its reply arrived') && has($traces[1], 'the trace and the capture each lost records'),
       'where the trace lost events too, a run gives no reply time and says why'
    ) or diag($traces[1]);

    # a run whose trace did not start, on a volume named "other", the word a
    # report has for a machine type of the server's own wording
    my $plain = run_folder($tmp, 'plain');
    unlink "$plain/traced.txt" or die "$plain/traced.txt: $!";
    spew(
       "$plain/mounts.txt",
       "65 160 0:53 / /home/alice/afp\\040mount rw,nosuid - fuse.afpfs alice\@hilltop.example:other rw,user_id=1000\n"
    );
    spew($_, slurp($_) =~ s/type: \S+/type: Orchid-Lab-Appliance-7731/r)
      for map {"$plain/status-$_-5055.txt"} qw(before after);
    {
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        $status = NetatalkClientDiag::report($plain, "$plain/share", 0, 548);
    }
    my $roles = slurp("$plain/share/daemons.txt");
    like($roles, qr/for mount1, followed\n\z/, 'a daemon followed and not traced is not called traced');
    ok(
       $status == 0
       && has(slurp("$plain/share/report-status.txt"), 'server1: AFP version AFP3.4, UAM DHX2, type other'),
       "a machine type of the server's own wording reads other, which a volume of that name does not stop"
    ) or diag(slurp("$tmp/leaks.txt"), slurp("$plain/share/report-status.txt"));

    # a mount point with a line break in one of its names
    my $broken = "65 160 0:53 / /mnt/first\\012ProjectOrchid rw,nosuid - fuse.afpfs "
      . "alice\@hilltop.example:Shared\\040Projects rw,user_id=1000\n";
    my @codes;
    for my $name ('broken', 'broken-leak') {
        my $run = run_folder($tmp, $name);
        spew("$run/mounts.txt",  $broken);
        spew("$run/tcpdump.txt", "tcpdump: listening on eth0 for ProjectOrchid\n") if $name eq 'broken-leak';
        local *STDERR;
        open(STDERR, '>', "$tmp/leaks.txt") or die;
        push @codes, NetatalkClientDiag::report($run, "$run/share", 0, 548);
    }
    is(
       slurp("$tmp/broken/share/mounts.txt"),
       "mount1: user1\@server1:volume1 on /+/+ (fuse.afpfs), options rw,nosuid\n",
       "a line break in a mount point is part of a name: the path keeps its depth alone"
    );
    is("@codes", '0 3', 'and each line of such a name is watched for');
    ok(has(slurp("$tmp/leaks.txt"), "tcpdump.txt line 1 holds 'ProjectOrchid'"), 'in the file that holds it')
      or diag(slurp("$tmp/leaks.txt"));
    return;
}

sub test_counters {
    my %before = (
                  TcpRetransSegs                          => 1,
                  TcpInSegs                               => 10,
                  'pid.utime_ticks'                       => 100,
                  'pid.stime_ticks'                       => 50,
                  'pid.status.voluntary_ctxt_switches'    => 5,
                  'pid.status.nonvoluntary_ctxt_switches' => 1,
                  'pid.status.VmRSS'                      => 1000,
                  'vfs.numvnodes'                         => 7,
    );
    my %after = (%before, TcpRetransSegs => 4, 'pid.status.VmRSS' => 1200, 'vfs.numvnodes' => 9);
    my $hz    = POSIX::sysconf(POSIX::_SC_CLK_TCK()) || 100;
    @after{'pid.utime_ticks', 'pid.stime_ticks'}                                          = (100 + 2 * $hz, 50 + $hz);
    @after{'pid.status.voluntary_ctxt_switches', 'pid.status.nonvoluntary_ctxt_switches'} = (9, 1);

    # thread 79 ends during the run with 100 switches, thread 80 begins in it
    my $threads = sub {
        my %of = @_;
        return map { ("thread.$_.voluntary" => $of{$_}[0], "thread.$_.nonvoluntary" => $of{$_}[1]) } keys %of;
    };
    %before = (%before, $threads->(77 => [5, 1], 78 => [10, 2], 79 => [100, 7]));
    %after  = (%after,  $threads->(77 => [9, 1], 78 => [26, 3], 80 => [50,  4]));
    my @out;
    NetatalkClientDiag::counter_report(\%before, \%after, \@out);
    my $text = join("\n", @out);
    ok(
       $text =~ /TcpRetransSegs\s+\+3$/m && $text =~ /pid\.status\.VmRSS\s+1000 -> 1200$/m,
       'a counter shows its change and a level both its values'
    ) or diag($text);
    ok(
       has(
           $text,
           'the followed daemon: 3.00 s on CPU (2.00 s user, 1.00 s system), 70 voluntary and 5 involuntary '
           . 'context switches of its threads'
       ),
       "the daemon's CPU time and each thread's switches of the run are one line, a thread that ended left out"
    ) or diag($text);
    ok(!has($text, 'vnodes'), "the server's storage counters are not the client's");
    my $proc = join(
                    "\n", '== snmp', 'Tcp: RtoAlgorithm RetransSegs', 'Tcp: 1 44', '== pid.stat',
                    '77 (afpfsd) S 1 77 77 0 -1 4194560 100 0 0 0 31 12 0 0 20 0 6 0 100 1000 200 1 1',
                    '== pid.status', 'VmRSS:      3888 kB', 'voluntary_ctxt_switches:        9', '== pid.threads',
                    '77 9 1',        '78 26 3',             '== if',                             'rx_bytes: 5'
    );
    my $v = NetatalkClientDiag::load_linux($proc);
    is_deeply(
            [
             @{$v}{
                 qw(Tcp:RetransSegs pid.utime_ticks pid.stime_ticks pid.status.VmRSS pid.status.voluntary_ctxt_switches
                 thread.77.voluntary thread.77.nonvoluntary thread.78.voluntary thread.78.nonvoluntary if.rx_bytes)
             }
            ],
            [44, 31, 12, 3888, 9, 9, 1, 26, 3, 5],
            "the Linux snapshot's figures are read by their names, each thread's switches by its ID"
    );

    # the snapshot of FreeBSD 15.1, as its netstat and procstat print it
    my $tcp = join(
                   "\n",
                   'tcp:',
                   "\t33448 packets sent",
                   "\t\t4195 data packets (4680441 bytes)",
                   "\t\t0 data packets (0 bytes) retransmitted",
                   "\t\t28991 ack-only packets (164 delayed)",
                   "\t62123 packets received",
                   "\t\t0 duplicate acks"
    );
    is_deeply(
              NetatalkClientDiag::load_netstat_s($tcp),
              {
               'tcp N packets sent'                         => 33448,
               'tcp N data packets (N bytes)'               => 4195,
               'tcp N data packets (N bytes) retransmitted' => 0,
               'tcp N ack-only packets (N delayed)'         => 28991,
               'tcp N packets received'                     => 62123,
               'tcp N duplicate acks'                       => 0,
              },
              "FreeBSD's TCP counters are named by their wording, each with its first number"
    );
    my $links =
      join(
           "\n",
           'Name    Mtu Network        Address        Ipkts Ierrs Idrop     Ibytes    Opkts Oerrs     Obytes  Coll',
           'lo0       - 127.0.0.0/8    127.0.0.1       3485     -     -    4612327     3485     -    4612327     -',
           'lo0   16384 <Link#2>       lo0             3490     0     0    4612999     3491     0    4613001     0',
           'vtnet0 1500 <Link#1>       52:54:00:12:34:56 9     0     0        900        8     0        800     0'
      );
    is_deeply(
              NetatalkClientDiag::load_table($links, 'lo0'),
              {
               'if.Ipkts'  => 3490,
               'if.Ierrs'  => 0,
               'if.Idrop'  => 0,
               'if.Ibytes' => 4612999,
               'if.Opkts'  => 3491,
               'if.Oerrs'  => 0,
               'if.Obytes' => 4613001,
               'if.Coll'   => 0,
              },
              "an interface's counters are those of its link-level row"
    );
    is_deeply(NetatalkClientDiag::load_table($links, 'em0'), {}, 'an interface the table lacks has none');
    my $usage = sub {
        my ($user, $system, $switches) = @_;
        return
          join(
               "\n",
               '  PID COMM             RESOURCE                          VALUE        ',
               " 5448 afpfsd           user time                    00:00:0$user   ",
               " 5448 afpfsd           system time                  00:01:0$system   ",
               ' 5448 afpfsd           maximum RSS                             6732 KB',
               ' 5448 afpfsd           messages sent                            295   ',
               " 5448 afpfsd           voluntary context switches              $switches   ",
               ' 5448 afpfsd           involuntary context switches               3   '
          );
    };
    my $was = NetatalkClientDiag::load_rusage($usage->('0.236304', '0.272252', 1415));
    is_deeply(
              $was,
              {
               'rusage.user time s'                  => 0.236304,
               'rusage.system time s'                => 60.272252,
               'rusage.maximum RSS'                  => 6732,
               'rusage.messages sent'                => 295,
               'rusage.voluntary context switches'   => 1415,
               'rusage.involuntary context switches' => 3,
              },
              "a FreeBSD process's times are seconds and its counts whole numbers"
    );
    my @bsd;
    NetatalkClientDiag::counter_report($was, NetatalkClientDiag::load_rusage($usage->('0.368304', '0.693252', 2773)),
                                       \@bsd);
    ok(
       has(
           join("\n", @bsd),
           'the followed daemon: 0.55 s on CPU (0.13 s user, 0.42 s system), 1358 voluntary and 0 involuntary '
           . 'context switches'
       ),
       "the daemon's CPU time and switches on FreeBSD are one line too"
    ) or diag(join("\n", @bsd));
    return;
}

sub test_marks {
    my ($tmp) = @_;
    my $c = capture();
    handshake($c, 800.0);
    exchange($c, 800.010, 1, enumext2(1),                         0.001);
    exchange($c, 800.020, 2, enumext2(2),                         0.001);
    exchange($c, 800.030, 3, getfiledirparms(2, 'navmark-named'), 0.001);
    exchange($c, 800.040, 4, enumext2(4),                         0.001);
    exchange($c, 800.050, 5, enumext2(5),                         0.001);
    exchange($c, 800.060, 6, getfiledirparms(2, 'navmark-'),      0.001);
    exchange($c, 800.070, 7, enumext2(7),                         0.001);
    write_pcap("$tmp/marks.pcap", $c->{recs});
    my $marks =
      NetatalkClientDiag::read_marks(
                                 "799.5 before\n800.015 cold\nnot a mark\n800.016 a label!\n800.045 warm\n900 after\n");
    is_deeply([map { $_->[1] } @{$marks}], [qw(before cold warm after)],
              'a mark is a time and a label of letters, digits, - and _');
    my $phases = sub {
        my (undef, $rows) =
          NetatalkClientDiag::analyse_capture("$tmp/marks.pcap", 548, NetatalkClientDiag::new_names(1), @_);
        return [map { $_->{phase} } @{$rows}];
    };
    is_deeply(
              $phases->($marks),
              [qw(before cold cold cold warm warm warm)],
              'a phase starts at a mark; a mark before the first request counts, one after the last does not'
    );
    is_deeply($phases->(), [qw(all all all all all all all)],
              "without a mark there is one phase: a name as the server's marker files have starts none");
    is_deeply($phases->([[800.035, 'late']]), [qw(all all all late late late late)], 'a mark alone moves the phase on');

    # the mark file: written in a run's folder, through no link
    mkdir "$tmp/$_" or die "$tmp/$_: $!" for qw(marked linked);
    is(NetatalkClientDiag::mark("$tmp/marked", 'cold'), 0, 'a mark is written');
    like(slurp("$tmp/marked/marks.txt"), qr/\A\d+\.\d{6} cold\n\z/, 'as its time and its label');
    spew("$tmp/elsewhere.txt", "kept\n");
    symlink("$tmp/elsewhere.txt", "$tmp/linked/marks.txt") or die "symlink: $!";
    ok(
       !eval { NetatalkClientDiag::mark("$tmp/linked", 'cold'); 1 } && slurp("$tmp/elsewhere.txt") eq "kept\n",
       'a link in the mark file\'s place is refused, and what it names is left alone'
    ) or diag($@);
    ok(!eval { NetatalkClientDiag::mark("$tmp/marked", 'a label!'); 1 }, 'a label of other characters is refused');
    ok(
       !eval { NetatalkClientDiag::mark("$tmp/marked", 'all'); 1 } && slurp("$tmp/marked/marks.txt") !~ / all$/m,
       'the name of the time before the first mark is refused as a label, and nothing is written'
    ) or diag($@);
    return;
}

sub test_run_command {
    my ($tmp) = @_;
    my ($result, $args) = ("$tmp/command.txt", "$tmp/args.txt");
    is(
       NetatalkClientDiag::run_command(
                                       $>, $result, 'sh', '-c', 'printf "%s\n" "$@" > "$0"; exit 3', $args, 'a b',
                                       q{c'd "e"}
       ),
       0,
       'a command is run'
    );
    my ($seconds, $status) = split ' ', slurp($result);
    ok(defined $status && $seconds >= 0 && $status == 3, 'its time and its exit status are noted');
    is(slurp($args), "a b\nc'd \"e\"\n", 'arguments with spaces and quotes reach it as given');
    NetatalkClientDiag::run_command($>, $result, 'sh', '-c', 'kill -TERM $$');
    is((split ' ', slurp($result))[1], 128 + 15, 'a signal that ends it is its status');
    unlink $result;
    ok(!eval { NetatalkClientDiag::run_command('no-such-user-here', $result, 'true'); 1 } && !-e $result,
       'a user that does not exist fails the call, which the front end takes for a command that did not start');
    ok(
          !eval { NetatalkClientDiag::run_command($>, $result, "$tmp/no-such-command"); 1 }
       && $@ =~ /cannot run \S+no-such-command: /
       && !-e $result,
       'a command that cannot be run fails the call too, and leaves no result'
    ) or diag($@);
    NetatalkClientDiag::run_command($>, $result, 'sh', '-c', 'exit 127');
    is((split ' ', slurp($result))[1], 127, 'a command that runs and exits with 127 keeps that status');
  SKIP: {
        my $nobody = getpwnam('nobody');
        skip 'another user takes root and a user nobody', 2 unless $> == 0 && defined $nobody;

        # the folders above the test's, by its path without links, are the
        # caller's and stay as they are
        my ($below, @closed) = (Cwd::realpath($tmp));
        while ((my $up = File::Basename::dirname($below)) ne $below) {
            push @closed, $up unless ((stat $up)[2] // 0) & 0001;
            $below = $up;
        }
        skip "nobody cannot search $closed[0], which the test's folder lies below", 2 if @closed;

        # nobody writes into a folder of its own: the test's folder, which
        # holds what root reads back, is searched by others and written by none
        my $dir = "$tmp/nobody";
        mkdir $dir, 0700 or die "$dir: $!";
        chown $nobody, -1, $dir or die "$dir: $!";
        chmod 0711, $tmp;
        NetatalkClientDiag::run_command('nobody', $result, 'sh', '-c', 'id -u > "$0"; id -G >> "$0"', "$dir/who.txt");
        my ($uid, $groups) = split /\n/, slurp("$dir/who.txt");
        is($uid, $nobody, 'the command runs as the user named');
      SKIP: {
            # a system may put nobody into root's group itself
            my @in_0 = split ' ', (getgrgid(0))[3] // '';
            skip "nobody is in root's group on this system", 1
              if (getpwuid($nobody))[3] == 0 || grep { $_ eq 'nobody' } @in_0;
            ok(!grep({ $_ == 0 } split ' ', $groups // '0'), "with that user's groups, none of root's");
        }
        chmod 0700, $tmp;
    }
  SKIP: {
        my $nobody = getpwnam('nobody');
        skip 'another user takes root and a user nobody', 1 unless $> == 0 && defined $nobody;

        # the child's group list is group 0, which nobody is not in; then a
        # system that refuses the new list changes the effective group alone
        my $pid = fork() // die "fork: $!";
        if (!$pid) {
            $) = '0 0';
            my (undef, @list) = split ' ', $);
            my @in_0 = split ' ', (getgrgid(0))[3] // '';
            POSIX::_exit(2) if "@list" ne '0' || (getpwuid($nobody))[3] == 0 || grep { $_ eq 'nobody' } @in_0;
            no warnings qw(redefine once);
            local *NetatalkClientDiag::set_groups = sub { $) = (split ' ', $_[0])[0]; return };
            eval { NetatalkClientDiag::become($nobody) };
            POSIX::_exit($@ =~ /cannot become nobody/ ? 0 : 1);
        }
        # a child that a signal ended has an exit status of 0 in its high byte too
        my $reaped = waitpid($pid, 0);
        skip 'this system let the test set no group list of its own', 1 if $reaped == $pid && $? == 2 << 8;
        ok($reaped == $pid && $? == 0, "no user is become while the caller's groups stay")
          or diag("the child's wait status is $?");
    }
  SKIP: {
        skip 'this Perl has no monotonic clock', 1 unless Time::HiRes::d_clock_gettime();
        like(NetatalkClientDiag::clock_line(), qr/\ACLOCK \d{9,} \d{18,}\n\z/, 'the clocks are read in nanoseconds');
    }
    {
        # three readings whose wall clock moved 2 s, 0.5 s and 1 s around the
        # other; a Perl with no monotonic clock has no constant for it either
        no warnings qw(redefine once);
        my @wall = (10, 12, 20, 20.5, 30, 31);
        my @mono = (1,  2,  3);
        local *Time::HiRes::CLOCK_MONOTONIC = sub { return 1 };
        local *Time::HiRes::d_clock_gettime = sub { return 1 };
        local *Time::HiRes::time            = sub { return shift @wall };
        local *Time::HiRes::clock_gettime   = sub { return shift @mono };
        is(NetatalkClientDiag::clock_line(), "CLOCK 2000000000 20250000000\n",
           'the reading whose two clocks were read closest together is the one kept');
        local *Time::HiRes::d_clock_gettime = sub { return 0 };
        is(NetatalkClientDiag::clock_line(), '', 'a Perl without a monotonic clock gives no clock line');
    }
    return;
}

sub test_programs {
    my $lib = '/usr/lib/libafpclient.so.1';
    my $listing =
      join(
          "\n",
          map {"0000000000012340 T $_"} qw(afpc_dsi_send afpc_dsi_wait afp_readext afp_readext_async
          afp_readext_ask afp_writeext afp_writeext_async afp_writeext_ask ml_read ml_write ml_open ml_close ml_fsync
          ml_flush ml_getattr afp_other)
      );
    my $calls = NetatalkClientDiag::library_calls($listing);
    is(scalar @{$calls}, 14, 'the calls a trace probes are picked out of a symbol listing');
    my $bt = NetatalkClientDiag::program('operations.bt', pid => 4242, lib => $lib, symbols => $calls);
    ok(
       has(
           $bt, "uprobe:$lib:ml_*\n/pid == 4242 || tid == 4242/\n{", "uretprobe:$lib:afpc_dsi_wait\n",
           "uprobe:$lib:afp_writeext_async\n",
           'printf("SEND write', 'printf("CALL read', '*(uint64 *)@open_f[$k]', "\tclear(\@read_t);\n"
       ),
       'a program for a library with the calls that wait apart and the requests sent apart'
    );
    ok(has($bt, "uprobe:$lib:afp_readext_ask\n", "uprobe:$lib:afp_writeext_ask\n"),
       "and the requests a window asks ahead and a write sends behind");
    ok(has($bt, "uprobe:$lib:ml_flush\n", 'printf("CALL flush', "\@flush_f[\$k] = arg0;"),
       "and the FLUSH, inside which the writes held behind leave, by its one argument");
    ok(!has($bt, 'afpc_dsi_send_data') && !has($bt, ":afp_read\n") && !has($bt, 'afpc_dsi_wait_all'),
       'holds no probe of a call the library lacks');
    ok(!grep({ !/nsecs\(monotonic\)/ || /\bnsecs\b(?!\(monotonic\))/ } $bt, NetatalkClientDiag::program('syscalls.bt')),
       'every time of a bpftrace program is of the monotonic clock, which the front end reads');
    my $plain = NetatalkClientDiag::program('operations.bt', lib => $lib);
    ok(
          has($plain, "uprobe:$lib:ml_*\n{", 'afpc_dsi_send_with_reply', ":afp_writeext\n", ":ml_write\n")
       && !has($plain, 'afpc_dsi_wait')
       && !has($plain, 'pid =='),
       "a program for every daemon and for a library whose symbols were not listed takes main's calls"
    );
    my $d = NetatalkClientDiag::program('operations.d');
    ok(
       has(
           $d, '#pragma D option zdefs', 'pid$target:libafpclient*:afpc_dsi_wait_all:entry', 'printf("CALL write',
           'printf("SEND read',
           'copyin(self->open_f', 'self->flush_f = arg0;', 'printa("OPT '
       ),
       'the D program names every call and lets the missing ones go'
    );
    ok(
       has(
           $plain, "uprobe:$lib:afpc_dsi_call_send,\n", "uprobe:$lib:afpc_dsi_call_wait\n",
           "uretprobe:$lib:afpc_dsi_call_send,\n", "uretprobe:$lib:afpc_dsi_call_wait\n"
       )
       && has(
              $d, 'pid$target:libafpclient*:afpc_dsi_call_send:entry',
              'pid$target:libafpclient*:afpc_dsi_call_wait:entry'
       ),
       "main's calls and the D program hold the send and the wait of the pipelined operations' calls"
    );
    my $listed = join("\n", map {"0000000000012340 T $_"} qw(afpc_dsi_send afpc_dsi_call_wait afp_readext ml_read));
    my $piped = NetatalkClientDiag::program('operations.bt', lib => $lib,
                                            symbols => NetatalkClientDiag::library_calls($listed));
    ok(
       has($piped, "uprobe:$lib:afpc_dsi_call_wait\n", "uretprobe:$lib:afpc_dsi_call_wait\n")
       && !has($piped, 'afpc_dsi_wait'),
       'a program for a library whose calls wait in afpc_dsi_call_wait probes it, and no wait it lacks'
    );

    # dtrace refuses a thread-local variable that a predicate reads before
    # any clause above it has set it
    for my $var (qw(depth wdepth)) {
        my ($declared, $read, $set) = map { index($d, $_) } "self int $var;", "self->$var ", "self->$var++";
        ok($declared >= 0 && $declared < $read && $read < $set, "the D program declares $var, which it reads first");
    }
    for my $text (
                  $bt, $plain, $d, NetatalkClientDiag::program('syscalls.bt', pid => 4242),
                  NetatalkClientDiag::program('syscalls.d')
    ) {
        ok(
           $text !~
           /\b(LIB|FUNC|WORD|FILTER|ENTRIES|RETURNS|CLEARS|HANDLE|KIND|WHO|OFFSET|SIZE|COUNT|FORK|WAITS|RECORDS)\b/
           && $text !~ /arg(FP|FORK)/,
           'no word of a program is left unfilled'
        ) or diag(join(' ', $text =~ /\b([A-Z]{3,})\b/g));
    }
    my $one = NetatalkClientDiag::program('syscalls.bt', pid => 4242);
    ok(has($one, 'curtask->group_leader->comm == "afpsld") && (pid == 4242 || tid == 4242)'),
       "the system calls of one daemon");
    ok($one !~ /[( ]comm ==/, "and of each of its threads, whatever a thread's own name is");
    ok(
       has(NetatalkClientDiag::program('syscalls.bt'), '/(curtask->group_leader->comm == "afpfsd" || ')
       && !has(NetatalkClientDiag::program('syscalls.bt'), 'pid =='),
       'the system calls of every daemon'
    );
    return;
}

sub test_traces {
    my $bt = join(
                  "\n",
                  'STARTED',
                  'SLOW 1500000 ml_readdir 75400 70000 2000 73000 400',
                  '@n[ml_readdir]: 2',           '@ns[ml_readdir]: 150900000',     '@waitns[ml_readdir]: 140000000',
                  '@oncpu[ml_readdir]: 5000000', '@asleep[ml_readdir]: 145000000', '@runnable[ml_readdir]: 900000',
                  '@n[ml_getattr]: 5',           '@ns[ml_getattr]: 56000000',      '@waitns[ml_getattr]: 50000000',
                  '@oncpu[ml_getattr]: 1000000', '@asleep[ml_getattr]: 54000000',  '@runnable[ml_getattr]: 1000000',
                  'Lost 12 events'
    );
    my @out;
    NetatalkClientDiag::operations_report($bt, \@out, 'bpftrace');
    my $text = join("\n", @out);
    ok(
       has($text, "== bpftrace trace of the daemon's operations: 7 operations, 0.207 s in them"),
       "bpftrace's maps become the totals"
    ) or diag($text);
    ok(
          $text =~ /^   ml_readdir\s+2\s+150\.9\s+140\.0\s+5\.0\s+145\.0\s+0\.9$/m
       && $text =~ /^   ml_getattr\s+5\s+56\.0\s+50\.0/m,
       'each operation has its calls, its time and where it went'
    ) or diag($text);
    ok(has($text, 'the trace lost 12 events', 'slow:    75400 us ml_readdir'),
       'a trace that lost events says so, and the slow ones are listed');
    @out = ();
    NetatalkClientDiag::operations_report("OPT ml_write 3 9000000 1000000 500000 8000000 100000\n", \@out, 'DTrace');
    ok(join("\n", @out) =~ /^   ml_write\s+3\s+9\.0\s+1\.0\s+0\.5\s+8\.0\s+0\.1$/m,
       "DTrace's OPT lines become the same table");
    @out = ();
    NetatalkClientDiag::operations_report("STARTED\n", \@out, 'bpftrace');
    is(scalar @out, 0, 'a trace of no operation reports nothing');
    my $matched = "dtrace: script 'operations.d' matched 31 probes\n";
    NetatalkClientDiag::trace_drops(
                                      $matched
                                    . "dtrace: 12 drops on CPU 0\ndtrace: 3 dynamic variable drops\n"
                                    . "dtrace: 1 aggregation drop on CPU 1\n",
                                    \@out
    );
    is_deeply(\@out, ['   the trace dropped 16 records for want of room: its calls, requests and totals miss some'],
              "DTrace's drops of every kind are counted from its messages");
    @out = ();
    NetatalkClientDiag::trace_drops($matched, \@out);
    is(scalar @out, 0, 'a trace that dropped nothing says nothing of it');
    @out = ();
    NetatalkClientDiag::syscall_totals(
                                 "SYS read 10 5000000\nSYS write 4 9000000\n\@n[tracepoint:syscalls:sys_exit_poll]: 3\n"
                               . "\@ns[tracepoint:syscalls:sys_exit_poll]: 20000000\n",
                               \@out, 'DTrace'
    );
    ok(has($out[0], 'system calls of the traced daemon: 17 calls, 0.034 s') && $out[1] =~ /poll\s+3 calls\s+0\.020 s/,
       'system calls of both tracers, the longest first');
    @out = ();
    NetatalkClientDiag::samples_report("hz 100\nSAMPLE S futex_wait 90\nSAMPLE R - 10\n", \@out);
    ok(
       has(join("\n", @out), "samples of the followed daemon's threads: 100", 'S on futex_wait')
       && $out[1] =~ /asleep\s+90\.0%/,
       "the sampler's states and wait channels"
    );
    return;
}

# trace nanoseconds of a second on the trace's clock, whose second 1 is the
# capture's 1700000000
sub ns {
    my ($seconds) = @_;
    return sprintf('%.0f', $seconds * 1e9);
}

sub wall {
    my ($seconds) = @_;
    return 1699999999 + $seconds;
}

sub test_transfers {
    my ($tmp)  = @_;
    my $clock  = 'CLOCK ' . ns(1) . " 1700000000000000000\n";
    my @events = (

                  # a write that leaves inside its call, as with no write behind
                  join(' ', 'CALL write', ns(1.010), ns(1.022), 11, 'aa00', 0, 100, 100),
                  join(' ', 'SEND write', ns(1.011), 11,        77, 0,      100),
                  join(' ', 'CALL close', ns(1.030), ns(1.031), 11, 'aa00', 0, 0, 0),

                  # two writes held and sent by another thread 100 ms after the first
                  # returned; no request of the file leaves inside a call of it
                  join(' ', 'CALL write', ns(2.000),  ns(2.0001), 11, 'bb00', 0,    4096, 4096),
                  join(' ', 'CALL write', ns(2.001),  ns(2.0011), 11, 'bb00', 4096, 4096, 4096),
                  join(' ', 'SEND write', ns(2.1001), 99,         78, 0,      8192),

                  # nine writes of 1000 bytes a millisecond apart, each sent by the
                  # other thread 10, 20 ... 90 ms after it returned
                  (
                   map {
                       my $t0 = 2.5 + $_ * 0.001;
                       (
                        join(' ', 'CALL write', ns($t0), ns($t0 + 0.0001), 11, 'ee00', $_ * 1000, 1000, 1000),
                        join(' ', 'SEND write', ns($t0 + 0.0001 + ($_ + 1) * 0.010), 99, 82, $_ * 1000, 1000)
                       )
                   } 0 .. 8
                  ),

                  # a request for bytes that no call wrote, and an append, which
                  # leaves inside its call with an offset the call did not give
                  join(' ', 'SEND write', ns(2.900), 99,        90, 500000, 10),
                  join(' ', 'CALL write', ns(2.950), ns(2.960), 11, 'ff00', 0, 50, 50),
                  join(' ', 'SEND write', ns(2.955), 11,        91, 7777,   50),

                  # a write that failed, and an append of one byte
                  join(' ', 'CALL write', ns(2.970),  ns(2.971), 11, 'ff00', 50, 10, -5),
                  join(' ', 'CALL write', ns(2.972),  ns(2.973), 11, 'ff00', 60, 1,   1),
                  join(' ', 'SEND write', ns(2.9725), 11,        91, 9999,   1),

                  # a read after the mark and before the capture's next request
                  join(' ', 'CALL read', ns(3.450), ns(3.460), 12, 'cc00', 100000, 500, 500),
                  join(' ', 'SEND read', ns(3.451), 12, 79, 100000, 500),

                  # a read that asks for its bytes and 8192 more, and a read those answer
                  join(' ', 'SEND read', ns(4.001), 12,         79, 0,      4096),
                  join(' ', 'SEND read', ns(4.002), 12,         79, 4096,   8192),
                  join(' ', 'CALL read', ns(4.000), ns(4.012),  12, 'cc00', 0,    4096, 4096),
                  join(' ', 'CALL read', ns(4.020), ns(4.0201), 12, 'cc00', 4096, 4096, 4096),

                  # a read of the first bytes again, which asks for them again
                  join(' ', 'CALL read', ns(4.030), ns(4.040), 12, 'cc00', 0, 4096, 4096),
                  join(' ', 'SEND read', ns(4.031), 12, 79, 0, 4096),

                  # a read half answered: it asks for the rest, for 5000 bytes that
                  # nobody reads and for 4000 of which a later read takes 1000
                  join(' ', 'CALL read', ns(4.050), ns(4.060), 12, 'cc00', 8192, 8192, 8192),
                  join(' ', 'SEND read', ns(4.051), 12,        79, 12288,  4096),
                  join(' ', 'SEND read', ns(4.052), 12,        79, 20000,  5000),
                  join(' ', 'SEND read', ns(4.053), 12,        79, 30000,  4000),
                  join(' ', 'CALL read', ns(4.090), ns(4.091), 12, 'cc00', 31000, 1000, 1000),

                  # that later read asks for 2000 bytes further on, which nobody reads
                  join(' ', 'SEND read', ns(4.0905), 12, 79, 60000, 2000),

                  # a read at the file's end: 8192 bytes asked for, 100 there
                  join(' ', 'CALL read', ns(4.069), ns(4.080), 12, 'cc00', 16384, 8192, 100),
                  join(' ', 'SEND read', ns(4.070), 12, 79, 16384, 8192),

                  # a read past the end, which gets nothing, and one of one byte
                  join(' ', 'CALL read', ns(4.095),  ns(4.096), 12, 'cc00', 40000, 4096, 0),
                  join(' ', 'SEND read', ns(4.0955), 12,        79, 40000,  4096),
                  join(' ', 'CALL read', ns(4.097),  ns(4.098), 12, 'cc00', 50000, 1, 1),
                  join(' ', 'SEND read', ns(4.0975), 12,        79, 50000,  1),

                  # a read whose bytes another thread asks for once it has begun
                  join(' ', 'CALL read', ns(4.100), ns(4.110), 12, 'cc00', 70000, 4096, 4096),
                  join(' ', 'SEND read', ns(4.101), 99, 79, 70000, 4096),

                  # and one inside the 8192 bytes asked for at the file's old end,
                  # past the 100 that reply brought
                  join(' ', 'CALL read', ns(4.120), ns(4.130), 12, 'cc00', 17000, 1000, 1000),
                  join(' ', 'SEND read', ns(4.121), 99, 79, 17000, 1000),
                  'CALL read mangled',
    );
    my $c = capture();
    handshake($c, wall(0.5));
    exchange($c, wall(1.011),  1, writeext(77, 0, 'x' x 100),  0.010, "\0" x 8, 6);
    exchange($c, wall(2.1001), 2, writeext(78, 0, 'y' x 8192), 0.010, "\0" x 8, 6);
    exchange($c, wall(3.500),  3, getfiledirparms(2, 'a'), 0.001);
    exchange($c, wall(4.001),  4, readext(79, 0,     4096), 0.005, 'r' x 4096);
    exchange($c, wall(4.002),  5, readext(79, 4096,  8192), 0.009, 'r' x 8192);
    exchange($c, wall(4.031),  6, readext(79, 0,     4096), 0.005, 'r' x 4096);
    exchange($c, wall(4.051),  7, readext(79, 12288, 4096), 0.005, 'r' x 4096);
    exchange($c, wall(4.070),  8, readext(79, 16384, 8192), 0.005, 'r' x 100);

    # a mark between the writes and the reads, which the trace's records
    # follow as the capture's requests do
    my @marks = ([wall(3.400), 'reads']);
    my (undef, $rows) = analyse($c, $tmp, 'transfers', 1, \@marks);
    my ($calls, $sends, $offset) = NetatalkClientDiag::read_events(join("\n", @events), $clock);
    is(scalar(@{$calls}) . ' ' . scalar(@{$sends}), '27 27',          'records are read, a mangled one dropped');
    is(sprintf('%.3f', $offset),                    '1699999999.000', "the trace's clock is set against the capture's");
    my @out;
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out, \@marks);

    # the failed write is no call that wrote; the ten held requests waited 10
    # to 100 ms, and the one reply captured came 110 ms after its call returned
    my @writes = (
                  ' writes: 14 calls for 17343 bytes; 14 requests of 1000 bytes at the median, 1 to 8192',
                  ' 10 of the requests left after the call that brought their first byte had returned',
                  ' that byte waited in the daemon: median 50.0 ms, 90th percentile 90.0 ms, longest 100.0 ms',
    );
    my $loose = ' 1 requests carried bytes of no call the trace recorded';
    block_is(
             \@out, "== the mount's transfers, phase all",
             'the writes of a phase: calls, requests, how long the held bytes waited, and no read', 0,
             "== the mount's transfers, phase all",
             @writes,
             ' and until its reply arrived: median 110.0 ms, 90th percentile 110.0 ms, longest 110.0 ms',
             $loose,
             ' reads: none',
    );

    # ten calls got bytes: those at 4096 and 31000 needed no request, and the one at 17000 did,
    # as the reply that asked for its bytes brought 100; unread are 5000, 3000, 4096 and 2000
    my $read  = ' reads: 10 calls, 27177 bytes delivered; 13 requests for 49365 bytes';
    my @reads = ($read, ' 2 of the calls were answered by bytes asked for before they began');
    block_is(
             \@out, "== the mount's transfers, phase reads",
             'the reads of a phase: calls, requests, calls that needed none and bytes nobody read', 0,
             "== the mount's transfers, phase reads",
             ' writes: none',
             @reads,
             ' 14096 bytes were asked for and taken by no call',
    );

    # without the clock the records have one phase and no reply: a request
    # counts for all the bytes it asked for, so the call at 17000 is answered
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events(join("\n", @events));
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out);
    ok(!defined $offset, 'a trace with no reading of both clocks has no offset');
    is_deeply(
              [map { words($_) } @out],
              [
               "== the mount's transfers, phase all",
               @writes,
               $loose,
               $read,
               ' 3 of the calls were answered by bytes asked for before they began',
               ' 16612 bytes were asked for and taken by no call'
              ],
              'without it the waits in the daemon stand alone, in one phase'
    ) or diag(join("\n", @out));

    # a handle's address used again after its close is another file
    my @reuse = (
                 join(' ', 'CALL write', ns(5.000),  ns(5.001), 11, 'dd00', 0, 10, 10),
                 join(' ', 'SEND write', ns(5.0005), 11,        80, 0,      10),
                 join(' ', 'CALL close', ns(5.010),  ns(5.011), 11, 'dd00', 0, 0,  0),
                 join(' ', 'CALL write', ns(5.020),  ns(5.021), 11, 'dd00', 0, 10, 10),
                 join(' ', 'SEND write', ns(5.200),  99,        81, 0,      10),
    );
    ($calls, $sends) = NetatalkClientDiag::read_events(join("\n", @reuse));
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, undef, [], \@out);
    ok(
       has(join("\n", @out), '1 of the requests left after', 'median 179.0 ms'),
       'a later file at the same address has its own bytes'
    ) or diag(join("\n", @out));

    # a file closed before a request left gave that request no byte
    my @closed = (
                  join(' ', 'CALL write', ns(6.000), ns(6.001), 11, 'ab00', 0, 100, 100),
                  join(' ', 'CALL close', ns(6.010), ns(6.011), 11, 'ab00', 0, 0,   0),
                  join(' ', 'SEND write', ns(6.200), 99,        83, 0,      100),
    );
    ($calls, $sends) = NetatalkClientDiag::read_events(join("\n", @closed));
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, undef, [], \@out);
    ok(
       has(
           join("\n", @out), '0 of the requests left after', '1 requests carried bytes of no call the trace recorded'
       ),
       'a write of a file that was closed by then is not the one a request carries'
    ) or diag(join("\n", @out));

    # another daemon's connection sent the same write a second before
    my $two = capture();
    exchange($two, wall(1.1), 1, writeext(77, 0, 'x' x 100), 0.010, "\0" x 8, 6);
    my $same = dsi(0, 6, 1, writeext(77, 0, 'x' x 100), 20);
    push @{$two->{recs}}, [wall(2.1001), frame($CLIENT, $SERVER, $CPORT + 1, $SPORT, 5000, $same)],
      [
       wall(2.1101),
       frame($SERVER, $CLIENT, $SPORT, $CPORT + 1, 6000, dsi(1, 6, 1, "\0" x 8), 0x18, 5000 + length $same)
      ];
    (undef, $rows) = analyse($two, $tmp, 'alike');
    my $held = join(' ', 'CALL write', ns(2.000), ns(2.0001), 11, 'aa00', 0, 100, 100) . "\n"
      . join(' ', 'SEND write', ns(2.1001), 99, 77, 0, 100);
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events($held, $clock);
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out);
    block_is(
             \@out, "== the mount's transfers, phase all",
             'a request that two connections sent alike takes the reply time of neither', 0,
             "== the mount's transfers, phase all",
             ' writes: 1 calls for 100 bytes; 1 requests of 100 bytes at the median, 100 to 100',
             ' 1 of the requests left after the call that brought their first byte had returned',
             ' that byte waited in the daemon: median 100.0 ms, 90th percentile 100.0 ms, longest 100.0 ms',
             ' reads: none',
             " 1 of the trace's requests were sent alike on more than one connection: no reply's time is theirs",
    );

    # the capture began before the trace: the connection sent the same write
    # a second before the one the trace holds
    my $early = capture();
    exchange($early, wall(1.1),    1, writeext(77, 0, 'x' x 100), 0.010, "\0" x 8, 6);
    exchange($early, wall(2.1001), 2, writeext(77, 0, 'x' x 100), 0.010, "\0" x 8, 6);
    (undef, $rows) = analyse($early, $tmp, 'early');
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events($held, $clock);
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out);
    ok(
       has(join("\n", @out), 'and until its reply arrived: median 110.0 ms'),
       "a request takes the reply of the capture's request that left when it was sent, not of an earlier one"
    ) or diag(join("\n", @out));

    # the trace holds the same write twice, a second apart, and the capture the second alone
    my $twice = sub {
        return
          join(
               "\n",
               map {
                   (
                    join(' ', 'CALL write', ns($_), ns($_ + 0.0001), 11, 'aa00', 0, 100, 100),
                    join(' ', 'SEND write', ns($_ + 0.0003), 99, 77, 0, 100)
                   )
               } @_
          );
    };
    my $write = sub { dsi($_[0], 6, $_[1], $_[0] ? "\0" x 8 : writeext(77, 0, 'x' x 100), $_[0] ? 0 : 20) };
    my $late  = capture();
    c2s($late, wall(3.0004), $write->(0, 1));
    s2c($late, wall(3.0104), $write->(1, 1));
    (undef, $rows) = analyse($late, $tmp, 'late');
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events($twice->(2.000, 3.000), $clock);
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out);
    my @both = (
                "== the mount's transfers, phase all",
                ' writes: 2 calls for 200 bytes; 2 requests of 100 bytes at the median, 100 to 100',
                ' 2 of the requests left after the call that brought their first byte had returned',
                ' that byte waited in the daemon: median 0.2 ms, 90th percentile 0.2 ms, longest 0.2 ms',
    );
    block_is(
             \@out, "== the mount's transfers, phase all",
             'a request that may be that of either of two sends alike gives neither a reply time', 0,
             @both,
             ' reads: none',
    );

    # the trace lost the second send too: the first then looks like the
    # capture's one request
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events($twice->(2.000), $clock);
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out, undef, 1);
    block_is(
             \@out, "== the mount's transfers, phase all",
             'where the trace and the capture both lost records, no send takes a reply time', 0,
             "== the mount's transfers, phase all",
             ' writes: 1 calls for 100 bytes; 1 requests of 100 bytes at the median, 100 to 100',
             ' 1 of the requests left after the call that brought their first byte had returned',
             ' that byte waited in the daemon: median 0.2 ms, 90th percentile 0.2 ms, longest 0.2 ms',
             ' reads: none',
             ' the trace and the capture each lost records: no request is sure of its reply, and none is timed',
    );

    # both in the capture, sent less apart than the two clocks are sure of: each has its own reply
    my $near = capture();
    c2s($near, wall(3.0004), $write->(0, 1));
    c2s($near, wall(3.0008), $write->(0, 2));
    s2c($near, wall(3.0104), $write->(1, 1));
    s2c($near, wall(3.0208), $write->(1, 2));
    (undef, $rows) = analyse($near, $tmp, 'near');
    ($calls, $sends, $offset) = NetatalkClientDiag::read_events($twice->(3.000, 3.0004), $clock);
    @out = ();
    NetatalkClientDiag::mount_transfers($calls, $sends, $offset, $rows, \@out);
    block_is(
             \@out, "== the mount's transfers, phase all",
             'two sends alike whose requests the capture both holds take their replies in order', 0,
             @both,
             ' and until its reply arrived: median 10.3 ms, 90th percentile 20.3 ms, longest 20.3 ms',
             ' reads: none',
    );
    return;
}

sub test_compare {
    my ($tmp) = @_;
    my $head = "phase,conn,requests,wall_s,waiting_s,arriving_s,leaving_s,client_s,flights,round_trips_s\r\n";
    my $reqs =
"t,phase,conn,cmd,result,vol,did,names,hops,path,wait_us,client_gap_us,ahead,bitmaps,reply_bytes,fork,offset,count\r\n";
    my %runs = (
                A => {
                        'phases.csv' => $head
                      . "list,c1,3,0.451000,0.400000,0.010000,0.000000,0.041000,35,0.350000\r\n"
                      . "list,all,3,0.451000,0.400000,0.010000,0.000000,0.041000,35,0.350000\r\n"
                      . "idle,all,1,0.011701,0.011701,0.000000,0.000000,0.000000,1,0.010109\r\n"
                      . "warm,all,2,0.020000,0.018000,0.000000,0.000000,0.002000,2,0.020000\r\n"
                      . "half,all,1,0.020000,0.018000,0.000000,0.000000,0.002000,1,0.018000\r\n",
                      'requests.csv' => $reqs
                      . "1.000000,list,c1,FPEnumerateExt2,0,1,2,0,0,,100000,,0,f0001 d0100,20,,,\r\n"
                      . "1.200000,list,c1,FPEnumerateExt2,0,1,2,0,0,\"a,\"\"b\",100000,,0,f0001 d0100,20,,,\r\n"
                      . "1.400000,list,c1,FPGetFileDirParms,0,1,2,1,0,n0123456789,0,,0,,20,,,\r\n"
                      . "2.000000,stuck,c1,FPReadExt,,1,,0,0,,,,0,,,,0,4096\r\n" x 3
                      . "4.000000,half,c1,FPReadExt,0,1,,0,0,,18000,,0,,4096,,0,4096\r\n"
                      . "5.000000,back,c1,FPReadExt,,1,,0,0,,,,0,,,,0,4096\r\n",
                      'status.csv' => "daemon,scope,name,change\r\ndaemon 1,server1,afpEnumerateExt2,35\r\n"
                      . "daemon 2,server1,afpGetFileDirParms,8\r\ndaemon 2,server2,afpGetFileDirParms,4\r\n"
                      . "daemon 3,server1,,\r\ndaemon 3,server2,,\r\ndaemon 3,server1,afpReadExt,90\r\n",
                },
                B => {
                        'phases.csv' => $head
                      . "list,all,3,0.150000,0.120000,0.010000,0.000000,0.020000,10,0.100000\r\n"
                      . "idle,all,1,0.010000,0.010000,0.000000,0.000000,0.000300,1,0.009000\r\n"
                      . "back,all,1,0.030000,0.025000,0.000000,0.000000,0.005000,1,0.025000\r\n",
                      'requests.csv' => $reqs
                      . "1.000000,list,c1,FPEnumerateExt2,0,1,2,0,0,,50000,,0,f0001 d0100,20,,,\r\n"
                      . "1.200000,list,c1,FPEnumerateExt2,0,1,2,0,0,,50000,,1,f0001 d0100,20,,,\r\n"
                      . "1.400000,list,c1,FPGetFileDirParms,0,1,2,1,0,n0123456789,0,,0,,20,,,\r\n"
                      . "2.000000,stuck,c1,FPReadExt,,1,,0,0,,,,0,,,,0,4096\r\n" x 2
                      . "3.000000,late,c1,FPReadExt,,1,,0,0,,,,0,,,,0,4096\r\n"
                      . "4.000000,half,c1,FPReadExt,,1,,0,0,,,,0,,,,0,4096\r\n"
                      . "5.000000,back,c1,FPReadExt,0,1,,0,0,,25000,,0,,4096,,0,4096\r\n",
                      'status.csv' => "daemon,scope,name,change\r\ndaemon 1,server1,afpEnumerateExt2,10\r\n"
                      . "daemon 2,server1,afpGetFileDirParms,6\r\n"
                      . "daemon 3,server1,,\r\ndaemon 3,server2,,\r\ndaemon 3,server1,afpReadExt,10\r\n",
                },
    );
    for my $run (sort keys %runs) {
        mkdir "$tmp/$run" or die;
        spew("$tmp/$run/$_", $runs{$run}{$_}) for keys %{$runs{$run}};
    }
    my $text = eval { join("\n", NetatalkClientDiag::compare("$tmp/A", "$tmp/B")) } // '';
    is($@, '', 'a figure of zero in a phase both runs have ends no comparison');
    ok(
       $text =~ /^   the client's own time, s\s+0\.000\s+0\.000\s+-$/m,
       'a figure of zero in the first run has no ratio'
    ) or diag($text);
    ok(has($text, 'B / A below 1: B is faster, or does less'), 'the ratio says which way is better');
    ok(
       $text =~ /^   wall, s\s+0\.451\s+0\.150\s+0\.33$/m && $text =~ /^   flights \(round trips\)\s+35\s+10\s+0\.29$/m,
       'a phase both runs have, side by side'
    ) or diag($text);
    ok(
       $text =~ /^   FPEnumerateExt2\s+2\s+2\s+200\.0\s+100\.0\s+0\.50$/m,
       "a command's requests and waiting, a quoted field with a comma and a quote read whole"
    ) or diag($text);
    is_deeply(
              [NetatalkClientDiag::read_csv(qq{a,b,c\r\n"x ""y"" z",2,3\r\n1,"p,q",\r\n})],
              [{a => 'x "y" z', b => 2, c => 3}, {a => 1, b => 'p,q', c => ''}],
              'a CSV row keeps the fields after a quote that is doubled'
    );
    ok($text =~ /^   FPGetFileDirParms\s+1\s+1\s+0\.0\s+0\.0\s+-$/m, 'a command of zero time has no ratio')
      or diag($text);
    ok(
       has($text, '== phase warm: only in A') && $text !~ /^== phase warm$/m,
       'a phase one run lacks is named, and nothing more is said of it'
    ) or diag($text);
    ok(
       has($text, "== phase stuck\n   no request of the phase was answered in A and B: no times there\n   command ")
       && $text =~ /^   FPReadExt\s+3\s+2\s+0\.0\s+0\.0\s+-$/m,
       'a phase none of whose requests was answered is compared by its requests alone'
    ) or diag($text);
    ok(has($text, '== phase late: only in B'), 'and one whose requests one run alone has is named') or diag($text);
    my $only = '\n +A +B +B \/ A\n   no request of the phase was answered in ';
    ok(
          $text =~ /^== phase half${only}B: no times there\n   wall, s +0\.020 +- +-$/m
       && $text =~ /^== phase back${only}A: no times there\n   wall, s +- +0\.030 +-$/m,
       'a phase whose requests one run alone saw answered has that run\'s times, whichever run it is'
    ) or diag($text);
    ok($text =~ /^   daemon 1, server1, afpEnumerateExt2\s+35\s+10\s+0\.29$/m, "the daemons' figures side by side")
      or diag($text);
    ok(
          $text =~ /^   daemon 2, server1, afpGetFileDirParms\s+8\s+6\s+\?$/m
       && $text =~ /^   daemon 2, server2, afpGetFileDirParms\s+4\s+0\s+\?$/m
       && has($text, '?: a run has more than one of these, numbered for itself: no ratio is taken'),
       "a daemon's servers have no ratio where a run numbers several of them"
    ) or diag($text);
    ok(
       $text =~ /^   daemon 3, server1, afpReadExt\s+90\s+10\s+\?$/m && $text !~ /^   daemon 3, server\d, \s/m,
       'a server whose figures did not change counts among them, and is no line of its own'
    ) or diag($text);
  SKIP: {
        skip 'Archive::Tar cannot write a compressed archive here', 1
          unless eval { require Archive::Tar; Archive::Tar->has_zlib_support() };
        my $tar = Archive::Tar->new();
        $tar->add_data("netatalk-client-diagnostics-1/$_", $runs{B}{$_}) for sort keys %{$runs{B}};
        $tar->write("$tmp/B.tar.gz", Archive::Tar::COMPRESS_GZIP()) or die $tar->error();
        my $packed = join("\n", NetatalkClientDiag::compare("$tmp/A", "$tmp/B.tar.gz"));
        is($packed =~ s/\AA is.*\nB is.*\n//r, $text =~ s/\AA is.*\nB is.*\n//r, 'an archive reads as its folder does');
    }
    return;
}

my $tmp = File::Temp::tempdir(CLEANUP => 1);
test_requests($tmp);
test_pipelined_and_lost($tmp);
test_tcp($tmp);
test_verdicts($tmp);
test_story($tmp);
test_reused_id($tmp);
test_sequence_numbers($tmp);
test_segments($tmp);
test_time_shares($tmp);
test_transfer_sizes();
test_encapsulations($tmp);
test_decoding();
test_status();
test_mounts_and_daemons();
test_log();
test_report($tmp);
test_counters();
test_marks($tmp);
test_run_command($tmp);
test_programs();
test_traces();
test_transfers($tmp);
test_compare($tmp);
done_testing();
