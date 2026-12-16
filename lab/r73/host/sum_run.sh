#!/bin/bash
# usage: sum_run.sh <tag>  -- summary of caps/<tag>-1_*; cleaned log goes to $OUT/<tag>.txt
T=$1; OUT=${OUT:-/tmp/claude-1000/s/315621426022/scratchpad}; cd "$(dirname "$0")"
perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g' caps/$T-1_run.log | grep -E 'battery|tzstop|dspstop|wlanstop|exec@|exec returned|RECOVERY|root OK|root FAIL|TXT|HB:|persist:' | cut -c1-240
F=caps/$T-1_persist.txt; [ -s $F ] || F=caps/$T-1_cap.txt; Z=$OUT/$T.txt
tr -d '\r' < $F | grep -av '^$' | sed -E 's/^<[0-9]>\[ *([0-9.]+)\] /\1 /' > $Z; echo "using $F lines=$(wc -l < $Z)"; tail -1 $Z | cut -c1-200
grep -aE "R73_RC|R73_SLOCK|Q6 is Up|Sound card|fastrpc_pdr_cb|R73_OOPS|Unable to handle|Internal error|Kernel panic|WATCHDOG KILLING|boot_completed|R73_WDOG|R73_STALL r[0-9]+ idle|remoteproc.*(now up|crash det)|sensorlock.*(fail|err)|starting service '(zygote|surfaceflinger|audioserver|hotplugd)|bootanim'" $Z | grep -avE 'avc|staging directory|Loading module|requested start' | cut -c1-200 | head -${N:-60}
echo "--- SystemServer 末尾"; grep -aE 'SystemServiceManager|SystemServerTiming' $Z | tail -10 | cut -c1-170
