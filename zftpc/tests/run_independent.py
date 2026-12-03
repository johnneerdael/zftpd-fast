#!/usr/bin/env python3
"""Run the Rust transport against Rui Nelson's separately built FTPMC server.
Nothing is copied from that implementation. The server must already be built:
python3 tests/run_independent.py /path/to/ftpsrv-posix.elf
"""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

server = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(prefix='zftpc-independent-') as d:
    with socket.socket() as reserve:
        reserve.bind(('127.0.0.1', 0))
        port = reserve.getsockname()[1]
    with open(Path(d)/'server.log','w+') as log:
        proc = subprocess.Popen([server,'-p',str(port)],cwd=d,stdout=log,stderr=log)
        try:
            for _ in range(100):
                if proc.poll() is not None: raise RuntimeError('independent server exited')
                try:
                    with socket.create_connection(('127.0.0.1',port),timeout=.1): break
                except OSError: time.sleep(.05)
            env = {**os.environ,'ZFTPC_TEST_SERVER':f'127.0.0.1:{port}','ZFTPC_TEST_REMOTE':str(Path(d)/'wire fixture')}
            result = subprocess.run(['cargo','test','legacy_transport','--','--ignored','--nocapture'],cwd=Path(__file__).parents[1],env=env,timeout=120)
            sys.exit(result.returncode)
        finally:
            proc.terminate()
            try: proc.wait(timeout=3)
            except subprocess.TimeoutExpired: proc.kill();proc.wait()
