# Handoff: Orange Pi 5 Plus 1.0.1 validation image

Date: 2026-12-05. This records the decisions and the first 1.0.1-based
validation image for the Orange Pi 5 Plus, built from the new `opi5plus`
board profile on a local branch.

Read together with [BUILD.md](../BUILD.md) and
[boards/opi5plus.md](../boards/opi5plus.md). The earlier
[HANDOFF-2026-12-05-BOARD-PROFILES-1.0.1.md](HANDOFF-2026-12-05-BOARD-PROFILES-1.0.1.md)
records the ROCK 5 ITX/CM3588 1.0.1 work.

> Post-handoff update (2026-12-07): all three board images have been tested.
> The current OPi artifact is `unplugged-opi5plus-1.0.1-4gb.img`, SHA-256
> `2d5978c2b062f37db5378822398e1f6ad2437532eaa490fe946cc24f82985d9a`; the
> validation wording below is the historical record.

## Decisions

- **Validation image first.** The OPi image is `CAPS=EXPERIMENTAL`; it is not a
  release until the capability gates pass on hardware.
- **4 GB clamp:** `mem=4G` and `RAM=4G`.
- **HDMI1:** HDMI-A-2 is the default output (`rockchiphdmi1`). HDMI-A-1 needs
  `rockchiphdmi0` in the service drop-in and `asound.conf`.
- **Vendor U-Boot 2017.09 retained.** The rootfs uses the vendor ext4 feature
  set; do not add `metadata_csum` or `64bit`.
- **OPi only.** CM3588 stays on its sd-fuse pipeline; no CM3588 audio port was
  added. The lab kernel already carries the HDMI audio/HBR/CTS and IEC958
  changes, isolated in `0003-opi5plus-hdmi-audio.patch`.

## Status at handoff

- Branch `rk3588/opi5plus-board`, based on `rk3588/rock5itx-board` at
  `330bd13`. Working tree has the profile and this handoff; **not pushed**.
- Kernel built from the pinned Orange Pi 6.1.99 tree.
- Validation image built and verified **offline only**. It has not been
  flashed or booted.

## Artifact

| Item | Value |
|---|---|
| Image | `unplugged-opi5plus-1.0.1-validation-4gb.img` |
| Size | 8,589,934,592 bytes (8 GiB) |
| SHA-256 | `e2394efff5a560efe3c098eacf7fd3e9de2882152bef10575315fe1711dd6e2a` |
| Kernel Image | SHA-256 `52b64f96f5962a846268f675d65497067971023c13e5081eb10ebcacf852ac17` |
| DTB | SHA-256 `f4deaf47da025f7784b7d39b10dac1d5b121b8920dd06d862ae0e26fe7ec7f4b` |
| SDK | ROCK 5 ITX 1.0.1 build (mpv `12e84bca…`, renderer `d89aecd2…`, shell `2ea628ca…`) |

Build host path: `/home/builder/opi5plus-1.0.1-validation/image/`.

The first assembly installed the Orange Pi vendor splash
(`logo.bmp` 800×480, `boot.bmp` 320×240). The image was repatched in place with
the shared Unplugged 1280×720 brand bitmaps from
`native/cm3588/image/boot-logo.bmp` and `boot-logo-kernel.bmp`, and with the
centred transition wordmark `native/shell/www/assets/wordmark-brand.png`.
The SHA above is the final patched artifact.

## Profile and build

`native/boards/opi5plus/` follows the ROCK 5 ITX contract:

- `board.conf` — OPi kernel pin `f6eedab0…`, vendor rootfs, 30 MiB vendor boot
  head, boot files, 8 GiB geometry, `mem=4G cma=1G`, HDMI1, rtw89.
- `kernel.config` — the vendor `/boot/config-6.1.99-rockchip-rk3588`.
- `patches/0001-opi5plus-dts.patch` — receiver enable and 12.5% fan floor.
- `patches/0002-opi5plus-hdmirx.patch` — HDR capture, NV20/NV15, HDR metadata,
  capture counters, sticky `AUDIO_OFF`, VMON same-timing filter.
- `patches/0003-opi5plus-hdmi-audio.patch` — lab HDMI audio/HBR/CTS and IEC958
  passthrough (kept separate).
- `build-kernel.sh`, `assemble-image.sh`, `build-image.sh`, `verify-image.sh`.

Build command used:

```sh
VENDOR="$HOME/cm3588/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_HEAD="/mnt/c/code/opi5plus-lab/bootstage/opi-sd-head.img" \
BOOT_STAGE="/mnt/c/code/opi5plus-lab/bootstage" \
FIRMWARE="/mnt/c/code/opi5plus-lab/firmware" \
SDK="$HOME/rock5itx-1.0.1-build/sdk" \
JOBS=8 bash native/boards/opi5plus/build-image.sh "$HOME/opi5plus-1.0.1-validation"
```

The full pipeline was not used for the kernel stage; the kernel was built
first, `Image`/DTB staged at the kernel build root, then `assemble-image.sh`
was run with the reused SDK.

## Build traps paid for

- **The vendor tree is not `O=` clean.** `mali_csffw.bin` is incbined with a
  source-relative path, and the bundled `rtl8189es` driver cannot find
  `drv_types.h` under an out-of-tree build. Build in-tree into the disposable
  work directory, as the vendor and lab do.
- **Kernel Image hashes are not reproducible across builds** because
  `compile.h` embeds the build timestamp. Compare the DTB and source, not the
  Image hash, to a previous build.
- **U-Boot 2017.09 cannot read `metadata_csum`/`64bit`.** The assembler uses
  `^64bit,^metadata_csum,^metadata_csum_seed,^uninit_bg,^orphan_file`.
- **The app uses `/dev/video0` via `SH_VIDEO_DEVICE`.** Do not install the
  lab's `/dev/video20` udev shim.
- **Plymouth holds `/dev/dri/card0`.** `plymouth.enable=0` and the `pkill`
  drop-in are both installed.
- **The stock fan is not PWM-controlled.** The DTS floor only matters with a
  4-wire fan on 40-pin pin 7.
- **Vendor boot logos.** The first profile installed the Orange Pi vendor
  `logo.bmp`/`boot.bmp`. The profile now installs the shared Unplugged
  1280×720 bitmaps (`BOOT_LOGO_SRC`/`BOOT_KERNEL_LOGO_SRC`); the validation
  artifact was repatched, so its hash is `e2394eff…`, not `5af5daa1…`.
- **Transition wordmark.** `status_frame()` loads the centred brand from
  `/home/pi/shell/www/assets/wordmark-brand.png`. The new board profiles
  copied only the web `wordmark.png`, so the transition screen had no logo.
  The shared 39 KB `wordmark-brand.png` is now in
  `native/shell/www/assets/`, pinned by `BRAND_ART_SHA` and checked by the
  image verifier; the validation image was repatched with it.

## Offline verification

`verify-image.sh` passed 30 checks: boot files, 1.0.1 app, the centred
transition wordmark, SDK renderer/mpv, rtw89 module/firmware, `/dev/video0`,
`rockchiphdmi1`, `RAM=4G`, `CAPS=EXPERIMENTAL`, `pi` user, masked SSH and no
host keys, empty machine-id, EDID service, caps drop-in, Plymouth off, the
Unplugged 1280×720 boot and kernel logos, `mem=4G`, `cma=1G`, matching fstab
UUID, and byte-identical Image/DTB/shell/renderer against the build outputs.
Rootfs: 3.5 GiB used, 4.0 GiB free.

## Not proven

- **Boot.** User-confirmed on the validation image: the Home and transitions
  run. The boot-logo/wordmark repatch is in the current artifact; the repatched
  image itself has not been reflashed for a fresh boot test.
- **Logo display.** Neither the Unplugged 1280×720 boot logo nor the centred
  transition wordmark has been seen on the panel yet. The vendor boot logo was
  800×480, so the U-Boot size/mode compatibility is unverified until first
  boot.
- **G1 — 10-bit HDR capture.** Not proven on this image.
- **G2 — VP picture.** Not proven on this image.
- **G3 — DV P7 FEL.** Not proven on this image.
- **HDMI RX stability.** The VMON same-timing filter is included but is not
  validated; the ~4.9 s relink may still occur.
- **Fan.** The stock 2-pin fan remains uncontrolled.
- **Audio.** `rockchiphdmi1` is assumed for HDMI-A-2; a different connector
  needs `rockchiphdmi0`.
- **CM3588 audio parity** was deliberately not ported as new work.

## Next

1. Flash the exact image to a separate card; verify the write.
2. Boot and confirm the Home at 4K, `/state` app 1.0.1, `MemTotal` ~3.9 GiB,
   `CmaTotal` 1 GiB.
3. Run G1–G3: NV20/NV15 capture, 4K50 HDR10 VP picture, DV P7 FEL.
4. If the VMON relink still occurs, sample `v4l2-ctl --query-dv-timings` across
   a re-lock and tighten `hdmirx_vmon_same_timing()`; do not mask the IRQ.
5. Only after the gates pass, promote `CAPS`, add the OPi row to the release
   notes and open a PR. Do not push before the hardware test.