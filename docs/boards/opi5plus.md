# Orange Pi 5 Plus

RK3588 validation board. The profile is under
[`native/boards/opi5plus/`](../../native/boards/opi5plus/) and follows the same
shared-stage contract as ROCK 5 ITX.

**Status: validation image, not a release.** The 2026-12-06 repatched
`unplugged-opi5plus-1.0.1-validation-4gb.img` (SHA-256
`e2394efff5a560efe3c098eacf7fd3e9de2882152bef10575315fe1711dd6e2a`) boots the
Unplugged Home; the Unplugged boot logos and the centred transition wordmark
are installed. The capability gates in [Gates](#gates) and HDMI RX stability
are still pending. Do not describe an OPi image as release-grade until they
pass on hardware.

The image is release-like: SSH is masked and accounts are locked. Use the web
UI for bench access; the profile has no `SSH_AUTHORIZED_KEY` debug path (the
ROCK 5 ITX one does, but it is not wired here).

## Pins

| Item | Value |
|---|---|
| SoC | RK3588 |
| Kernel | `orangepi-xunlong/linux-orangepi` 6.1.99 @ `f6eedab0cbe9b4be3f855661a0a7e7008812d40a` |
| DTB | `rk3588-orangepi-5-plus.dtb` |
| Bootloader | vendor U-Boot 2017.09, 30 MiB head, MBR partition at sector 61440 |
| Rootfs | FriendlyElec Noble minimal (shared with ROCK 5 ITX) |
| Filesystem | ext4 `^64bit,^metadata_csum,^metadata_csum_seed,^uninit_bg,^orphan_file` (U-Boot 2017.09 cannot read `metadata_csum`) |
| RAM budget | `mem=4G`; `cma=1G`; `RAM=4G` stamp |
| Output | HDMI-A-2 (HDMI1), audio card `rockchiphdmi1` |
| Capture | `rk_hdmirx`, `/dev/video0`; `SH_VIDEO_DEVICE=/dev/video0` |
| Wi-Fi | onboard RTL8852BE (`rtw89`), firmware `rtw8852b_fw.bin` |
| Power | USB-C **5 V / 4 A (20 W)**; a 5 V/2 A (10 W) supply hard-resets under 4K load |
| Fan | stock 2-pin 5 V fan is **not** PWM-controlled; see below |

## Build

A full source build uses the shared sysroot/SDK stages:

```sh
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_HEAD="$HOME/inputs/opi5plus/opi-sd-head.img" \
BOOT_STAGE="$HOME/inputs/opi5plus/boot" \
FIRMWARE="$HOME/inputs/opi5plus/firmware" \
JOBS=8 bash native/boards/opi5plus/build-image.sh "$HOME/opi5plus-build"
```

The work directory must not exist. Inputs are not in the repository:

- **Rootfs:** the FriendlyElec Noble archive (`VENDOR_URL`/`VENDOR_SHA` in
  `board.conf`).
- **Boot head:** the first 30 MiB of the Orange Pi 5 Plus 1.2.2 vendor image
  (`dd if=<vendor>.img of=opi-sd-head.img bs=512 count=61440`).
- **Boot stage:** the vendor `/boot` files `uInitrd-6.1.99-rockchip-rk3588`,
  `initrd.img-6.1.99-rockchip-rk3588`, `boot.scr` and `boot.cmd`.
- **Firmware:** `rtw89/rtw8852b_fw.bin` (vendor image or linux-firmware).

`board.conf` pins the boot-head and boot-file hashes; `assemble-image.sh`
verifies them. The 2026-12-05 validation image reused the board-independent
ROCK 5 ITX 1.0.1 SDK (`SDK=/path/to/rock5itx-1.0.1-build/sdk`) and compiled
only the OPi kernel. The from-scratch SDK path is wired but has not been
exercised end-to-end; record a clean build before calling it proven.

The output is
`image/unplugged-opi5plus-1.0.1-validation-4gb.img` plus `SHA256SUMS`.

| Current validation image | Value |
|---|---|
| SHA-256 | `e2394efff5a560efe3c098eacf7fd3e9de2882152bef10575315fe1711dd6e2a` |
| Size | 8,589,934,592 bytes (8 GiB) |
| Offline checks | `verify-image.sh` 30/30 |

```sh
bash native/boards/opi5plus/verify-image.sh <image> [kernel-build] [sdk-build]
```

Inputs are pinned in `board.conf`: the vendor rootfs archive, the 30 MiB boot
head, and the vendor `uInitrd`/`initrd`/`boot.scr`/`boot.cmd`. The Unplugged
1280×720 boot and kernel logos are installed from the shared
`native/cm3588/image/` bitmaps instead of the vendor splash. The shell's
centred transition wordmark is the shared
`native/shell/www/assets/wordmark-brand.png`. The build verifies every hash
before writing the image.

## Boot

U-Boot 2017.09 reads `boot.scr`, imports `orangepiEnv.txt`, loads `uInitrd`,
`Image` and `dtb/rockchip/rk3588-orangepi-5-plus.dtb`, and boots the extlinux-
free vendor chain. The image writes:

```
verbosity=1
bootlogo=true
extraargs=cma=1G mem=4G plymouth.enable=0
overlay_prefix=rk3588
fdtfile=rockchip/rk3588-orangepi-5-plus.dtb
rootdev=UUID=<rootfs uuid>
rootfstype=ext4
```

Do not add `console=` to `extraargs`; `boot.cmd` already sets `console=both`
(`ttyS2,1500000` and `tty1`). Do not reformat the rootfs with `metadata_csum`.

## Fan

The stock fan is a 2-pin 5 V fan on a header with 5 V and GND only. No
`cooling-levels` value can change its speed. PWM3 is on the 40-pin header,
physical pin 7. Software control requires a 4-wire 5 V fan wired to pin 7; the
DTS already sets a 12.5% floor (`cooling-levels = <32 ...>`) and 20 kHz. The
ROCK 5 ITX fan fix does not transfer to the onboard header.

## Wi-Fi

The onboard RTL8852BE uses the in-kernel `rtw89` driver. The build installs the
pinned `rtw89` firmware and does not apply the ROCK 5 ITX RTL8821CU patch or
`8821cu.conf`. The `unplugged-wifi-watchdog` unit is not installed on this
board.

## Audio and output

HDMI-A-2 (HDMI1) is the default; `asound.conf` and the service drop-in use
`rockchiphdmi1`. For HDMI-A-1 change `AUDIO_DEVICE`, `AUDIO_PCM_DEVICE` and the
card defaults in `asound.conf` to `rockchiphdmi0`.

The lab kernel already carries the HDMI audio/HBR/CTS and IEC958 passthrough
changes. They are isolated in `patches/0003-opi5plus-hdmi-audio.patch` and were
not re-ported as new work for this validation image.

## Power

The board is powered over USB-C and needs **5 V / 4 A (20 W)**. A 5 V/2 A
(10 W) adapter caused hard resets with no shutdown entry, panic or ramoops
under 4K playback; with a compatible supply the board stopped resetting. A
standard USB-C PD charger typically provides only 5 V/3 A (15 W), which is
below the board's rating. Use the dedicated 5 V/4 A USB-C adapter; do not use
a PD trigger set above 5 V.

## Update signing

The image carries `/etc/unplugged/release_pub.pem` (DER SHA-256
`bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a`), the same
trust anchor as CM3588 and ROCK 5 ITX. The private key never exists on the
board; sign the channel manifest with the matching release key. See
[BUILD.md](../BUILD.md#update-signing).

## Gates

Pass these on the exact image before calling it release-grade:

1. **G1 — 10-bit HDR capture.** `v4l2-ctl -d /dev/video0 --list-formats-ext`
   shows NV20/NV15; `--query-dv-timings` locks at 3840×2160p50; capture runs
   with no DMA errors; `capture_stats` increments.
2. **G2 — VP picture.** The processed 4K50 HDR10 picture is confirmed on the
   panel.
3. **G3 — DV P7 FEL.** A known DV P7 FEL title plays with BL+EL composition.
4. **Stability.** The HDMI RX does not tear down on a steady signal. The lab
   VMON same-timing filter is included, but it is not yet proven to eliminate
   the ~4.9 s relock.

## Verification

The offline gates are in `verify-image.sh` (30 checks including the boot
logos and the transition wordmark):

```sh
bash native/boards/opi5plus/verify-image.sh <image> [kernel-build] [sdk-build]
```

Runtime spot checks:

```sh
cat /proc/cmdline                      # mem=4G, cma=1G
cat /etc/unplugged-release             # HW=OPI5PLUS, RAM=4G, CAPS=EXPERIMENTAL
cat /sys/class/hdmirx/hdmirx/capture_stats
cat /sys/class/hwmon/hwmon*/name       # pwmfan
cat /sys/class/hwmon/hwmon*/pwm1       # 32 at idle with a 4-wire fan
lsmod | grep rtw89
cat /sys/class/net/wlan0/operstate
```

The fan `pwm1` value changes only with a 4-wire fan on header pin 7; the stock
fan is not controlled.

## Traps

- U-Boot 2017.09 cannot read `metadata_csum` ext4. Keep the vendor feature set.
- The app opens `SH_VIDEO_DEVICE`; this profile sets `/dev/video0`. The lab's
  `/dev/video20` udev shim is not used.
- Plymouth holds `/dev/dri/card0`; the image disables it in `extraargs` and
  kills a residual `plymouthd` before `unplugged.service`.
- Never power-cycle the board; use `systemctl reboot` / `poweroff`.
- The vendor head and boot files are pinned binaries, not built from source.
- The validation image masks SSH and ships no host keys. Use the web UI; this
  profile has no debug-SSH build path.
- The transition screen brand is
  `/home/pi/shell/www/assets/wordmark-brand.png`. A missing file logs
  `shell: brand art not found` and leaves the screen without the centred
  wordmark. The boot splash uses the shared 1280×720 `logo.bmp`; the vendor
  splash was 800×480, so U-Boot display compatibility is only proven on boot.