#!/bin/bash
# usage: early_loop.sh <image tag> <count> [min battery]   repeat the early-phase-only image, stop at the first bad boot
cd /home/user/r73-lab-claude-review/r73-work; T=$1; N=$2; MB=${3:-17}; L=caps/early_$T.txt
m(){ perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g'; }
for k in $(seq 1 $N); do
  export ANDROID_SERIAL=$(adb devices -l | awk '/model:Quest_3S/{print $1}'); [ -n "$ANDROID_SERIAL" ] || { echo NO_DEVICE; exit 1; }
  adb shell 'dumpsys power | grep -q "mWakefulness=Awake" && input keyevent 223; P=$(pidof com.yvr.account); [ -n "$P" ] && kill -STOP $P' >/dev/null 2>&1
  c=$(adb shell cat /sys/class/power_supply/battery/capacity | tr -d '\r'); [ "${c:-0}" -ge $MB ] || { echo "battery $c < $MB, stop after $((k-1)) runs"; exit 0; }
  rm -f caps/$T-1_cap.txt; ./next_run.sh - $T >/dev/null 2>&1; f=caps/$T-1_cap.txt
  if [ ! -f $f ] || ! grep -aq 'R73_SEQ 000' $f; then r=NO_START
  elif grep -aq 'R73_EARLY_LOOP ok' $f && ! tr -d '\r' < $f | grep -aqE 'R73_TX .*page=|R73_MW pass=|R73_XT (EXEC|DATA)'; then r=clean
  else r=BAD; fi
  cp $f caps/${T}_$(date +%H%M%S)_$r.txt 2>/dev/null
  echo "$(date +%T) run=$k bat=$c $r last=$(tr -d '\r' < $f 2>/dev/null | grep -aoE 'R73_SEQ [0-9]+ begin \S+' | tail -1) $(tr -d '\r' < $f 2>/dev/null | grep -aoE 'R73_(TX|MW) done.*' | tr '\n' ' ')" | tee -a $L
  [ $r = BAD ] && { tr -d '\r' < $f | grep -aE 'R73_(TX|MW|XT|OOPS|REGS|CODE)|Unable to handle|Internal error' | m | cut -c1-330 | head -60; tr -d '\r' < $f | grep -v '^$' | tail -5 | m | cut -c1-200; exit 2; }
done
