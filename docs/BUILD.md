# Building a CM3588 image

This guide describes the source and build stages for an Unplugged CM3588 SD
image. It is for developers familiar with Linux image building; device owners
should use the [setup guide](../README.md) instead.

**Status:** a clean, end-to-end rebuild from this checkout has not yet been
verified. The native SDK build needs an ARM64 environment, the image build
needs FriendlyElec inputs, and the application packager needs a prepared board
or equivalent staging environment. Some build inputs and exact versions still
need to be identified. Do not present an image as reproducible or equivalent
to the tested 1.0.0 candidate solely because these steps succeed.

## 1. Prepare the build environment

Use Ubuntu 24.04 on an x86-64 machine or WSL2 for image assembly, with enough
free disk space for kernel sources, SDK, rootfs and an approximately 8.8 GB
raw image. Image assembly requires `sudo` and loop mounts; WSL must support
them. Keep all work in a **dedicated disposable build directory**: image
scripts replace staged rootfs and application files, and SDK scripts reset and
clean their source checkouts.

You will also need:

- A CM3588 or equivalent ARM64 Ubuntu 24.04 environment to build and verify
  the native SDK and prepare the board-side app payload.
- Git, Python 3, make, a C/C++ toolchain, Meson, Ninja, pkg-config, `rsync`,
  `pigz`, `parted`, `mtools`, `device-tree-compiler` and Android sparse-image
  tools (`simg2img`/`img2simg`). FriendlyElec's scripts may request further
  packages.
- For cross-building the shell: an AArch64 cross compiler and a matching ARM64
  sysroot with the development headers and libraries used by
  [`build-shell.sh`](../scripts/build-shell.sh) and
  [`build-render.sh`](../scripts/build-render.sh), including the matching
  Rockchip MPP and RGA dependencies. The exact sysroot preparation is not yet
  captured as a verified, automated clean-host recipe.
- A suitable FriendlyElec CM3588 minimal Ubuntu Noble base image, compatible
  boot artifacts, kernel source and the matching Wi-Fi module. Obtain these
  from FriendlyElec and observe their distribution terms.
- An application seed (`s3_shell.ini` and presets), the release **public**
  update-verification key, and a matching `8821cu.ko` if using the existing
  packager. These are build inputs, not an instruction to copy a personal
  device's private configuration.

Clone the repository into the build workspace:

```sh
git clone https://github.com/spedagadi/unplugged-rk3588.git
cd unplugged-rk3588
git checkout 1.0.0
export REPO="$PWD"
```

The source tag identifies the repository snapshot; equivalence to a particular
image must be established separately from its build manifest and binaries.

## 2. Obtain the board inputs

The build workstation used these upstream checkout revisions:

```sh
export WORK="$HOME/unplugged-build"
mkdir -p "$WORK"
git clone https://github.com/friendlyarm/sd-fuse_rk3588.git "$WORK/sd-fuse"
git -C "$WORK/sd-fuse" checkout 430f0c09ff7ce75f25eb21185c28016c27d660c1
git clone https://github.com/friendlyarm/kernel-rockchip.git "$WORK/kernel"
git -C "$WORK/kernel" checkout 30d3e1c2470a7282f37b96fdd4354314dda69aa3
export SD_FUSE="$WORK/sd-fuse"
export KERNEL_SRC="$WORK/kernel"
```

These are checkout revisions, not proof that the original build trees had no
local modifications. Before relying on them, compare the kernel, sd-fuse
scripts, boot files, base image and configuration against the intended
release. Follow the [FriendlyElec sd-fuse instructions](https://github.com/friendlyarm/sd-fuse_rk3588)
to obtain the compatible minimal Noble board directory and its images archive.
Record each downloaded input's origin and SHA-256. The exact published base
archive and complete clean-build recipe remain to be verified.

The kernel build does **not** apply the Unplugged patches automatically. In a
fresh, dedicated checkout, apply the patches in numeric order and stop if any
does not apply:

```sh
for patch in "$REPO"/native/cm3588/kernel-*.patch; do
  git -C "$KERNEL_SRC" apply --check "$patch" || exit 1
  git -C "$KERNEL_SRC" apply "$patch" || exit 1
done
```

Do not silently skip failed patches or assume an existing kernel image has the
changes. Kernel configuration and the separately built Wi-Fi module must match
the target kernel and its modules.

## 3. Build the ARM64 media SDK

On the ARM64 build machine, clone the same source tag and set `REPO` and
`WORK` there too. `sdk/versions.env` pins FFmpeg-rockchip, libplacebo and mpv;
[`sdk/MANIFEST.txt`](../sdk/MANIFEST.txt) records an earlier SDK build and is
not proof that every later binary or patch is identical.

Install the prerequisites with `sudo bash sdk/deps.sh`. Review the package
list for your distribution and make sure Rockchip MPP/RGA development packages
are available. The SDK's `vo_zion` patch links the renderer, so the renderer
must be installed into the SDK prefix **before** building mpv:

```sh
cd "$REPO"
sudo install -d -o "$(id -u)" -g "$(id -g)" /opt/unplugged-sdk/arm64
make -C native/render
make -C native/render install
export SRC_ROOT="$WORK/sdk-sources"
export PREFIX=/opt/unplugged-sdk/arm64
bash sdk/build-sdk.sh
bash sdk/package-sdk.sh "$WORK"
```

The SDK script resets and cleans its checkout directories under `SRC_ROOT`.
Use an empty dedicated directory, never a working tree containing personal
changes. Confirm the SDK's configure flags, patch hashes, runtime library
resolution and hardware decode on a real CM3588 before using the artifact.
The experimental x86 cross-build scripts under `scripts/cross` have not been
qualified as an equivalent replacement for the native release SDK.

## 4. Build and package the application

The shell can be cross-built on the x86-64 host with a prepared matching ARM64
sysroot and extracted SDK. Set `SDK_TGZ` to the absolute path of the SDK
archive from step 3 and use separate disposable output directories:

```sh
export SDK_TGZ="$WORK/path-to-sdk.tgz" # Replace with the actual archive.
export SYSROOT="$WORK/sysroot"
export SDK_PREFIX="$WORK/sdk/arm64"
export OUT="$WORK/app-build"
mkdir -p "$WORK/sdk"
tar -xzf "$SDK_TGZ" -C "$WORK/sdk"
bash "$REPO/scripts/build-render.sh"
install -m 755 "$OUT/libzion_render.so" "$SDK_PREFIX/lib/libzion_render.so"
bash "$REPO/scripts/build-shell.sh"
```

Cross-built binaries have not been hardware-qualified by this guide; test
them on the target before release.

The current [`package-app.sh`](../native/cm3588/image/package-app.sh) runs on
the board and expects a staged shell tree, indexer source, models, clean
settings/presets, system files, a release public key and a matching
`/lib/modules/<kernel-version>/extra/8821cu.ko`. Set `SHELL_SRC`, `IDX_SRC`,
`MODELS_SRC`, `STATE_SRC`, `UNIT_SRC` and `KVER` to the appropriate prepared
inputs before running:

```sh
bash "$REPO/native/cm3588/image/package-app.sh" 1.0.0 "$WORK"
```

The script packages files from the chosen staging environment; it does not
construct a clean board environment from this repository alone. In particular,
verify the seed, module and public-key provenance and the payload manifest.
Never include personal media, network credentials, private signing keys, API
keys or other secrets in an image. The packager can generate an obfuscated
OMDb key from local inputs; obfuscation is **not** secrecy. Check the generated
payload and image before any distribution.

## 5. Assemble the SD image

Copy the verified SDK and app tarballs to the image-build host. Set their
absolute paths and run the dependency check, then build:

```sh
export SDK_TGZ="$WORK/path-to-sdk.tgz"
export APP_TGZ="$WORK/path-to-app.tgz"
export SDK_PREFIX="$WORK/sdk/arm64"
export SYSROOT="$WORK/sysroot"
bash "$REPO/scripts/check-deps.sh"
ENABLE_SSH=0 VERSION=1.0.0 \
  bash "$REPO/native/cm3588/image/build-image.sh" "$SDK_TGZ" "$APP_TGZ"
```

Replace the example tarball paths with actual files. `ENABLE_SSH=0` is
important for a customer image: the script's historical default enables SSH.
Do not use `SKIP_KERNEL` or `SKIP_ROOTFS` for a clean build unless you have
separately verified the reused inputs. The build performs image and app
verification before creating a raw `.img` under `$SD_FUSE/out`.

The bundled webpage guide has image links. If including it in a payload,
ensure the referenced `images/` files accompany it; the current packager
copies the guide Markdown but not its images.

## 6. Verify before release

1. Record the source commit, all upstream revisions, patch hashes, build
   options, dependencies and SHA-256 for the image and input artifacts.
2. Verify there are no personal settings, network credentials, API keys,
   private signing keys or other secrets in the image. Verify SSH is disabled
   when intended.
3. Verify and provide complete corresponding source, applicable licence texts,
   notices and any required build/installation information for the exact
   binaries. [Credits](../THIRD-PARTY.md) and source pins alone are not proof
   of compliance.
4. Flash the raw image to a **separate 16 GB or larger card**, verifying the
   flash. This erases the selected card. Boot and test the exact image on the
   target device.
5. Test the intended HDMI, audio, player, network and update workflows.
   4K50 HDR10 VP has a recorded Lean-profile zero-fault result; 4K60 VP,
   repeated-mode-switch stability and numbered-frame identity remain
   unqualified. A source tag or successful build does not change that status.

The 2026-12-01 1.0.0 candidate was assembled and checked, but was not boot-tested
as an exact image at the time of packaging. Follow its accompanying build
information and do not infer acceptance from the filename.
