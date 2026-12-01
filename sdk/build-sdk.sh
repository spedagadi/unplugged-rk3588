#!/bin/bash
#
# Build the Unplugged media SDK (FFmpeg-rockchip + libplacebo + mpv) from
# pinned sources with our patches applied.
#
# Designed to be re-run: every repo is hard-reset to its pinned commit, our
# patches are re-applied from patches/, and the whole thing is rebuilt.  The
# installed prefix is only touched by `make install` / `ninja install`, so a
# failed build leaves the previous SDK intact.
#
#   ./build-sdk.sh                 # full rebuild, all components
#   FAST=1 ./build-sdk.sh          # keep build objects (incremental)
#   TARGET=mpv ./build-sdk.sh      # rebuild one component (ffmpeg|libplacebo|mpv)
#   TARGET=fetch ./build-sdk.sh    # only clone + pin + patch (proves a clean tree)
#
# Run as the normal user (e.g. pi).  $PREFIX must be writable by that user.
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=versions.env
source "$HERE/versions.env"

JOBS=${JOBS:-$(nproc)}
FAST=${FAST:-0}
TARGET=${TARGET:-all}
LOG_DIR=${LOG_DIR:-$SRC_ROOT/logs}
PATCH_DIR=$HERE/patches

log()  { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
die()  { printf '\033[31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

# Run one build step, tee nothing, keep a per-step log, print the tail on error.
step() {
    local name=$1; shift
    log "$name"
    if ! "$@" >"$LOG_DIR/$name.log" 2>&1; then
        printf '\033[31mFAILED: %s\033[0m\n' "$name" >&2
        echo "---- last 80 lines of $LOG_DIR/$name.log ----" >&2
        tail -80 "$LOG_DIR/$name.log" >&2
        exit 1
    fi
}

require_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "missing '$1' -- run deps.sh first"
}

# --------------------------------------------------------------------------
# preflight
# --------------------------------------------------------------------------
for c in git make meson ninja pkg-config gcc g++; do require_cmd "$c"; done
mkdir -p "$SRC_ROOT" "$LOG_DIR"
[ -d "$PREFIX" ] || mkdir -p "$PREFIX" 2>/dev/null || \
    die "cannot create $PREFIX (create it once: sudo install -d -o $USER -g $USER $PREFIX)"
[ -w "$PREFIX" ] || die "$PREFIX is not writable by $USER"

log "SDK build"
echo "  source root : $SRC_ROOT"
echo "  prefix      : $PREFIX"
echo "  jobs        : $JOBS"
echo "  target      : $TARGET"
echo "  fast        : $FAST"

# --------------------------------------------------------------------------
# fetch + pin + patch
# --------------------------------------------------------------------------
checkout_repo() {
    local name=$1 url=$2 commit=$3
    local dir="$SRC_ROOT/$name"

    if [ ! -d "$dir/.git" ]; then
        log "clone $name"
        git clone --filter=blob:none "$url" "$dir" >/dev/null 2>&1 \
            || die "clone failed: $url"
    else
        local remote
        remote=$(git -C "$dir" config --get remote.origin.url || true)
        [ "$remote" = "$url" ] || die "$dir has remote '$remote', expected '$url'"
    fi

    log "pin $name @ ${commit:0:12}"
    git -C "$dir" fetch --tags --force origin >/dev/null 2>&1 || true
    git -C "$dir" reset --hard "$commit" >/dev/null
    git -C "$dir" submodule sync --recursive >/dev/null 2>&1 || true
    git -C "$dir" submodule update --init --recursive --force >/dev/null 2>&1 || true

    if [ "$FAST" = "1" ]; then
        # Only drop untracked non-build noise; leave objects in place.
        git -C "$dir" clean -fd -e build >/dev/null 2>&1 || true
    else
        git -C "$dir" clean -fdx >/dev/null
    fi

    local p
    for p in "$PATCH_DIR/$name"/*.patch; do
        [ -e "$p" ] || continue
        log "apply $(basename "$p")"
        git -C "$dir" apply --check "$p" || die "patch does not apply: $p"
        git -C "$dir" apply "$p"
    done
}

fetch_all() {
    checkout_repo ffmpeg-rockchip "$FFMPEG_REPO"      "$FFMPEG_COMMIT"
    checkout_repo libplacebo      "$LIBPLACEBO_REPO"   "$LIBPLACEBO_COMMIT"
    checkout_repo mpv             "$MPV_REPO"          "$MPV_COMMIT"
}

# --------------------------------------------------------------------------
# build targets
# --------------------------------------------------------------------------
build_ffmpeg_configure() {
    cd "$SRC_ROOT/ffmpeg-rockchip"
    # Same reasoning as mpv: an image cannot rely on LD_LIBRARY_PATH.  Without
    # this, bin/ffmpeg cannot find its own libavdevice.so.63 and refuses to run.
    ./configure \
        --prefix="$PREFIX" \
        --extra-ldflags="-Wl,-rpath,$PREFIX/lib" \
        --enable-rkmpp --enable-rkrga \
        --enable-libdrm \
        --enable-gpl --enable-version3 \
        --enable-shared --disable-static
}
build_ffmpeg() {
    cd "$SRC_ROOT/ffmpeg-rockchip"
    make -j"$JOBS"
    make install
}

build_libplacebo_configure() {
    cd "$SRC_ROOT/libplacebo"
    rm -rf build
    meson setup build --prefix="$PREFIX" \
        -Dopengl=enabled -Dvulkan=disabled -Ddemos=false -Dtests=false
}
build_libplacebo() {
    cd "$SRC_ROOT/libplacebo"
    ninja -C build
    ninja -C build install
}

build_mpv_configure() {
    cd "$SRC_ROOT/mpv"
    export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:$PREFIX/lib/aarch64-linux-gnu/pkgconfig"
    # Bake the SDK prefix in as an RPATH.  Without this every invocation (and
    # every app linking libmpv) needs LD_LIBRARY_PATH set, which an appliance
    # launched by a desktop session will not have.
    export LDFLAGS="-Wl,-rpath,$PREFIX/lib -Wl,-rpath,$PREFIX/lib/aarch64-linux-gnu ${LDFLAGS:-}"
    rm -rf build
    meson setup build --prefix="$PREFIX" \
        -Dgpl=false -Dvulkan=disabled \
        -Dwayland=enabled -Dx11=disabled \
        -Dgbm=enabled -Ddrm=enabled -Degl-drm=enabled \
        -Ddmabuf-wayland=enabled -Degl-wayland=enabled \
        -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled
}
build_mpv() {
    cd "$SRC_ROOT/mpv"
    ninja -C build
    ninja -C build install
}

# --------------------------------------------------------------------------
# manifest
# --------------------------------------------------------------------------
write_manifest() {
    local out="$PREFIX/unplugged-sdk-manifest.txt"
    {
        echo "# Unplugged CM3588 SDK manifest"
        echo "# generated: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
        echo "# host:      $(uname -srm)"
        echo "# distro:    $(. /etc/os-release; echo "$PRETTY_NAME")"
        echo "# gcc:       $(gcc --version | head -1)"
        echo "# meson:     $(meson --version)"
        echo
        echo "## sources"
        printf 'ffmpeg-rockchip %s\n'   "$(git -C "$SRC_ROOT/ffmpeg-rockchip" rev-parse HEAD)"
        printf 'libplacebo      %s\n'   "$(git -C "$SRC_ROOT/libplacebo"      rev-parse HEAD)"
        printf 'mpv             %s\n'   "$(git -C "$SRC_ROOT/mpv"             rev-parse HEAD)"
        echo
        echo "## patches"
        find "$PATCH_DIR" -name '*.patch' -print0 | sort -z \
            | xargs -0 sha256sum | sed "s#$PATCH_DIR/##"
        echo
        echo "## installed binaries"
        find "$PREFIX" -type f \( -name '*.so.*' -o -name mpv -o -name ffmpeg \) \
            -print0 | sort -z | xargs -0 sha256sum
    } > "$out"
    log "manifest written to $out"
}

# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------
fetch_all

case "$TARGET" in
    all)
        step ffmpeg-configure   build_ffmpeg_configure
        step ffmpeg-build       build_ffmpeg
        step libplacebo-configure build_libplacebo_configure
        step libplacebo-build   build_libplacebo
        step mpv-configure      build_mpv_configure
        step mpv-build          build_mpv
        ;;
    ffmpeg)
        step ffmpeg-configure   build_ffmpeg_configure
        step ffmpeg-build       build_ffmpeg
        ;;
    libplacebo)
        step libplacebo-configure build_libplacebo_configure
        step libplacebo-build   build_libplacebo
        ;;
    mpv)
        step mpv-configure      build_mpv_configure
        step mpv-build          build_mpv
        ;;
    fetch)
        log "sources cloned, pinned and patched (no build requested)"
        ;;
    *) die "TARGET must be all|ffmpeg|libplacebo|mpv|fetch" ;;
esac

write_manifest
log "SDK build complete"
echo
echo "Use it with:  source $HERE/env.sh"
echo "Verify the SDK and hardware decode on the target before release."