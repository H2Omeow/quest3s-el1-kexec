#!/usr/bin/env python3
"""usage: putfile.py <local> <device path>   copy a small file to a running R73 over the serial shell"""
import base64,gzip,hashlib,subprocess,sys
src,dst=sys.argv[1:3]; d=open(src,'rb').read(); z=base64.b64encode(gzip.compress(d,9)).decode(); N=2400
def run(c,t=15): return subprocess.run(['./r73_term.py','-t',str(t),'-c',c],capture_output=True,timeout=t+20).stdout.decode(errors='ignore')
run(f'rm -f {dst}.b64')
for i in range(0,len(z),N):
    for _ in range(4):
        if f'K{i}K' in run(f'S=$(stat -c %s {dst}.b64 2>/dev/null || echo 0); [ $S = {i} ] && echo -n {z[i:i+N]} >> {dst}.b64; [ $(stat -c %s {dst}.b64) = {min(i+N,len(z))} ] && echo K$(({i}))K'): break
    else: sys.exit(f'failed at {i}')
o=run(f'base64 -d {dst}.b64 | gzip -dc > {dst}; rm -f {dst}.b64; md5sum {dst}')
print('ok' if hashlib.md5(d).hexdigest() in o else 'MD5 MISMATCH',len(d))
