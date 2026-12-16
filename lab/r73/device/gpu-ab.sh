#!/system/bin/sh
# 对照：显卡抢占开/关时的挂起次数。需要 VR 合成在工作（模拟佩戴）且桌面持续出画面。用法: gpu-ab.sh <0|1> [秒]
# 只测一种设置，测完保持该设置，方便继续观察。
G=/sys/class/kgsl/kgsl-3d0; K=$(cat /data/local/Droidspaces/Pids/arch.asock); DS="/data/local/Droidspaces/bin/droidspaces --name=arch run --"
fc() { tail -1 $G/snapshot/faultcount; }
echo $1 > $G/preemption; am broadcast -a com.oculus.vrpowermanager.prox_close >/dev/null; input keyevent 224; sleep 2
pidof com.anland.consumer >/dev/null || { (timeout 8 am start -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$K" --es window_name arch >/dev/null 2>&1 &); sleep 5; }
(timeout $((${2:-40}+6)) $DS su - Gold -c "export XDG_RUNTIME_DIR=/run/user/1000 DISPLAY=:0 XAUTHORITY=\$(ls /run/user/1000/xauth* | head -1); timeout ${2:-40} vkcube" >/dev/null 2>&1 &)
a=$(fc); b=0; n=0; i=0; while [ $i -lt ${2:-40} ]; do b=$((b+$(tr -dc 0-9 < $G/gpu_busy_percentage))); n=$((n+1)); sleep 2; i=$((i+2)); done
echo "抢占=$(cat $G/preemption) ${2:-40}秒: 挂起 $(( $(fc) - a )) 平均占用 $((b/n))% 抢占次数 $(cat $G/preempt_count) $(dumpsys power | grep -o 'mWakefulness=.*') $(tail -1 /data/local/Droidspaces/Logs/arch/anland | cut -c13-80)"
