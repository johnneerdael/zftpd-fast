# Install zftpc and download the PS5 payload

Use the [GitHub releases](https://github.com/johnneerdael/zftpd-fast/releases).
Each `zftpc-vVERSION` release contains the desktop client, install metadata and
an FTP-only PS5 `.elf` / stripped `.bin`. `SHA256SUMS` covers every release asset.
The server retains embedded upstream version 1.7.1; the tag identifies the
combined toolset version. Desktop package managers install **zftpc**, not a
console payload. Console files are downloaded separately and are never injected
automatically.

## macOS and Linux: Homebrew

Install the published release:

```sh
brew tap johnneerdael/zftpd-fast https://github.com/johnneerdael/zftpd-fast.git
brew install johnneerdael/zftpd-fast/zftpc
zftpc --help
```

The formula selects a prebuilt binary for macOS Apple Silicon/Intel or Linux
ARM64/x64 and checks its SHA-256. Updates use `brew update` and `brew upgrade
zftpc`. This is a [custom tap](https://docs.brew.sh/How-to-Create-and-Maintain-a-Tap),
not a homebrew/core listing. Publication updates `Formula/zftpc.rb` in this repo;
a separate workflow also handles publishing a draft later through GitHub.

## Windows: Chocolatey

Download the release's `zftpc.VERSION.nupkg` into an otherwise empty directory.
From an elevated PowerShell in that directory, for example for version 0.1.1:

```powershell
choco install zftpc --version 0.1.1 --source . -y
zftpc --help
```

The package embeds `zftpc.exe` and its MIT license; Chocolatey creates its command
shim. No secondary executable download is required. Uninstall with `choco
uninstall zftpc`. The workflow tests installation, the shim and uninstallation on
a Windows runner. This local-package command works without a Chocolatey
Community listing; publishing there separately requires a maintainer account/API
key and moderation. See [local package installation](https://docs.chocolatey.org/docs/create-packages/).

## Windows: WinGet

Download `JohnNeerdael.zftpc.yaml` from the release. It contains the exact URL and
SHA-256 of that release's Windows portable ZIP. Validate and install it:

```powershell
winget validate --manifest .\JohnNeerdael.zftpc.yaml
winget install --manifest .\JohnNeerdael.zftpc.yaml
```

[Local manifests](https://learn.microsoft.com/windows/package-manager/winget/install#local-install)
require the administrator setting `winget settings --enable LocalManifestFiles`.
The workflow checks the manifest against Microsoft's schema. A public
`winget install JohnNeerdael.zftpc` command requires a separate reviewed submission
to microsoft/winget-pkgs; generating a manifest does not create that catalog entry.

## Linux: Debian/Ubuntu, RPM or portable tarball

Select `amd64` / `x86_64` for Intel/AMD or `arm64` / `aarch64` for ARM64.
Download the matching release package, verify it against `SHA256SUMS`, then:

```sh
sudo apt install ./zftpc_0.1.1_amd64.deb
# Fedora / RHEL family:
sudo dnf install ./zftpc-0.1.1-1.x86_64.rpm
```

Both packages install `/usr/bin/zftpc` and license documentation. The binary is
built with musl and does not depend on the host's glibc version. No apt/dnf
repository is configured automatically. Alternatively unpack the Linux tarball
and install `zftpc` into `~/.local/bin`, or use the Homebrew tap above.

## PS5 ELF and bin

The same release contains `zftpd-fast.elf` and
`zftpd-fast.bin`. They are built from the release commit with the
SHA-256-pinned PacBrew payload SDK bundle v0.40.2, HTTP disabled and the optional
console network filter disabled. Both include SHA-256, FTPMC and Mode B.
The payload filenames stay unchanged between releases. Permanent latest-release
links are [zftpd-fast.elf](https://github.com/johnneerdael/zftpd-fast/releases/latest/download/zftpd-fast.elf)
and [zftpd-fast.bin](https://github.com/johnneerdael/zftpd-fast/releases/latest/download/zftpd-fast.bin).
The release tag and checksum identify the version.

Use your existing payload loader. Desktop packages do not start a server or
change anything on the console. Hardware validation and performance measurement
are separate from compiling the payload.

## Maintainers: run the release action

Run **Release agent tools and PS5 payload** from Actions with the version in
`zftpc/Cargo.toml`. Leave `draft` enabled to inspect a draft, or disable it to
publish after all checks pass. Pushing `zftpc-vVERSION` also publishes. The older
upstream `v*` release workflow is separate; use the `zftpc-v` prefix for this kit.

The action:

1. Checks the stable version and rejects an existing tag at another commit.
2. Builds/tests five native client targets and builds PS5 ELF/bin from the pinned SDK.
3. Builds/installs Linux packages and an embedded Chocolatey package on runners.
4. Requires every client archive, four Linux packages, Chocolatey package and both
   PS5 payloads; generates checksums, WinGet metadata and a Homebrew formula.
5. Validates the WinGet schema and Ruby syntax, uploads all assets, then publishes.
6. Updates the same-repository Homebrew tap for a public release.

Failed jobs prevent publication. An interrupted draft can be retried; an existing
public release is never overwritten. Publishing a reviewed draft in the UI
triggers the separate tap workflow. No third-party catalog PR or package submission
is sent automatically.

## Verified release 0.1.0

[Release 0.1.0](https://github.com/johnneerdael/zftpd-fast/releases/tag/zftpc-v0.1.0)
is public. The [release workflow](https://github.com/johnneerdael/zftpd-fast/actions/runs/47226725733)
and [server/client checks](https://github.com/johnneerdael/zftpd-fast/actions/runs/47226727436)
passed. All 18 assets were downloaded without authentication; all 17 inventory
hashes, the WinGet schema, tag provenance and PS5 ELF identity were verified.
Homebrew installation and its formula test passed on Linux using the published
archive. Chocolatey installation/uninstallation and Debian/RPM package smoke
tests passed on their native runners. The Windows import check confirmed the
release needs no separate MSVC runtime DLL. These checks do not constitute a
PS5 hardware test or a third-party package-catalog submission.

## Stable payload filenames in 0.1.1

[Release 0.1.1](https://github.com/johnneerdael/zftpd-fast/releases/tag/zftpc-v0.1.1)
uses `zftpd-fast.elf` and `zftpd-fast.bin`. Its
[release workflow](https://github.com/johnneerdael/zftpd-fast/actions/runs/47229138866)
and [server/client CI](https://github.com/johnneerdael/zftpd-fast/actions/runs/47229141120)
passed. All 18 assets were downloaded anonymously and checked against the
checksum inventory; both `releases/latest/download/` payload URLs returned the
verified PS5 files. This change affects release filenames only.
