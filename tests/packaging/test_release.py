import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'tools/release_agent.py'
TARGETS = ['x86_64-pc-windows-msvc', 'aarch64-apple-darwin', 'x86_64-apple-darwin',
           'x86_64-unknown-linux-musl', 'aarch64-unknown-linux-musl']

class ReleaseTests(unittest.TestCase):
    def run_tool(self, *args, success=True):
        result = subprocess.run([sys.executable, str(SCRIPT), *map(str,args)], capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result

    def test_archives_and_real_manifests(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name); binary = root/'program'; binary.write_bytes(b'actual binary fixture')
            dist = root/'dist'
            for target in TARGETS:
                self.run_tool('archive', '--binary', binary, '--target',target,'--version','0.1.0','--out',dist)
            windows = dist/'zftpc-0.1.0-x86_64-pc-windows-msvc.zip'
            with zipfile.ZipFile(windows) as z:
                self.assertEqual(z.read('zftpc.exe'), binary.read_bytes())
                self.assertIn('LICENSE',z.namelist())
            linux = dist/'zftpc-0.1.0-x86_64-unknown-linux-musl.tar.gz'
            with tarfile.open(linux) as archive:
                self.assertEqual(archive.getmember('zftpc').mode,0o755)
            for suffix in ('elf','bin'):
                (dist/f'zftpd-fast-ps5-v0.1.0.{suffix}').write_bytes(b'payload '+suffix.encode())
            packages=['zftpc.0.1.0.nupkg','zftpc_0.1.0_amd64.deb','zftpc_0.1.0_arm64.deb',
                      'zftpc-0.1.0-1.x86_64.rpm','zftpc-0.1.0-1.aarch64.rpm']
            for package in packages: (dist/package).write_bytes(b'package fixture')
            for package in packages:
                (dist/package).unlink()
                self.run_tool('metadata','--dist',dist,'--version','0.1.0','--repo','johnneerdael/zftpd-fast',success=False)
                (dist/package).write_bytes(b'package fixture')
            self.run_tool('metadata','--dist',dist,'--version','0.1.0','--repo','johnneerdael/zftpd-fast')
            manifest = json.loads((dist/'JohnNeerdael.zftpc.yaml').read_text())
            installer = manifest['Installers'][0]
            self.assertEqual(installer['InstallerSha256'],hashlib.sha256(windows.read_bytes()).hexdigest().upper())
            self.assertTrue(installer['InstallerUrl'].endswith('/zftpc-v0.1.0/'+windows.name))
            formula = (dist/'zftpc.rb').read_text()
            self.assertIn(hashlib.sha256(linux.read_bytes()).hexdigest(),formula)
            for line in (dist/'SHA256SUMS').read_text().splitlines():
                digest,filename = line.split('  ')
                self.assertEqual(digest,hashlib.sha256((dist/filename).read_bytes()).hexdigest())
            self.run_tool('metadata','--dist',dist,'--version','0.1.0','--repo','johnneerdael/zftpd-fast')
            self.assertNotIn('SHA256SUMS',(dist/'SHA256SUMS').read_text())

    def test_invalid_inputs_and_incomplete_release_fail(self):
        with tempfile.TemporaryDirectory() as name:
            root=Path(name); binary=root/'program'; binary.write_bytes(b'x')
            for version in ('../bad','1.2','1.2.3;exit','01.2.3'):
                self.run_tool('archive','--binary',binary,'--target',TARGETS[0],'--version',version,'--out',root/'dist',success=False)
            self.run_tool('metadata','--dist',root,'--version','0.1.0','--repo','owner/repo',success=False)
            self.run_tool('archive','--binary',root/'missing','--target',TARGETS[0],'--version','0.1.0','--out',root/'dist',success=False)
            self.run_tool('metadata','--dist',root,'--version','0.1.0','--repo','bad/repo/extra',success=False)

    def test_deb_contains_executable(self):
        import shutil
        if not shutil.which('dpkg-deb'): self.skipTest('dpkg-deb unavailable')
        with tempfile.TemporaryDirectory() as name:
            root=Path(name); binary=root/'program'; binary.write_bytes(b'executable bytes')
            self.run_tool('deb','--binary',binary,'--target',TARGETS[3],'--version','0.1.0','--out',root/'dist')
            package=root/'dist/zftpc_0.1.0_amd64.deb'
            subprocess.run(['dpkg-deb','--extract',str(package),str(root/'installed')],check=True)
            installed=root/'installed/usr/bin/zftpc'
            self.assertEqual(installed.read_bytes(),binary.read_bytes())
            self.assertEqual(installed.stat().st_mode & 0o777,0o755)

if __name__ == '__main__': unittest.main()
