# zftpc

A small Rust FTP / FTPMC client for agents and scripts. Every normal invocation
writes one JSON result to stdout. `batch` writes one JSON result per input record.
Diagnostics go to stderr. Credentials are read from an environment variable.

Install prebuilt releases with [Homebrew, Chocolatey, WinGet or Linux packages](https://github.com/johnneerdael/zftpd-fast/blob/main/packaging/README.md).

## Build and test

Rust 1.74 or newer; Linux, macOS and Windows. No native libraries are required.

```sh
cargo build --release --locked
cargo test --locked
cargo build --locked
python3 -m unittest discover -s tests -v
```

The executable is `target/release/zftpc` (`zftpc.exe` on Windows). The test suite
uses local TCP peers, temporary directories and bounded subprocess timeouts.
The project is MIT licensed; dependency licenses are recorded in Cargo metadata.

## Commands

```sh
zftpc --host 192.0.2.10 probe
zftpc --host 192.0.2.10 --require-mc --mode block put game.elf 'incoming/game.elf'
zftpc --host 192.0.2.10 get 'incoming/game.elf' game.elf
zftpc --host 192.0.2.10 hash 'incoming/game.elf'
zftpc --host 192.0.2.10 stat 'incoming/game.elf'
zftpc --host 192.0.2.10 list incoming
zftpc --host 192.0.2.10 rename incoming/game.elf incoming/ready.elf
```

Options can appear before or after the operation. Use `--` before operands that
begin with `-`. Paths are passed verbatim, including spaces; CR, LF and NUL are
rejected before commands are sent. Remote paths follow the server's FTP working
directory and confinement rules. IPv4, IPv6 and DNS hostnames are supported.

| Option | Default | Meaning |
| --- | --- | --- |
| `--host HOST` | required | Server address; IPv6 uses the bare `::1` form |
| `--port PORT` | `2121` | Control port |
| `--user USER` | `anonymous` | Login name |
| `--password-env NAME` | `ZFTPC_PASSWORD` | Environment variable containing password |
| `--connections N` | `4` | Requested MC data connections, 1–64 |
| `--stripe BYTES` | `65536` | Requested stripe size, 1–1048576 |
| `--mode auto\|stream\|block` | `auto` | `auto` requests MODE B and accepts an explicit unsupported reply |
| `--require-mc` | off | Fail if MC is absent from FEAT |
| `--timeout SECONDS` | `30` | Each socket connect/read/write timeout, 1–86400 |
| `--resume` | off | Resume `put` or `get` from its temporary file |

Anonymous login uses `zftpc@` when the password environment variable is absent.
Other users use an empty password when it is absent. Password values never
appear in JSON, logs or command-line arguments. Only plain FTP is implemented.

## Verified file transfers

`put LOCAL REMOTE` uploads to `REMOTE.zftpc-part`, checks its `SIZE` and whole-file
SHA-256, then activates it using `RNFR` / `RNTO` in the same directory. A failed
size or hash check leaves the temporary file and never renames the destination.
The server must support whole-file `HASH` with `OPTS HASH SHA-256`, or `XSHA256`.
Replies are parsed by algorithm and digest position; a digest-like filename
cannot substitute for a digest.

`get REMOTE LOCAL` reads the remote size and SHA-256, downloads to
`LOCAL.zftpc-part`, checks the received size and locally calculated SHA-256,
syncs the temporary file, and renames it to `LOCAL`. Verification failures leave
an existing destination untouched. Renaming follows the destination filesystem's
usual atomicity and replacement rules; FTP does not promise server-side fsync.

`--resume` uploads use the existing remote temporary file's size as the offset.
The client first verifies its complete existing prefix against the local source,
then sends numeric `REST` followed by `STOR`. Resumed downloads retain the local
temporary prefix and use `REST` followed by `RETR`; the final full-file hash must
match before activation. Files longer than their source are rejected. The stable
temporary suffix makes interrupted transfers resumable; avoid concurrent writes
to the same destination. Rename success verifies transfer activation, without
executing or deploying the file.

All file data and hashing stream through bounded buffers. Transfers use one
stripe buffer, at most 1 MiB, plus socket/standard-library buffers. Listings are
limited to 4 MiB and status lines to 8192 bytes / 256 lines. A socket timeout is
an inactivity bound for that socket, not an overall wall-clock transfer deadline.

## Persistent MODE B batches

Separate CLI processes open separate FTP sessions. To reuse a MODE B connection
set across files, send JSONL to one `batch` process:

```sh
zftpc --host 192.0.2.10 --require-mc --mode block batch < transfers.jsonl
```

`transfers.jsonl`:

```jsonl
{"operation":"probe"}
{"operation":"put","local":"first.bin","remote":"incoming/first.bin"}
{"operation":"put","local":"second.bin","remote":"incoming/second.bin","resume":true}
{"operation":"get","remote":"incoming/first.bin","local":"copy.bin"}
{"operation":"hash","remote":"incoming/first.bin"}
{"operation":"stat","remote":"incoming/first.bin"}
{"operation":"list","remote":"incoming"}
{"operation":"rename","from":"incoming/first.bin","to":"incoming/renamed.bin"}
```

Each record is bounded to 64 KiB. Records run in order and stop on the first
error; later operations are never attempted. Results include a one-based
`record` number, including failures within a record. Connection or input-stream
failures before a record can be identified use `record: null`. Valid outputs
already emitted before a failure remain valid. `list` returns raw FTP LIST
lines in `entries`, with `format: "ftp-list"`, because server listing formats vary.

## JSON and exit status

A successful put/get includes `ok`, `operation`, `path`, `bytes`, `transferred`,
`resumed_at`, `sha256` and `verified`. Probe reports `features`, negotiated
`connections`, `stripe`, `mode` and `mc`. Stat reports `bytes`; hash reports
`algorithm` and `sha256`.

```json
{"ok":true,"operation":"put","path":"incoming/file.bin","bytes":100,"transferred":100,"resumed_at":0,"sha256":"...","verified":true}
```

Errors have `ok: false`, `operation`, `error` and numeric `code`. Do not parse
human diagnostic wording. Exit statuses are stable:

| Status | Meaning |
| --- | --- |
| 0 | All requested operations succeeded |
| 2 | Invalid input or batch record |
| 3 | Network, timeout or local filesystem I/O failure |
| 4 | Malformed FTP response or rejected FTP command |
| 5 | Size, digest or resume-prefix verification failure |
| 6 | Required MC, block mode or SHA-256 support unavailable |

## Protocol interoperability

FTPMC uses `FEAT` → `OPTS MC N S` → `MPSV`. Each transfer's stripe phase starts
at zero; stripe `i` travels over data socket `i mod N`. Negotiated limits may
be lower than requested. An absent MC advertisement permits ordinary passive
FTP; advertised MC that is malformed or refused fails explicitly. Ordinary FTP
uses EPSV, with IPv4 PASV fallback. Data sockets always use the control peer's
address, ignoring PASV's advertised address.

MODE B uses the RFC 959 descriptor plus big-endian 16-bit payload length.
Each MC socket receives/sends its own EOF, including empty sockets. Frame
boundaries may cross stripe boundaries. Successful final `250` replies keep the
set open for subsequent batch transfers. Stream mode and final `226` close it.
MC block mode accepts only descriptor zero or EOF; ordinary block mode handles
restart metadata. Truncated or unexpectedly remaining striped data fails.

Compatibility was independently checked against Rui Nelson's separately built
[ftpsrv-streamextract](https://github.com/RuiNelson/ftpsrv-streamextract) server,
using stream and persistent block mode, empty/partial/full stripes, a 1 MiB file,
and nonaligned REST offsets. No server implementation source is included here.
That older server lacks SHA-256 commands, so its independent check exercises the
transport directly. Full verified CLI workflows also run against zftpd.

```sh
python3 tests/run_independent.py /path/to/ftpsrv-posix.elf
python3 tests/run_live.py /path/to/zftpd.elf
```

The published [FTPMC draft repository](https://github.com/RuiNelson/FTPMC) was
unavailable when this client was written. Public protocol documentation and the
[curl-streamextract](https://github.com/RuiNelson/curl-streamextract) client
(commit `975059d672dfa50c53626467a7d3aff5fed446cb`, curl license) were consulted
for wire compatibility. This project contains an original implementation.
