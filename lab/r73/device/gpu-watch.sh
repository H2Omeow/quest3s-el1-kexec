#!/system/bin/sh
# 已弃用：会在窗口开着时切换抢占，可能卡死整个画面。改用 gpu-safe.sh。
exit 1
# 窗口真正接通后才开始计数。A 段：抢占开，满 10 次挂起或 180 秒结束；A 段有挂起才进 B 段：抢占关 180 秒。
# B 段每分钟挂起数明显更少就保留关闭，否则恢复。结果在 gpu-watch.log。重启后设置失效。
G=/sys/class/kgsl/kgsl-3d0; L=/data/local/Droidspaces/Logs/arch/anland; O=/data/local/Droidspaces/gpu-watch.log
fc() { tail -1 $G/snapshot/faultcount; }
say() { echo "$(date +%T) $*" >> $O; }
conn() { grep -E 'listening on|consumer (connected|disconnected)' $L | tail -1 | grep -q 'consumer connected'; }
# 只累计窗口接通的秒数；$1=目标秒数 $2=挂起上限。结果放 T(秒) H(挂起) U(平均占用)
phase() { T=0; H=0; b=0; n=0; l=$(fc); while [ $T -lt $1 ] && [ $H -lt $2 ]; do sleep 2; c=$(fc); [ $(date +%s) -gt $END ] && return 1; if conn; then T=$((T+2)); H=$((H+c-l)); b=$((b+$(tr -dc 0-9 < $G/gpu_busy_percentage))); n=$((n+1)); fi; l=$c; done; U=$((b/n)); }
END=$(($(date +%s)+3600)); : > $O; echo 1 > $G/preemption; say "等待窗口接通"
while ! conn; do sleep 2; [ $(date +%s) -gt $END ] && { say "结束：一小时内窗口没有接通"; exit; }; done; say "窗口已接通"
phase 180 10 || { say "结束：A 段超时 ${T}秒 挂起$H"; exit; }; say "A 抢占开: ${T}秒 挂起$H 占用$U%"; TA=$T; HA=$H
[ $HA -eq 0 ] && { say "结束：抢占开也没有挂起，不改设置"; exit; }
echo 0 > $G/preemption; phase 180 10 || { echo 1 > $G/preemption; say "结束：B 段超时 ${T}秒 挂起$H，已恢复抢占"; exit; }; say "B 抢占关: ${T}秒 挂起$H 占用$U%"
if [ $((H*TA*3)) -lt $((HA*T)) ]; then say "结束：关闭抢占后明显减少，保持关闭"; else echo 1 > $G/preemption; say "结束：没有明显改善，已恢复抢占"; fi
