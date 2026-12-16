#!/usr/bin/perl
# R73 串口日志着色与去重(watch_log.sh 调用)。
# 去 \r 和空行；遮蔽设备序列号；同类日志(去掉时间戳和数字后相同)超过 20 次即折叠，
# 每折叠 500 行打一行灰色汇总。R73/R70/R61 标记行从不折叠。
use strict; use warnings;
$| = 1;
my (%seen, $folded);
$folded = 0;
while (my $l = <STDIN>) {
    $l =~ s/\r//g;
    next if $l =~ /^\s*$/;
    $l =~ s/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g;
    $l =~ s/(serialno=)\S+/$1<SERIAL>/g;
    my $marker = $l =~ /R73_|R70_|R61_|SEEN_5013|--- (READ|END)/;
    unless ($marker) {
        my $k = $l;
        $k =~ s/^<\d>\[\s*[\d.]+\]\s*//;
        $k =~ s/0x[0-9a-fA-F]+/#/g;
        $k =~ s/\d+/#/g;
        if (++$seen{$k} > 20) {
            $folded++;
            if ($folded % 500 == 1) {
                chomp(my $s = substr($k, 0, 90));
                print "\e[90m[已折叠重复日志 累计 $folded 行，例: $s]\e[0m\n";
            }
            next;
        }
    }
    chomp $l;
    if ($l =~ /^<[0-3]>/) { print "\e[31m$l\e[0m\n" }
    elsif ($marker) { print "\e[32m$l\e[0m\n" }
    elsif ($l =~ /first stage started|second stage started|Switching root|wait_for_prop|guard|boot_completed|starting service .(zygote|adbd|surfaceflinger)/) { print "\e[33m$l\e[0m\n" }
    else { print "$l\n" }
}
