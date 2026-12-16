#!/bin/sh
# 在容器里以 Gold 运行：关掉 KDE 动画、模糊和透明特效，减少操作时的显卡重画。原设置备份为 *.before-lite
export XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus
cd ~/.config; for f in kwinrc kdeglobals; do [ -f $f ] && [ ! -f $f.before-lite ] && cp -p $f $f.before-lite; done
kwriteconfig6 --file kdeglobals --group KDE --key AnimationDurationFactor 0
Q="$(command -v qdbus6 || command -v qdbus)"; n=0
for e in blur contrast translucency slidingpopups slide fadingpopups fade scale squash maximize fullscreen dialogparent dimscreen login logout morphingpopups frozenapp windowaperture sheet glide magiclamp wobblywindows overview windowview tileseditor; do
  kwriteconfig6 --file kwinrc --group Plugins --key ${e}Enabled false
  $Q org.kde.KWin /Effects org.kde.kwin.Effects.unloadEffect $e >/dev/null 2>&1 && n=$((n+1)); done
$Q org.kde.KWin /KWin reconfigure >/dev/null 2>&1; echo "已处理 $n 个特效，仍在运行: $($Q org.kde.KWin /Effects org.kde.kwin.Effects.loadedEffects 2>&1 | tr '\n' ' ' | cut -c1-200)"
