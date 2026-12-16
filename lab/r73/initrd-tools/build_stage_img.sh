#!/bin/bash
# 用 initrd 的 r70-payload 构建只读 ext4 stage 镜像，文件带 SELinux 标签(策略加载后仍有效)。
# usage: build_stage_img.sh <payload dir> <out img>
set -e
P=$1; OUT=$2
SZ=$(du -sk "$P" | cut -f1); SZ=$(( SZ * 2 + 2048 ))K
rm -f "$OUT"
mke2fs -q -t ext4 -b 4096 -I 256 -O ^has_journal,^resize_inode -L r73stage -m 0 -E root_owner=0:0 -d "$P" "$OUT" $SZ
CMD=$(mktemp)
echo "sif / mode 040755" >> $CMD
echo "ea_set / security.selinux u:object_r:system_file:s0" >> $CMD
for f in $(ls "$P"); do
  case $f in
    guard) lab=u:object_r:init_exec:s0; mode=0100500 ;;
    fstab.*) lab=u:object_r:vendor_configs_file:s0; mode=0100444 ;;
    *) lab=u:object_r:system_file:s0; mode=0100444 ;;
  esac
  echo "sif /$f uid 0"; echo "sif /$f gid 0"; echo "sif /$f mode $mode"; echo "ea_set /$f security.selinux $lab"
done >> $CMD
debugfs -w -f $CMD "$OUT" >/dev/null 2>&1
rm -f $CMD
e2fsck -fn "$OUT" >/dev/null 2>&1 && echo "fsck clean" || { echo "fsck FAILED"; exit 1; }
