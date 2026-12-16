#!/bin/bash
# usage: next_run.sh <running tag|-> <new tag>   reset R73 (if running), wait for its runner, start the next image
cd /home/user/r73-lab-claude-review/r73-work; OLD=$1; NEW=$2
if [ "$OLD" != - ]; then
  timeout 30 ./r73_term.py -t 15 -c 'sync; echo 3 > /sys/module/quest_handoff/parameters/deadman; sleep 8' 2>&1 | tail -1
  for i in $(seq 1 200); do pgrep -f "run_z.sh $OLD\$" >/dev/null || break; sleep 3; done
  pgrep -f "run_z.sh $OLD\$" >/dev/null && { echo "runner $OLD still busy"; exit 1; }
fi
export ANDROID_SERIAL=$(adb devices -l | awk '/model:Quest_3S/{print $1}'); [ -n "$ANDROID_SERIAL" ] || { echo NO_DEVICE; exit 1; }
[ -f caps/$NEW-1_cap.txt ] && mv caps/$NEW-1_cap.txt caps/$NEW-prev$(date +%H%M)_cap.txt  # keep the old log, wait_boot.sh must not read it
HOLD=${HOLD:-4200} WLANSTOP=1 DSPSTOP=1 TZSTOP=1 MINBAT=15 bash ./run_z.sh $NEW > caps/$NEW-run.out 2>&1; echo "run rc=$?"
