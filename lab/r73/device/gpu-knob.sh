#!/system/bin/sh
# 关窗后设置抢占相关开关再开窗。用法 gpu-knob.sh <抢占0|1> <skipsaverestore0|1> <preempt_level0-2>
G=/sys/class/kgsl/kgsl-3d0
am force-stop com.anland.consumer; sleep 3
echo $2 > $G/skipsaverestore; echo $3 > $G/preempt_level; echo $1 > $G/preemption; sleep 2
echo "抢占=$(cat $G/preemption) skipsaverestore=$(cat $G/skipsaverestore) preempt_level=$(cat $G/preempt_level) usesgmem=$(cat $G/usesgmem) 挂起=$(tail -1 $G/snapshot/faultcount)"
sh /data/local/Droidspaces/win-wait.sh 40 2>&1 | grep -E "接通|Wakeful"
