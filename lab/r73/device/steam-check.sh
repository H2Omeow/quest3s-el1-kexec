#!/bin/bash
# 在容器内以 Gold 运行：按 beta 清单核对每个包。用法 steam-check.sh [place]
cd ~/.local/share/Steam/package || exit 1; M=steam_client_publicbeta_linuxarm64.manifest; V=/var/tmp/steam-vz
awk -F'"' '/"file"/{f=$4} /"sha2"/&&!/sha2vz/{s=$4} /"zipvz"/{z=$4} /^\s*}/{if(f!=""){print f, s, z}; f=""; s=""; z=""}' $M | sort -u > /tmp/need.txt
have=0; vz=0; miss=0
while read f s z; do
  if [ -e "$f" ]; then have=$((have+1))
  elif [ -n "$z" ] && [ -e "$V/$z" ]; then vz=$((vz+1)); [ "$1" = place ] && cp -n "$V/$z" "./$z"
  else miss=$((miss+1)); echo "缺: $f ${z:-无vz}"; fi
done < /tmp/need.txt
echo "清单条目=$(wc -l < /tmp/need.txt) 已就位=$have 可由推送包补=$vz 缺=$miss"
[ "$1" = place ] && { ls *.vz.* 2>/dev/null | wc -l; du -sh .; }
