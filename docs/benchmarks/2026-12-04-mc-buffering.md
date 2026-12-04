# PS5 multi-connection buffering investigation

The initial 500,000,000-byte Ethernet sweep showed ordinary FTP uploads around
86.8 MB/s but MC uploads around 12.4–18.1 MB/s. All hashes passed. Functional
correctness therefore did not establish that the MC implementation was efficient.
The original trials remain in [the baseline dataset](2026-12-04-ps5-500mb.json).

## Change under test

Previously, `ftp_mc_recv()` could return each received fragment immediately.
The upload caller then wrote that fragment to disk. With this benchmark driver,
a 65,536-byte stripe in Mode B splits into a 65,535-byte frame and a one-byte
frame; small writes could
therefore occur even with a large caller buffer.

The receiver now fills the caller's existing bounded buffer across stripes and
frames, stopping at EOF or error. If a later frame fails after valid data has
already been received, it returns that contiguous prefix once, then reports
`EPROTO` on the next read. The deferred error explicitly resets `errno`, including
when a caller previously left `EINTR` set. Per-channel EOF checks, cancellation,
deadlines and persistent transfer resets remain in force.

PS5 buffered RETR uses a one-MiB heap buffer, matching the ordinary PS5 fallback
buffer size. Other platforms retain their existing defaults. This does not
change ordinary RETR's sendfile selection, MC stripe size, socket window settings,
wire format, or filesystem durability policy.

## PS5Upload reference

The research used pinned source revisions, rather than its advertised speeds:

- [PS5Upload HTTP upload path](https://github.com/phantomptr/ps5upload/blob/339e05e40676df713f18e64aeb5146902ef8e865/payload/src/webui_files.c#L323)
  writes accumulated buffers through a complete-write loop.
- Its [AVA1 receive/apply path](https://github.com/phantomptr/ava1/blob/f641dd132089232f7b7741431ced26078015dfab/c/ava1_data.c#L371)
  separates receiving from bounded, owned write jobs.
- The [AVA1 specification](https://github.com/phantomptr/ava1/blob/f641dd132089232f7b7741431ced26078015dfab/spec/SPEC.md#L1121)
  describes adaptive lanes and chunk sizes, including rolling back lane additions
  that do not improve throughput.
- Its [connection setup](https://github.com/phantomptr/ava1/blob/f641dd132089232f7b7741431ced26078015dfab/c/ava1_conn.c#L419)
  requests larger socket buffers and reads back the values the kernel accepted.

No source was copied. The immediate change applies the transferable principle
of avoiding tiny disk operations. AVA1's parallel `pwrite` and credit protocol
cannot simply replace FTP's ordered stream and contiguous-prefix failure rules.
Bounded receive/write overlap and actual socket-buffer readback are possible
future experiments; neither is part of this measurement.

## Build and verification controls

The measured candidate contains source patch `9f9eeab`, subsequently cherry-picked
as `d737164`. It was built with the release workflow's pinned PacBrew payload SDK
v0.40.2. The SDK archive SHA-256 is
`a85f65de418a8e6a898c6c3e3c870d50fff7618a200e4dd59ea9692af6ecec4d`.
The tested ELF SHA-256 is
`5bb453414efde056805722fff58b5d0b8f35bbd00d593a5d2827409930de6d6c`.
A CI release built from the same source may have a different ELF hash.

An initial local build used a customized SDK from a game project. Its ordinary
download control unexpectedly slowed, so that run was stopped and excluded.
One concrete SDK difference was a stubbed `posix_fadvise`, versus a syscall in
the pinned release SDK. This identifies a confound, not proof that this one
function caused the slowdown. Reloading the published payload restored the
ordinary-transfer control; rebuilding the candidate with the pinned SDK restored
it too. The full comparison uses that matched SDK only.

Host regression coverage includes caller-sized reads across frames, short tails,
truncated headers and bodies after valid data, deferred error with `errno=EINTR`,
all-channel EOF and persistent reuse. The console functional run passed 15 grouped
checks covering 52 byte-checked round trips plus released-client resume and batch
operations before the large-file sweep.

The benchmark times FTP command to completion, with data connections established
before timing. Hash verification is separate. Caches are not cleared and console
writes are not explicitly fsynced. See the README and raw datasets for results
and limitations; these measurements are application throughput with the Python
driver, rather than an upper bound on server or Rust-client performance.
Unrelated shader preparation and compiler jobs were observed on the four-vCPU
WSL host during the final round. The report retains slow trials and records this
competing load rather than treating the host as isolated.
