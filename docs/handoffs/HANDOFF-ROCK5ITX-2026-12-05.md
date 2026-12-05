# ROCK 5 ITX image handoff

Status as of 2026-12-05. This describes the Unplugged port for the Radxa
ROCK 5 ITX, its source-built image, what has been tested and what remains.
This is a point-in-time record. The build files have since been reorganised
into board profiles; current instructions are in the
[build index](../BUILD.md) and the
[ROCK 5 ITX guide](../boards/rock5itx.md). The restructure, the fan fix, the
4 GB cap and the 1.0.1 images are recorded in
[HANDOFF-2026-12-05-BOARD-PROFILES-1.0.1.md](HANDOFF-2026-12-05-BOARD-PROFILES-1.0.1.md).

## Status and deliverable

The latest source-built image is a **7 GiB raw, flashable image**:

| Item | Location or value |
|---|---|
| Image | `unplugged-rock5itx-1.0.0-source-20261204-180832.img` |
| Checksum file | Same path with `.sha256` appended |
| SHA-256 | `955b41919cadb77555fcf544e849f621a1937c5d19b167b6c1165e700505707f` |
| Application version | `1.0.0`, verified inside the image |
| Hardware status | **Not boot-tested or hardware-qualified** |
| Remote access | SSH is masked; root and `pi` passwords are locked |

The image was assembled from a stock vendor root filesystem, a pinned Radxa
boot region, source-built kernel and drivers, and source-built Unplugged
components. It is not a rebuild of an earlier Unplugged image. This is
**source plus pinned binaries**, not a build of every OS and firmware
component from source.

An earlier experimental image did boot on the board and exercised capture,
display, telemetry and Wi-Fi, but those results are **not** a boot test of
the image above. In particular, the new kernel, SDK, shell and Wi-Fi modules
have not been qualified on hardware as part of this exact image. The complete
clean recipe has not been rerun from an empty workspace using the final
package lock; see [Rebuild status](#rebuild-status-and-caveats).

On 2026-12-04 the board was confirmed to be running an **earlier** image, not
the new `1.0.0` image. Its web interface reported application `0.1.0`. Web
access worked; SSH refused connections during the later investigation.
Addresses and access are observations, not a promise of static addresses or
current access. The earlier image had previously allowed SSH; do not assume
why access changed.

## Source and worktree

Repository: `C:\code\unplugged-rk3588`, branch `main`, HEAD at handoff:
`eba677f270f06ae89aa9577e86d92af65fef2c8a`. The worktree has **substantial
uncommitted and untracked changes**, including the Radxa build files. HEAD
alone does not reproduce this image. No merge or commit was made; preserve
the worktree and capture the exact changed files and build inputs before
trying to reproduce or release it.

Important paths:

Paths as reorganised into board profiles:

| Path | Purpose |
|---|---|
| [native/rk3588/](../../native/rk3588/) | Shared RK3588 stages and image files |
| [common kernel patches](../../native/rk3588/patches/common/) | Receiver HDR capture, counters, UVC and uapi changes every RK3588 board applies |
| [native/boards/rock5itx/](../../native/boards/rock5itx/) | ROCK 5 ITX board profile |
| [board.conf](../../native/boards/rock5itx/board.conf) | Pins, geometry, cmdline, release stamp |
| [kernel.config](../../native/boards/rock5itx/kernel.config) | Kernel configuration used by the source build |
| [0001-rock5itx-dts.patch](../../native/boards/rock5itx/patches/0001-rock5itx-dts.patch) | Board device tree (including the fan control) |
| [build-kernel.sh](../../native/boards/rock5itx/build-kernel.sh) | Pinned Radxa kernel, DTB, modules and Realtek driver source build |
| [build-image.sh](../../native/boards/rock5itx/build-image.sh) | Full pipeline orchestrator |
| [prepare-sysroot.sh](../../native/rk3588/prepare-sysroot.sh) | Clean build sysroot from the vendor rootfs and pinned Ubuntu packages |
| [ubuntu-build-packages.lock](../../native/rk3588/ubuntu-build-packages.lock) | Package paths and SHA-256 hashes |
| [build-sdk.sh](../../native/rk3588/build-sdk.sh) | Cross-build FFmpeg, libplacebo, renderer, mpv and shell |
| [assemble-image.sh](../../native/boards/rock5itx/assemble-image.sh) | Assemble and check the 7 GiB Radxa image |
| [asound.conf](../../native/boards/rock5itx/asound.conf) | Radxa HDMI audio device configuration |
| [version.txt](../../native/shell/version.txt) | Application version installed by the assembler; currently `1.0.0` |
| [release_pub.pem](../../native/shell/release_pub.pem) | Public update verification key |
| [capture_signal.h](../../native/shell/capture_signal.h) | HDMI input classification; currently heuristic for Dolby Vision |

The pinned Radxa commit already carries the colorimetry fix. The older
standalone `hdmirx-colorimetry.patch` is obsolete and kept for provenance in
`native/boards/rock5itx/patches/legacy/`. **Do not apply it.**

## Inputs and provenance

| Input | Pin or SHA-256 |
|---|---|
| Radxa kernel | `https://github.com/radxa/kernel.git` at `3e26818dcaaac53f3d21d1de4cae17b1566c8ff4`, plus the repository patch/config |
| Realtek 8821cu source | `https://github.com/morrownr/8821cu-20210916.git` at `bda65aac150d2cde0df9603206eec23a6f3b77c4`, plus [8821cu-linux-6.1.patch](../../native/rk3588/8821cu-linux-6.1.patch) |
| FFmpeg-rockchip | `e6fd228e1e2be00f9a4e1f003b287a72d252a55d` |
| libplacebo | `9fabf6d5057c40089afb020017c6347002b07308` and its checked-out submodules |
| mpv | `55d3feb45c3dda1afd02b3087d3463c57d6514f7` |
| [FriendlyElec Noble archive](https://downloads.friendlyelec.com/os-images/rk3588/images/ubuntu-noble-minimal-arm64-images-20280806.tgz) | `ebed81a933400550ea6aa17ceb18e640a373fc737a9b314923e6c401001627f9` |
| [Radxa ROCK 5 ITX rsdk-b3 image](https://github.com/radxa-build/rock-5-itx/releases/download/rsdk-b3/rock-5-itx_bookworm_kde_b3.output.img.xz) | `3b31837f0845aca54567402f00d5a470b2afe5f7fce8418f79c7af176641ae90` |
| Public update key, SHA-256 of DER | `bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a` |

SDK repository URLs and pins are also recorded in [versions.env](../../sdk/versions.env);
the package lock records additional package hashes. Vendor boot binaries,
firmware, Mali userspace, OS packages and similar binary inputs are not
source-built here. The private release signing key is not needed for image
assembly and must not be copied into an image.

## How to build

The following is the intended x86-64 Ubuntu 24.04 / WSL2 source-to-image
sequence. Run in a dedicated disposable workspace with ample free disk
space; every stage requires a **new**, nonexistent output directory. Network
access is required for pinned sources/packages, unless a verified package
cache is supplied. Image assembly requires loop mounts and passwordless
`sudo`; scripts check their tool dependencies. The final package-lock caveat
below still applies.

```sh
export WORK="$HOME/rock5itx-build"
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_IMAGE="$HOME/downloads/rock-5-itx_bookworm_kde_b3.output.img.xz" \
JOBS=4 bash native/boards/rock5itx/build-image.sh "$WORK"
```

The pipeline runs the kernel, sysroot, SDK and image stages into `$WORK`; the
individual stage commands are in the
[ROCK 5 ITX guide](../boards/rock5itx.md). The assembler writes
`unplugged-rock5itx-source-7gb.img` and `SHA256SUMS` under the image work
directory. Check the version in `native/shell/version.txt`
before assembly; the CM3588 release previously passed `1.0.0` explicitly,
but that source file used to contain `0.1.0`. The first source-built Radxa
image therefore reported the wrong version; the later artifact above was
reassembled and checked with `1.0.0`.

The build used WSL distribution `Ubuntu-24.04`. Retained kernel, SDK and
image outputs live on a separate ext4 scratch volume that is mounted when
needed; the mount can disappear when WSL stops. Check whether it is already
mounted and whether its loop device is in use before mounting it again. Do
not delete or reformat it; it contains retained build outputs.

### Rebuild status and caveats

- The pinned kernel and matching modules were built from source in a fresh
  kernel workspace. The resulting kernel release is `6.1.43+`; the DTB
  matched the previously exercised DTB byte-for-byte.
- A scripted SDK/shell source build succeeded and `mpv --version` ran under
  ARM64 QEMU using its staged libraries. The sysroot was supplemented with
  verified SDL-related runtime packages that were subsequently added to the
  final lock. A fresh preparation with that **final** lock followed by all
  build stages has not been rerun end-to-end.
- The `1.0.0` image was reassembled using the existing source-built kernel
  and SDK outputs; it was not a fresh rebuild of all upstream components.
  Their recorded manifest entries were verified. They do not constitute a
  complete provenance manifest for every file or prove bit-reproducibility.
- Record the complete dirty-tree snapshot, compiler/tool versions, package
  inputs, submodule revisions and output hashes for a release. Verify
  third-party licences, notices, corresponding source and installation
  information before distribution.

## Image construction and configuration

- The first 332 MiB of the pinned Radxa image provides the boot region.
  The root partition starts at sector `679936` and has GPT attribute bit 2
  set. Missing that bootable attribute caused an earlier black-screen boot
  failure. The assembler repairs the backup GPT after copying the boot region;
  warnings during that initial repair are expected, but the **final**
  `sgdisk -v` must pass.
- The source-built kernel, matching modules and Radxa DTB are installed with
  an extlinux entry. Kernel modules compressed with XZ must use **CRC32**;
  CRC64 modules failed to load on the earlier board image.
- HDMI capture uses `/dev/video0` via `SH_VIDEO_DEVICE`. The audio
  configuration refers to `rockchiphdmi1`; its ALSA syntax was checked
  offline, not verified as working playback on the new image.
- CPU-frequency modules and the performance governor are configured; Radxa
  GPU telemetry accounts for its different sysfs device name. Realtek
  `8821cu` and MT7612U support and firmware are included.
- RAM is capped with `mem=4G` on the extlinux `append` line, matching the
  CM3588 4 GB product budget on a 24 GB board. The DTS still reserves a
  1 GiB CMA pool, so expect roughly 3 GiB usable. `/etc/unplugged-release`
  reports `RAM=4G`. Remove `mem=4G` to use the full module.
- Application files are placed under `/opt/unplugged/app/1.0.0`; relative
  `/home/pi/shell` and `/home/pi/models` links point to that version.
  The public verification key is installed. No OMDb API key is embedded;
  artwork falls back to local art/frames.
- The assembler excludes prior host SSH keys, personal network profiles,
  machine ID and random seed, then masks SSH and locks root and `pi`
  passwords. Ethernet DHCP is configured. Do not copy private keys,
  personal settings, network credentials or API keys into a distributable
  image.

## Work completed and verification

### Earlier experimental board image

- The image booted and displayed the Unplugged home screen at 4K. The custom
  receiver exposed `/dev/video0`. A timing-race fix was deployed after
  capture had initially started at 640x480 before the 4K input locked.
  A 4K50 capture was observed; reconnect and long-duration stability remain
  limited.
- The HDMI receiver colorimetry fix and BT.709 renderer matrix corrected
  the Fire TV home screen; the user confirmed the SDR picture and an HDR10
  stream looked correct. One HDR10 NV20 source was exercised. NV15 10-bit
  4:2:0 was implemented but not hardware-validated.
- The flipped setting-action overlay was removed across settings and presets;
  web responses and errors remained available. CPU policy clocks and GPU
  load/clock readings were observed after telemetry fixes.
- The connected USB Wi-Fi adapter was **Realtek `0bda:c820`**, not MT7612U.
  An earlier source-built `8821cu` driver bound, scanned and connected using
  the CM3588 power-saving settings. MT7612U modules and firmware were added,
  but no MT7612U adapter was tested. Eighteen capture drops appeared during
  Wi-Fi/USB setup and did not rise during a short subsequent observation;
  cause and long-term stability remain unknown.
- One earlier image initially appeared not to boot. Rewriting the card with
  Balena Etcher restored boot; the original failure cause was not established.

### Exact source-built 1.0.0 image

- Pinned vendor archives and recorded kernel/SDK output hashes passed.
- Assembly passed `e2fsck -fn`, final `sgdisk -v`, sudoers parsing, module
  alias checks, ARM64 shell/mpv dynamic dependency resolution and an offline
  ALSA configuration parse. The earlier source-built image additionally had
  CRC32 module checks, public-key fingerprint and enabled-service checks.
- The finished `1.0.0` image was mounted read-only and its application
  version, executable and versioned links were checked. SSH masking, empty
  machine ID and absence of SSH host keys were checked. The exported D: copy
  was SHA-256 compared with the assembled raw image.
- These are offline checks. They do not prove boot, graphics, HDMI input,
  audio, networking, updates, thermal stability or full feature parity.

## Fan control (2026-12-05)

The 4-pin fan header ran at 100% regardless of load. Root cause: the pwm-fan
driver writes PWM 255 (full speed) at probe, and only a thermal governor or
the Rockchip system-monitor notifier (`rockchip,temp-trips`) can lower it.
`soc-thermal` runs the `power_allocator` governor
(`CONFIG_THERMAL_DEFAULT_GOV_POWER_ALLOCATOR`), which only drives cooling
devices that implement power-actor operations; pwm-fan implements none, so
the fan cooling device was never updated (`cur_state` stayed at 4, `pwm1` at
255 at 25 °C). The board DTS had no `rockchip,temp-trips`, so the notifier
path was not in use either.

The fix is in the board device tree patch
([0001-rock5itx-dts.patch](../../native/boards/rock5itx/patches/0001-rock5itx-dts.patch)),
applied to the `fan0` node:

- `rockchip,temp-trips = <45000 1, 52000 2, 58000 3, 64000 4>` — the system
  monitor polls `soc-thermal` every 200 ms and sets the PWM directly.
- `cooling-levels = <32 64 128 192 255>` — level 0 is a 12.5% floor, not 0,
  because a disabled PWM line floats and 4-wire fans then run at full speed.
- PWM period 10000 → 50000 ns (20 kHz, the range 4-wire fans expect).
- The fan-only `map4`/`map5` cooling maps were removed from `soc-thermal`;
  the fan is no longer a thermal cooling device.

Verified live on the board (app 1.0.0, kernel 6.1.43+): before,
`policy=power_allocator`, pwm-fan `cur_state=4`, `pwm1=255` at 25 °C; after,
`pwm1=32` at 27 °C idle. A temporary DTB with trips at 28/32/34/36 °C ramped
`pwm1` 128 → 192 → 255 as the temperature rose and stepped back to 64 when it
cooled, proving the notifier path. Under 8-core CPU load the SoC only reaches
about 38–40 °C, below the 45 °C first trip, so the fan stays at the floor;
GPU/decode loads still need watching.

The new DTB was installed live at
`/usr/lib/linux-image-6.1.43+/rockchip/rk3588-rock-5-itx.dtb` (the pre-fix DTB
is kept as `.orig`). The original `1.0.0` artifact was not rebuilt; a separate
copy with only the fan-fix DTB replaced, otherwise identical (same inode and
block counts, SSH masked, root locked, app 1.0.0), was produced as
`unplugged-rock5itx-1.0.0-source-20261205-fanfix.img`. The current build
carries the fix directly from the board DTS patch.

A debug build of the image with key-only root SSH and the fan-fix DTB is
produced with `SSH_AUTHORIZED_KEY=<key.pub>` on `build-image.sh`; see the
[board guide](../boards/rock5itx.md). Debug images are for the bench only;
do not distribute them.

## Dolby Vision / LLDV investigation

The latest live Apple TV input on the earlier image reported 4K24, BT.2020,
PQ and HDR10. The receiver's capture classification is heuristic; 10-bit
BT.2020/PQ is not by itself proof that LLDV is absent or present. The VP
capture path receives an already processed HDMI picture and does not apply
the file-playback DV RPU/MMR LUT. The receiver does not expose the original
file's Dolby Vision profile or HDR10+ dynamic metadata.

The built-in HDR EDID in the CM3588 and Radxa kernel source trees was compared
and found **byte-identical**. It advertises PQ/HDR but has no Dolby vendor
block. An earlier suggestion that a *difference* between those default EDIDs
explained the problem was premature. This does not establish the active EDID
presented to the Apple TV: an external splitter/EDID emulator or runtime
override can change negotiation. The actual live receiver EDID and upstream
HDMI chain were not captured because SSH refused connections.

Do not relabel HDR10 as Dolby Vision to make the UI appear correct. Obtain
read-only diagnostic access, identify the Apple TV HDMI chain and source
settings, read the active receiver EDID, and compare with the known-working
CM3588 configuration. Then validate negotiation, receiver metadata, picture
quality and LLDV processing on hardware before advertising support. HLG lacks
a dedicated capture transfer path, and HDR10+ dynamic metadata is not
processed; neither is qualified by the current work.

## Next steps

1. Preserve and review the dirty worktree; capture a complete build/source
   manifest and run a genuinely clean build using the final package lock.
2. With explicit approval, flash the `1.0.0` image to a **separate** card
   and verify the write. Flashing erases the selected card. The image has
   SSH disabled, so arrange an approved local/diagnostic access method
   before testing.
3. Boot the exact image and test display, input capture and mode changes,
   long-duration drop counters, SDR/HDR10 color, audio, web UI, CPU/GPU
   telemetry, Ethernet, both supported Wi-Fi adapters, signed updates and
   reboot persistence. Record which tests pass and which hardware was used.
   Confirm the `mem=4G` cap took effect (`MemTotal` ≈ 3.9 GiB in
   `/proc/meminfo`, also in the diagnostics bundle's `display.txt`) and that
   the 4K renderer still runs under the 1 GiB CMA pool.
4. Resolve the LLDV/EDID investigation above and separately qualify NV15,
   HDR10+, HLG, and claimed Dolby Vision workflows. Do not infer support
   from an HDR label or a successful image build.
5. Verify release licences/notices and only then consider a commit, merge or
   production release. No board reboot or flashing was performed during
   this handoff.
