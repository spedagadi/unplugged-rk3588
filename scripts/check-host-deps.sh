#!/bin/bash
# Check the host tools for the Unplugged RK3588 image builds.
#
#   bash scripts/check-host-deps.sh [cm3588|rock5itx|opi5plus|all]
#
# The common set is needed by every cross-image build. The board argument adds
# that board's host extras. This is a preflight, not an installer: it prints
# the Ubuntu package for every missing command and exits non-zero.
#
# Board-specific inputs (kernel trees, vendor images, SDK/app tarballs) are
# checked by the board build scripts and scripts/check-deps.sh.
set -u

board=${1:-}
case "$board" in
    ""|cm3588|rock5itx|opi5plus|all) ;;
    *) echo "usage: bash scripts/check-host-deps.sh [cm3588|rock5itx|opi5plus|all]" >&2; exit 2 ;;
esac

missing=0
missing_pkgs=()

check() { # command apt-package
    local cmd=$1 pkg=$2
    if command -v "$cmd" >/dev/null 2>&1; then
        printf '  ok    %-26s\n' "$cmd"
    else
        printf '  MISS  %-26s  apt: %s\n' "$cmd" "$pkg"
        missing=$((missing + 1))
        missing_pkgs+=("$pkg")
    fi
}

echo "== common host tools =="
check git            git
check make           build-essential
check gcc            build-essential
check g++            build-essential
check aarch64-linux-gnu-gcc gcc-aarch64-linux-gnu
check aarch64-linux-gnu-g++ g++-aarch64-linux-gnu
check meson          meson
check ninja          ninja-build
check pkg-config     pkg-config
check python3        python3
check qemu-aarch64-static qemu-user-static
check dtc            device-tree-compiler
check curl           curl
check wget           wget
check rsync          rsync
check xz             xz-utils
check tar            tar
check dpkg-deb       dpkg
check ssh-keygen     openssh-client
check openssl        openssl
check losetup        util-linux
check mountpoint     util-linux
check mkfs.ext4      e2fsprogs
check e2fsck         e2fsprogs
check simg2img       android-sdk-libsparse-utils
check img2simg       android-sdk-libsparse-utils
check depmod         kmod
check modinfo        kmod
check sudo           sudo
check awk            mawk
check realpath       coreutils
check sha256sum      coreutils
check nproc          coreutils

if [ "$board" = cm3588 ] || [ "$board" = all ]; then
    echo
    echo "== CM3588 extras =="
    check cmake      cmake
    check pigz       pigz
    check parted     parted
    check mcopy      mtools
fi

if [ "$board" = rock5itx ] || [ "$board" = all ]; then
    echo
    echo "== ROCK 5 ITX extras =="
    check sgdisk     gdisk
fi

if [ "$board" = opi5plus ]; then
    echo
    echo "== Orange Pi 5 Plus extras =="
    echo "  none beyond the common set"
fi

echo
if [ "$missing" -ne 0 ]; then
    mapfile -t pkgs < <(printf '%s\n' "${missing_pkgs[@]}" | sort -u)
    echo "missing: $missing tool(s)"
    echo "install the apt packages with:"
    echo "  sudo apt-get install -y --no-install-recommends ${pkgs[*]}"
    exit 1
fi
echo "all checked host tools present"