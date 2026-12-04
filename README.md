# zftpd-fast

Agent-oriented fork of [seregonwar/zftpd](https://github.com/seregonwar/zftpd),
maintained at [johnneerdael/zftpd-fast](https://github.com/johnneerdael/zftpd-fast).
Adds raw-file SHA-256 verification, FTPMC striped transfers, RFC 959 Mode B,
and the cross-platform Rust [`zftpc`](zftpc/) client.
See [installation and releases](packaging/README.md) for Homebrew, WinGet,
Chocolatey, Linux packages and the PS5 payload release action.
See [agent transfers](docs/AGENT_TRANSFERS.md) for builds, protocol details,
verification guarantees and test coverage. The performance section distinguishes
measured PS5 results from inherited upstream reference figures.

<div align="center">

<img src="assets/zftpd-logo.png" alt="zftpd" width="75%" />

<br/><br/>

**A zero-copy FTP daemon built for speed, correctness, and portability.**  
Runs on POSIX systems and as a console payload, with a Rust client for agents.

<br/>

[![C11](https://img.shields.io/badge/C-11-informational?style=flat-square&logo=c&logoColor=white)](https://en.cppreference.com/w/c/11)
[![MIT](https://img.shields.io/badge/license-MIT-informational?style=flat-square)](LICENSE)
[![Downloads](https://img.shields.io/github/downloads/johnneerdael/zftpd-fast/total?style=flat-square&color=brightgreen)](https://github.com/johnneerdael/zftpd-fast/releases)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows%20%7C%20PS4%20%7C%20PS5-blueviolet?style=flat-square)](#build)

<br/>

[Overview](#overview) · [Performance](#-performance) · [Features](#-features) · [Best Setup](#-best-setup) · [Build](#-build) · [Running](#-running) · [Configuration](#-configuration) · [ZHTTP](#-zhttp)

<br/>

</div>

---

## Repository architecture

The C code is split into responsibility-based modules (`ftp`, `http`, `transfer`,
`archive`, `runtime`, `platform`, and `app`) rather than a flat `src/`/`include/`
namespace. Generated assets live under `build/`, not in the source tree. See
[`docs/architecture.md`](docs/architecture.md) for the dependency rules and layout,
and [`CHANGELOG.md`](CHANGELOG.md) for the release history.

## Overview

`zftpd` is a high-performance FTP server written in C11. It was designed around a single idea: **the data path should be as fast as the hardware allows**, with no unnecessary work anywhere between file and socket.

The ordinary stream path uses `sendfile` where supported. Console filesystems, FTPMC and Mode B use buffered I/O where required. The implementation handles short writes and TCP backpressure; measured throughput depends on the transport, client, network and filesystem.

The server also targets PS4 and PS5 as console payloads, with on-screen notifications and an optional browser-based file explorer. This fork retains the upstream platform layer and adds verified agent transfers.

```
Philosophy
  ├── Keep the data path fast          →  sendfile fast path, zero-copy where available
  ├── Handle TCP correctly             →  partial sends, EINTR, backpressure-aware buffers
  ├── Stay portable                    →  C11, POSIX, standard toolchain
  ├── Be predictable under load        →  bounded buffers independent of file size
  └── Extras are opt-in               →  encryption, rate limiting, web UI — all compile-time
```

---

## ⚡ Performance

### Measured PS5 Ethernet throughput — 500 MB baseline

Measured on **4 December 2026**, using **500,000,000-byte random files**, three
verified upload/download trials per row. Values are **median MB/s**, with the
observed minimum–maximum in parentheses; 1 MB = 1,000,000 bytes.

| Transport | Data connections | Upload MB/s | Download MB/s |
|---|---:|---:|---:|
| Ordinary FTP, stream | 1 | **86.8** (86.5–90.3) | **115.6** (99.5–116.1) |
| FTPMC, stream | 2 | **15.3** (14.7–15.4) | **58.4** (52.2–66.8) |
| FTPMC, Mode B | 2 | **12.4** (12.2–12.6) | **65.2** (59.6–69.9) |
| FTPMC, stream | 4 | **18.1** (18.1–18.2) | **34.6** (32.1–40.5) |
| FTPMC, Mode B | 4 | **14.8** (14.7–14.8) | **36.6** (36.5–39.5) |
| FTPMC, Mode B | 16 | **14.7** (14.7–14.7) | **31.9** (31.9–34.9) |

All **18 uploads and 18 downloads** matched SHA-256, covering **18 GB** of
verified application payload. The separate remote SHA-256 checks took a median
**8.13 seconds per 500 MB** and are excluded from the transfer rates.

Test setup: PS5 connected by Ethernet (user reported), temporary file under
`/data`; Python 3.14.4 on WSL2 through a Windows Realtek 2.5GbE adapter with a
2.5 Gbps host link. The console's link negotiation, model and firmware were not
independently recorded. Socket connection setup and hash checks are outside the
timed interval; local file I/O, flush and the final FTP completion reply are
inside it. Downloads immediately follow upload verification, caches are not
cleared, and console writes are not explicitly fsynced.

These are application-transfer results with this synchronous Python driver.
Client framing and buffering affect the outcome; this table does not establish
maximum server or Rust `zftpc` throughput. The two-connection rows were measured
in a subsequent batch. Large-file timing also excludes the connection-setup
savings that persistent Mode B can provide for small-file batches.

[All trials and conditions](docs/benchmarks/2026-12-04-ps5-500mb.json) ·
[Reproducible benchmark driver](tools/benchmark_ftp.py)

```sh
python3 tools/benchmark_ftp.py --host YOUR_PS5_IP --port 2120 \
  --bytes 500000000 --repeat 3 \
  --configs ordinary-stream mc4-stream mc4-block mc16-block \
  --output build/benchmark-500mb.json
python3 tools/benchmark_ftp.py --host YOUR_PS5_IP --port 2120 \
  --bytes 500000000 --repeat 3 --configs mc2-stream mc2-block \
  --output build/benchmark-500mb-mc2.json
```

The driver creates and removes its own temporary directory. In this wired
large-file test, no MC configuration outperformed ordinary single-stream FTP
with this driver. The [earlier upstream README](https://github.com/seregonwar/zftpd/blob/6f32415/README.md)
reports 117 MB/s download / 108 MB/s upload for its own reference setup.

**What makes it fast:**

| Technique | What it does |
|---|---|
| `sendfile` kernel fast path | Moves file data directly to the socket — zero userspace copies |
| Partial-send loop | Handles short writes without stalling or corrupting the stream |
| EINTR-safe I/O | Signal interrupts are absorbed cleanly in the hot loop |
| Bounded transfer buffers | File size does not determine transfer memory use |
| Token-bucket limiter is opt-in | Adds zero overhead when rate limiting is not needed |

> **On encryption:** enabling `AUTH XCRYPT` (ChaCha20) disables `sendfile` and switches to buffered I/O. Throughput becomes CPU-bound. For maximum speed on a trusted network, use plain transfers — that is what `sendfile` is there for.

---

## ✦ Features

<table>
<tr>
<td width="50%" valign="top">

**Transfer engine**
- `sendfile` zero-copy fast path (Linux · BSD · macOS)
- PS4/PS5 FTP and HTTP downloads use buffered reads on exFAT/FAT, PFS and
  nullfs mounts, and when mount detection fails, to avoid incompatible vnode
  pagers. Other filesystems retain the zero-copy path.
- Fallback to buffered I/O when encrypted, rate-limited, or when `sendfile`
  fails mid-transfer — a download never dies because the zero-copy path gave up
- Backpressure-aware send loop, EINTR-safe
- Upload resume: `REST` + `STOR`
- Append mode: `APPE`
- Server-side copy: `CPFR`/`CPTO`, `COPY` *(async background thread)*
- Cross-device move: `RNTO` fallback with async copy
- Transfer rate limiting via token bucket *(compile-time, opt-in)*

**Connection handling**
- Active mode: `PORT`
- Passive mode: `PASV`, `EPSV`
- Control and data channel timeouts
- Session idle timeout
- Up to `FTP_MAX_SESSIONS` concurrent sessions

</td>
<td width="50%" valign="top">

**Security**
- Path canonicalization — no traversal possible
- Optional blocklist for `/dev`, `/proc`, `/sys`
- Optional ChaCha20 stream cipher with PSK (`AUTH XCRYPT`)

**Observability**
- Structured per-session logging
- Transfer stats: bytes sent/received, files transferred
- Per-command logging *(compile-time toggle)*

**Platform extras**
- Linux, macOS, PS4, PS5
- On-screen IP/port notification on PS4 and PS5
- Rest Mode resilience — listener recreate + daemon `instance_id` *(see [docs/restmode.md](docs/restmode.md))*
- ZHTTP web file explorer *(compile-time, see [ZHTTP](#-zhttp))*

</td>
</tr>
</table>

<details>
<summary><b>Complete FTP command reference</b></summary>

<br/>

| Group | Commands |
|---|---|
| Authentication | `USER` `PASS` `QUIT` `NOOP` |
| Navigation | `CWD` `CDUP` `PWD` |
| Directory listing | `LIST` `NLST` `MLSD` `MLST` |
| File transfer | `RETR` `STOR` `APPE` `REST` |
| File management | `DELE` `RMD` `MKD` `RNFR` `RNTO` |
| Server-side copy | `CPFR` `CPTO` `COPY` — async background thread |
| Data connection | `PORT` `PASV` `EPSV` |
| Metadata | `SIZE` `MDTM` `STAT` `SYST` `FEAT` `HELP` |
| Transfer parameters | `TYPE` `MODE` `STRU` |
| Negotiation | `OPTS` `CLNT` |
| Site extensions | `SITE CHMOD` — change Unix permission bits |
| Encryption | `AUTH XCRYPT` — ChaCha20 with PSK *(opt-in)* |

</details>

---

## 🛠 Best Setup

### Network — record the test conditions

Use wired Ethernet for repeatable comparisons and record the client link rate, console connection, transport and storage path. Network conditions, software buffering and filesystem I/O all affect the result.

A direct Ethernet connection is one possible controlled topology:

```
  [Source machine]
        │
  Ethernet cable
        │
  [Destination machine]
```

When using a switch, record the negotiated link rates and keep the topology unchanged between comparison runs.

Use DHCP reservations or static addresses for repeatable connections.

---

### FTP clients

| Client | Platform | Recommendation |
|---|---|---|
| **zftpc** | Windows · macOS · Linux | JSON output, verified staging, resume and FTPMC/Mode B batches. |
| **FileZilla** | Windows · macOS · Linux | Best general-purpose choice. Enable parallel transfers for directory trees. |
| **WinSCP** | Windows | Excellent throughput and error recovery. |
| **lftp** | Linux · macOS | Best CLI option. `pget -n 4` enables parallel chunked downloads. |
| **Cyberduck** | macOS · Windows | Solid for occasional transfers. |
| OS built-in FTP | platform-specific | Check binary/passive modes and resume support for the chosen client. |

**Things that matter on the client side:**

- **Transfer mode must be Binary** (`TYPE I`). `zftpd` defaults to Binary, but a misconfigured client can override this silently — always verify.
- **Use passive mode** (`PASV`). It's the default and works cleanly behind NAT and firewalls. Active mode requires the server to reach back to the client and is frequently blocked.
- **Measure connection counts for your workload.** Parallel FTP sessions overlap separate files; FTPMC stripes one logical transfer over multiple data sockets. The large-file results above show how connection counts behaved in this particular setup.
- **Keep end-to-end file verification.** SHA-256 checks the resulting stored file; report verification time separately when measuring transport throughput.

---

### Linux — optional kernel tuning

The results above used the existing network configuration. Benchmark before changing kernel or socket limits; these optional settings are available when investigating a measured buffer limit:

```bash
# Raise socket buffer limits — run as root, optional
sysctl -w net.core.rmem_max=134217728
sysctl -w net.core.wmem_max=134217728
sysctl -w net.ipv4.tcp_rmem="4096 87380 134217728"
sysctl -w net.ipv4.tcp_wmem="4096 65536 134217728"
```

To make these persistent, add them to `/etc/sysctl.conf`.

<details>
<summary><b>PS4 / PS5 — console-specific notes</b></summary>

<br/>

- `zftpd` requires a payload loader to run on console (WebKit / PPPwn / GoldHEN on PS4; etaHEN or equivalent on PS5). The daemon itself does not require a resident HEN.
- Launch after the system is fully booted and the loader is ready. The on-screen notification will display the IP and port.
- For repeatable throughput comparisons, keep the wired topology unchanged and record the negotiated link rates and storage path.
- Avoid initiating transfers while background downloads or system updates are active — the network stack is shared.
- If you see **"payload already loaded"**: a previous instance is still active. The new payload asks it to shut down on its control port (`127.0.0.1:28888`) and the previous instance runs its own teardown even when its threads are blocked, so it always releases the FTP, HTTP and MCP ports. Instances that predate the control port — or one wedged after accepting it — are identified by thread name and stopped, never signalling the loader's process group. If the old payload survives that, the new instance does **not** abort: it starts anyway and takes the first free FTP port in `2120–2129`, shown in the on-screen notification (`Old zftpd still running: use FTP port 2121`). The web UI has a fixed port, so when it stays with the old instance a second toast says so (`ZHTTP port 8888 busy (old zftpd)`). A stale `/data/zftpd/instance.pid` left by a reboot or a crash no longer blocks startup either — deleting it is only useful to silence the takeover attempt.

</details>

</details>

<details>
<summary><b>PS5 — interpreting storage measurements</b></summary>

The recorded benchmark covers one PS5 setup and the `/data` path. It does not
establish firmware-by-firmware limits or external USB storage throughput.
Firmware, filesystem, buffering, transfer mode and client behavior should be
recorded when comparing results. The source of a slowdown requires measurement;
it should not automatically be assigned to firmware or the network.

Use a separate measurement for `/mnt/usb0` or another filesystem. Keep the same
file size, verification policy, transport and cache conditions when comparing
storage paths.

</details>

---

## 📦 Build & commands

**Make targets (host auto-detection, best-effort toolchains):**

- `make` — build default target (Linux on Linux host, macOS on macOS host) release.
- `make release-all` — release build per platform detected (macos, linux, ps3, ps4, ps5).
- `make debug-all` — debug build per platform detected.
- `make release-matrix` — release build per platform *and* variant `ENABLE_ZHTTPD=0/1`, producing ELF/BIN dove applicabile.
- `make TARGET=<platform> BUILD_TYPE=<release|debug> [ENABLE_ZHTTPD=0|1] clean all` — build singolo.

**Useful Makefile variables:**

- `TARGET`: `linux`, `macos`, `ps3`, `ps4`, `ps5` (auto su host). Case-insensitive.
- `BUILD_TYPE`: `release` (default), `debug`.
- `ENABLE_ZHTTPD`: `1` abilita web UI zhttp (default 0 su console, 1 su PC). Influenza naming: es. `zftpd-ps5-zhttp-v1.3.0.bin`.
- `ARTIFACT_PREFIX`: prefisso binari (default `zftpd`).
- `ffi_langs`: opzionale, per build dei binding FFI.

**Output naming (release):**
- ELF: `build/<target>/release[/ -zhttp]/zftpd-<platform-tag>[-zhttp]-v<version>.elf`
- BIN (console): `... .bin`

**Execution (binaries host):**

```
./build/macos/release/zftpd-macos-$(uname -m)-v1.3.0 -p <port> -d <root>
./build/linux/release/zftpd-linux-$(uname -m)-v1.3.0.elf -p <port> -d <root>
```

Supported options:
- `-p <PORT>`  (default 2121)
- `-d <DIR>`   root FTP
- `-h`         help


---

## 📦 Build

Output artifacts are versioned and platform-tagged, placed in `build/<target>/<build_type>/`.

### Requirements

| | |
|---|---|
| Compiler | C11 — `gcc` or `clang` |
| Build system | `make` |
| `.bin` generation | `objcopy` (binutils or llvm-objcopy); PS4: `orbis-objcopy`; PS5: `prospero-objcopy` |
| PS4 | `PS4_PAYLOAD_SDK` set in environment; zhttp builds with downloads use the PacBrew PS4 portlibs, installed by `tools/fetch_pacbrew_ps4.sh` |
| PS5 | `PS5_PAYLOAD_SDK` set in environment; zhttp builds require the PacBrew SDK bundle with libcurl + libnfs |

### Commands

```bash
# Targets
make TARGET=linux
make TARGET=macos
make TARGET=ps4
make TARGET=ps5

# Modifiers
make TARGET=linux BUILD_TYPE=debug
make TARGET=linux ENABLE_ZHTTPD=1     # enable web UI (off by default on POSIX)
make TARGET=ps5   ENABLE_ZHTTPD=0     # disable web UI (on by default on console)

# Tests (POSIX only)
make TARGET=linux test
make TARGET=macos test
```

### Console web downloads

PS4 and PS5 zhttp builds use the maintained PacBrew ports of **libcurl**
(PS5 also **libnfs**). The downloader supports HTTP/HTTPS/FTP/FTPS and
`nfs://` NAS sources; HTTPS certificate verification stays enabled and the
PacBrew Mozilla CA bundle is embedded into the payload at build time.
See [`docs/dependencies.md`](docs/dependencies.md).

PS5 zhttp releases also accept `magnet:?` links. They use a native
libtorrent-rasterbar engine inside the payload; no companion computer is
required. For local PS5 builds, install a PS5 SDK, then run
`bash tools/build_ps5_libtorrent.sh "$PS5_PAYLOAD_SDK"` followed by
`make TARGET=ps5 ENABLE_LIBTORRENT=1 clean all`. The release workflow builds this
dependency automatically.

PS5 extracts ZIP archives with its built-in reader. To enable other formats
supported by libarchive, install PacBrew `ps5-payload-libarchive` in the PS5
SDK and build with `make TARGET=ps5 ENABLE_LIBARCHIVE=1`. ZIP files continue
to use the built-in reader in that build.

PS4 builds detect the PacBrew package through the target toolchain only
(`orbis-pkg-config` / `orbis-curl-config` inside `PS4_PAYLOAD_SDK`, or the
`OPENORBIS` environment), never through the host's libcurl. When the package
is missing the downloader is disabled at build time and the rest of zftpd is
unaffected; the same behaviour is available explicitly with
`ENABLE_LIBCURL=0`. Override `PS4_PKG_CONFIG`, `PS4_CURL_CONFIG` and
`PS4_CA_BUNDLE` to point at a custom install.

#### Download queue and resume

Links pasted into the Transfers view line up in a FIFO queue: `TRANSFER_MAX_CONCURRENT`
downloads run at a time (2 by default, override at build time with
`-DTRANSFER_MAX_CONCURRENT=<n>`) and the rest wait, showing their position.
Queued jobs can be held back or cancelled before they ever start; up to
`TRANSFER_MAX_ACTIVE` (16) jobs are tracked.

HTTP/FTP/NFS downloads write to `<name>.zftpd.part` and rename it after
`fsync()`. Magnet downloads write a `<name>.zftpd.part` directory containing
the torrent files; the directory is renamed after every piece is verified.
Download status, destination and progress are recorded
atomically in `/data/zftpd/transfers.state` (falling back to `/tmp/zftpd/`).
BitTorrent resume data is stored alongside that state file. On startup zftpd
restores the visible list and resumes unfinished jobs from the bytes already
on disk. Paused jobs stay paused, and failed
jobs remain visible for retry. The Transfers view can delete a saved partial
and its record, or use Start over to delete it and start the same link from
zero. Removing a completed record leaves the completed file untouched.

On PS5, `/data/zftpd/instance.pid` is a saved control identity, not a lock.
After a reboot its PID may belong to another process, so startup verifies a
candidate by thread name and by the random token stored next to the PID before
it sends anything. A PID that is not alive, not a zftpd payload, or that fails
the `STOP <token>` handshake is treated as stale and the identity is removed.
Even a genuine previous payload that survives `SIGTERM` — the case that used to
end with `zftpd: previous instance is stuck; restart console` — no longer stops
startup: the new instance runs beside it and falls back to the next free FTP
port instead of dead-ending. `transfers.state` is retained for download
recovery and never acts as an instance lock.

### Artifacts

| Platform | Output |
|---|---|
| Linux | `build/linux/release/zftpd-linux-<arch>-v<ver>.elf` |
| macOS | `build/macos/release/zftpd-macos-<arch>-v<ver>` |
| PS4 | `zftpd-ps4-v<ver>.bin` · `zftpd-ps4-v<ver>.elf` |
| PS5 | `zftpd-ps5-v<ver>.bin` · `zftpd-ps5-v<ver>.elf` |

---

## 🚀 Running

### Linux

```bash
./build/linux/release/zftpd-linux-<arch>-v<version>.elf [-p <port>] [-d <root>]
```

### macOS

```bash
./build/macos/release/zftpd-macos-<arch>-v<version> [-p <port>] [-d <root>]
```

### PS4

Send `.bin` to your payload loader, or `.elf` if the loader accepts ELF directly.  
On startup: on-screen notification displays IP and port.

### PS5

Send `.bin` or `.elf` depending on your loader.  
On startup: `FTP: <ip>:<port>` notification.

---

## ⚙️ Configuration

All configuration is compile-time, in [`include/ftp/ftp_config.h`](include/ftp/ftp_config.h).

| Macro | Default | Notes |
|---|---|---|
| `FTP_DEFAULT_PORT` | `2121` (POSIX) · `2120` (console) | Listening port |
| `FTP_MAX_SESSIONS` | — | Maximum concurrent client sessions |
| `FTP_SESSION_TIMEOUT` | — | Idle session timeout |
| `FTP_TRANSFER_RATE_LIMIT_BPS` | *disabled* | Token-bucket average rate cap |
| `FTP_TRANSFER_RATE_BURST_BYTES` | *disabled* | Token-bucket burst allowance |
| `FTP_LOG_COMMANDS` | — | Log every received command |

---

## 🌐 ZHTTP

ZHTTP is a lightweight HTTP server embedded in `zftpd` that serves a browser-based file explorer. It allows browsing, downloading, and optionally uploading files from any browser on the local network — no FTP client required.

| Target | Default | To override |
|---|---|---|
| PS4 / PS5 | ✅ on | `make TARGET=ps5 ENABLE_ZHTTPD=0` |
| Linux / macOS | ❌ off | `make TARGET=linux ENABLE_ZHTTPD=1` |

Once the daemon is running, open `http://<ip>:<port>/` — the HTTP port mirrors the configured FTP port.

Upload support is enabled automatically alongside ZHTTP (`ENABLE_WEB_UPLOAD=1`).

> **Security:** ZHTTP has no authentication beyond network access. It is designed for local-network use. Do not expose it on a public interface.

After console Rest Mode, ZHTTP auto-reconnects via `/api/status` (see [docs/restmode.md](docs/restmode.md)).

Custom console toasts are available via `GET /api/notify?text=Hello` (useful for Home Assistant and similar local automation — see [docs/API.md](docs/API.md)).

The System view also drives the hardware: fan threshold, network-listener restart and **Blu-ray eject** (`POST /api/system/eject`, hidden on Digital Edition consoles). The eject path comes from [BD-EJ](https://github.com/seregonwar/BD-EJ).

Downloads and previews send the raw file bytes. Console **SELF containers** can be requested decrypted instead, exactly like the FTP path does: enable *Settings → Downloads → Decrypt protected files* (or pass `?decrypt=1` to `/api/file/get`). The kernel pager is swapped in for that transfer only, so every other file — and every other client — keeps getting the on-disk bytes untouched.

Some containers cannot be decrypted by the kernel pager (no loadable segments, unsupported layout). These used to be sent as the encrypted container with no hint at all; now the request stops with `422` and a JSON body naming the reason, and `GET /api/file/decrypt_check?path=…` reports `{"self":…,"decryptable":…,"reason":…}` so the browser can warn before the download starts. Disabling the option still gives you the untouched container.

Right-click an item (or use the selection bar) and choose **Permissions…** to read and set its Unix `rwx` bits — the same operation as `SITE CHMOD`, now available without an FTP client (`POST /api/chmod?path=…&mode=755`). The dialog shows the mode the filesystem actually kept, because FAT/exFAT mounts accept `chmod()` and ignore it.

Selecting many items (folders included) offers **Download as ZIP**: the archive is built *while* it streams (`/api/archive/zip`), so nothing is written to the console and even multi-gigabyte selections need no free space.

---

## Acknowledgements

I would like to express our sincere thanks to:

- **hippie68** — for the PS4 FTP reference implementation  
- **John Törnblom** — for the PS5 payload framework  
- **Drakmor** — for the inspiration in the implementation of PFR / CPTO / COPY  
- **The PlayStation homebrew community** — for testing, feedback, and ongoing support  

---

## Contributors

Special thanks to **M///Class** for contributing to the project through testing and for the steady commitment shown in following its development.

---

<div align="center">

Released under the [MIT License](LICENSE)

</div>
