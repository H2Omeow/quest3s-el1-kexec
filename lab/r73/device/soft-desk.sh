#!/system/bin/sh
# 桌面(plasmashell)改用 CPU 绘制：on=开 off=恢复。只动 Gold 的 systemd 用户覆盖文件 r73-soft.conf
D=/data/local/Droidspaces; DS="$D/bin/droidspaces --name=arch run --"; G=/sys/class/kgsl/kgsl-3d0
P=/sys/module/msm_kgsl/parameters; for x in r73_va_lo r73_va_hi r73_svm_hi; do [ -w $P/$x ] && echo 0 > $P/$x; done
p=$(pidof plasmashell | cut -d' ' -f1); echo "之前 plasmashell 显卡映射=$(grep -c kgsl /proc/$p/maps 2>/dev/null) 挂起=$(tail -1 $G/snapshot/faultcount)"
timeout 45 $DS su - Gold -c "export XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus; d=\$HOME/.config/systemd/user/plasma-plasmashell.service.d; if [ $1 = on ]; then mkdir -p \$d; printf '[Service]\nEnvironment=QT_QUICK_BACKEND=software\n' > \$d/r73-soft.conf; else rm -f \$d/r73-soft.conf; fi; systemctl --user daemon-reload; systemctl --user restart plasma-plasmashell; sleep 8; systemctl --user is-active plasma-plasmashell" 2>&1 | grep -v ttyname
p=$(pidof plasmashell | cut -d' ' -f1); echo "现在 plasmashell 显卡映射=$(grep -c kgsl /proc/$p/maps 2>/dev/null) $(tr '\0' '\n' < /proc/$p/environ 2>/dev/null | grep QT_QUICK) 挂起=$(tail -1 $G/snapshot/faultcount)"
