# Radxa ROCK 5 ITX

RK3588 board profile for the Unplugged image.

- `board.conf` — every pin and board-specific value (kernel commit, vendor
  inputs, partition geometry, cmdline, release stamp).
- `kernel.config` — kernel configuration built by `build-kernel.sh`.
- `patches/0001-rock5itx-dts.patch` — board device tree only. The shared
  RK3588 receiver patches live in `native/rk3588/patches/common/`.
- `patches/legacy/` — the original combined port, kept for provenance only;
  do not apply.
- `build-kernel.sh`, `assemble-image.sh` — board stages.
- `build-image.sh` — runs the full pipeline into a new work directory.

Build instructions and verification: [docs/boards/rock5itx.md](../../../docs/boards/rock5itx.md).