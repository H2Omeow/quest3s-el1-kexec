# usage: replace_initrd_entry.py <src initrd> <out initrd> <entry name>=<file> [...]
# Replaces file entries in a gzip+newc initrd (mode kept), keeps the bootconfig tail byte for byte.
import sys, gzip, zlib, hashlib, pathlib
sys.path.insert(0, '/home/user/quest-build/rdlog/r73-acm-userspace')
import repack_initrd as R
src, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
blob = src.read_bytes()
d = zlib.decompressobj(31); cpio = d.decompress(blob); tail = d.unused_data
assert d.eof and b"#BOOTCONFIG\n" in tail
entries, post = R.parse_cpio(cpio)
rep = {}
for a in sys.argv[3:]:
    name, f = a.split('=', 1)
    if not f:  # "name=" removes the entry
        n0 = len(entries); entries = [e for e in entries if e['name'] != name]; assert len(entries) == n0 - 1, name
        print('remove', name); continue
    rep[name] = (pathlib.Path(f).read_bytes(), None)
    print('replace', name, len(rep[name][0]), hashlib.sha256(rep[name][0]).hexdigest()[:16])
new = R.rebuild(entries, post, rep)
gz = gzip.compress(new, compresslevel=9, mtime=0)
outb = gz + tail
d2 = zlib.decompressobj(31); chk = d2.decompress(outb); assert d2.eof and d2.unused_data == tail and chk == new
e2, _ = R.parse_cpio(chk)
by = {e["name"]: e for e in e2}
for n, (data, _) in rep.items(): assert by[n]["data"] == data
out.write_bytes(outb); print('ok', len(outb), hashlib.sha256(outb).hexdigest()[:16])
