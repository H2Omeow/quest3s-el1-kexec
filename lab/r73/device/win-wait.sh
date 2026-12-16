#!/system/bin/sh
# 修定位、打开 Anland 窗口，等到守护程序记录到新的 consumer connected（最多 $1 秒）
D=/data/local/Droidspaces; L=$D/Logs/arch/anland; DS="$D/bin/droidspaces --name=arch run --"
timeout 8 $DS su - Gold -c "pkill -f '[k]win_wayland --virtual'" >/dev/null 2>&1
n0=$(wc -l < $L); sh $D/track-fix.sh
pidof com.anland.consumer >/dev/null || (timeout 8 am start -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$(cat $D/Pids/arch.asock)" --es window_name arch >/dev/null 2>&1 &)
t=0; while [ $t -lt ${1:-60} ]; do tail -n +$((n0+1)) $L | grep -q 'consumer connected' && { echo "窗口已接通 ${t}秒"; break; }; sleep 2; t=$((t+2)); [ $t = 20 ] && { am force-stop com.anland.consumer; sleep 1; (timeout 8 am start -n com.anland.consumer/.SecondaryActivity -f 0x18000000 --es socket_path "$(cat $D/Pids/arch.asock)" --es window_name arch >/dev/null 2>&1 &); }; done
tail -n +$((n0+1)) $L | grep -E 'consumer|screen info|producer' | tail -3 | cut -c13-90
dumpsys power | grep -o 'mWakefulness=.*'; timeout 6 dumpsys activity service com.oculus.guardian/com.oculus.vrguardianservice.VrGuardianService | grep -E '"isTrackingLost"|Dialog In Use' | tr -d ' '
