#!/usr/bin/perl
# Tower Hunter over USB on macOS. Uses the system Perl and its bundled modules.
use strict;
use warnings;
use Fcntl qw(O_RDWR O_NOCTTY O_NONBLOCK);
use IO::Select;
use JSON::PP qw(decode_json);
use POSIX qw(:termios_h);
use Term::ReadKey;
use Time::HiRes qw(time);

my $manual;
if (@ARGV) {
    die "Usage: $0 [--port /dev/cu.usbmodemXXXX]\n"
        unless @ARGV == 2 && $ARGV[0] eq '--port' && $ARGV[1] =~ m{^/dev/(?:cu\.|tty)[a-zA-Z0-9_.-]+$};
    $manual = $ARGV[1];
}
die "Open Tower Hunter in Terminal.\n" unless -t STDIN && -t STDOUT;

# Only auto-open Espressif USB Serial/JTAG devices. A Mac may have other
# USB modems or development boards attached to it.
sub find_board {
    return $manual if defined $manual;
    open my $registry, '-|', '/usr/sbin/ioreg', '-l', '-w', '0', '-r', '-c',
        'IOUSBHostDevice', '-n', 'USB JTAG/serial debug unit' or return;
    my ($vendor, $product, @ports);
    while (<$registry>) {
        ($vendor, $product) = (0, 0) if /^\+-o /;
        $vendor = $1 if /"idVendor" = (\d+)/;
        $product = $1 if /"idProduct" = (\d+)/;
        push @ports, $1 if $vendor && $vendor == 0x303a && $product && $product == 0x1001
            && m{"IOCalloutDevice" = "(/dev/cu\.usbmodem[\w.-]+)"};
    }
    close $registry;
    return @ports > 1 ? 'multiple' : $ports[0];
}

sub open_board {
    my ($path) = @_;
    sysopen(my $fh, $path, O_RDWR | O_NOCTTY | O_NONBLOCK) or return;
    my $tty = POSIX::Termios->new;
    $tty->getattr(fileno $fh) or return;
    $tty->setiflag(0);
    $tty->setoflag(0);
    $tty->setlflag(0);
    $tty->setcflag(CS8 | CREAD | CLOCAL);
    # Darwin specifies baud rates as integers.
    $tty->setispeed(115200);
    $tty->setospeed(115200);
    $tty->setcc(VMIN, 1);
    $tty->setcc(VTIME, 0);
    $tty->setattr(fileno($fh), TCSANOW) or return;
    return $fh;
}

my ($usb, $path, $state, $notice, $latest, $cell, $progress, $peak, $target);
my ($since, $received, $decoded, $reconnect, $last_draw) = (0) x 5;
my (@carriers, @levels);
my $buf = '';
my $watch = IO::Select->new(\*STDIN);

sub clear_meter {
    ($latest, $cell, $peak, $target) = ();
    @levels = ();
}

sub reset_board {
    $watch->remove($usb) if $usb;
    close $usb if $usb;
    undef $usb;
    undef $progress;
    $state = 'Waiting for USB';
    $notice = 'Connect the ESP32-C6 with a USB-C data cable.';
    $buf = '';
    @carriers = ();
    clear_meter();
    $reconnect = time + 1;
}

sub connect_board {
    $reconnect = time + 1;
    $path = find_board();
    return unless $path;
    if ($path eq 'multiple') {
        $notice = 'Several ESP boards found. Unplug the others or use --port.';
        return;
    }
    $usb = open_board($path);
    unless ($usb) {
        $notice = 'Cannot open USB. Close any other serial monitor.';
        return;
    }
    $watch->add($usb);
    $state = 'Listening';
    $notice = 'Waiting for readings. Press S to start a scan.';
    $since = $received = time;
}

sub number {
    my ($v, $min, $max) = @_;
    return defined $v && !ref $v && $v =~ /^-?\d+(?:\.\d+)?$/ && $v >= $min && $v <= $max;
}

sub receive {
    my ($line) = @_;
    my $r = eval { decode_json($line) };
    return unless ref $r eq 'HASH';
    my $event = $r->{event} // '';
    if ($event eq 'scan_start') {
        @carriers = ();
        clear_meter();
        undef $progress;
        $state = 'Scanning';
        $since = time;
    } elsif ($event eq 'progress') {
        return unless ($r->{phase} // '') =~ /^(sweep|verify)$/ && number($r->{steps}, 1, 10000)
            && number($r->{step}, 0, $r->{steps}) && number($r->{mhz}, 100, 6000) && number($r->{found}, 0, 1000);
        if ($state ne 'Scanning') {
            @carriers = ();
            clear_meter();
            $state = 'Scanning';
            $since = time;
        }
        $progress = $r;
    } elsif ($event eq 'scan_done') {
        return unless number($r->{carriers}, 0, 100);
        $state = $r->{carriers} ? 'Scan complete' : 'No LTE confirmed';
        undef $progress;
    } elsif ($event eq 'carrier' || (!$event && defined $r->{t})) {
        return unless number($r->{mhz}, 100, 5997) && number($r->{pci}, -1, 503)
            && number($r->{level_db}, -200, 200) && number($r->{snr_db}, -200, 200);
        if ($event eq 'carrier') {
            push @carriers, $r if @carriers < 12 && !grep { $_->{mhz} == $r->{mhz} } @carriers;
        } else {
            return if defined $target && $target != $r->{mhz} && time - $since < 3;
            clear_meter() if $latest && $latest->{mhz} != $r->{mhz};
            undef $target;
            $state = 'Hunt';
            $latest = $r;
            $peak = $r->{level_db} if !defined $peak || $r->{level_db} > $peak;
            push @levels, $r->{level_db};
            shift @levels if @levels > 60;
            if ($r->{pci} >= 0) {
                $cell = $r;
                $decoded = time;
            }
        }
    } else {
        return;
    }
    $notice = '';
    $received = time;
}

sub send_command {
    my ($cmd) = @_;
    my $n = syswrite($usb, "$cmd\n");
    return 1 if defined $n && $n == length($cmd) + 1;
    reset_board();
    return 0;
}

sub keypress {
    my ($key) = @_;
    exit 0 if $key eq 'q' || $key eq "\x03";
    return unless $usb;
    if ($key eq 's' || $key eq 'r') {
        return unless send_command($key eq 's' ? 'TH SCAN' : 'TH RESUME');
        $notice = $key eq 's' ? 'Requesting a scan...' : 'Resuming...';
    } elsif ($key eq 'n' || $key =~ /^[1-9]$/) {
        if (!@carriers || $state eq 'Scanning') {
            $notice = $state eq 'Scanning' ? 'Let the scan finish.' : 'Press S to load the carrier list.';
            return;
        }
        my $index = 0;
        if ($key eq 'n') {
            my $current = $target // ($latest ? $latest->{mhz} : $carriers[0]->{mhz});
            for my $i (0 .. $#carriers) {
                $index = ($i + 1) % @carriers if $carriers[$i]->{mhz} == $current;
            }
        } else {
            $index = $key - 1;
        }
        return if $index > $#carriers;
        my $freq = $carriers[$index]->{mhz};
        return unless send_command(sprintf 'TH HUNT %.1f', $freq);
        clear_meter();
        $target = $freq;
        $state = 'Tuning';
        $since = time;
        $notice = sprintf 'Tuning to %.1f MHz', $freq;
    }
}

sub meter {
    my ($value, $max, $size) = @_;
    my $fill = int($size * $value / $max + .5);
    $fill = 0 if $fill < 0;
    $fill = $size if $fill > $size;
    return '[' . ('#' x $fill) . ('.' x ($size - $fill)) . ']';
}

sub draw {
    my $now = time;
    return if $now - $last_draw < .12;
    $last_draw = $now;
    my ($width, $rows) = GetTerminalSize(*STDOUT);
    $width ||= 80;
    $rows ||= 24;
    my $w = $width > 77 ? 72 : $width > 15 ? $width - 5 : 10;
    my $age = $now - $received;
    my $stale = $usb && ($state eq 'Hunt' ? $age > 3 :
        $state eq 'Scanning' ? $age > 25 : $state eq 'Tuning' && $now - $since > 5);
    my $label = $stale ? 'USB quiet' : $state;
    my @lines = (sprintf('TOWER HUNTER    %s', uc $label),
                 $usb ? "$path    LTE  /  RX" : 'ESP32-C6  /  USB-C', '');
    if ($stale) {
        push @lines, sprintf('Last update %.0f s ago. Press S to scan again.', $age);
    } elsif ($state eq 'Scanning') {
        if ($progress) {
            my $p = $progress;
            push @lines, sprintf('%s   %d/%d    %.1f MHz', uc $p->{phase}, $p->{step} + 1, $p->{steps}, $p->{mhz}),
                meter($p->{step} + 1, $p->{steps}, $w - 2),
                sprintf('%d confirmed    %d s elapsed', $p->{found}, $now - $since);
        } else {
            push @lines, 'Starting scan...';
        }
    } elsif ($state eq 'Hunt' && $latest) {
        my $level = $latest->{level_db};
        my $scale = $peak > 20 ? ($peak > 40 ? 60 : 40) : 20;
        push @lines, sprintf('%.1f MHz    %+.1f dB    peak %+.1f dB', $latest->{mhz}, $level, $peak),
            meter($level, $scale, $w - 2), "0 to +$scale dB above the noise floor", '';
        if ($cell) {
            push @lines, sprintf('Last PCI %d    SNR %.1f dB    %.1f s ago', $cell->{pci}, $cell->{snr_db}, $now - $decoded);
            push @lines, 'Waiting for another cell ID.' if $now - $decoded > 8;
        } else {
            push @lines, 'Listening for a cell ID...';
        }
        my $trace = join '', map { substr(' .:-=+*#%@', $_ < 0 ? 0 : $_ > $scale ? 9 : int(9 * $_ / $scale), 1) } @levels;
        push @lines, 'Recent  ' . substr($trace, length($trace) > $w-8 ? length($trace) - ($w-8) : 0);
        push @lines, 'Press S to load the carrier list.' unless @carriers;
    } elsif ($state eq 'No LTE confirmed') {
        push @lines, 'Try a window and press S to rescan.';
    }
    if (@carriers) {
        push @lines, '', 'Last scan      MHz       PCI      Level       SNR';
        for my $i (0 .. $#carriers) {
            my $c = $carriers[$i];
            my $mark = $latest && $c->{mhz} == $latest->{mhz} ? '>' : ' ';
            push @lines, sprintf('%s %2d       %7.1f       %3d    %+5.1f dB   %4.1f dB',
                $mark, $i+1, $c->{mhz}, $c->{pci}, $c->{level_db}, $c->{snr_db});
        }
    }
    push @lines, '', $notice if $notice;
    my $keys = 'S scan   N next   1-9 tune   R resume   Q quit';
    splice @lines, $rows - 3 if $rows > 4 && @lines > $rows - 3;
    push @lines, '', $keys;
    my $frame = "\e[H";
    for my $i (0 .. $#lines) {
        my $color = $i == 0 || $i == $#lines ? '1;36' : $lines[$i] =~ /^\[/ ? '1;32' : '0';
        $frame .= "\e[" . $color . 'm' . substr($lines[$i], 0, $width - 1) . "\e[0m\e[K";
        $frame .= "\r\n" if $i < $#lines;
    }
    print $frame, "\e[J";
}

my $active;
END {
    if ($active) {
        ReadMode('restore');
        print "\e[0m\e[?25h\e[?1049l";
    }
}
$| = 1;
$SIG{INT} = $SIG{TERM} = $SIG{HUP} = sub { exit 0 };
ReadMode('cbreak');
$active = 1;
print "\e[?1049h\e[?25l\e[2J";
reset_board();
$reconnect = 0;
while (1) {
    # Some USB drivers remove the device node without returning EOF.
    reset_board() if $usb && time - $received > 1 && !-e $path;
    connect_board() if !$usb && time >= $reconnect;
    draw();
    for my $fh ($watch->can_read(.15)) {
        if (fileno($fh) == fileno(STDIN)) {
            my $n = sysread(STDIN, my $key, 1);
            exit 0 unless $n;
            keypress(lc $key);
            next;
        }
        next unless $usb;
        my $n = sysread($usb, my $data, 4096);
        next if !defined($n) && ($!{EINTR} || $!{EAGAIN});
        if (!$n) {
            reset_board();
            next;
        }
        $buf .= $data;
        while ($buf =~ s/^([^\n]*)\n//) {
            my $line = $1;
            # A disconnected USB FIFO can leave a partial line before a good one.
            $line =~ s/^.*(?=\{)//;
            receive($line) if length($line) < 1024 && $line =~ /^\{/;
        }
        $buf = '' if length($buf) > 4096;
    }
}
