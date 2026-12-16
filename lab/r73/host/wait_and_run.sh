#!/bin/bash
# usage: wait_and_run.sh <tag> [min_battery] [max_hours]
# Waits for the Quest to be back in stock Android with enough charge, then runs
# TZSTOP=1 run_z.sh <tag> once. Polls every 30 s; prints a battery line every 10 min.
T=$1; MIN=${2:-55}; H=${3:-4}; W=/home/user/r73-lab-claude-review/r73-work
end=$(( $(date +%s) + H*3600 )); last=0
while [ $(date +%s) -lt $end ]; do
  S=$(adb devices -l 2>/dev/null | awk '/model:Quest_3S/ && $2=="device"{print $1}')
  if [ -n "$S" ]; then
    export ANDROID_SERIAL=$S
    bc=$(timeout 5 adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')
    B=$(timeout 8 adb shell dumpsys battery 2>/dev/null | tr -d '\r')
    cap=$(echo "$B" | awk -F': ' '/^ *level:/{print $2}'); st=$(echo "$B" | awk -F': ' '/^ *status:/{print "status="$2}')
    now=$(date +%s)
    [ $((now-last)) -ge 600 ] && { echo "$(date +%T) quest boot_completed=$bc battery=${cap}% $st"; last=$now; }
    if [ "$bc" = 1 ] && [ -n "$cap" ] && [ "$cap" -ge "$MIN" ] 2>/dev/null; then
      echo "$(date +%T) ready (battery ${cap}% $st) -> run $T"
      cd $W && TZSTOP=1 MINBAT=$MIN bash ./run_z.sh "$T"
      exit $?
    fi
  fi
  sleep 30
done
echo "$(date +%T) gave up waiting"
exit 2
