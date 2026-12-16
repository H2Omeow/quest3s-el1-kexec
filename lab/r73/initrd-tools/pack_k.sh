#!/bin/bash
# usage: pack_k.sh <base initrd tag> <new r73k tag> <kernel tree>
# take every kernel module from <tree>, rebuild the r73_* helper modules against it, drop r73_compat_config.ko
set -e
cd /home/user/r73-lab-claude-review/r73-work; B=$1; T=$2; K=$3; case $T in r73k*) ;; *) echo "tag must be r73k*"; exit 2;; esac
python3 - initrd.cpio.gz.$B $K kimg/$T.lst <<'P'
import sys,zlib,os
sys.path.insert(0,'/home/user/quest-build/rdlog/r73-acm-userspace'); import repack_initrd as R
own={'r73_btf.ko','r73_nosuspend.ko','r73_compat_config.ko'}; b={}
for d,_,fs in os.walk(sys.argv[2]):
    for f in fs:
        if f.endswith('.ko'): b.setdefault(f,[]).append(os.path.join(d,f))
e,_=R.parse_cpio(zlib.decompressobj(31).decompress(open(sys.argv[1],'rb').read())); o=[]
for x in e:
    n=x['name'].split('/')[-1]
    if not n.endswith('.ko') or n in own: continue
    assert len(b.get(n,[]))==1,(n,b.get(n)); o.append(x['name']+'='+b[n][0])
o+=['lib/modules/r73_btf.ko=kmod/r73_btf/r73_btf.ko','lib/modules/r73_nosuspend.ko=kmod/r73_nosuspend/r73_nosuspend.ko']
open(sys.argv[3],'w').write('\n'.join(o)+'\n'); print('modules',len(o))
P
sz=$(python3 -c "import struct,sys;print(struct.unpack('<Q',open('$K/arch/arm64/boot/Image','rb').read(24)[16:])[0])")
head -c $sz $K/arch/arm64/boot/Image > kimg/$T.Image; ls -l kimg/$T.Image | awk '{print "kernel",$5}'
python3 replace_initrd_entry.py initrd.cpio.gz.$B initrd.cpio.gz.$T $(cat kimg/$T.lst) lib/modules/r73_compat_config.ko= | grep -vE "^replace"
