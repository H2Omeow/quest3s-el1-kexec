#!/system/bin/sh
# 打开 Anland 窗口并收集连接情况（不改任何设置）
K=$(cat /data/local/Droidspaces/Pids/arch.asock); ls -laZ "$K" | cut -c1-120; am force-stop com.anland.consumer; input keyevent 224; M=$(date "+%m-%d %H:%M:%S.000")
(timeout 25 am start -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$K" --es window_name arch >/data/local/tmp/am.out 2>&1 &) ; sleep 12
head -3 /data/local/tmp/am.out; echo "pid=$(pidof com.anland.consumer)"; tail -4 /data/local/Droidspaces/Logs/arch/anland
logcat -d -v time -T "$M" | grep -E "ActivityManager|ActivityTaskManager|AndroidRuntime|lowmemorykiller|/Anland|avc:" | grep -E "anland|Anland|ksu" | cut -c1-220 | tail -18
dumpsys meminfo 2>/dev/null | grep -E "Total RAM|Free RAM|ZRAM" ; dumpsys battery | grep level
