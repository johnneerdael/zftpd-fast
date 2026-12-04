#!/usr/bin/env python3
"""Bounded-memory, SHA-256-verified FTP/FTPMC throughput benchmark.

Creates one unique remote directory, overwrites only its own payload.bin, then
removes it. Timings cover STOR/RETR through the final FTP completion reply;
setup and post-transfer SHA-256 checks are recorded separately.
"""
import argparse
import datetime
import ftplib
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import signal
import socket
import statistics
import struct
import tempfile
import time
import uuid

CONFIGS = {
    'ordinary-stream': (0, 'S'),
    'mc2-stream': (2, 'S'),
    'mc2-block': (2, 'B'),
    'mc4-stream': (4, 'S'),
    'mc4-block': (4, 'B'),
    'mc16-block': (16, 'B'),
}


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


class Channel:
    def __init__(self, stream, block):
        self.stream, self.block = stream, block
        self.left = 0
        self.frame_eof = self.eof = False

    def exact(self, count):
        out = bytearray()
        while len(out) < count:
            part = self.stream.recv(count - len(out))
            if not part:
                raise ValueError('truncated MODE B frame')
            out.extend(part)
        return out

    def write(self, data):
        if self.block:
            for start in range(0, len(data), 65535):
                part = data[start:start + 65535]
                self.stream.sendall(struct.pack('!BH', 0, len(part)))
                self.stream.sendall(part)
        else:
            self.stream.sendall(data)

    def finish(self):
        if self.block:
            self.stream.sendall(b'\x40\0\0')
        else:
            self.stream.shutdown(socket.SHUT_WR)

    def read(self, count):
        if not self.block:
            return self.stream.recv(count)
        while not self.left:
            if self.eof:
                return b''
            flags, length = struct.unpack('!BH', self.exact(3))
            if flags not in (0, 64):
                raise ValueError('unsupported MODE B descriptor')
            self.left, self.frame_eof = length, bool(flags & 64)
            if not length and self.frame_eof:
                self.eof = True
        data = self.stream.recv(min(count, self.left))
        if not data:
            raise ValueError('truncated MODE B payload')
        self.left -= len(data)
        if not self.left and self.frame_eof:
            self.eof = True
        return data

    def reset(self):
        self.left = 0
        self.frame_eof = self.eof = False


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host', required=True)
    p.add_argument('--port', type=int, default=2120)
    p.add_argument('--remote-parent', default='/data')
    p.add_argument('--bytes', type=int, default=500_000_000)
    p.add_argument('--repeat', type=int, default=3)
    p.add_argument('--stripe', type=int, default=65536)
    p.add_argument('--timeout', type=int, default=30)
    p.add_argument('--network-note', default='Not recorded')
    p.add_argument('--configs', nargs='+', choices=CONFIGS, default=list(CONFIGS))
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    if a.bytes < 1 or a.repeat < 1 or not 1 <= a.stripe <= 65536:
        p.error('bytes/repeat must be positive; stripe must be 1..65536')
    if any(c in a.remote_parent for c in '\r\n\0'):
        p.error('invalid remote path')
    remote = a.remote_parent.rstrip('/') + '/zftpd-fast-bench-' + uuid.uuid4().hex[:12]
    report = {
        'schema': 1, 'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'host': a.host, 'port': a.port, 'bytes': a.bytes, 'repetitions': a.repeat,
        'stripe_bytes': a.stripe, 'network_note': a.network_note,
        'client_os': platform.platform(), 'python': platform.python_version(),
        'driver': 'tools/benchmark_ftp.py', 'remote_directory': remote,
        'method': 'One random source file. Rotate configuration order each round. '
                  'Time command through final completion; data sockets connect beforehand. '
                  'SHA-256 checks excluded. Download immediately follows upload hash check; '
                  'caches are not cleared and console writes are not explicitly fsynced.',
        'status': 'running', 'results': [],
    }
    a.output.parent.mkdir(parents=True, exist_ok=True)

    def save():
        temporary = a.output.with_suffix('.json.tmp')
        temporary.write_text(json.dumps(report, indent=2) + '\n')
        temporary.replace(a.output)

    def announce(**fields):
        print(json.dumps(fields), flush=True)

    def connect():
        f = ftplib.FTP()
        f.connect(a.host, a.port, timeout=a.timeout)
        f.login()
        f.sendcmd('TYPE I')
        return f

    def channels(f, count, block):
        if count:
            reply = f.sendcmd('MPSV')
            match = re.search(r'\(\|\|\|([0-9,]+)\|\)', reply)
            if not reply.startswith('224 ') or not match:
                raise ValueError('invalid MPSV response')
            ports = [int(port) for port in match[1].split(',')]
            if len(ports) != count:
                raise ValueError('unexpected MC connection count')
        else:
            ports = [f.makepasv()[1]]
        result = []
        try:
            for port in ports:
                result.append(Channel(socket.create_connection((a.host, port), timeout=a.timeout), block))
            return result
        except BaseException:
            for c in result:
                c.stream.close()
            raise

    def benchmark(source, destination, expected, config, trial):
        count, mode = CONFIGS[config]
        f, peers = connect(), []
        try:
            f.cwd(remote)
            f.sendcmd('MODE ' + mode)
            if count:
                reply = f.sendcmd(f'OPTS MC {count} {a.stripe}')
                if reply.split()[1:] != ['MC', str(count), str(a.stripe)]:
                    raise ValueError('negotiated limits differ from requested benchmark')
            peers = channels(f, count, mode == 'B')
            timings = {}
            for direction in ('upload', 'download'):
                announce(config=config, trial=trial, phase=direction, bytes=a.bytes)
                done, index, last = 0, 0, time.perf_counter()
                started = last
                command = ('STOR' if direction == 'upload' else 'RETR') + ' payload.bin'
                reply = f.sendcmd(command)
                if not reply.startswith(('125', '150')):
                    raise ValueError(reply)
                path = source if direction == 'upload' else destination
                with path.open('rb' if direction == 'upload' else 'wb') as local:
                    while done < a.bytes:
                        count_bytes = min(a.stripe, a.bytes - done)
                        if direction == 'upload':
                            part = local.read(count_bytes)
                            if len(part) != count_bytes:
                                raise ValueError('local source changed or ended early')
                            peers[index].write(part)
                        else:
                            part = bytearray()
                            while len(part) < count_bytes:
                                chunk = peers[index].read(count_bytes - len(part))
                                if not chunk:
                                    raise ValueError('download ended early')
                                part.extend(chunk)
                            if local.write(part) != len(part):
                                raise OSError('short local write')
                        done += len(part)
                        index = (index + 1) % len(peers)
                        now = time.perf_counter()
                        if now - last >= 10:
                            announce(config=config, trial=trial, phase=direction,
                                     percent=round(done / a.bytes * 100, 1),
                                     MB_s=round(done / (now - started) / 1e6, 2))
                            last = now
                    if direction == 'upload':
                        if local.read(1):
                            raise ValueError('source grew during transfer')
                        for c in peers:
                            c.finish()
                    else:
                        local.flush()
                        for c in peers:
                            if c.read(1):
                                raise ValueError('unexpected payload after expected file length')
                completion = f.voidresp()
                expected_code = '250' if mode == 'B' else '226'
                if not completion.startswith(expected_code):
                    raise ValueError(completion)
                seconds = time.perf_counter() - started
                timings[direction + '_seconds'] = seconds
                timings[direction + '_MB_s'] = a.bytes / seconds / 1e6
                announce(config=config, trial=trial, phase=direction + '_complete',
                         seconds=round(seconds, 3), MB_s=round(a.bytes / seconds / 1e6, 3))
                verify_start = time.perf_counter()
                announce(config=config, trial=trial, phase=direction + '_verify')
                if direction == 'upload':
                    if f.size('payload.bin') != a.bytes:
                        raise ValueError('remote SIZE mismatch')
                    reply = f.sendcmd('HASH payload.bin').split()
                    if reply[:3] != ['213', 'SHA-256', f'0-{a.bytes-1}'] or reply[3] != expected:
                        raise ValueError('remote SHA-256 mismatch')
                elif destination.stat().st_size != a.bytes or digest(destination) != expected:
                    raise ValueError('download SHA-256 mismatch')
                timings[direction + '_verification_seconds'] = time.perf_counter() - verify_start
                if direction == 'upload':
                    if mode == 'S':
                        for c in peers:
                            c.stream.close()
                        peers = channels(f, count, False)
                    else:
                        for c in peers:
                            c.reset()
            result = {'config': config, 'trial': trial, 'connections': count or 1,
                      'mode': mode, 'bytes_per_direction': a.bytes, 'verified': True, **timings}
            report['results'].append(result)
            save()
            announce(result=result)
        finally:
            for c in peers:
                c.stream.close()
            f.close()

    def stop(signum, frame):
        raise KeyboardInterrupt('benchmark interrupted')
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    created = False
    try:
        with tempfile.TemporaryDirectory(prefix='zftpd-benchmark-', dir=a.output.parent) as temp:
            source, destination = Path(temp)/'source.bin', Path(temp)/'download.bin'
            h = hashlib.sha256()
            remaining = a.bytes
            announce(phase='generating_random_file', bytes=a.bytes)
            with source.open('wb') as f:
                while remaining:
                    data = os.urandom(min(1024*1024, remaining))
                    f.write(data); h.update(data); remaining -= len(data)
            expected = h.hexdigest()
            report['source_sha256'] = expected
            f = connect()
            try:
                report['welcome'] = f.getwelcome()
                report['features'] = f.sendcmd('FEAT')
                f.mkd(remote); created = True
            finally:
                f.close()
            save()
            for trial in range(1, a.repeat + 1):
                order = a.configs[(trial-1) % len(a.configs):] + a.configs[:(trial-1) % len(a.configs)]
                for config in order:
                    benchmark(source, destination, expected, config, trial)
        report['summary'] = {}
        for config in a.configs:
            rows = [r for r in report['results'] if r['config'] == config]
            report['summary'][config] = {'trials': len(rows)}
            for direction in ('upload', 'download'):
                rates = [r[direction+'_MB_s'] for r in rows]
                report['summary'][config][direction+'_MB_s'] = {
                    'median': statistics.median(rates), 'min': min(rates), 'max': max(rates)}
        report['status'] = 'complete'
    except BaseException as error:
        report['status'], report['error'] = 'failed', repr(error)
        raise
    finally:
        if created:
            f = None
            try:
                f = connect(); f.cwd(remote)
                for name in f.nlst():
                    if name not in ('.', '..'):
                        if name != 'payload.bin':
                            raise ValueError('unexpected file in benchmark directory; not deleting it')
                        f.delete(name)
                f.cwd('/'); f.rmd(remote)
                report['cleanup'] = {'remote_directory_removed': True}
                report['final_features'] = f.sendcmd('FEAT')
            except Exception as error:
                report['cleanup'] = {'remote_directory_removed': False, 'error': repr(error)}
                report['status'] = 'failed'
            finally:
                if f: f.close()
        report['ended_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        save()
        announce(status=report['status'], summary=report.get('summary'), cleanup=report.get('cleanup'))
    if report['status'] != 'complete':
        raise SystemExit(1)


if __name__ == '__main__':
    main()
