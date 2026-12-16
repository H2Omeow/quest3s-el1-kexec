#!/bin/bash
# usage: boot_r73.sh <image tag> [tries]   start R73 and retry when it dies before Android is up
# Runs until R73 ends. Progress goes to caps/boot_<tag>.txt
cd /home/user/r73-lab-claude-review/r73-work; T=$1; N=${2:-3}; L=caps/boot_$T.txt; : > $L
for k in $(seq 1 $N); do
  echo "$(date +%T) try $k" | tee -a $L
  ./next_run.sh - $T >/dev/null 2>&1 & P=$!
  ok=0; sleep 3
  while kill -0 $P 2>/dev/null; do
    [ $ok = 0 ] && grep -aq R70_ANDROID_BOOT_COMPLETED caps/$T-1_cap.txt 2>/dev/null && { ok=1; echo "$(date +%T) ANDROID UP" | tee -a $L; }
    sleep 3
  done
  [ $ok = 1 ] && { echo "$(date +%T) session ended" | tee -a $L; exit 0; }
  cp caps/$T-1_cap.txt caps/${T}_earlydead_$(date +%H%M%S).txt 2>/dev/null
  echo "$(date +%T) died early: $(tr -d '\r' < caps/$T-1_cap.txt 2>/dev/null | grep -aoE 'R73_SEQ [0-9]+ begin \S+' | tail -1)" | tee -a $L
done
echo "all $N tries failed" | tee -a $L; exit 1
