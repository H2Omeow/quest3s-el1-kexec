#!/system/bin/sh
# 开着 Anland 窗口，分别用 Wayland / X11 反复启停 vkcube，数显卡挂起。用法 wsi-test.sh [轮数]
G=/sys/class/kgsl/kgsl-3d0; f() { tail -1 $G/snapshot/faultcount; }; D=/data/local/Droidspaces; DS="$D/bin/droidspaces --name=arch run --"; N=${1:-5}
run() { a=$(f); timeout $((N*3+8)) $DS su - Gold -c "export XDG_RUNTIME_DIR=/run/user/1000 WAYLAND_DISPLAY=wayland-1 DISPLAY=:0 XAUTHORITY=\$(ls /run/user/1000/xauth* | head -1); i=0; while [ \$i -lt $N ]; do timeout 2 vkcube $2 >/dev/null 2>&1; sleep 0.5; i=\$((i+1)); done" >/dev/null 2>&1; echo "$1 $N 轮: 新增挂起=$(( $(f)-a ))"; }
echo "窗口=$(pidof com.anland.consumer) $(grep -E 'consumer (conn|disc)' $D/Logs/arch/anland | tail -1 | cut -c13-70) 抢占=$(cat $G/preemption) va48=$(cat /sys/module/msm_kgsl/parameters/r73_gpu_va48 2>/dev/null)"
run "Wayland 缓冲共享" "--wsi wayland"; run "X11 缓冲共享" "--wsi xcb"
