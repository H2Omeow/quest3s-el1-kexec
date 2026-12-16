import sys, gzip, zlib, hashlib, pathlib
sys.path.insert(0, '/home/user/quest-build/rdlog/r73-acm-userspace')
import repack_initrd as R
src, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
drops = sys.argv[3].split(',')
blob = src.read_bytes()
d = zlib.decompressobj(31); cpio = d.decompress(blob); tail = d.unused_data
assert d.eof and b"#BOOTCONFIG\n" in tail
entries, post = R.parse_cpio(cpio)
by = {e["name"]: e for e in entries}
rep = {}
for n in ['lib/modules/modules.load', 'lib/modules/modules.load.recovery']:
    old = by[n]["data"] if "data" in by[n] else None
    if old is None:
        raw = by[n]["raw"]; hdr = by[n]["header"]; fs = int(hdr[54:62], 16)
        old = raw[len(raw) - fs - ((4 - fs % 4) % 4): len(raw) - ((4 - fs % 4) % 4)] if fs else b""
    lines = old.decode().split('\n')
    keep = [l for l in lines if l.strip() not in drops]
    print(n, 'removed', len(lines) - len(keep), [l for l in lines if l.strip() in drops])
    rep[n] = ('\n'.join(keep).encode(), None)
new = R.rebuild(entries, post, rep)
gz = gzip.compress(new, compresslevel=9, mtime=0)
outb = gz + tail
d2 = zlib.decompressobj(31); chk = d2.decompress(outb); assert d2.eof and d2.unused_data == tail and chk == new
out.write_bytes(outb)
print('ok', len(outb), hashlib.sha256(outb).hexdigest()[:16])
