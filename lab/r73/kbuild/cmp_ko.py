#!/usr/bin/env python3
"""usage: cmp_ko.py <initrd> <kernel tree>   compare every .ko in the initrd with the tree's build"""
import sys,zlib,os,subprocess,tempfile,hashlib
sys.path.insert(0,'/home/user/quest-build/rdlog/r73-acm-userspace'); import repack_initrd as R
OC='/var/tmp/quest-r73w-kbuild/clang/bin/llvm-objcopy'
K=sys.argv[2]; built={}
for d,_,fs in os.walk(K):
    for f in fs:
        if f.endswith('.ko'): built.setdefault(f,[]).append(os.path.join(d,f))
e,_=R.parse_cpio(zlib.decompressobj(31).decompress(open(sys.argv[1],'rb').read()))
same=strip=0; diff=[]; none=[]; multi=[]
def st(b):
    with tempfile.TemporaryDirectory() as t:
        open(t+'/a','wb').write(b); subprocess.run([OC,'--strip-debug',t+'/a',t+'/b'],check=True); return open(t+'/b','rb').read()
for x in e:
    if not x['name'].endswith('.ko'): continue
    n=x['name'].split('/')[-1]
    if n not in built: none.append(x['name']); continue
    if len(built[n])>1: multi.append(n)
    bs=[open(p,'rb').read() for p in built[n]]
    if x['data'] in bs: same+=1
    elif st(x['data']) in [st(b) for b in bs]: strip+=1
    else: diff.append((x['name'],len(x['data']),[len(b) for b in bs]))
print('identical',same,'identical after strip',strip,'different',len(diff),'not in tree',none,'dup names',multi); print(*diff,sep='\n')
