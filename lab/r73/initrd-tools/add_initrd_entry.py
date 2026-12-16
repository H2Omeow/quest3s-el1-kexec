# usage: add_initrd_entry.py <src initrd> <out initrd> <name>=<file>[:octal mode] ...
# Adds new regular files (uid/gid 0) before TRAILER in a gzip+newc initrd; keeps bootconfig tail.
import sys, gzip, zlib, hashlib, pathlib
sys.path.insert(0, '/home/user/quest-build/rdlog/r73-acm-userspace')
import repack_initrd as R
src, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
blob = src.read_bytes()
d = zlib.decompressobj(31); cpio = d.decompress(blob); tail = d.unused_data
assert d.eof and b"#BOOTCONFIG\n" in tail
entries, post = R.parse_cpio(cpio)
names = {e["name"] for e in entries}
ino = max(int(e["header"][6:14], 16) for e in entries) + 1
new = []
for a in sys.argv[3:]:
    name, spec = a.split('=', 1)
    f, _, m = spec.partition(':'); mode = 0o100000 | int(m or '444', 8)
    assert name not in names, name
    data = pathlib.Path(f).read_bytes()
    nb = name.encode() + b'\0'
    fields = [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0]
    h = b'070701' + b''.join(f'{x:08x}'.encode() for x in fields)
    ent = h + nb + b'\0' * ((4 - (len(h) + len(nb)) % 4) % 4) + data + b'\0' * ((4 - len(data) % 4) % 4)
    new.append(ent); ino += 1
    print('add', name, oct(mode), len(data), hashlib.sha256(data).hexdigest()[:16])
body = b''.join(e["raw"] for e in entries if e["name"] != "TRAILER!!!")
trailer = [e["raw"] for e in entries if e["name"] == "TRAILER!!!"][0]
newcpio = body + b''.join(new) + trailer + post
e2, p2 = R.parse_cpio(newcpio)
by = {e["name"]: e for e in e2}
for a in sys.argv[3:]:
    name, spec = a.split('=', 1)
    assert by[name]["data"] == pathlib.Path(spec.partition(':')[0]).read_bytes()
for e in entries: assert by[e["name"]]["data"] == e["data"] if "data" in e else True
gz = gzip.compress(newcpio, compresslevel=9, mtime=0)
outb = gz + tail
d2 = zlib.decompressobj(31); chk = d2.decompress(outb); assert d2.eof and d2.unused_data == tail and chk == newcpio
out.write_bytes(outb); print('ok', len(outb), hashlib.sha256(outb).hexdigest()[:16])
