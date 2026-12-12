#!/usr/bin/env perl
# Render afp_pipeline CSV captures as a chart of lookups per second against
# the window, one line per capture. gnuplot draws it; core Perl modules only.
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

# A capture's rows are window,lookups,seconds,lookups_per_second.

use strict;
use warnings;

use File::Basename qw(basename);
use File::Temp     qw(tempfile);
use Getopt::Long   qw(GetOptions);

my $output = 'pipeline';
my $title  = 'Lookups per second by window: afp_pipeline over a shaped link';
GetOptions('o=s' => \$output, 'title=s' => \$title) && @ARGV
  or die "usage: $0 CAPTURE.csv [...] [-o OUTPUT_BASENAME] [--title TITLE]\n";

# A capture's label from its name: pipeline-<rate>-<delay>.csv.
sub label_of {
    my ($path) = @_;
    my $stem = basename($path, '.csv');

    if ($stem =~ /^pipeline-([^-]+)-([^-]+)$/) {
        return "$1, $2 one way asked";
    }

    return $stem;
}

# A string inside gnuplot's single quotes, where a quote is written twice.
sub quoted {
    my ($text) = @_;
    $text =~ s/'/''/g;
    return $text;
}

my @plots;

for my $csv (@ARGV) {
    # A run's -net.csv holds its TCP segment and byte counts, not its rates.
    next if $csv =~ /-net\.csv$/;
    open(my $in, '<', $csv) or die "Cannot read $csv: $!\n";
    my ($dat, $dat_name) = tempfile('plot_pipeline_XXXXXX', TMPDIR => 1, SUFFIX => '.dat', UNLINK => 1);
    my $rows = 0;

    while (my $line = <$in>) {
        chomp $line;
        my @f = split /,/, $line;
        next unless @f >= 4 && $f[0] =~ /^\d+$/;
        print {$dat} "$f[0] $f[3]\n";
        $rows++;
    }

    close $in;
    close $dat;

    # A run whose windows all failed leaves its header alone.
    if (!$rows) {
        warn "No rows in $csv\n";
        next;
    }

    push @plots,
      sprintf(
              "'%s' using 1:2 with linespoints linewidth 2 pointtype 7 title '%s'",
              quoted($dat_name), quoted(label_of($csv))
      );
}

@plots or die "No capture holds a row\n";

my ($gp, $gp_name) = tempfile('plot_pipeline_XXXXXX', TMPDIR => 1, SUFFIX => '.gp', UNLINK => 1);
print {$gp} <<"GNUPLOT";
set terminal pngcairo size 1000,620 noenhanced font 'DejaVu Sans,10'
set output '@{[ quoted($output) ]}.png'
set title '@{[ quoted($title) ]}'
set xlabel 'window (requests in flight)'
set ylabel 'lookups per second'
set logscale x 2
set logscale y 10
set format y '%.0f'
set grid
set key top left
plot @{[ join(", \\\n     ", @plots) ]}
GNUPLOT
close $gp;
system('gnuplot', $gp_name) == 0 or die "gnuplot failed\n";
print "wrote $output.png\n";
