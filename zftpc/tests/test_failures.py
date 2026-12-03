import json
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import unittest
from test_cli import Peer, BINARY
import test_cli

class FailureTests(unittest.TestCase):
    invoke=test_cli.CliTests.invoke
    def test_bad_resume_prefix_is_not_written_or_renamed(self):
        peer=Peer()
        peer.files['final.zftpc-part']=b'wrong prefix'
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'upload'; p.write_bytes(b'correct prefix plus content')
                self.invoke(peer,'put',str(p),'final','--resume',expected=5)
                self.assertEqual(peer.files['final.zftpc-part'],b'wrong prefix')
                self.assertFalse(any(c in ('STOR','RNFR') for c,_ in peer.commands))
        finally:peer.close()
    def test_bad_download_hash_preserves_destination(self):
        peer=Peer(bad_hash=True)
        try:
            with tempfile.TemporaryDirectory() as d:
                p=Path(d)/'download'; p.write_bytes(b'previous good file')
                self.invoke(peer,'get','source file',str(p),expected=5)
                self.assertEqual(p.read_bytes(),b'previous good file')
                self.assertTrue(Path(str(p)+'.zftpc-part').exists())
        finally:peer.close()
    def test_explicit_block_never_silently_uses_stream(self):
        peer=Peer(block=False)
        try:self.invoke(peer,'--mode','block','probe',expected=6)
        finally:peer.close()
    def test_auto_falls_back_when_block_unavailable(self):
        peer=Peer(block=False)
        try:
            out=self.invoke(peer,'probe')
            self.assertEqual(out['mode'],'stream')
        finally:peer.close()
    def test_malformed_advertised_mc_is_an_error(self):
        peer=Peer(feature_override=[' MC invalid'])
        try:self.invoke(peer,'probe',expected=4)
        finally:peer.close()
    def test_wrong_hash_algorithm_cannot_use_digest_like_filename(self):
        peer=Peer(hash_reply='213 SHA-1 0-5 '+('a'*40)+' '+('b'*64))
        try:self.invoke(peer,'hash','source file',expected=4)
        finally:peer.close()
    def test_missing_hash_cannot_use_digest_like_filename(self):
        peer=Peer(hash_reply='213 SHA-256 0-5 missing '+('b'*64))
        try:self.invoke(peer,'hash','source file',expected=4)
        finally:peer.close()
    def test_refused_mc_is_not_silently_fallback(self):
        # A standalone wire peer makes a FEAT promise, then refuses negotiation.
        with socket.socket() as listener:
            listener.bind(('127.0.0.1',0));listener.listen()
            def serve():
                conn,_=listener.accept()
                with conn,conn.makefile('rb') as wire:
                    conn.sendall(b'220 Welcome\r\n')
                    for raw in wire:
                        if raw.startswith(b'USER'):reply=b'230 Login\r\n'
                        elif raw.startswith(b'TYPE'):reply=b'200 Binary\r\n'
                        elif raw.startswith(b'FEAT'):reply=b'211-Features\r\n MC 4\r\n211 End\r\n'
                        elif raw.startswith(b'OPTS MC'):reply=b'504 Cannot enable\r\n'
                        elif raw.startswith(b'QUIT'):break
                        else:reply=b'500 Unexpected\r\n'
                        conn.sendall(reply)
            thread=threading.Thread(target=serve);thread.start()
            result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(listener.getsockname()[1]),'probe'],capture_output=True,text=True,timeout=4)
            thread.join(2)
            self.assertEqual(result.returncode,4,result.stdout+result.stderr)
    def test_status_timeout_is_bounded_and_machine_readable(self):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1',0));listener.listen()
            accepted=threading.Event()
            release=threading.Event()
            def serve():
                conn,_=listener.accept();accepted.set()
                with conn: release.wait(3)
            thread=threading.Thread(target=serve);thread.start()
            try:
                result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(listener.getsockname()[1]),'--timeout','1','probe'],capture_output=True,text=True,timeout=3)
                self.assertEqual(result.returncode,3,result.stdout+result.stderr)
                self.assertFalse(json.loads(result.stdout)['ok'])
            finally:release.set();thread.join()
