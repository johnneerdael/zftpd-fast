import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_cli import Peer, BINARY

class BatchTests(unittest.TestCase):
    def test_batch_reuses_block_set_and_resets_stripe_phase(self):
        peer=Peer()
        try:
            with tempfile.TemporaryDirectory() as d:
                first=Path(d)/'first'; first.write_bytes(b'12345')
                second=Path(d)/'second'; second.write_bytes(b'A'*391)
                lines=[{'operation':'put','local':str(first),'remote':'one'}, {'operation':'put','local':str(second),'remote':'two'}, {'operation':'get','remote':'one','local':str(Path(d)/'one')}, {'operation':'get','remote':'two','local':str(Path(d)/'two')}]
                result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(peer.port),'--mode','block','--stripe','127','batch'],input=''.join(json.dumps(x)+'\n' for x in lines),capture_output=True,text=True,timeout=15)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
                records=[json.loads(line) for line in result.stdout.splitlines()]
                self.assertEqual(len(records),4)
                self.assertTrue(all(x['ok'] for x in records))
                self.assertEqual((Path(d)/'one').read_bytes(),first.read_bytes())
                self.assertEqual((Path(d)/'two').read_bytes(),second.read_bytes())
                self.assertEqual(sum(cmd=='MPSV' for cmd,_ in peer.commands),1)
        finally:peer.close()

    def test_batch_failure_identifies_record_and_stops_before_later_writes(self):
        peer=Peer()
        try:
            request='{"operation":"probe"}\n{"operation":"rename","from":"missing"}\n{"operation":"rename","from":"source file","to":"changed"}\n'
            result=subprocess.run([BINARY,'--host','127.0.0.1','--port',str(peer.port),'batch'],input=request,capture_output=True,text=True,timeout=5)
            self.assertEqual(result.returncode,2,result.stdout+result.stderr)
            records=[json.loads(line) for line in result.stdout.splitlines()]
            self.assertEqual(len(records),2)
            self.assertEqual(records[0]['record'],1)
            self.assertEqual(records[1]['record'],2)
            self.assertFalse(records[1]['ok'])
            self.assertFalse(any(c=='RNFR' for c,_ in peer.commands))
        finally:peer.close()
