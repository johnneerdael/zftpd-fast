# Agent transfer implementation plan

**Goal:** Add verified, efficient agent transfers to zftpd and implement the companion Rust zftpc CLI.
**Spec:** ../specs/2026-12-03-agent-transfer-design.md

- [x] Inspect zftpd/uFTP/StreamExtract, check licence boundaries and run baseline FTP-only daemon tests.
- [x] Write and observe failing HASH protocol regression before production changes.
- [x] Implement/test bounded native SHA256 handlers; integrate command discovery/OPTS and source attribution.
- [x] Implement/test FTPMC channel management and MODE B framing; integrate negotiation, transfers, listings and cleanup.
- [x] Implement Rust zftpc JSON CLI, staging, verification, resume and protocol negotiation.
- [x] Run independent existing-peer interoperability and malformed/error tests.
- [x] Run full relevant daemon/client suites and review protocol/state/resource boundaries.
- [x] Build and inspect lightweight PS5 ELF; document client/server usage, artifact identities and validation limits.

Ownership: checksum module/tests, MC transport/session/transfer modules, and separate Rust client are parallel independent tasks. Root integrates shared command tables, Makefile, docs, full verification and final builds. No console deployment or remote push without an applicable explicit instruction.
