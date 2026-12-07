# Building an Unplugged RK3588 image

This is the build index for the Unplugged RK3588 images. Each supported board
has a profile under `native/boards/` and a detailed guide under
[docs/boards/](boards/). Device owners should use the
[setup guide](../README.md); this document is for developers.

The images are **source plus pinned binaries**: the kernel, receiver patches,
SDK, renderer and shell are built here, while the vendor root filesystem,
boot region, firmware and Mali userspace are pinned binary inputs. A successful
build does not by itself prove that the image boots or that every feature
works; test the exact image on the target.

## Supported boards

| Board | SoC | Pipeline | RAM budget | Guide |
|---|---|---|---|---|
| Radxa ROCK 5 ITX | RK3588 | pinned Radxa kernel + FriendlyElec rootfs + Radxa boot region | 4 GiB (`mem=4G`) | [rock5itx.md](boards/rock5itx.md) |
| Orange Pi 5 Plus | RK3588 | pinned Orange Pi 6.1.99 kernel + FriendlyElec rootfs + vendor U-Boot head (**validation**) | 4 GiB (`mem=4G`) | [opi5plus.md](boards/opi5plus.md) |
| FriendlyElec CM3588 | RK3588 | FriendlyElec sd-fuse + vendor images | 4 GiB (`mem=4G`) | [cm3588.md](boards/cm3588.md) |

## Current artifacts

| Board | Artifact | SHA-256 | Status |
|---|---|---|---|
| ROCK 5 ITX | `unplugged-rock5itx-1.0.1-20261205-4gb.img` | `e5d0e6c799350ba69c333623ea295c0b73029b3f53ab9bd7c805a04ce4960321` | 1.0.1 candidate, offline-verified; hardware test pending |
| CM3588 | `unplugged-cm3588-1.0.1-20261205-4gb.img` | `4f91d71b47b9945a658fa7723a3807b2bc6c2e2ad07535ac54aa1381ee920378` | 1.0.1 candidate, hybrid SDK; hardware test pending |
| Orange Pi 5 Plus | `unplugged-opi5plus-1.0.1-validation-4gb.img` | `e2394efff5a560efe3c098eacf7fd3e9de2882152bef10575315fe1711dd6e2a` | validation; boot confirmed, G1–G3 pending |

Artifacts are raw `.img` files; do not xz them for flashing. The filenames and
hashes identify build outputs, not hardware acceptance — see
[docs/handoffs/](handoffs/) for the tests actually run on each board.

## Repository layout

```
native/
  rk3588/                     shared RK3588 layer
    prepare-sysroot.sh        vendor rootfs -> clean cross-build sysroot
    build-sdk.sh              FFmpeg-rockchip, libplacebo, mpv, vo_zion,
                              renderer and shell
    patches/common/           SoC/vendor kernel patches for the Radxa-based profiles
    image/                    image files shared by boards (sudoers)
  boards/
    rock5itx/                 board profile (see below)
    opi5plus/                 Orange Pi 5 Plus validation profile
    cm3588/                   CM3588 patches (its image pipeline is separate)
sdk/                          SDK pins and versions.env
scripts/                      shell/renderer/app cross builds
docs/boards/                  one detailed guide per board
```

A board profile lives in `native/boards/<id>/` and contains only what differs
between boards:

| File | Purpose |
|---|---|
| `board.conf` | kernel repo/commit, DTB name, vendor inputs and hashes, partition geometry, cmdline, runtime env, release stamp |
| `kernel.config` | kernel configuration |
| `patches/*.patch` | board device tree (and board-only quirks) |
| `build-kernel.sh` | applies the common patches, then the board patches, and builds Image + DTB + modules |
| `assemble-image.sh` | assembles the rootfs and image from the pinned inputs |
| `build-image.sh` | runs the full pipeline into a new work directory |

Shared code must not hard-code a board. If a change is needed by more than one
RK3588 board, it belongs in `native/rk3588/` (script or `patches/common/`).

## Build stages

1. **Kernel** — checkout the pinned vendor kernel, apply
   `native/rk3588/patches/common/*.patch` when the profile enables them
   (`APPLY_COMMON_PATCHES`), then `native/boards/<id>/patches/*.patch`, apply
   the board config, build `Image`, the board DTB and modules, install any
   board-specific Wi-Fi module, and validate module compression (XZ/CRC32) and
   aliases. Emits `SHA256SUMS`.
2. **Sysroot** — extract the pinned vendor rootfs, then add the SHA-256-pinned
   Ubuntu build packages from the lock file. This is a build sysroot, not a
   deployable root filesystem.
3. **SDK** — cross-build FFmpeg-rockchip, libplacebo, the renderer, mpv with
   `vo_zion`, and the shell against the sysroot. Emits its own `SHA256SUMS`.
4. **Image** — verify every input hash, lay down the vendor boot region,
   create the root partition, install kernel/DTB/modules and the SDK, install
   the application and services, then run the offline gates and write a raw
   `.img` plus `SHA256SUMS`.

Every stage requires a **new, nonexistent output directory**. Use a dedicated
disposable workspace: the scripts mount, replace and clean files inside it.

## Prerequisites

- x86-64 Ubuntu 24.04 or WSL2 with working loop mounts and passwordless
  `sudo`, several tens of GiB of free disk space, and network access for the
  pinned sources and packages unless a verified package cache is supplied.
- `git`, `make`, an AArch64 cross toolchain, `qemu-aarch64-static`, `meson`,
  `ninja`, `pkg-config`, `rsync`, `simg2img`, `sgdisk`, `e2fsck`,
  `device-tree-compiler`, `openssl` and the other tools each script checks.
- The board inputs, downloaded separately and verified by SHA-256 against
  `board.conf`: the vendor rootfs archive and the vendor boot image.

## Building a board

ROCK 5 ITX, one command:

```sh
export WORK="$HOME/rock5itx-build"
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_IMAGE="$HOME/downloads/rock-5-itx_bookworm_kde_b3.output.img.xz" \
JOBS=4 bash native/boards/rock5itx/build-image.sh "$WORK"
```

Stage by stage, with the same inputs:

```sh
JOBS=4 bash native/boards/rock5itx/build-kernel.sh "$WORK/kernel"
VENDOR_SHA=<sha from board.conf> \
  bash native/rk3588/prepare-sysroot.sh "$VENDOR" "$WORK/sysroot-build"
JOBS=4 bash native/rk3588/build-sdk.sh "$WORK/sysroot-build/sysroot" "$WORK/sdk"
bash native/boards/rock5itx/assemble-image.sh \
  "$VENDOR" "$BOOT_IMAGE" "$WORK/kernel" "$WORK/sdk" "$WORK/image"
```

To build a debug image with key-only root SSH:

```sh
SSH_AUTHORIZED_KEY="$HOME/.ssh/board.pub" \
  bash native/boards/rock5itx/build-image.sh "$WORK"
```

Debug images are for the bench only. Never distribute one; the release image
masks SSH and locks the accounts.

### Orange Pi 5 Plus

The OPi profile reuses the shared sysroot/SDK stages and is a validation
profile; the kernel base is the Orange Pi 6.1.99 tree. Inputs are not in the
repository. Obtain:

- the FriendlyElec Noble rootfs archive (`VENDOR_URL`/`VENDOR_SHA` in
  `native/boards/opi5plus/board.conf`);
- the Orange Pi 5 Plus 1.2.2 vendor image. Extract the **first 30 MiB** as the
  boot head (`dd if=<vendor>.img of=opi-sd-head.img bs=512 count=61440`) and
  the vendor `/boot` files `uInitrd-6.1.99-rockchip-rk3588`,
  `initrd.img-6.1.99-rockchip-rk3588`, `boot.scr` and `boot.cmd` into a
  boot-stage directory;
- `rtw89/rtw8852b_fw.bin` (the vendor image or linux-firmware) in a firmware
  directory.

`board.conf` pins the boot-head and boot-file hashes; the assembler verifies
them. A full source build (omit `SDK`) builds the shared sysroot and SDK:

```sh
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_HEAD="$HOME/inputs/opi5plus/opi-sd-head.img" \
BOOT_STAGE="$HOME/inputs/opi5plus/boot" \
FIRMWARE="$HOME/inputs/opi5plus/firmware" \
JOBS=8 bash native/boards/opi5plus/build-image.sh "$HOME/opi5plus-build"
```

The 2026-12-05 validation image reused the board-independent ROCK 5 ITX 1.0.1
SDK (`SDK=/path/to/rock5itx-1.0.1-build/sdk`) and compiled only the OPi
kernel. A clean OPi end-to-end build from an empty workspace has not yet been
exercised; treat that path as a build candidate until one is recorded. The
image output is `image/unplugged-opi5plus-1.0.1-validation-4gb.img` plus
`SHA256SUMS`; see [opi5plus.md](boards/opi5plus.md) for the image hash and the
30-check verifier.

### FriendlyElec CM3588

The CM3588 keeps the FriendlyElec sd-fuse pipeline and does not use the board
profile stages. It consumes a verified SDK tarball and app tarball and the
FriendlyElec base/boot inputs; follow [cm3588.md](boards/cm3588.md). The
1.0.1 image used the validated 1.0.0 SDK tree with only the new renderer
replaced; a clean SDK rebuild from the shared stages is outstanding.

## Update signing

Every image carries `/etc/unplugged/release_pub.pem`, the Ed25519 public key
that `unplugged-update.sh` uses to verify the signed `release.json`. The
CM3588, ROCK 5 ITX and Orange Pi 5 Plus profiles all install the same key from
`native/shell/release_pub.pem`; its DER SHA-256 fingerprint is
`bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a`.

The private key never exists on a board. Sign the channel manifest with the
matching private key on the release host; a signature from a different key
fails closed at the update step. If the key is ever rotated, replace
`native/shell/release_pub.pem`, rebuild every board image, and reflash before
signing with the new key.

## Adding another RK3588 board

1. Add `native/boards/<id>/` with a `board.conf` copied from an existing
   profile and adjusted: kernel repo/commit, DTB, vendor inputs and hashes,
   boot geometry, cmdline, runtime device paths, release stamp.
2. Add the board device tree patch under `patches/`. Do **not** copy the
   common receiver patches; they are applied from `native/rk3588/patches/common/`.
3. Copy `build-kernel.sh` and `assemble-image.sh` and adjust only what the
   board genuinely changes. Prefer adding a `board.conf` variable over editing
   logic.
4. Verify the patch stack applies in order to the pristine pinned commit, and
   that the DTB builds (`dtc`).
5. Add `docs/boards/<id>.md` and a row in the table above.
6. Run the same gates: input hashes, module aliases, dependency resolution,
   ALSA parse, filesystem check, GPT check, and a boot test of the exact image
   on a separate card.

## Gates before release

1. Record the source commit, upstream revisions, patch hashes, build options,
   dependency versions and the SHA-256 of every input and output.
2. Verify there are no personal settings, network credentials, API keys,
   private signing keys or host keys in the image, and that SSH is masked for
   a release build.
3. Confirm the licence texts, notices and corresponding source for the exact
   binaries; credits and pins alone are not proof of compliance.
4. Flash to a **separate** card, verify the write, and boot and test the exact
   image. Filenames and successful builds are not acceptance tests.
5. Record which hardware was used and which tests passed.

## Provenance caveats

The vendor rootfs, boot region, firmware, Mali userspace and OS packages are
not built from source here. The pinned tags and hashes identify inputs, not a
bit-reproducible build. Until a clean end-to-end rebuild from a fresh
workspace has been verified with the final package lock, treat images as
build candidates and distinguish them from hardware-tested artifacts. The
platform handoffs in [docs/handoffs/](handoffs/) record what was actually
verified on hardware and what remains open.