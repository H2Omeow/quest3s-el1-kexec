#!/system/bin/sh
# 打印 KWin 的显卡地址分布（看第 47 位）
mount | grep -q ' /sys/kernel/debug ' || mount -t debugfs none /sys/kernel/debug 2>/dev/null
for n in kwin_wayland Xwayland; do p=$(pidof $n | cut -d' ' -f1); [ -n "$p" ] || continue; F=/sys/kernel/debug/kgsl/proc/$p/mem
  [ -r $F ] || { echo "$n 无 debugfs"; continue; }
  awk -v n=$n 'NR>1 && $1 ~ /^[0-9a-f]+$/ {a=$1; if (length(a)>=12 && substr(a,1,1) ~ /[89a-f]/) hi++; else lo++; if (min==""||a<min) min=a; if (a>max) max=a} END {printf "%s 显卡地址: >=2^47 有 %d 个, 低于的 %d 个, 范围 %s..%s\n", n, hi, lo, min, max}' $F; done
