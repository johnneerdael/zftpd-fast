#!/usr/bin/env python3
"""Full verified CLI workflow against a built local zftpd daemon; isolated files.
python3 tests/run_live.py /path/to/zftpd.elf [--client /path/to/zftpc]
"""
import argparse
import hashlib
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time
from test_cli import BINARY

parser=argparse.ArgumentParser()
parser.add_argument('server')
parser.add_argument('--client',default=BINARY)
a=parser.parse_args()
with tempfile.TemporaryDirectory(prefix='zftpc-live-') as d:
    root=Path(d)/'server';root.mkdir()
    local=Path(d)/'local';local.mkdir()
    with socket.socket() as reserve:
        reserve.bind(('127.0.0.1',0));port=reserve.getsockname()[1]
    with open(Path(d)/'daemon.log','w+') as log:
        proc=subprocess.Popen([str(Path(a.server).resolve()),'-p',str(port),'-d',str(root)],stdout=log,stderr=log)
        try:
            for _ in range(100):
                if proc.poll() is not None: raise RuntimeError('server exited')
                try:
                    with socket.create_connection(('127.0.0.1',port),timeout=.1):break
                except OSError:time.sleep(.05)
            common=[a.client,'--host','127.0.0.1','--port',str(port),'--require-mc','--timeout','5']
            count=0
            def invoke(*args,body=None):
                global count
                result=subprocess.run([*common,*args],input=body,text=True,capture_output=True,timeout=30)
                if result.returncode:raise AssertionError(result.stdout+result.stderr)
                records=[json.loads(line) for line in result.stdout.splitlines()]
                if not all(record['ok'] for record in records):raise AssertionError(records)
                count+=len(records)
                return records
            for mode in ('stream','block'):
                for size in (0,1,262144,262161,1048593):
                    content=bytes((i*37+11)%251 for i in range(size))
                    source=local/'source file';source.write_bytes(content)
                    destination=local/'download file'
                    invoke('--mode',mode,'put',str(source),'remote file')
                    assert (root/'remote file').read_bytes()==content
                    invoke('--mode',mode,'get','remote file',str(destination))
                    assert destination.read_bytes()==content
                prefix=139
                (root/'resume file.zftpc-part').write_bytes(content[:prefix])
                r=invoke('--mode',mode,'put',str(source),'resume file','--resume')[0]
                assert r['resumed_at']==prefix
                assert (root/'resume file').read_bytes()==content
                Path(str(destination)+'.zftpc-part').write_bytes(content[:prefix])
                r=invoke('--mode',mode,'get','resume file',str(destination),'--resume')[0]
                assert r['resumed_at']==prefix and destination.read_bytes()==content
            records=[{'operation':'put','local':str(source),'remote':'batch one'}, {'operation':'put','local':str(source),'remote':'batch two'}, {'operation':'get','remote':'batch one','local':str(local/'batch one')}, {'operation':'get','remote':'batch two','local':str(local/'batch two')}, {'operation':'stat','remote':'batch one'}, {'operation':'hash','remote':'batch one'}, {'operation':'rename','from':'batch one','to':'batch renamed'}, {'operation':'list','remote':'.'}]
            out=invoke('--mode','block','batch',body=''.join(json.dumps(r)+'\n' for r in records))
            assert (local/'batch one').read_bytes()==content and (local/'batch two').read_bytes()==content
            assert out[4]['bytes']==len(content)
            assert out[5]['sha256']==hashlib.sha256(content).hexdigest()
            assert (root/'batch renamed').read_bytes()==content
            assert 'entries' in out[7]
            print(f'PASS {count} live verified operations, stream + block, MC4, resume139, persistent batch, metadata and rename')
        finally:
            proc.terminate()
            try:proc.wait(timeout=3)
            except subprocess.TimeoutExpired:proc.kill();proc.wait()
