#!/system/bin/sh
# 用忽高忽低的显卡负载代替手动拖动：每轮跑 2 秒停 1 秒。只改频率档位（正常调频路径，不暂停显卡）。用法 burst.sh <名称> <轮数>
G=/sys/class/kgsl/kgsl-3d0; f() { tail -1 $G/snapshot/faultcount; }; DS="/data/local/Droidspaces/bin/droidspaces --name=arch run --"
w=$(pidof com.anland.consumer); a=$(f); h0=$(cat $G/gpuclk); m=0
(timeout $((${2:-8}*3+6)) $DS su - Gold -c "export XDG_RUNTIME_DIR=/run/user/1000 DISPLAY=:0 XAUTHORITY=\$(ls /run/user/1000/xauth* | head -1); i=0; while [ \$i -lt ${2:-8} ]; do timeout 2 vkcube --present_mode 0 >/dev/null 2>&1; sleep 1; i=\$((i+1)); done" >/dev/null 2>&1 &)
t=0; cl=""; while [ $t -lt $((${2:-8}*6)) ]; do sleep 0.5; t=$((t+1)); cl="$cl $(($(cat $G/gpuclk)/1000000))"; b=$(tr -dc 0-9 < $G/gpu_busy_percentage); [ $b -gt $m ] && m=$b; [ $(( $(f)-a )) -ge 8 ] && break; done
echo "$1: $((t/2))秒 新增挂起=$(( $(f)-a )) 最高占用=$m% 窗口=$w 频率出现: $(echo $cl | tr ' ' '\n' | sort -n | uniq -c | awk '{printf "%s×%s ",$2,$1}')"
