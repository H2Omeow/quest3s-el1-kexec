#!/usr/bin/env python3
"""Rebuild the R73 kernel source tree (r72src baseline + r73-storage-v2.patch).

Layers, later wins, only non-empty regular files that are not build outputs:
  1. git HEAD of /home/user/quest-build/r72src   (symlinks, modes, tracked files)
  2. local /home/user/quest-build/r72src worktree leftovers
  3. external drive copy /media/.../quest-build/r72src (many files were 0-byte there)
Then .config from the drive copy, then the patch. Every hash recorded in the
original build's inputs.json (baseline_before / before) must match.
Writes only under OUT. Sources are read-only.
"""
import hashlib, json, os, shutil, subprocess, sys
from pathlib import Path

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else '/var/tmp/quest-r73w-kbuild/src')
LOCAL = Path('/home/user/quest-build/r72src')
DRIVE = Path('/media/user/android1/quest-build/r72src')
RD = Path('/media/user/android1/quest-build/rdlog')
INPUTS = json.load(open(RD / 'r73-kernel-build-20261128/inputs.json'))
PATCH = RD / 'r73-kernel-integration/r73-storage-v2.patch'

SKIP_DIRS = {'.git', '.thinlto-cache', '.tmp_versions'}
SKIP_SUFFIX = ('.o', '.ko', '.a', '.cmd', '.mod', '.mod.c', '.order', '.symvers', '.lto.o', '.d', '.su',
               '.dwo', '.tmp', '.lds', '.S.tmp', '.dtb', '.dtbo', '.gz', '.lz4')
SKIP_NAMES = {'vmlinux', 'vmlinux.o', 'System.map', 'Image', 'Image.gz', '.config', '.config.old',
              'modules.builtin', 'modules.builtin.modinfo', 'Module.symvers', '.version', '.vmlinux.cmd'}
SKIP_TOP = ('include/config/', 'include/generated/', 'arch/arm64/include/generated/', 'usr/include/')


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def is_output(rel):
    name = rel.rsplit('/', 1)[-1]
    if rel.startswith(SKIP_TOP) or name in SKIP_NAMES or name.endswith(SKIP_SUFFIX):
        return True
    if name.startswith('.') and name.endswith('.cmd'):
        return True
    return False


def overlay(src_root, tag, stats):
    n = same = new = 0
    for dirpath, dirnames, filenames in os.walk(src_root):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        rel_dir = os.path.relpath(dirpath, src_root)
        for fn in filenames:
            rel = fn if rel_dir == '.' else f'{rel_dir}/{fn}'
            sp = os.path.join(dirpath, fn)
            if os.path.islink(sp) or not os.path.isfile(sp) or is_output(rel):
                continue
            try:
                if os.path.getsize(sp) == 0:
                    continue
            except OSError:
                continue
            dp = OUT / rel
            if dp.is_file() and not dp.is_symlink():
                if dp.stat().st_size == os.path.getsize(sp) and sha(dp) == sha(sp):
                    same += 1
                    continue
                mode = dp.stat().st_mode & 0o777
            else:
                new += 1
                mode = 0o644
            dp.parent.mkdir(parents=True, exist_ok=True)
            if dp.is_symlink():
                dp.unlink()
            shutil.copyfile(sp, dp)
            os.chmod(dp, mode)
            n += 1
    stats[tag] = {'written': n, 'identical': same, 'new_files': new}
    print(tag, stats[tag], flush=True)


def check(table, label):
    bad = {}
    for rel, want in table.items():
        p = OUT / rel
        got = sha(p) if p.is_file() else None
        if want is None:
            if got is not None:
                bad[rel] = ('should_not_exist', got[:12])
        elif got != want:
            bad[rel] = (want[:12], got[:12] if got else None)
    print(label, 'mismatch' if bad else 'all match', len(table), bad, flush=True)
    return not bad


def main():
    if OUT.exists():
        sys.exit(f'{OUT} exists; refusing to overwrite')
    OUT.mkdir(parents=True)
    stats = {}
    git = subprocess.Popen(['git', '-C', str(LOCAL), 'archive', 'HEAD'], stdout=subprocess.PIPE)
    subprocess.run(['tar', '-x', '-C', str(OUT)], stdin=git.stdout, check=True)
    assert git.wait() == 0
    print('git HEAD extracted', flush=True)
    overlay(LOCAL, 'local', stats)
    overlay(DRIVE, 'drive', stats)
    shutil.copyfile(DRIVE / '.config', OUT / '.config')
    ok1 = check(INPUTS['baseline_before'], 'baseline_before')
    r = subprocess.run(['patch', '-p1', '--forward', '--batch', '-i', str(PATCH)], cwd=OUT,
                       capture_output=True, text=True)
    print('patch rc', r.returncode, r.stdout[-600:], r.stderr[-300:], flush=True)
    ok2 = check(INPUTS['before'], 'before(after patch)')
    json.dump({'stats': stats, 'baseline_ok': ok1, 'patched_ok': ok2, 'patch_rc': r.returncode},
              open(OUT.parent / 'reconstruct.json', 'w'), indent=1)
    sys.exit(0 if ok1 and ok2 and r.returncode == 0 else 2)


if __name__ == '__main__':
    main()
