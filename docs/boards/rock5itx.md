# Radxa ROCK 5 ITX

RK3588 board profile for the Unplugged image. Device owners should use the
[setup guide](../../README.md); this page covers building and verifying the
image. See the [build index](../BUILD.md) for the shared model.

**Status:** images have been built and booted on the board, with 4K display,
HDMI capture, the web UI and CPU/GPU telemetry exercised. The fan-control fix
and the 4 GB RAM cap are in the current profile. This is not yet a fully
hardware-qualified release: see [Known limitations](#known-limitations).

## Inputs and pins

All values live in [`board.conf`](../../native/boards/rock5itx/board.conf) and
are checked by the stages.

| Input | Pin |
|---|---|
| Radxa kernel | `https://github.com/radxa/kernel.git` at `3e26818dcaaac53f3d21d1de4cae17b1566c8ff4` |
| Realtek 8821cu driver | `https://github.com/morrownr/8821cu-20210916.git` at `bda65aac150d2cde0df9603206eec23a6f3b77c4` |
| FriendlyElec Noble archive | [`ubuntu-noble-minimal-arm64-images-20280806.tgz`](https://downloads.friendlyelec.com/os-images/rk3588/images/ubuntu-noble-minimal-arm64-images-20280806.tgz), SHA-256 `ebed81a933400550ea6aa17ceb18e640a373fc737a9b314923e6c401001627f9` |
| Radxa ROCK 5 ITX boot image (rsdk-b3) | [`rock-5-itx_bookworm_kde_b3.output.img.xz`](https://github.com/radxa-build/rock-5-itx/releases/download/rsdk-b3/rock-5-itx_bookworm_kde_b3.output.img.xz), SHA-256 `3b31837f0845aca54567402f00d5a470b2afe5f7fce8418f79c7af176641ae90` |
| FFmpeg-rockchip / libplacebo / mpv | pinned in [`sdk/versions.env`](../../sdk/versions.env) |
| Release public key | [`native/shell/release_pub.pem`](../../native/shell/release_pub.pem), DER SHA-256 `bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a` |

Kernel release is `6.1.43+`. The vendor rootfs and boot region are binary
inputs, not source-built here.

## Build

Prerequisites are in the [build index](../BUILD.md#prerequisites). The two
vendor inputs are passed as paths; the work directory must not exist.

```sh
export WORK="$HOME/rock5itx-build"
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_IMAGE="$HOME/downloads/rock-5-itx_bookworm_kde_b3.output.img.xz" \
JOBS=4 bash native/boards/rock5itx/build-image.sh "$WORK"
```

The script runs four stages, each in `$WORK`:

1. `kernel` — `native/boards/rock5itx/build-kernel.sh`: checks out the pinned
   Radxa kernel, applies `native/rk3588/patches/common/*.patch` (receiver HDR
   capture, counters, UVC/uapi) and then `native/boards/rock5itx/patches/*.patch`
   (board DTS), builds `Image`, `rk3588-rock-5-itx.dtb` and the modules, and
   validates the XZ/CRC32 module compression and the MT7612U/8821cu aliases.
2. `sysroot-build` — `native/rk3588/prepare-sysroot.sh`: extracts the vendor
   rootfs and adds the SHA-256-pinned Ubuntu packages from
   [`ubuntu-build-packages.lock`](../../native/rk3588/ubuntu-build-packages.lock).
   `VENDOR_SHA` is exported by the orchestrator; `PACKAGE_CACHE` may point at
   a verified package directory.
3. `sdk` — `native/rk3588/build-sdk.sh`: cross-builds FFmpeg-rockchip,
   libplacebo, the renderer, mpv with `vo_zion`, and the shell.
4. `image` — `native/boards/rock5itx/assemble-image.sh`: verifies every input,
   assembles the image, runs the offline gates, and writes
   `image/unplugged-rock5itx-source-7gb.img` plus `SHA256SUMS`.

The image takes its application version from
[`native/shell/version.txt`](../../native/shell/version.txt); check it before
assembling a release.

To build a bench-only debug image with key-only root SSH:

```sh
SSH_AUTHORIZED_KEY="$HOME/.ssh/board.pub" \
  bash native/boards/rock5itx/build-image.sh "$WORK"
```

It installs the key for root, generates host keys, and enables `ssh.service`
with password authentication off. Never distribute a debug image; the release
image masks SSH, ships no host keys and locks the accounts.

### Current 1.0.1 candidate

| Item | Value |
|---|---|
| Build output | `image/unplugged-rock5itx-source-7gb.img` |
| Release artifact | `unplugged-rock5itx-1.0.1-20261205-4gb.img` |
| SHA-256 | `e5d0e6c799350ba69c333623ea295c0b73029b3f53ab9bd7c805a04ce4960321` |
| Status | offline-verified; hardware test of the exact artifact pending |

The 1.0.1 image predates the shared
`native/shell/www/assets/wordmark-brand.png` used by the shell's centred
transition screen, so that artifact has no transition wordmark. Rebuild from
the current branch to include it.

## What the image contains

- Boot region: the first 332 MiB of the pinned Radxa image. The root partition
  starts at sector 679936 and carries GPT attribute bit 2 (bootable). The
  assembler repairs the backup GPT; warnings during the repair are expected,
  but the final `sgdisk -v` must pass.
- Kernel `6.1.43+`, the board DTB, and modules compressed with XZ/**CRC32**.
  CRC64 modules failed to load on an earlier board image.
- `extlinux.conf` and the DTB live on the **root** partition; the bootloader
  reads them from there. Replacing
  `/usr/lib/linux-image-6.1.43+/rockchip/rk3588-rock-5-itx.dtb` is enough to
  change the device tree on an existing card.
- Command line: `root=PARTUUID=... rootwait rw console=ttyFIQ0,1500000n8
  console=tty1 earlycon coherent_pool=2M irqchip.gicv3_pseudo_nmi=0 mem=4G`.
- RAM is capped to 4 GiB to match the CM3588 product budget on a 24 GiB
  module. `mem=` limits total memblock memory; the board DTS still reserves a
  1 GiB CMA pool, so expect roughly 3 GiB usable. Remove `mem=4G` to use the
  full module.
- Release stamp: `HW=ROCK5ITX`, `RAM=4G`, `CAPS=EXPERIMENTAL`,
  `BUILD=SOURCE`.
- HDMI capture uses `/dev/video0` via `SH_VIDEO_DEVICE`; audio uses
  `rockchiphdmi1`; the performance cpufreq governor and the MT7612U/8821cu
  support are installed.

## Fan control

The 4-pin fan header is driven by `pwm-fan` on `pwm14`. The default vendor
device tree mapped the fan into the `soc-thermal` cooling maps, but
`soc-thermal` runs the `power_allocator` governor, which only drives cooling
devices that implement power-actor operations. `pwm-fan` implements none, so
the fan stayed at the 255 (full speed) the driver writes at probe, regardless
of temperature.

The board DTS now drives the fan from the Rockchip system monitor instead:

- `rockchip,temp-trips = <45000 1 52000 2 58000 3 64000 4>` — 25 / 50 / 75 /
  100 % at 45 / 52 / 58 / 64 °C, polled every 200 ms.
- `cooling-levels = <32 64 128 192 255>` — level 0 is a 12.5 % floor, because
  a disabled PWM line floats and 4-wire fans then run at full speed.
- PWM period 20 kHz (the 25 kHz-class signal 4-wire fans expect).
- The fan-only cooling maps were removed from `soc-thermal`.

Verified on hardware: before the fix, `pwm1=255` and `cur_state=4` at 25 °C
under `power_allocator`; after, `pwm1=32` at 27 °C idle. A temporary DTB with
trips at 28/32/34/36 °C ramped `pwm1` 128 → 192 → 255 as the temperature rose
and stepped back to 64 as it cooled. Eight-core CPU load only reaches about
38–40 °C, below the 45 °C first trip, so the fan stays at the floor there;
watch GPU/decode loads.

## Verification checklist

1. `MemTotal` ≈ 3.9 GiB and `CmaTotal` = 1 GiB in `/proc/meminfo` (also in
   the diagnostics bundle's `display.txt`). Confirm the 4K Home/VP picture
   still comes up under the cap.
2. Fan: `pwm1` in `/sys/class/hwmon/hwmon*/pwm1` (the `pwmfan` device) reads
   32 at idle, and rises with temperature under a real 4K/GPU workload.
3. Display: 4K output, mode changes, and the VP/player switch.
4. Capture: `v4l2-ctl -d /dev/video0 --get-fmt-video`; a 4K50/4K60 source;
   10-bit NV20 or NV15 only if the common receiver patch is in the kernel.
5. Long-run capture drop counters and repeated mode switches.
6. SDR/HDR10 colour on a known source; audio over HDMI; Ethernet and Wi-Fi;
   signed updates; reboot persistence.
7. `mem=4G` is applied by the image, not by the card's vendor boot args.

## Known limitations

- The 4 GB cap was added on 2026-12-05 and is applied by the current images;
  its `MemTotal` must be confirmed on the target.
- NV15 (10-bit 4:2:0) capture is implemented but has not been hardware-
  validated. NV20 (10-bit 4:2:2) was exercised with one HDR10 source.
- HLG has no dedicated capture transfer path; HDR10+ dynamic metadata is not
  processed; the BT.2020/depth signal classification is still a heuristic.
- Dolby Vision over HDMI (LLDV/EDID negotiation) remains open; the receiver
  does not expose the file's DV profile or dynamic metadata. Do not relabel
  HDR10 as Dolby Vision.
- MT7612U hardware has not been tested; the Realtek `0bda:c820` adapter has.
- The ALSA configuration was checked offline, not by long playback.
- The 1.0.1 candidate was built from a clean workspace with the pinned inputs
  and the final package lock. Treat it as a build candidate until a boot test
  of the exact artifact is recorded.

## Hardware notes

- The GPU devfreq node is `fb000000.gpu-mali` on this board (the CM3588 uses
  `fb000000.gpu`); telemetry handles both and reports `-1`/`—` when absent.
- The receiver is `/dev/video0`. Device numbering can change; check it on the
  target.
- The pinned Radxa commit already contains the HDMI colorimetry fix
  (`AVI_COLORIMETRY`, BT.601/709). The old standalone
  `hdmirx-colorimetry.patch` is superseded and must not be applied.
- [`patches/legacy/`](../../native/boards/rock5itx/patches/legacy/) holds the
  original combined kernel port for provenance; it is not part of the build.