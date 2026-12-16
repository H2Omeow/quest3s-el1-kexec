#!/bin/bash
# wait_cap.sh <tag> [秒]: 等该轮出日志，死机或满 N 秒后打印显示相关关键行
cd "$(dirname "$0")"; f=caps/$1-1_cap.txt; S=/tmp/claude-1000/s/315621426022/scratchpad
for i in $(seq 1 900); do grep -qa 'READ /dev' $f 2>/dev/null && break; grep -qaE 'ABORT|DONE' caps/$1-1_run.log 2>/dev/null && { echo "no capture"; exit; }; sleep 1; done
for i in $(seq 1 ${2:-90}); do grep -qa 'END /dev' $f && break; sleep 1; done
o=$S/${1#r7}.txt; tr -d '\r' < $f | perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g; s/^<\d+>//' | grep -v '^\s*$' > $o; echo "$o $(wc -l < $o)"
grep -aE 'R73_PLL0|R73_RPMH|R73_BCM sent|R73_DCP|R73_SDE sample|R73_DISP|rcg|latch|boot_completed|panic[^_]|BUG:|^---|R73_SHELL.*rc=0' $o | grep -v 'command line' | cut -c1-260 | tail -90; tail -3 $o | cut -c1-200
