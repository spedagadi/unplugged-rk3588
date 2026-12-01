#!/bin/bash
# Check the external inputs the image build needs, before starting a long run.
#
#   SD_FUSE      FriendlyElec sd-fuse tree  (default /home/builder/cm3588/sd-fuse)
#   KERNEL_SRC   kernel source tree         (default /home/builder/cm3588/kernel)
#   SYSROOT      arm64 sysroot              (for scripts/build-shell.sh)
#   SDK_PREFIX   extracted SDK prefix       (for scripts/build-shell.sh)
#   SDK_TGZ APP_TGZ  the two artifacts build-image.sh takes
#
set -u
SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
KERNEL_SRC=${KERNEL_SRC:-/home/builder/cm3588/kernel}
SYSROOT=${SYSROOT:-/home/builder/arm64-dev/sysroot}
SDK_PREFIX=${SDK_PREFIX:-/home/builder/arm64-dev/sdk/arm64}

ok=0
miss=0
chk() { # name path
  if [ -e "$2" ]; then printf '  ok    %s  %s\n' "$1" "$2"; ok=$((ok+1));
  else printf '  MISS  %s  %s\n' "$1" "$2"; miss=$((miss+1)); fi
}

echo "== toolchain =="
chk "aarch64-linux-gnu-g++" "$(command -v aarch64-linux-gnu-g++ 2>/dev/null || echo /nonexistent)"
chk "sysroot" "$SYSROOT/usr/include"
chk "SDK prefix (shell build)" "$SDK_PREFIX/include"

echo "== board integration =="
chk "sd-fuse" "$SD_FUSE"
chk "sd-fuse build-kernel.sh" "$SD_FUSE/build-kernel.sh"
chk "sd-fuse mk-sd-image.sh" "$SD_FUSE/mk-sd-image.sh"
chk "kernel source" "$KERNEL_SRC"
chk "base images tarball" "$(ls -1 "$SD_FUSE"/ubuntu-*-images-*.tgz 2>/dev/null | head -1)"

echo "== artifacts (build-image.sh takes these) =="
chk "SDK tarball" "${SDK_TGZ:-/nonexistent}"
chk "app tarball" "${APP_TGZ:-/nonexistent}"

echo
echo "inputs ok: $ok   missing: $miss"
[ "$miss" -eq 0 ]