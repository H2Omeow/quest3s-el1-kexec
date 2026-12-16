#!/system/bin/sh
# 等头显被戴上(醒来)后再接 Arch 窗口；最多等 $1 秒
t=0; while [ $t -lt ${1:-240} ]; do dumpsys power | grep -q 'mWakefulness=Awake' && break; sleep 2; t=$((t+2)); done
echo "醒来用时 ${t}秒 $(date +%T)"; sleep 3; sh /data/local/Droidspaces/win-wait.sh 60 2>&1 | grep -v 'Broken pipe'
