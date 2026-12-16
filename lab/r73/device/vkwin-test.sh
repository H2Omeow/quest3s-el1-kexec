#!/system/bin/sh
# 不依赖 Anland：另起一个虚拟 KWin(wayland-9)，用它合成 vkcube，数显卡挂起。用法 vkwin-test.sh [轮数]
G=/sys/class/kgsl/kgsl-3d0; f() { tail -1 $G/snapshot/faultcount; }; DS="/data/local/Droidspaces/bin/droidspaces --name=arch run --"; N=${1:-6}
U='export XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus; unset DISPLAY'
echo "va48=$(cat /sys/module/msm_kgsl/parameters/r73_gpu_va48 2>/dev/null) 抢占=$(cat $G/preemption) 起始挂起=$(f)"
pg=$(timeout 8 $DS su - Gold -c "pgrep -f '[k]win_wayland --virtual'" 2>/dev/null | tr -dc 0-9)
[ -n "$pg" ] || timeout 12 $DS su - Gold -c "$U; setsid -f kwin_wayland --virtual --width 1280 --height 720 --socket wayland-9 --xwayland > /var/tmp/vkwin.log 2>&1 < /dev/null" >/dev/null 2>&1
sleep 8; timeout 15 $DS su - Gold -c "$U; WAYLAND_DISPLAY=wayland-9 timeout 6 wayland-info 2>/dev/null | grep -c interface; ls /tmp/.X11-unix; grep -v 'invalid param id: 14' /var/tmp/vkwin.log | tail -3" 2>&1 | grep -v ttyname | sed 's/^/  虚拟KWin: /'
run() { a=$(f); m=0; ( timeout $((N*3+10)) $DS su - Gold -c "$U; $2; i=0; ok=0; while [ \$i -lt $N ]; do timeout 2 vkcube $3 >/dev/null 2>&1; [ \$? = 124 ] && ok=\$((ok+1)); sleep 0.5; i=\$((i+1)); done; echo \$ok > /var/tmp/vkok" >/dev/null 2>&1 & ); t=0; while [ $t -lt $((N*3+6)) ]; do sleep 1; t=$((t+1)); b=$(tr -dc 0-9 < $G/gpu_busy_percentage); [ $b -gt $m ] && m=$b; done
  ok=$(timeout 5 $DS su - Gold -c "cat /var/tmp/vkok" 2>/dev/null | tr -dc 0-9); echo "$1 $N 轮: 新增挂起=$(( $(f)-a )) 跑满=${ok:-?}/$N 最高占用=$m%"; }
run "虚拟KWin Wayland" "export WAYLAND_DISPLAY=wayland-9" "--wsi wayland"
X=$(timeout 8 $DS su - Gold -c "ls /tmp/.X11-unix 2>/dev/null | grep -v '^X0\$' | head -1" 2>/dev/null | tr -dc 'X0-9' | sed 's/^X/:/'); [ -n "$X" ] && run "虚拟KWin X11($X)" "export DISPLAY=$X WAYLAND_DISPLAY=" "--wsi xcb"
timeout 8 $DS su - Gold -c "pkill -f '[k]win_wayland --virtual'" >/dev/null 2>&1; echo "结束挂起=$(f)"
