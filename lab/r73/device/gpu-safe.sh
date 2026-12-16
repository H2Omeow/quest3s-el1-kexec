#!/system/bin/sh
# 安全对照：窗口关着时才切抢占；开窗后挂起满 5 次立刻关窗。用法 gpu-safe.sh <0|1> [秒]。绝不在窗口开着时写 preemption。
G=/sys/class/kgsl/kgsl-3d0; D=/data/local/Droidspaces; O=$D/gpu-safe.log; fc() { tail -1 $G/snapshot/faultcount; }
say() { echo "$(date +%T) $*" | tee -a $O; }
am force-stop com.anland.consumer; sleep 4; a=$(fc); sleep 2; [ "$(fc)" = "$a" ] || { say "显卡还在挂起，放弃"; exit 1; }
[ "$(cat $G/preemption)" = "$1" ] || timeout 10 sh -c "echo $1 > $G/preemption"; sleep 2
[ "$(cat $G/preemption)" = "$1" ] || { say "抢占没有切到 $1，放弃"; exit 1; }
a=$(fc); (timeout 8 am start -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$(cat $D/Pids/arch.asock)" --es window_name arch >/dev/null 2>&1 &)
t=0; c=0; b=0; n=0; while [ $t -lt ${2:-60} ]; do sleep 1; t=$((t+1)); h=$(($(fc)-a)); b=$((b+$(tr -dc 0-9 < $G/gpu_busy_percentage))); n=$((n+1)); [ $h -ge 5 ] && { am force-stop com.anland.consumer; c=1; break; }; done
w=$(grep -E 'listening on|consumer (connected|disconnected)' $D/Logs/arch/anland | tail -1 | cut -c1-80)
say "抢占=$(cat $G/preemption) ${t}秒 挂起$h 平均占用$((b/n))% 自动关窗=$c 最后状态: $w"
logcat -d -v time | grep "FPS=" | tail -1 | grep -oE "FPS=[0-9/]+|Stale=[0-9]+" | tr '\n' ' '; echo
