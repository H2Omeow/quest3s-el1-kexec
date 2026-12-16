#!/bin/bash
# 用重建的 R73 源码树原样编译(复现 r73-kernel-build-20261128)。
# 用法: build_r73.sh <源码目录> <日志文件> [make 目标...]
# 命令参数取自原 result.json，版本串固定为 R73 Image 中记录的值，便于逐字节比对。
set -euo pipefail
SRC=${1:?src}; LOG=${2:?log}; shift 2
TARGETS=("$@"); [ ${#TARGETS[@]} -eq 0 ] && TARGETS=(Image modules)
CLANG=/var/tmp/quest-r73w-kbuild/clang/bin
# 与原 build.py 一致加入 quest-build/bin(提供 python -> python3);工具链目录在前
export PATH=$CLANG:/home/user/quest-build/bin:$PATH
export KBUILD_BUILD_USER=user KBUILD_BUILD_HOST=host
# 原树是带未提交改动的 git 树，setlocalversion 会追加 "+";重建树无 git，显式给出
export LOCALVERSION=+
export KBUILD_BUILD_TIMESTAMP='Sat Nov 28 00:31:00 CST 2026' KBUILD_BUILD_VERSION=119
# 参数取自 rdlog/r73-kernel-build-20261128/result.json(原在移动硬盘)，固化在此，不再依赖硬盘
BASE=(make -C "$SRC" ARCH=arm64 LLVM=1 CC=clang HOSTCC=clang LD=ld.lld AR=llvm-ar NM=llvm-nm
  OBJCOPY=llvm-objcopy OBJDUMP=llvm-objdump STRIP=llvm-strip HOSTLD=ld.lld
  CROSS_COMPILE=aarch64-linux-gnu- CLANG_TRIPLE=aarch64-linux-gnu- LLVM_IAS=1
  "WLAN_ROOT=$SRC/drivers/staging/qcacld-3.0" CONFIG_QCA_CLD_WLAN_PROFILE=qca6490)
echo "start $(date '+%F %T') src=$SRC targets=${TARGETS[*]}" > "$LOG"
rc=0
nice -n 15 "${BASE[@]}" -j12 "${TARGETS[@]}" >> "$LOG" 2>&1 || rc=$?
echo "end $(date '+%F %T') rc=$rc" >> "$LOG"
exit $rc
