#!/usr/bin/env python3
"""Build release archives and generate metadata from their actual bytes (stdlib)."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TARGETS = ('x86_64-pc-windows-msvc', 'aarch64-apple-darwin', 'x86_64-apple-darwin',
           'x86_64-unknown-linux-musl', 'aarch64-unknown-linux-musl')


def version(value):
    if not re.fullmatch(r'(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)', value):
        raise ValueError('release version must be stable MAJOR.MINOR.PATCH')
    return value


def sha(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(65536), b''): h.update(chunk)
    return h.hexdigest()


def archive_name(v, target):
    return f'zftpc-{v}-{target}.' + ('zip' if 'windows' in target else 'tar.gz')


def copy_binary(binary, destination):
    if not binary.is_file() or binary.stat().st_size == 0:
        raise ValueError('binary must be a nonempty regular file')
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binary, destination)
    destination.chmod(0o755)


def archive(args):
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        executable = 'zftpc.exe' if 'windows' in args.target else 'zftpc'
        copy_binary(args.binary, root/executable)
        shutil.copyfile(ROOT/'zftpc/LICENSE', root/'LICENSE')
        shutil.copyfile(ROOT/'zftpc/README.md', root/'README.md')
        output = args.out/archive_name(args.version,args.target)
        if 'windows' in args.target:
            with zipfile.ZipFile(output,'w',zipfile.ZIP_DEFLATED) as z:
                for path in sorted(root.iterdir()): z.write(path,path.name)
        else:
            with tarfile.open(output,'w:gz') as tar:
                for path in sorted(root.iterdir()): tar.add(path,arcname=path.name)


def chocolatey(args):
    root = args.out/'chocolatey'
    copy_binary(args.binary,root/'tools/zftpc.exe')
    shutil.copyfile(ROOT/'zftpc/LICENSE',root/'tools/LICENSE.txt')
    (root/'zftpc.nuspec').write_text(f'''<?xml version="1.0" encoding="utf-8"?>
<package xmlns="http://schemas.microsoft.com/packaging/2015/06/nuspec.xsd">
 <metadata><id>zftpc</id><version>{args.version}</version>
 <title>zftpc</title><authors>JohnNeerdael</authors><owners>JohnNeerdael</owners>
 <projectUrl>https://github.com/johnneerdael/zftpd-fast</projectUrl>
 <licenseUrl>https://github.com/johnneerdael/zftpd-fast/blob/main/zftpc/LICENSE</licenseUrl>
 <requireLicenseAcceptance>false</requireLicenseAcceptance>
 <description>Verified FTP and FTPMC client with JSON results, resume and MODE B batches.</description>
 <tags>ftp ftpmc cli agents portable</tags></metadata>
 <files><file src="tools\\**" target="tools" /></files>
</package>
''',encoding='utf-8')
    # Embedded portable packages are automatically shimmed by Chocolatey.
    (root/'tools/chocolateyinstall.ps1').write_text(
        "if (-not [Environment]::Is64BitOperatingSystem) { throw 'zftpc requires 64-bit Windows' }\n",encoding='utf-8')


def linux_package(args, rpm=False):
    if 'linux' not in args.target: raise ValueError('Linux package requires a Linux target')
    arm = args.target.startswith('aarch64')
    arch = ('aarch64' if arm else 'x86_64') if rpm else ('arm64' if arm else 'amd64')
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        if not rpm:
            copy_binary(args.binary,root/'usr/bin/zftpc')
            doc = root/'usr/share/doc/zftpc'; doc.mkdir(parents=True)
            shutil.copyfile(ROOT/'zftpc/LICENSE',doc/'copyright')
            control = root/'DEBIAN'; control.mkdir()
            (control/'control').write_text(f'''Package: zftpc
Version: {args.version}
Architecture: {arch}
Maintainer: JohnNeerdael <johninnl@proton.me>
Section: net
Priority: optional
Description: Verified FTP/FTPMC CLI for agents and scripts
 JSON results, SHA-256 verification, resume and persistent MODE B.
''')
            subprocess.run(['dpkg-deb','--build','--root-owner-group',str(root),str(args.out/f'zftpc_{args.version}_{arch}.deb')],check=True)
        else:
            for d in ('BUILD','BUILDROOT','RPMS','SOURCES','SPECS','SRPMS'): (root/d).mkdir()
            copy_binary(args.binary,root/'SOURCES/zftpc')
            shutil.copyfile(ROOT/'zftpc/LICENSE',root/'SOURCES/LICENSE')
            spec = root/'SPECS/zftpc.spec'
            spec.write_text(f'''Name: zftpc
Version: {args.version}
Release: 1
Summary: Verified FTP/FTPMC CLI for agents and scripts
License: MIT
URL: https://github.com/johnneerdael/zftpd-fast
Source0: zftpc
Source1: LICENSE
BuildArch: {arch}
AutoReqProv: no
%global debug_package %{{nil}}
%description
JSON results, SHA-256 verification, resume and persistent MODE B.
%install
install -Dm755 %{{SOURCE0}} %{{buildroot}}/usr/bin/zftpc
install -Dm644 %{{SOURCE1}} %{{buildroot}}/usr/share/licenses/zftpc/LICENSE
%files
/usr/bin/zftpc
%license /usr/share/licenses/zftpc/LICENSE
''')
            subprocess.run(['rpmbuild','--define',f'_topdir {root}','--define','__os_install_post %{nil}','--target',arch,'-bb',str(spec)],check=True)
            for package in (root/'RPMS').rglob('*.rpm'): shutil.copyfile(package,args.out/package.name)


def metadata(args):
    if not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+',args.repo): raise ValueError('repo must be owner/name')
    files = {target: args.dist/archive_name(args.version,target) for target in TARGETS}
    required = [*files.values(),
        *(args.dist/f'zftpd-fast-ps5-v{args.version}.{ext}' for ext in ('elf','bin')),
        args.dist/f'zftpc.{args.version}.nupkg',
        *(args.dist/f'zftpc_{args.version}_{arch}.deb' for arch in ('amd64','arm64')),
        *(args.dist/f'zftpc-{args.version}-1.{arch}.rpm' for arch in ('x86_64','aarch64'))]
    for path in required:
        if not path.is_file() or path.stat().st_size == 0: raise ValueError(f'missing release artifact: {path.name}')
    for target, path in files.items():
        executable = 'zftpc.exe' if 'windows' in target else 'zftpc'
        if 'windows' in target:
            with zipfile.ZipFile(path) as archive:
                if executable not in archive.namelist() or archive.getinfo(executable).file_size == 0:
                    raise ValueError(f'archive lacks executable: {path.name}')
        else:
            with tarfile.open(path) as archive:
                item = archive.getmember(executable)
                if not item.isfile() or item.size == 0 or item.mode & 0o111 == 0:
                    raise ValueError(f'archive lacks executable: {path.name}')
    base = f'https://github.com/{args.repo}/releases/download/zftpc-v{args.version}/'
    win = files[TARGETS[0]]
    manifest = dict(PackageIdentifier='JohnNeerdael.zftpc',PackageVersion=args.version,
        PackageLocale='en-US',Publisher='JohnNeerdael',PackageName='zftpc',License='MIT',
        ShortDescription='Verified FTP and FTPMC client for agents and scripts',
        PackageUrl=f'https://github.com/{args.repo}',InstallerType='zip',NestedInstallerType='portable',
        NestedInstallerFiles=[dict(RelativeFilePath='zftpc.exe',PortableCommandAlias='zftpc')],
        Installers=[dict(Architecture='x64',InstallerUrl=base+win.name,InstallerSha256=sha(win).upper())],
        ManifestType='singleton',ManifestVersion='1.9.0')
    (args.dist/'JohnNeerdael.zftpc.yaml').write_text(json.dumps(manifest,indent=2)+'\n')
    formula = f'''require "json"

class Zftpc < Formula
  desc "Verified FTP/FTPMC client with JSON results and persistent batches"
  homepage "https://github.com/{args.repo}"
  version "{args.version}"
  license "MIT"

'''
    for system,targets in (('macos',TARGETS[1:3]),('linux',(TARGETS[4],TARGETS[3]))):
        formula += f'  on_{system} do\n'
        for cpu,target in zip(('arm','intel'),targets):
            path = files[target]
            formula += f'    on_{cpu} do\n      url "{base}{path.name}"\n      sha256 "{sha(path)}"\n    end\n'
        formula += '  end\n\n'
    formula += '''  def install
    bin.install "zftpc"
  end

  test do
    assert_equal true, JSON.parse(shell_output("#{bin}/zftpc --help"))["ok"]
  end
end
'''
    (args.dist/'zftpc.rb').write_text(formula)
    notice = (ROOT/'include/ftp/ftp_sha256.h').read_text().split('*/',1)[0]+'*/\n'
    (args.dist/'NOTICE-SHA256.txt').write_text(notice)
    shutil.copyfile(ROOT/'LICENSE',args.dist/'LICENSE.server.txt')
    shutil.copyfile(ROOT/'zftpc/LICENSE',args.dist/'LICENSE.zftpc.txt')
    paths = sorted(p for p in args.dist.iterdir() if p.is_file() and p.name != 'SHA256SUMS')
    (args.dist/'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.name}\n' for p in paths))


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    commands=parser.add_subparsers(dest='operation',required=True)
    for command in ('archive','chocolatey','deb','rpm'):
        p=commands.add_parser(command)
        p.add_argument('--binary',type=Path,required=True)
        p.add_argument('--target',choices=TARGETS,required=True)
        p.add_argument('--version',required=True)
        p.add_argument('--out',type=Path,required=True)
    p=commands.add_parser('metadata')
    p.add_argument('--dist',type=Path,required=True)
    p.add_argument('--version',required=True)
    p.add_argument('--repo',required=True)
    args=parser.parse_args()
    try:
        version(args.version)
        if hasattr(args,'out'): args.out.mkdir(parents=True,exist_ok=True)
        if args.operation=='archive': archive(args)
        elif args.operation=='chocolatey': chocolatey(args)
        elif args.operation=='deb': linux_package(args)
        elif args.operation=='rpm': linux_package(args,rpm=True)
        else: metadata(args)
    except (ValueError,OSError,KeyError,tarfile.TarError,zipfile.BadZipFile,subprocess.CalledProcessError) as error:
        parser.exit(1,f'{error}\n')

if __name__=='__main__': main()
