#!/system/bin/sh
# 定位起不来、dock 和窗口都不出现：开机时佩戴状态快速跳变，追踪等级服务会卡在「强制空模式」，追踪相机不再打开。
# 只在「头显亮着 + 处于强制覆盖 + 模式为空」时处理。
T=/data/local/tmp/tf.txt; g() { timeout 6 dumpsys oculus.internal.ITrackingFidelityService/default > $T 2>&1; grep -m1 'MuxMode =' $T; }
m=$(g); dumpsys power | grep -q 'mWakefulness=Awake' || { echo "头显没亮，跳过定位检查"; rm -f $T; exit 0; }
if grep -q inOverrideMuxModes $T && echo "$m" | grep -q empty; then
  sleep 3; m=$(g); grep -q inOverrideMuxModes $T && echo "$m" | grep -q empty || { echo "定位模式已自行恢复"; rm -f $T; exit 0; }
  setprop ctl.restart trackingfidelityservice; sleep 6; input keyevent 223; sleep 5; input keyevent 224; sleep 7; echo "已重置定位:$(g)"
else echo "定位正常:$m"; fi; rm -f $T
