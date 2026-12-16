#!/usr/bin/env python3
"""Replace the R49 observer and run id in a gzip+newc initrd, preserving every
other entry, the newc padding, and the appended bootconfig blob byte for byte."""
import argparse, gzip, hashlib, json, pathlib, struct, sys, zlib

def sha(b): return hashlib.sha256(b).hexdigest()

def parse_cpio(cpio):
    entries = []
    off = 0
    while True:
        if off + 110 > len(cpio):
            raise ValueError(f"truncated newc header at {off}")
        h = cpio[off:off + 110]
        if h[:6] != b"070701":
            raise ValueError(f"unexpected newc magic {h[:6]!r} at {off}")
        f = [int(h[6 + i * 8:14 + i * 8], 16) for i in range(13)]
        mode, size, namesize = f[1], f[6], f[11]
        name_start = off + 110
        name_end = name_start + namesize
        if name_end > len(cpio) or namesize == 0:
            raise ValueError(f"bad name at {off}")
        name_bytes = cpio[name_start:name_end]
        if name_bytes[-1:] != b"\x00":
            raise ValueError(f"unterminated name at {off}")
        name = name_bytes[:-1].decode("utf-8", "surrogateescape")
        data_start = (name_end + 3) & ~3
        data_end = data_start + size
        entry_end = (data_end + 3) & ~3
        if entry_end > len(cpio):
            raise ValueError(f"truncated data for {name!r}")
        entries.append({"name": name, "mode": mode, "size": size,
                        "raw": cpio[off:entry_end], "header": h,
                        "name_bytes": name_bytes,
                        "name_pad": cpio[name_end:data_start],
                        "data": cpio[data_start:data_end],
                        "data_pad": cpio[data_end:entry_end]})
        if name == "TRAILER!!!":
            return entries, cpio[entry_end:]
        off = entry_end

def rebuild(entries, post, replacements):
    # replacements: name -> (bytes, mode or None)
    out = []
    seen = set()
    for e in entries:
        if e["name"] in replacements:
            data, mode = replacements[e["name"]]
            if e["name"] in seen:
                raise ValueError(f"duplicate replacement target {e['name']}")
            seen.add(e["name"])
            if mode is not None and mode != e["mode"]:
                raise ValueError(f"mode mismatch for {e['name']}")
            if mode is not None and mode != 0o100755 and e["name"] == "r49-init":
                raise ValueError("r49-init must stay executable")
            h = e["header"][:54] + f"{len(data):08x}".encode() + e["header"][62:]
            out.append(h + e["name_bytes"] + e["name_pad"] + data +
                       b"\x00" * ((4 - len(data) % 4) % 4))
        else:
            out.append(e["raw"])
        if e["name"] == "TRAILER!!!":
            out.append(post)
    missing = set(replacements) - seen
    if missing:
        raise ValueError(f"missing entries: {sorted(missing)}")
    return b"".join(out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", type=pathlib.Path, required=True)
    ap.add_argument("--init", type=pathlib.Path, required=True)
    ap.add_argument("--run-id", required=True)
    ap.add_argument("--out", type=pathlib.Path, required=True)
    ap.add_argument("--report", type=pathlib.Path, required=True)
    a = ap.parse_args()

    init = a.init.read_bytes()
    if init[:4] != b"\x7fELF" or init[18:20] != b"\xb7\x00":
        raise SystemExit("init is not an AArch64 ELF")
    if len(init) > 16 * 1024 * 1024:
        raise SystemExit("init is unreasonably large")
    if not a.run_id or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789-_" for c in a.run_id):
        raise SystemExit("invalid run id")

    raw = a.src.read_bytes()
    d = zlib.decompressobj(31)
    cpio = d.decompress(raw) + d.flush()
    tail = d.unused_data
    if not d.eof:
        raise SystemExit("gzip stream did not terminate")
    if not tail.startswith(b"androidboot."):
        raise SystemExit(f"unexpected bootconfig tail prefix: {tail[:32]!r}")
    if b"#BOOTCONFIG\n" not in tail:
        raise SystemExit("bootconfig footer missing")

    entries, post = parse_cpio(cpio)
    before = {e["name"]: e for e in entries if e["name"] != "TRAILER!!!"}
    if "r49-init" not in before or "r49-run-id" not in before:
        raise SystemExit("required entries missing")
    new_run = (a.run_id + "\n").encode()
    out_cpio = rebuild(entries, post, {
        "r49-init": (init, 0o100755),
        "r49-run-id": (new_run, 0o100444),
    })

    gz = gzip.compress(out_cpio, compresslevel=9, mtime=0)
    out = gz + tail
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(out)

    d2 = zlib.decompressobj(31)
    cpio2 = d2.decompress(out) + d2.flush()
    tail2 = d2.unused_data
    if not d2.eof or tail2 != tail:
        raise SystemExit("round-trip bootconfig tail mismatch")
    entries2, post2 = parse_cpio(cpio2)
    if post2 != post:
        raise SystemExit("post-trailer bytes changed")
    after = {e["name"]: e for e in entries2 if e["name"] != "TRAILER!!!"}
    if len(entries2) != len(entries):
        raise SystemExit("entry count changed")
    other_ok = True
    for name, e in before.items():
        if name in ("r49-init", "r49-run-id"):
            continue
        e2 = after[name]
        if e2["raw"] != e["raw"]:
            other_ok = False
            break
    if not other_ok:
        raise SystemExit("an unrelated entry changed")
    if after["r49-init"]["data"] != init or after["r49-init"]["mode"] != 0o100755:
        raise SystemExit("init entry mismatch")
    if after["r49-run-id"]["data"] != new_run or after["r49-run-id"]["mode"] != 0o100444:
        raise SystemExit("run id entry mismatch")

    report = {
        "source": {"path": str(a.src), "bytes": len(raw), "sha256": sha(raw)},
        "output": {"path": str(a.out), "bytes": len(out), "sha256": sha(out)},
        "cpio": {"source_bytes": len(cpio), "output_bytes": len(out_cpio),
                 "entries": len(entries2) - 1, "trailer": True},
        "bootconfig_tail": {"bytes": len(tail), "sha256": sha(tail),
                            "footer_present": b"#BOOTCONFIG\n" in tail},
        "init": {"bytes": len(init), "sha256": sha(init),
                 "mode": oct(after["r49-init"]["mode"])},
        "run_id": {"value": a.run_id, "entry_bytes": len(new_run)},
        "unchanged_entries": len(before) - 2,
        "verified": True,
    }
    a.report.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))

if __name__ == "__main__":
    main()
