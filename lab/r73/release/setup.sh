#!/usr/bin/env bash
# R73 内核切换器 —— 把仓库里的脚本装成一个可直接运行的目录。
#
#   用法: bash setup.sh <安装目录>
#   例:   bash setup.sh ~/r73-switch
#
# 它做的事全在本机、可反复运行、不碰设备:
#   1. 建好切换器要的目录结构(镜像文件平铺,caps/ kimg/ 等);
#   2. 把 host 脚本和图形界面拷进去,把脚本里的占位路径换成这个安装目录;
#   3. 检查 adb / python3 / PyQt5 在不在;
#   4. 告诉你还差哪三样东西(目标内核、root 工具、initrd),以及怎么补。
#
# 它【不会】替你准备这三样 —— 原因见同目录的 RELEASE.md。装完目录结构是这样:
#
#   <安装目录>/
#     root_tool              <- 你自己放:外部提权脚本(仓库不含,见 RELEASE.md)
#     r73-logs/              <- 运行时写脱敏后的日志
#     r73-work/              <- 切换器和脚本都在这里跑
#       kswitch.py kterm.py  boot_r73.sh next_run.sh run_z.sh run_handoff.sh
#       r73_term.py putfile.py  initrd-tools/
#       kimg/                <- 你自己放 r73k*.Image(release 附件)
#       caps/                <- 运行时产物
#       payload/             <- 设备端准备脚本(你自己补,见 payload/README.md)
#       initrd.cpio.gz.<标签> <- 你自己用 initrd-tools 从你的原厂 initramfs 现做
set -u

PLACEHOLDER=/home/user/r73-lab-claude-review   # 仓库 host 脚本里的占位安装根

die(){ echo "错误: $*" >&2; exit 1; }
[ $# -eq 1 ] || die "用法: bash setup.sh <安装目录>"

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)   # .../lab/r73/release
LAB=$(cd "$HERE/.." && pwd)                             # .../lab/r73
DST=$(readlink -f "$1") || die "路径不对: $1"
W="$DST/r73-work"

echo "== 安装到 $DST"
mkdir -p "$W/caps" "$W/kimg" "$W/payload" "$DST/r73-logs" || die "建目录失败"

# 1. host 脚本 + 图形界面(kswitch.py 用脚本自身所在目录定位,不写死路径)
for f in boot_r73.sh next_run.sh run_z.sh run_handoff.sh r73_term.py putfile.py kswitch.py kterm.py; do
  [ -f "$LAB/host/$f" ] || die "仓库缺 host/$f"
  cp "$LAB/host/$f" "$W/$f"
done
chmod +x "$W"/*.sh "$W"/r73_term.py "$W"/putfile.py 2>/dev/null

# 2. initrd 工具和设备端脚本随手带上(做 initrd、调容器时要用)
cp -r "$LAB/initrd-tools" "$W/initrd-tools"
[ -d "$LAB/device" ] && cp -r "$LAB/device" "$W/device"

# 3. 把 shell 脚本里的占位安装根换成真实安装目录(kswitch.py/kterm.py 无需改)
changed=0
for f in boot_r73.sh next_run.sh run_z.sh run_handoff.sh; do
  if grep -q "$PLACEHOLDER" "$W/$f"; then
    sed -i "s#$PLACEHOLDER#$DST#g" "$W/$f"; changed=$((changed+1))
  fi
done
echo "   路径占位已替换的脚本数: $changed"
if grep -rnF "$PLACEHOLDER" "$W"/*.sh 2>/dev/null; then
  die "仍有未替换的占位路径(见上),请检查"
fi

# payload 模板
if [ ! -e "$W/payload/README.md" ]; then
  cp "$HERE/payload/README.md" "$W/payload/README.md" 2>/dev/null || true
fi

echo
echo "== 环境检查"
command -v adb      >/dev/null && echo "   adb      OK" || echo "   adb      缺 —— 需要 Android platform-tools"
command -v python3  >/dev/null && echo "   python3  OK" || echo "   python3  缺"
command -v sha256sum>/dev/null && echo "   sha256sum OK" || echo "   sha256sum 缺"
if python3 -c 'import PyQt5' 2>/dev/null; then echo "   PyQt5    OK"; else echo "   PyQt5    缺 —— 图形界面需要它(apt install python3-pyqt5 之类)"; fi

echo
echo "== 还差三样东西(切换器本身不含,原因见 RELEASE.md):"
[ -e "$DST/root_tool" ] && echo "   [有] root 工具 $DST/root_tool" \
  || echo "   [缺] root 工具 -> 放到 $DST/root_tool (外部 CVE 提权脚本,见 RELEASE.md)"
if ls "$W"/kimg/*.Image >/dev/null 2>&1; then echo "   [有] 目标内核 $(ls "$W"/kimg/*.Image)"; \
  else echo "   [缺] 目标内核 -> 把 release 附件 r73k4.Image 放到 $W/kimg/ (仅 r73k* 标签需要)"; fi
if ls "$W"/initrd.cpio.gz.* >/dev/null 2>&1; then echo "   [有] initrd $(ls "$W"/initrd.cpio.gz.* | tr '\n' ' ')"; \
  else echo "   [缺] initrd -> 用 $W/initrd-tools 从【你自己设备的】原厂 initramfs 现做,见 RELEASE.md"; fi

echo
echo "都齐了之后,启动图形切换器:"
echo "   cd $W && python3 kswitch.py"
