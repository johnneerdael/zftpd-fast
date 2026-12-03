"""Black-box checks with a deliberately small independent FTP wire peer.
Run: python3 -m unittest discover -s tests -v (cargo build first).
ZFTPC_BINARY and ZFTPC_TEST_PORT optionally select another build/server.
"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
import unittest

BINARY = os.environ.get('ZFTPC_BINARY', str(Path(__file__).parents[1] / ('target/debug/zftpc.exe' if os.name == 'nt' else 'target/debug/zftpc')))

class Peer:
    def __init__(self, mc=True, bad_hash=False, block=True, feature_override=None, hash_reply=None):
        self.mc, self.bad_hash, self.block = mc, bad_hash, block
        self.feature_override = feature_override
        self.hash_reply = hash_reply
        self.files = {'source file': b'abcde0123456789' * 781 + b'!'}
        self.commands = []
        self.received_password = None
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen()
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()
        self.failure = None
    def close(self):
        self.listener.close()
        self.thread.join(3)
        if self.failure:
            raise self.failure
    def serve(self):
        try:
            conn, _ = self.listener.accept()
            conn.settimeout(4)
            with conn, conn.makefile('rb') as wire:
                def reply(s): conn.sendall((s+'\r\n').encode())
                reply('220 Independent test peer')
                n, stripe, blocked, offset = 1, 4, False, 0
                listeners, channels, rename = [], [], None
                for line in wire:
                    cmd, _, arg = line.decode().rstrip('\r\n').partition(' ')
                    self.commands.append((cmd, '<redacted>' if cmd == 'PASS' else arg))
                    if cmd == 'USER': reply('331 Password')
                    elif cmd == 'PASS': self.received_password=arg; reply('230 Logged in')
                    elif cmd == 'TYPE': reply('200 Binary')
                    elif cmd == 'FEAT':
                        reply('211-Features')
                        for feature in (self.feature_override if self.feature_override is not None else [' HASH SHA-256*', ' SIZE', ' REST STREAM'] + ([' MC 4'] if self.mc else [])): reply(feature)
                        reply('211 End')
                    elif cmd == 'OPTS' and arg.startswith('MC '):
                        p = arg.split(); n, stripe = min(int(p[1]),4), min(int(p[2]),4096)
                        reply(f'200 MC {n} {stripe}')
                    elif cmd == 'OPTS': reply('200 SHA-256 selected')
                    elif cmd == 'MODE':
                        blocked = arg == 'B' and self.block
                        reply('200 Mode selected' if arg == 'S' or blocked else '504 Unsupported')
                    elif cmd in ('MPSV','EPSV'):
                        for channel in channels: channel.close()
                        channels=[]; listeners=[]
                        for _ in range(n if cmd=='MPSV' else 1):
                            s=socket.socket(); s.bind(('127.0.0.1',0)); s.listen(); listeners.append(s)
                        ports=','.join(str(s.getsockname()[1]) for s in listeners)
                        reply(f'224 Multi-passive (|||{ports}|)' if cmd=='MPSV' else f'229 Extended passive (|||{ports}|)')
                    elif cmd == 'SIZE': reply(f'213 {len(self.files[arg])}' if arg in self.files else '550 Missing')
                    elif cmd in ('HASH','XSHA256'):
                        digest = '0'*64 if self.bad_hash else hashlib.sha256(self.files[arg]).hexdigest()
                        reply(self.hash_reply if self.hash_reply is not None else '213 SHA-256 0-'+str(len(self.files[arg]))+' '+digest+' '+arg)
                    elif cmd == 'REST': offset=int(arg); reply('350 Restart set')
                    elif cmd in ('STOR','RETR','LIST'):
                        if not channels:
                            channels=[s.accept()[0] for s in listeners]
                            for s in listeners: s.close()
                        for s in channels: s.settimeout(4)
                        reply('125 Ready')
                        if cmd == 'STOR':
                            parts=[]
                            for s in channels:
                                out=b''
                                while True:
                                    if blocked:
                                        head=self.exact(s,3); desc,length=struct.unpack('!BH',head)
                                        out+=self.exact(s,length)
                                        if desc & 64: break
                                    else:
                                        chunk=s.recv(65536)
                                        if not chunk: break
                                        out+=chunk
                                parts.append(out)
                            body=b''
                            for i in range(0,max(map(len,parts),default=0),stripe):
                                for part in parts: body+=part[i:i+stripe]
                            self.files[arg]=self.files.get(arg,b'')[:offset]+body
                        else:
                            body=self.files[arg][offset:] if cmd=='RETR' else b'-rw-r--r-- 1 owner group 3 Jan 1 00:00 source file\r\n'
                            parts=[bytearray() for _ in channels]
                            for i in range(0,len(body),stripe): parts[(i//stripe)%len(parts)].extend(body[i:i+stripe])
                            for s,part in zip(channels,parts):
                                if blocked:
                                    # Frame boundaries intentionally differ from stripe boundaries.
                                    for i in range(0,len(part),31):
                                        p=part[i:i+31]; s.sendall(struct.pack('!BH',0,len(p))+p)
                                    s.sendall(b'\x40\0\0')
                                else: s.sendall(part)
                        offset=0
                        if not blocked:
                            for s in channels: s.close()
                            channels=[]
                        reply('250 Complete' if blocked else '226 Complete')
                    elif cmd == 'RNFR': rename=arg; reply('350 Ready')
                    elif cmd == 'RNTO': self.files[arg]=self.files.pop(rename); reply('250 Renamed')
                    elif cmd == 'QUIT': reply('221 Bye'); break
                    else: reply('500 Unsupported')
                for s in channels: s.close()
                for s in listeners: s.close()
        except (BrokenPipeError, ConnectionResetError): pass
        except Exception as e: self.failure=e
    @staticmethod
    def exact(sock,n):
        out=b''
        while len(out)<n:
            p=sock.recv(n-len(out))
            if not p: raise EOFError('Truncated wire data')
            out+=p
        return out

class CliTests(unittest.TestCase):
    def invoke(self, peer, *args, expected=0, **env):
        result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(peer.port),'--stripe','127',*args],capture_output=True,text=True,timeout=12,env={**os.environ,**env})
        self.assertEqual(result.returncode,expected,result.stdout+result.stderr)
        output=json.loads(result.stdout)
        self.assertEqual(output['ok'],expected==0)
        return output
    def test_probe_negotiates_advertised_mc(self):
        peer=Peer()
        try:
            out=self.invoke(peer,'probe')
            self.assertEqual(out['connections'],4)
            self.assertEqual(out['stripe'],127)
            self.assertIn('MC 4',out['features'])
        finally: peer.close()
    def test_put_is_verified_before_activation(self):
        peer=Peer()
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'upload'; p.write_bytes(bytes(range(256))*37+b'end')
                out=self.invoke(peer,'--mode','block','put',str(p),'final file')
                self.assertEqual(peer.files['final file'],p.read_bytes())
                self.assertEqual(out['sha256'],hashlib.sha256(p.read_bytes()).hexdigest())
                self.assertTrue(any(c=='RNTO' for c,_ in peer.commands))
        finally: peer.close()
    def test_bad_hash_never_activates_destination(self):
        peer=Peer(bad_hash=True)
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'upload'; p.write_bytes(b'payload')
                self.invoke(peer,'put',str(p),'final',expected=5)
                self.assertNotIn('final',peer.files)
                self.assertFalse(any(c=='RNFR' for c,_ in peer.commands))
        finally: peer.close()
    def test_get_reassembles_block_stripes_and_commits(self):
        peer=Peer()
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'download file'
                self.invoke(peer,'--mode','block','get','source file',str(p))
                self.assertEqual(p.read_bytes(),peer.files['source file'])
        finally: peer.close()
    def test_resume_put_checks_prefix_and_uses_rest_stor(self):
        peer=Peer()
        try:
            body=peer.files['source file']; peer.files['final.zftpc-part']=body[:139]
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'upload'; p.write_bytes(body)
                self.invoke(peer,'put',str(p),'final','--resume')
                self.assertEqual(peer.files['final'],body)
                self.assertIn(('REST','139'),peer.commands)
                self.assertIn(('STOR','final.zftpc-part'),peer.commands)
        finally: peer.close()
    def test_resume_get_preserves_local_prefix(self):
        peer=Peer()
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'download'; Path(str(p)+'.zftpc-part').write_bytes(peer.files['source file'][:139])
                self.invoke(peer,'get','source file',str(p),'--resume')
                self.assertEqual(p.read_bytes(),peer.files['source file'])
                self.assertIn(('REST','139'),peer.commands)
        finally: peer.close()
    def test_require_mc_rejects_missing_feature(self):
        peer=Peer(mc=False)
        try: self.invoke(peer,'--require-mc','probe',expected=6)
        finally: peer.close()
    def test_plain_ftp_fallback_download(self):
        peer=Peer(mc=False)
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'download'
                self.invoke(peer,'get','source file',str(p))
                self.assertEqual(p.read_bytes(),peer.files['source file'])
                self.assertTrue(any(c=='EPSV' for c,_ in peer.commands))
        finally: peer.close()
    def test_password_comes_from_environment_and_never_appears_in_output(self):
        peer=Peer()
        try:
            secret='sensitive-test-password'
            result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(peer.port),'--user','tester','--password-env','ZFTPC_TEST_SECRET','probe'],capture_output=True,text=True,timeout=5,env={**os.environ,'ZFTPC_TEST_SECRET':secret})
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertEqual(peer.received_password,secret)
            self.assertNotIn(secret,result.stdout+result.stderr)
        finally:peer.close()
    def test_input_injection_is_rejected_before_connection(self):
        result=subprocess.run([BINARY,'--host','127.0.0.1','hash','file\r\nDELE other'],capture_output=True,text=True)
        self.assertEqual(result.returncode,2)
        self.assertFalse(json.loads(result.stdout)['ok'])

if __name__=='__main__': unittest.main()
