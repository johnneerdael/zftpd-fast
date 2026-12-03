#!/usr/bin/env python3
"""Black-box FTP regression, using stdlib peers rather than the Rust client."""
import argparse
import concurrent.futures
import ftplib
import hashlib
import pathlib
import socket
import struct
import subprocess
import tempfile
import time


def exact(sock, length):
    chunks = bytearray()
    while len(chunks) < length:
        data = sock.recv(length - len(chunks))
        if not data:
            raise AssertionError('truncated block')
        chunks.extend(data)
    return bytes(chunks)


def receive(sock, block):
    chunks = bytearray()
    while True:
        if block:
            flags, length = struct.unpack('!BH', exact(sock, 3))
            assert flags in (0, 64), flags
            chunks.extend(exact(sock, length))
            if flags & 64:
                return bytes(chunks)
        else:
            data = sock.recv(65536)
            if not data:
                return bytes(chunks)
            chunks.extend(data)


def send(sock, data, block):
    if block:
        for start in range(0, len(data), 65535):
            chunk = data[start:start + 65535]
            sock.sendall(struct.pack('!BH', 0, len(chunk)) + chunk)
        sock.sendall(b'\x40\0\0')
    else:
        sock.sendall(data)
        sock.shutdown(socket.SHUT_WR)


def channels(ftp):
    reply = ftp.sendcmd('MPSV')
    assert reply.startswith('224 '), reply
    ports = reply.split('(|||', 1)[1].split('|)', 1)[0].split(',')
    return [socket.create_connection(('127.0.0.1', int(port)), timeout=5)
            for port in ports]


def striped(data, count, stripe):
    out = [bytearray() for _ in range(count)]
    for number, start in enumerate(range(0, len(data), stripe)):
        out[number % count].extend(data[start:start + stripe])
    return [bytes(part) for part in out]


def check_hash(ftp, path, data):
    digest = hashlib.sha256(data).hexdigest()
    reply = ftp.sendcmd('HASH ' + path)
    assert reply.split()[1:4] == ['SHA-256', f'0-{max(0, len(data)-1)}', digest], reply
    assert ftp.sendcmd('XSHA256 ' + path) == '250 ' + digest


def exercise(port, root):
    ftp = ftplib.FTP()
    ftp.connect('127.0.0.1', port, timeout=5)
    try:
        ftp.sendcmd('HASH ordinary.bin')
        raise AssertionError('hash accepted before login')
    except ftplib.error_perm as error:
        assert str(error).startswith('530'), error
    ftp.login()
    feat = ftp.sendcmd('FEAT')
    for feature in ('HASH SHA-256*;', 'XSHA256', 'MC 16', 'MODE B'):
        assert feature in feat, feat
    assert ftp.sendcmd('OPTS HASH') == '200 SHA-256'
    data = b'\x4f\x15\x3d\x1dSELF raw bytes\x00\xff'
    with tempfile.TemporaryFile() as fixture:
        fixture.write(data)
        fixture.seek(0)
        ftp.storbinary('STOR ordinary.bin', fixture)
    check_hash(ftp, 'ordinary.bin', data)
    assert (root / 'ordinary.bin').read_bytes() == data
    pool = concurrent.futures.ThreadPoolExecutor(max_workers=4)
    try:
        for block in (False, True):
            ftp.sendcmd('MODE ' + ('B' if block else 'S'))
            ftp.sendcmd('OPTS MC 4 17')
            peers = None
            try:
                for length in (0, 1, 16, 17, 18, 68, 69, 65536, 131073):
                    if peers is None:
                        peers = channels(ftp)
                    data = bytes((n * 71 + 13) % 256 for n in range(length))
                    assert ftp.sendcmd('STOR mc.bin').startswith(('125', '150'))
                    jobs = [pool.submit(send, peer, part, block)
                            for peer, part in zip(peers, striped(data, 4, 17))]
                    for job in jobs:
                        job.result(timeout=10)
                    assert ftp.voidresp().startswith('250' if block else '226')
                    assert (root / 'mc.bin').read_bytes() == data
                    check_hash(ftp, 'mc.bin', data)
                    if not block:
                        for peer in peers:
                            peer.close()
                        peers = channels(ftp)
                    assert ftp.sendcmd('RETR mc.bin').startswith(('125', '150'))
                    jobs = [pool.submit(receive, peer, block) for peer in peers]
                    parts = [job.result(timeout=10) for job in jobs]
                    assert parts == striped(data, 4, 17)
                    assert ftp.voidresp().startswith('250' if block else '226')
                    if not block:
                        for peer in peers:
                            peer.close()
                        peers = None
                print(f'MC4 MODE {"B" if block else "S"}: 9 verified upload/download sizes', flush=True)
            finally:
                if peers:
                    for peer in peers:
                        peer.close()
        ftp.sendcmd('MODE S')
        ftp.quit()
    finally:
        pool.shutdown(wait=True, cancel_futures=True)
        ftp.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('server', type=pathlib.Path)
    args = parser.parse_args()
    server = args.server.resolve()
    with tempfile.TemporaryDirectory(prefix='zftpd-live-') as name:
        root = pathlib.Path(name)
        with socket.socket() as reservation:
            reservation.bind(('127.0.0.1', 0))
            port = reservation.getsockname()[1]
        with tempfile.TemporaryFile() as log:
            process = subprocess.Popen([str(server), '-p', str(port), '-d', name],
                                       stdout=log, stderr=subprocess.STDOUT)
            try:
                for _ in range(100):
                    if process.poll() is not None:
                        log.seek(0)
                        raise AssertionError(log.read().decode(errors='replace'))
                    try:
                        with socket.create_connection(('127.0.0.1', port), timeout=.1):
                            break
                    except OSError:
                        time.sleep(.05)
                else:
                    raise AssertionError('server did not start')
                exercise(port, root)
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    print('live agent protocol tests: PASS')


if __name__ == '__main__':
    main()
