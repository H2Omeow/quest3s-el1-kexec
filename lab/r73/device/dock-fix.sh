#!/system/bin/sh
# dock 不显示：开机时偶尔残留「系统弹窗」标记，边界服务因此一直暂停。短暂切到沉浸应用再返回可以清掉。
f() { timeout 8 dumpsys volumetric_window 2>/dev/null | grep -m1 -oE 'uiModeFlags = [0-9a-f]+ \([A-Z_ ]*\)'; }
a=$(f); case "$a" in *SYSTEM_DIALOG*) ;; *) echo "没有残留标记: $a"; exit 0;; esac
# 真有系统弹窗开着时不处理，先让用户关掉它
timeout 8 dumpsys window windows | grep -qE 'u0 (Application Not Responding|Application Error|Error)|package=android ' && { echo "有系统弹窗开着，先在头显里关掉它"; exit 1; }
timeout 8 am start -f 0x10008000 -n com.anlandnext.questvr/.QuestVrActivity >/dev/null 2>&1; sleep 6
am force-stop com.anlandnext.questvr; timeout 8 am start -a android.intent.action.MAIN -c android.intent.category.HOME >/dev/null 2>&1; sleep 2
echo "之前 $a，现在 $(f)。戴上头显动一下，定位恢复后 dock 会出现"
