Verified FTP/FTPMC tools for desktop agents and a lightweight PS5 server payload.

- PS5 MC uploads now coalesce network fragments before disk writes; buffered PS5 downloads use a one-MiB heap buffer.
- Added reproducible 500 MB Ethernet benchmarks, SHA-256 verification for every trial, and baseline/comparison datasets in the README.
- Multi-connection downloads remain slower than ordinary FTP in this setup; use ordinary FTP for large downloads.
- Desktop `zftpc`: Windows x64, macOS Apple Silicon/Intel, Linux x64/ARM64.
- Persistent Mode B batches, JSON results, staging, SHA-256 verification and resume.
- PS5: stable filenames `zftpd-fast.elf` and `zftpd-fast.bin`, FTP only; HTTP/network filter disabled.
- Linux `.deb` / `.rpm`, embedded Chocolatey `.nupkg`, WinGet local manifest and Homebrew formula.

See `packaging/README.md` in the repository for installation and catalog submission instructions.
Verify downloaded artifacts against `SHA256SUMS`. The server's embedded upstream version remains 1.7.1; the release tag identifies the combined toolset version. No payload is automatically installed or started on a console.
