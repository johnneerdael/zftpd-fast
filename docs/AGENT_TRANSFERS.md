# Verified agent transfers

This fork adds raw-file SHA-256, FTPMC, and Mode B to zftpd. The companion
Rust CLI lives in [`../zftpc`](../zftpc/) and reports machine-readable JSON.
Ordinary FTP clients retain the single-stream path. No console installation is
performed by building either project.

## Build

Linux FTP-only server and tests:

```sh
make TARGET=linux ENABLE_ZHTTPD=0 WERROR=0 -j4 test
```

`WERROR=0` permits existing upstream warnings with newer host compilers.
New checksum and MC transport modules are also checked separately with warnings
as errors. The ordinary upstream build still enables its optional web service.

Lightweight PS5 payload, using an already installed payload SDK:

```sh
make TARGET=ps5 ENABLE_ZHTTPD=0 ENABLE_PS5_NET_FILTER=0 \
  PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk ARTIFACT_PREFIX=zftpd-fast -j4
```

This produces `build/ps5/release/zftpd-fast-ps5-v1.7.1.elf` and its stripped
`.bin`. The inherited version number identifies the upstream base; use the Git
commit and artifact SHA-256 to distinguish fork builds. This profile includes
FTP and excludes ZHTTP and the optional console network filter.

Build the client with `cargo build --release --manifest-path zftpc/Cargo.toml`.
See its README for commands, JSON fields, exit codes, credentials and resume.

## SHA-256

After login:

```text
OPTS HASH SHA-256
200 SHA-256
HASH /data/example.bin
213 SHA-256 0-2 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad /data/example.bin
XSHA256 /data/example.bin
250 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
```

The example file contains the three bytes `abc`. `FEAT` advertises
`HASH SHA-256*;` and `XSHA256`. `OPTS HASH` queries the selected algorithm;
other algorithms receive `504`. HASH uses the expired IETF FTP HASH draft
format, not a finalized RFC. The inclusive byte range is `0-(size-1)`;
empty files use `0-0`. Only whole-file hashing is implemented.

Each request reads the native on-disk bytes afresh, with a 64 KiB heap buffer.
There is no digest cache, file-size cutoff, SELF decryption, or virtual-file
transformation. REST, TYPE, and the selected data mode remain unchanged.
Read errors never produce a digest. A changed identity, size, mode, modification
time or change time produces `450`; missing or nonregular files produce `550`.
The server checks both the open descriptor and the current pathname after the
read. Disconnects and server termination cancel long checks.

These checks detect ordinary concurrent modification; they do not provide a
filesystem snapshot or promise persistence after power loss. For verified
uploads, stage the file, check size and digest, then rename it into place.

## FTPMC and Mode B

`FEAT` advertises `MC 16` and `MODE B`. Negotiate explicitly:

```text
OPTS MC 4 65536
200 MC 4 65536
MPSV
224 Entering Multi-Passive Mode (|||port1,port2,port3,port4|)
MODE B
200 ...
```

The actual reply contains decimal ports. Connect each port in order. The server
clamps connection count to 16 and stripe size to 65536 bytes and reports the
accepted values. Logical stripes alternate between sockets in order; every new
transfer starts on socket zero. `MPRT` provides IPv4 active mode with the control
peer as the only permitted destination. Passive connections are likewise bound
to the control peer. Standard PASV/EPSV/PORT select the ordinary transport again.

Mode S closes data sockets at transfer end and completes with `226`. Mode B
frames each socket separately using the RFC 959 three-byte header: descriptor,
big-endian 16-bit payload length, payload. Every socket receives an EOF block
(`40 00 00` in hex). Successful Mode B transfers complete with `250` and retain
the data connections. Failed transfers tear down the set. The stripe length is
independent of the maximum 65535-byte block payload.

RETR, STOR, APPE and data-channel listings share the adapter. Uploads expose
only the next contiguous logical bytes to disk, avoiding sparse writes from
later stripes. Truncated frames, unsupported descriptors and payload on a
channel after the aggregate end are transfer errors. MC and Mode B cannot be
combined with the optional XCRYPT transport. Timeouts and cancellation apply to
channel operations. Legacy sendfile acceleration remains available for ordinary
Mode S; MC and Mode B use the buffered path.

Mode B avoids reconnecting for each small file only when the client keeps the
same control and data sessions alive. More TCP connections do not imply a higher
throughput on an already saturated link. PS5 hardware measurements are needed.

## Sources and licensing

The fork retains zftpd's MIT license. The SHA-256 algorithm is adapted from
[Ugo Cirmignani's MIT uFTP](https://github.com/kingk85/uFTP) checkout
`8652904d736495a61755c54f1f8cb3a36c084e99`, `library/checksum.h`; its complete
copyright and permission notice is retained in `include/ftp/ftp_sha256.h`.

FTPMC was implemented independently from observable wire behavior and the
[RuiNelson curl client](https://github.com/RuiNelson/curl-streamextract),
reference revision `975059d672dfa50c53626467a7d3aff5fed446cb`.
No GPL ftpsrv server implementation was copied into this MIT daemon.
Mode B framing follows [RFC 959](https://www.rfc-editor.org/rfc/rfc959).
HASH reply syntax follows the
[IETF HASH draft](https://datatracker.ietf.org/doc/html/draft-bryan-ftpext-hash).

## Validation

The C tests include known SHA-256 vectors, padding/read boundaries, native SELF
bytes, path confinement, cancellation and injected I/O/mutation faults. MC tests
exercise real sockets, stripe boundaries, framing, reuse and failed transfers.
The Rust tests and independent existing-server checks are described in the
client README. Build and host-test results are not a console runtime benchmark.

Local validation on 3 December 2026:

- All 20 FTP-only C test binaries passed on Linux.
- The independent Python FTP peer passed MC4 Mode S/B upload/download checks
  for nine sizes per mode, including empty files and multiple stripe boundaries.
- The client passed 21 black-box Python tests, two Rust unit tests, formatting,
  and Clippy with warnings denied. The opt-in independent-server test was also
  run separately, against the existing StreamExtract host server in both modes.
- The complete client ran 32 verified live operations against this daemon,
  including nonaligned resumes, staging and persistent mixed-operation batches.
- Rust 1.74 passed the locked tests. Cross-target `cargo check` passed for
  `aarch64-apple-darwin` and `x86_64-pc-windows-gnu`; these are compile checks,
  not macOS or Windows runtime tests. The CI matrix adds native runtime checks.
- The FTP-only PS5 payload compiled with the existing payload SDK. This build
  has not been run on PS5 hardware; transfer speed and console behavior remain
  to be measured there.
