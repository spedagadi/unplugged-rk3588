# Orange Pi 5 Plus

RK3588 validation board profile for the Unplugged image.

- `board.conf` — every pin and board-specific value (kernel commit, vendor
  inputs, boot geometry, cmdline, runtime devices, release stamp).
- `kernel.config` — the Orange Pi 6.1.99 vendor configuration.
- `patches/0001-opi5plus-dts.patch` — receiver enable and fan floor.
- `patches/0002-opi5plus-hdmirx.patch` — HDR capture, NV20/NV15, HDR metadata,
  capture counters, sticky `AUDIO_OFF` and the VMON same-timing filter.
- `patches/0003-opi5plus-hdmi-audio.patch` — the lab HDMI audio/HBR/CTS and
  IEC958 passthrough changes. Kept separate so it can be dropped.
- `build-kernel.sh`, `assemble-image.sh` — board stages.
- `build-image.sh` — runs the full pipeline into a new work directory.

This profile is a **validation** profile. It is not a release until the OPi
capability gates (10-bit HDR capture, VP picture, DV P7 FEL) pass on hardware.
The shared Radxa common receiver patch does not apply to this vendor base; the
board patches carry the equivalent changes.

Build and verification: [docs/boards/opi5plus.md](../../../docs/boards/opi5plus.md).