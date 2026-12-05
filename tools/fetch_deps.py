#!/usr/bin/env python3
"""Fetch the third-party sources at the pinned commits and apply our patches.

    python3 tools/fetch_deps.py [DEPS.txt ...] [--dest DIR]

DEPS files list "name url commit [patch]" (default: NanoNET/deps.txt; NanoNCM
adds its own). Sources go to DIR, by default the third_party/ folder the build
already uses (NanoNET/third_party or ../third_party), else NanoNET/third_party.
Existing checkouts are left alone if they are at the pinned commit; otherwise
the script stops and says so (it never discards local changes).

Afterwards run NanoApps' setup once (`python3 third_party/NanoApps/start setup`):
it creates NanoApps' Python environment and fetches its pinned LVGL.
"""
import subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent      # NanoNET/


def git(*a, cwd=None, check=True):
    return subprocess.run(['git', *a], cwd=cwd, check=check, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout.strip()


def default_dest():
    for d in (HERE / 'third_party', HERE.parent / 'third_party'):
        if (d / 'NanoApps').exists():
            return d
    return HERE / 'third_party'


def read_deps(path):
    for line in Path(path).read_text().splitlines():
        line = line.split('#', 1)[0].split()
        if line:
            name, url, commit, *patch = line
            yield name, url, commit, (Path(path).resolve().parent / patch[0]) if patch else None


def main():
    args = sys.argv[1:]
    dest = None
    if '--dest' in args:
        i = args.index('--dest')
        dest = Path(args[i + 1]).resolve()
        del args[i:i + 2]
    files = args or [HERE / 'deps.txt']
    dest = dest or default_dest()
    dest.mkdir(parents=True, exist_ok=True)
    print('third_party:', dest)
    bad = False
    for f in files:
        for name, url, commit, patch in read_deps(f):
            d = dest / name
            if not d.exists():
                print(f'  {name}: cloning {url} @ {commit[:12]}')
                git('init', '-q', str(d))
                git('remote', 'add', 'origin', url, cwd=d)
                git('fetch', '-q', '--depth', '1', 'origin', commit, cwd=d)
                git('checkout', '-q', 'FETCH_HEAD', cwd=d)
            head = git('rev-parse', 'HEAD', cwd=d, check=False)
            if head != commit:
                print(f'  {name}: at {head[:12]}, expected {commit[:12]} (check it out yourself)')
                bad = True
                continue
            if patch:
                applied = subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)], cwd=d,
                                         capture_output=True).returncode == 0
                if applied:
                    print(f'  {name}: ok, {patch.name} applied')
                else:
                    r = subprocess.run(['git', 'apply', str(patch)], cwd=d, capture_output=True, text=True)
                    if r.returncode:
                        print(f'  {name}: cannot apply {patch.name}: {r.stderr.strip()}')
                        bad = True
                    else:
                        print(f'  {name}: applied {patch.name}')
            else:
                print(f'  {name}: ok')
    if not (dest / 'NanoApps/lvgl').exists():
        print(f'next: python3 {dest / "NanoApps/start"} setup   (NanoApps Python env + LVGL)')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
