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

## Repository layout

```
native/
  rk3588/                     shared RK3588 layer
    prepare-sysroot.sh        vendor rootfs -> clean cross-build sysroot
    build-sdk.sh              FFmpeg-rockchip, libplacebo, mpv, vo_zion,
                              renderer and shell
    patches/common/           SoC/vendor kernel patches every board applies
    image/                    image files shared by boards (sudoers)
  boards/
    rock5itx/                 board profile (see below)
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
   `native/rk3588/patches/common/*.patch` then `native/boards/<id>/patches/*.patch`,
   apply the board config, build `Image`, the board DTB and modules, install
   the Realtek 8821cu module, and validate module compression (XZ/CRC32) and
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