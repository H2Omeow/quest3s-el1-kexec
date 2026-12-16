#!/system/bin/sh
# R73 上一键启动 Arch 容器: sh /data/local/Droidspaces/arch-start.sh
# 交换文件、SELinux 规则都只在本次开机有效。
case "$(uname -r)" in *va48*) ;; *) echo "当前不是 R73 内核，Arch 的反作弊环境需要 48 位地址，退出"; exit 1;; esac
DS=/data/local/Droidspaces/bin/droidspaces; C=/data/local/Droidspaces/Containers/arch; KO=/data/local/tmp/r73ko; KSUD=/data/adb/ksud
# 观察进程偶尔没有加载这两个模块时补上
lsmod | grep -q '^r73_nosuspend ' || insmod $KO/nosus.ko
lsmod | grep -q '^wlan ' || { insmod $KO/wlan.ko country_code=0; sleep 3; svc wifi enable; }
grep -q arch-swap /proc/swaps || swapon -p 1 /data/local/arch-swap.img
# 显卡任务切换（抢占）会让桌面和 VR 一起挂起，关掉后次数降到十分之一左右。只能在窗口关着时切，开着时切会卡死整个画面。
P=/sys/class/kgsl/kgsl-3d0/preemption
[ "$(cat $P)" = 0 ] || { am force-stop com.anland.consumer; sleep 3; timeout 10 sh -c "echo 0 > $P"; echo "显卡抢占=$(cat $P)"; }
# Anland 的显示守护程序只接受 root 窗口端，应用通过 su 启动的助手去连接（用户已授权 com.anland.consumer 使用 root）。
# 下面几条只让应用和画面合成收下助手传来的句柄。
$KSUD sepolicy patch "allow untrusted_app ksu unix_stream_socket { read write }" >/dev/null
$KSUD sepolicy patch "allow untrusted_app ksu fd use" >/dev/null
$KSUD sepolicy patch "allow surfaceflinger ksu fd use" >/dev/null
$KSUD sepolicy patch "allow hal_graphics_composer_default ksu fd use" >/dev/null
$DS show 2>/dev/null | grep -qw arch || $DS --name=arch --hostname=arch --rootfs=$C/rootfs --net=nat --dns=223.5.5.5,1.1.1.1 --gpu --anland --allow-sandboxing start
i=0; while [ $i -lt 20 ] && [ ! -s /data/local/Droidspaces/Pids/arch.asock ]; do sleep 1; i=$((i+1)); done
[ -f /data/local/Droidspaces/track-fix.sh ] && sh /data/local/Droidspaces/track-fix.sh
[ -f /data/local/Droidspaces/dock-fix.sh ] && sh /data/local/Droidspaces/dock-fix.sh
# 打开桌面窗口
am start -a android.intent.action.MAIN -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$(cat /data/local/Droidspaces/Pids/arch.asock)" --es window_name arch
sleep 6; sh /data/local/Droidspaces/arch-tune.sh; setprop debug.oculus.refreshRate 90
