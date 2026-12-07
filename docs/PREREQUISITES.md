# Build prerequisites

This page separates what is common to every RK3588 image from what each board
adds. Build commands are in [BUILD.md](BUILD.md); per-board guides are in
[boards/](boards/).

## Host base

| Item | Requirement |
|---|---|
| OS | Ubuntu 24.04 on x86-64, or WSL2 with Ubuntu 24.04 |
| User | a normal user with passwordless `sudo` (loop mounts, image ownership) |
| Kernel | loop devices and `mount` usable by the host or WSL kernel |
| Disk | 40–60 GiB free per clean build; the image itself is 8–12 GiB |
| Network | Ubuntu archive/snapshot, GitHub, and the pinned vendor URLs |
| Architecture | x86-64 for cross builds; the CM3588 legacy native SDK needs ARM64 Ubuntu 24.04 |

The host is **not** the target root filesystem. The target is the pinned
FriendlyElec Noble rootfs (ROCK 5 ITX / Orange Pi 5 Plus) or the FriendlyElec
CM3588 base. The CM3588 native SDK path additionally expects an ARM64 Ubuntu
24.04 environment.

## Common host packages (cross-image builds)

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential git make meson ninja-build pkg-config \
  gcc-aarch64-linux-gnu g++-aarch64-linux-gnu qemu-user-static \
  device-tree-compiler \
  curl wget rsync xz-utils tar \
  dpkg openssh-client openssl \
  util-linux e2fsprogs \
  android-sdk-libsparse-utils \
  python3 python3-setuptools
```

| Package | Why |
|---|---|
| `build-essential`, `git`, `make`, `meson`, `ninja-build`, `pkg-config` | source/SDK builds |
| `gcc-aarch64-linux-gnu`, `g++-aarch64-linux-gnu` | AArch64 cross compiler |
| `qemu-user-static` | `qemu-aarch64-static` chroot dependency checks |
| `device-tree-compiler` | `dtc` for the board DTB |
| `curl`, `wget`, `rsync`, `xz-utils`, `tar` | pinned source and package fetch/extract |
| `dpkg` | `dpkg-deb` for sysroot packages |
| `openssh-client` | `ssh-keygen` for image host keys/SSH setup |
| `openssl` | release-key fingerprint and update checks |
| `util-linux`, `e2fsprogs` | `losetup`, `mountpoint`, `mkfs.ext4`, `e2fsck` |
| `android-sdk-libsparse-utils` | `simg2img` / `img2simg` |
| `python3`, `python3-setuptools` | image assembly scripts |

### Board host extras

| Board | Extra host packages |
|---|---|
| CM3588 | `pigz`, `parted`, `mtools` (`mcopy`); `cmake` for the native SDK |
| ROCK 5 ITX | `gdisk` (`sgdisk`) |
| Orange Pi 5 Plus | none beyond the common set |

```sh
# CM3588 image assembly (+ native SDK)
sudo apt-get install -y --no-install-recommends pigz parted mtools cmake
# ROCK 5 ITX image
sudo apt-get install -y --no-install-recommends gdisk
```

The cross build does **not** install target libraries on the host; they come
from the sysroot built from
[`native/rk3588/ubuntu-build-packages.lock`](../native/rk3588/ubuntu-build-packages.lock).

### Legacy CM3588 native SDK

Only needed when building the CM3588 SDK on an ARM64 Ubuntu 24.04 environment
rather than using a prebuilt/hybrid SDK. [`sdk/deps.sh`](../sdk/deps.sh) is
the authoritative package list: FFmpeg/Rockchip MPP/RGA, libplacebo, mpv with
Wayland/ALSA/audio/subtitle libraries, and `v4l-utils`. Do not install these
on an x86-64 cross host.

### Preflight

- `bash scripts/check-host-deps.sh` checks the common tools. Pass the board
  (`cm3588`, `rock5itx`, `opi5plus` or `all`) to add its extras; for example
  `bash scripts/check-host-deps.sh cm3588`.
- `bash scripts/check-deps.sh` checks the CM3588 external inputs. Set
  `SD_FUSE`, `KERNEL_SRC`, `SYSROOT`, `SDK_PREFIX`, `SDK_TGZ` and `APP_TGZ`.
- Each `build-image.sh` verifies its own pinned input hashes before the long
  stages start.

## Common source and input pins

| Input | Location | Used by |
|---|---|---|
| FriendlyElec Noble rootfs | `VENDOR_NAME`/`VENDOR_URL`/`VENDOR_SHA` in the board `board.conf` | ROCK 5 ITX, Orange Pi 5 Plus |
| FFmpeg-rockchip, libplacebo, mpv | [`sdk/versions.env`](../sdk/versions.env) commit SHAs | all SDK builds |
| Shell/renderer sources and patches | `native/shell`, `native/render`, `sdk/patches` | all images |
| Target build packages | [`native/rk3588/ubuntu-build-packages.lock`](../native/rk3588/ubuntu-build-packages.lock) | cross sysroot |
| Release public key | [`native/shell/release_pub.pem`](../native/shell/release_pub.pem) | all images |
| Host package set | this page | all cross builds |

The vendor rootfs, boot region, firmware, Mali userspace and OS packages are
pinned binaries, not built from source here.

## Per-board prerequisites

### FriendlyElec CM3588

| Item | Value |
|---|---|
| Kernel | `friendlyarm/kernel-rockchip` @ `30d3e1c2470a7282f37b96fdd4354314dda69aa3` |
| sd-fuse | `friendlyarm/sd-fuse_rk3588` @ `430f0c09ff7ce75f25eb21185c28016c27d660c1` |
| Base/boot | FriendlyElec CM3588 minimal Noble base and boot artifacts |
| SDK/app | verified `sdk.tgz` and `app.tgz`; native SDK needs `sdk/deps.sh`; matching `8821cu.ko` |
| Toolchain | ARM64 Ubuntu 24.04 for the native SDK; x86-64 + cross toolchain + pigz/parted/mtools for image assembly |
| Check | `scripts/check-deps.sh` with the environment above; `scripts/check-host-deps.sh cm3588` for host extras |
| Build | [boards/cm3588.md](boards/cm3588.md) |

### Radxa ROCK 5 ITX

| Item | Value |
|---|---|
| Kernel | `radxa/kernel` @ `3e26818dcaaac53f3d21d1de4cae17b1566c8ff4` |
| Boot | Radxa rsdk-b3 `rock-5-itx_bookworm_kde_b3.output.img.xz` |
| Wi-Fi | Realtek 8821cu driver @ `bda65aac150d2cde0df9603206eec23a6f3b77c4` + MT7612U config |
| Rootfs | FriendlyElec Noble archive |
| Toolchain | x86-64 cross host (common list above) + `gdisk` (`sgdisk`) |
| Build | `native/boards/rock5itx/build-image.sh`; [boards/rock5itx.md](boards/rock5itx.md) |

### Orange Pi 5 Plus

| Item | Value |
|---|---|
| Kernel | `orangepi-xunlong/linux-orangepi` @ `f6eedab0cbe9b4be3f855661a0a7e7008812d40a` |
| Boot | Orange Pi 5 Plus 1.2.2 vendor image: first 30 MiB boot head plus `/boot` `uInitrd`/`initrd`/`boot.scr`/`boot.cmd` |
| Wi-Fi | rtw89 firmware `rtw8852b_fw.bin` (in-kernel driver) |
| Rootfs | FriendlyElec Noble archive |
| Toolchain | x86-64 cross host (common list above) |
| Build | `native/boards/opi5plus/build-image.sh`; extraction details in [boards/opi5plus.md](boards/opi5plus.md) |

## Common vs board-specific

| Component | Common | CM3588 | ROCK 5 ITX | Orange Pi 5 Plus |
|---|---|---|---|---|
| Ubuntu 24.04 host + cross toolchain | yes | image assembly only | yes | yes |
| Host extras | — | pigz, parted, mtools, cmake | gdisk (sgdisk) | — |
| ARM64 native SDK environment | — | yes (legacy/native SDK) | — | — |
| FriendlyElec Noble rootfs | shared input | separate FriendlyElec base | yes | yes |
| FFmpeg/libplacebo/mpv pins | yes | yes | yes | yes |
| Release public key | yes | yes | yes | yes |
| Kernel source/commit | — | FriendlyElec | Radxa | Orange Pi |
| Boot region/files | — | FriendlyElec | Radxa rsdk-b3 | Orange Pi 1.2.2 |
| Wi-Fi | — | 8821cu | 8821cu | rtw89 |
| Common Radxa kernel patches | — | no | yes | no (`APPLY_COMMON_PATCHES=no`) |
| Board DTS/quirks patch | — | CM3588 | ROCK 5 ITX | Orange Pi |
| SDK/app tarballs | — | yes | cross SDK in the build | cross SDK in the build |
| Final image size | — | ~8.2 GiB | ~7 GiB | ~8 GiB |

## What is not a prerequisite

- A board, serial console or SD card is not needed to **build**; they are
  needed to flash and verify.
- The private update-signing key is not needed to build. The public key ships
  in the image; only the release host holds the private key.
- Target development libraries are not installed on the x86-64 host; they are
  unpacked into the cross sysroot from the pinned package lock.