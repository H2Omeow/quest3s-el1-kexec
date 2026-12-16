#!/system/bin/sh
# 只记录不改设置：每 2 秒看一次，有新挂起就写一行；默认 10 分钟
G=/sys/class/kgsl/kgsl-3d0; O=/data/local/Droidspaces/hang-log.log; p=$(tail -1 $G/snapshot/faultcount); s=$p; t=0; echo "$(date +%T) 开始 基数=$p" > $O
while [ $t -lt ${1:-600} ]; do sleep 2; t=$((t+2)); c=$(tail -1 $G/snapshot/faultcount); [ $c != $p ] && { echo "$(date +%T) +$((c-p)) 占用=$(cat $G/gpu_busy_percentage) $(dmesg | grep ctx_type | tail -1 | sed -E 's/.*kgsl-3d0: ([^ ]+)\[.*/\1/' | cut -c1-30)" >> $O; p=$c; }; done; echo "$(date +%T) 结束 共$((p-s))" >> $O
