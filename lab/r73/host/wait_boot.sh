#!/bin/bash
# usage: wait_boot.sh <tag> [extra seconds]   wait until Android is up on R73 (or say why not)
cd /home/user/r73-lab-claude-review/r73-work; f=caps/$1-1_cap.txt; m(){ perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g'; }
for i in $(seq 1 260); do sleep 4; [ -f $f ] && grep -aq R70_ANDROID_BOOT_COMPLETED $f && break
 grep -aqE 'Kernel panic|END /dev/ttyACM0' $f 2>/dev/null && { echo EARLY_END; tr -d '\r' < $f | grep -aE 'R73_(OOPS|CODE|REGS|WLAN|CCFG)|Unable to handle|panic|pc :' | m | tail -30 | cut -c1-200; exit 1; }; done
grep -aq R70_ANDROID_BOOT_COMPLETED $f 2>/dev/null || { echo NO_BOOT; tail -8 caps/$1-1_run.log | m | cut -c1-160; exit 1; }
sleep ${2:-35}; tr -d '\r' < $f | grep -aE 'R73_(WLAN|CCFG|RENEW|WDOG boot)|BOOT_COMPLETED|R73_COMPAT' | m | cut -c1-160
