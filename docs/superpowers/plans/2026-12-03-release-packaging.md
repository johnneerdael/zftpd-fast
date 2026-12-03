# Release packaging implementation plan

**Goal:** Installable zftpc releases plus PS5 ELF/bin from one workflow.
**Spec:** ../specs/2026-12-03-release-packaging-design.md

- [x] Add failing packaging tests for archive layout, binary modes, real checksum manifests, platform selection and invalid/missing release inputs.
- [x] Implement stdlib Python release packaging/generation: native archives, deb/rpm, embedded Chocolatey, WinGet singleton manifest, binary Homebrew formula and checksums. Validate all five clients before metadata generation.
- [x] Add tag/manual release workflow: version gate, five native tested clients, pinned PS5 build, package verification, release upload, published-only formula update.
- [ ] Fix canonical-path assumption in macOS HASH directory test; rerun server tests and native CI.
- [ ] Document exact install commands and public catalog limits. Run packaging and actual package installation checks, review, commit, push and exercise public release workflow and verify published assets.
