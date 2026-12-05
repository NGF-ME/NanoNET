#!/usr/bin/env python3
"""Stage a NanoNET release in packages/ from the built images.

    python3 tools/dist.py            (run `make` first)

Produces, for the version in VERSION:

    packages/NanoNET-<ver>/            device layout: copy onto the iPod's disk
        Library/NanoNet/nanonet.hbapp  the service
        Apps/BT PAN.nanoapp/           settings app (scan / pair / connect)
        Apps/Net Demo.nanoapp/         example client
        LICENSE, NOTICE, THIRD_PARTY_LICENSES.md, README.md
    packages/NanoNET-<ver>.zip         the same, zipped
    packages/sdk/                      nanonet.h + client/ for app developers
    packages/NanoNET-sdk-<ver>.zip     the SDK, zipped

App folders are made with NanoApps' own packager (tools/package_app.py), found
through $NANOAPPS (default: ./third_party/NanoApps or ../third_party/NanoApps).
"""
import os, shutil, sys, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent            # NanoNET/
NA = Path(os.environ.get('NANOAPPS') or next(
    (p for p in (HERE / 'third_party/NanoApps', HERE.parent / 'third_party/NanoApps') if p.exists()),
    HERE / 'third_party/NanoApps'))
SERVICE = HERE / 'service/build/nanonet.hbapp'
DOCS = ['LICENSE', 'NOTICE', 'THIRD_PARTY_LICENSES.md', 'README.md']
APPS = [HERE / 'apps/btpan', HERE / 'examples/netdemo']


def package(src):
    sys.path.insert(0, str(NA / 'tools'))
    from package_app import package_app
    link = NA / 'apps' / src.name          # the packager only looks in its apps/
    if link.is_symlink() and link.resolve() != src:
        link.unlink()
    if not link.exists():
        link.symlink_to(src)
    return Path(package_app(src.name, NA / 'build/packages' / (src.name + '.zip')))


def zipdir(archive, root, base):
    with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED) as z:
        for f in sorted(root.rglob('*')):
            if f.is_file():
                z.write(f, f.relative_to(base))


def main():
    ver = (HERE / 'VERSION').read_text().strip()
    missing = [str(p) for p in [SERVICE] + [a / 'build' / (a.name + '.hbapp') for a in APPS] if not p.exists()]
    if missing:
        sys.exit('build first (make): ' + ', '.join(missing))
    out = HERE / 'packages'
    stage = out / f'NanoNET-{ver}'
    if stage.exists():
        shutil.rmtree(stage)
    (stage / 'Library/NanoNet').mkdir(parents=True)
    shutil.copyfile(SERVICE, stage / 'Library/NanoNet/nanonet.hbapp')
    for app in APPS:
        with zipfile.ZipFile(package(app)) as z:
            for info in z.infolist():
                if info.is_dir():
                    continue
                dst = stage / 'Apps' / info.filename
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(z.read(info))
    for doc in DOCS:
        shutil.copyfile(HERE / doc, stage / doc)
    archive = out / f'NanoNET-{ver}.zip'
    zipdir(archive, stage, out)
    sdk = out / 'sdk'
    if sdk.exists():
        shutil.rmtree(sdk)
    (sdk / 'client').mkdir(parents=True)
    shutil.copyfile(HERE / 'include/nanonet.h', sdk / 'nanonet.h')
    for f in (HERE / 'client').iterdir():
        shutil.copyfile(f, sdk / 'client' / f.name)
    for doc in ['LICENSE', 'NOTICE', 'docs/API.md']:
        shutil.copyfile(HERE / doc, sdk / Path(doc).name)
    zipdir(out / f'NanoNET-sdk-{ver}.zip', sdk, out)
    for f in sorted(stage.rglob('*')):
        if f.is_file():
            print(f'{f.stat().st_size:>8}  {f.relative_to(out)}')
    print('zip:', archive, '+', out / f'NanoNET-sdk-{ver}.zip')


if __name__ == '__main__':
    main()
