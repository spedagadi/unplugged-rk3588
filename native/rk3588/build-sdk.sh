#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "Usage: $0 <prepared-sysroot> <new-build-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../.." && pwd)
input=$(realpath "$1")
work=$2
jobs=${JOBS:-4}
prefix=/opt/unplugged-sdk/arm64
source "$repo/sdk/versions.env"

for cmd in curl dpkg-deb git make meson ninja pkg-config sha256sum aarch64-linux-gnu-gcc aarch64-linux-gnu-g++ rsync; do
    command -v "$cmd" >/dev/null || { echo "Missing required command: $cmd" >&2; exit 1; }
done
test "$(uname -m)" = x86_64 || { echo "This cross-build requires an x86-64 host" >&2; exit 1; }
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo "JOBS must be a positive integer" >&2; exit 1; }
test -d "$input/usr/include" || { echo "Invalid sysroot: $input" >&2; exit 1; }
mkdir "$work" || { echo "Build directory must not already exist: $work" >&2; exit 1; }
work=$(cd "$work" && pwd)
mkdir "$work/src" "$work/sysroot" "$work/bin"
rsync -a "$input/" "$work/sysroot/"
sysroot="$work/sysroot"
test ! -e "$sysroot$prefix" || { echo "Input sysroot already contains an SDK" >&2; exit 1; }
scanner=libwayland-bin_1.22.0-2.1build1_amd64.deb
if ! curl --fail --location --retry 3 --output "$work/$scanner" \
    "https://snapshot.ubuntu.com/ubuntu/20261201T000000Z/pool/main/w/wayland/$scanner"; then
    echo "Snapshot download failed for $scanner; trying Ubuntu archive" >&2
    curl --fail --location --retry 3 --output "$work/$scanner" \
        "https://archive.ubuntu.com/ubuntu/pool/main/w/wayland/$scanner"
fi
printf '%s  %s\n' 9562788fd1d795f703bac4c50187b08071521d58c113b18d598df82e0ebe7ff6 \
    "$work/$scanner" | sha256sum -c -
mkdir "$work/host-tools"
dpkg-deb -x "$work/$scanner" "$work/host-tools"
export PATH="$work/host-tools/usr/bin:$PATH"
command -v wayland-scanner >/dev/null || { echo "Wayland scanner missing from package" >&2; exit 1; }

checkout() {
    local name=$1 url=$2 commit=$3 patch
    git init -q "$work/src/$name"
    git -C "$work/src/$name" remote add origin "$url"
    git -C "$work/src/$name" fetch --depth 1 origin "$commit"
    git -C "$work/src/$name" checkout --detach FETCH_HEAD
    test "$(git -C "$work/src/$name" rev-parse HEAD)" = "$commit"
    for patch in "$repo/sdk/patches/$name/"*.patch; do
        test -f "$patch" || continue
        git -C "$work/src/$name" apply --check "$patch"
        git -C "$work/src/$name" apply "$patch"
    done
}

run() {
    local name=$1
    shift
    echo "Building $name..."
    if ! "$@" >"$work/$name.log" 2>&1; then
        tail -80 "$work/$name.log" >&2
        echo "$name failed; full log: $work/$name.log" >&2
        exit 1
    fi
}

export PKG_CONFIG_SYSROOT_DIR="$sysroot"
export PKG_CONFIG_LIBDIR="$sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:$sysroot/usr/share/pkgconfig"
checkout ffmpeg-rockchip "$FFMPEG_REPO" "$FFMPEG_COMMIT"
cd "$work/src/ffmpeg-rockchip"
run ffmpeg-configure ./configure --prefix="$prefix" \
    --enable-cross-compile --arch=aarch64 --target-os=linux \
    --cross-prefix=aarch64-linux-gnu- --sysroot="$sysroot" --pkg-config=pkg-config \
    --enable-shared --disable-static --enable-gpl --enable-version3 \
    --enable-rkmpp --enable-rkrga --enable-libdrm --disable-doc --disable-debug \
    --extra-ldflags="-Wl,-rpath-link,$sysroot/usr/lib/aarch64-linux-gnu -Wl,-rpath,$prefix/lib"
run ffmpeg make -j"$jobs"
run ffmpeg-install make DESTDIR="$sysroot" install

checkout libplacebo "$LIBPLACEBO_REPO" "$LIBPLACEBO_COMMIT"
git -C "$work/src/libplacebo" submodule update --init --depth 1 \
    3rdparty/glad 3rdparty/Vulkan-Headers 3rdparty/fast_float \
    3rdparty/jinja 3rdparty/markupsafe
cat > "$work/aarch64.cross" <<EOF
[binaries]
c = 'aarch64-linux-gnu-gcc'
cpp = 'aarch64-linux-gnu-g++'
ar = 'aarch64-linux-gnu-ar'
strip = 'aarch64-linux-gnu-strip'
pkgconfig = 'pkg-config'
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
[properties]
sys_root = '$sysroot'
c_args = ['--sysroot=$sysroot']
cpp_args = ['--sysroot=$sysroot']
c_link_args = ['--sysroot=$sysroot', '-Wl,-rpath-link,$sysroot/usr/lib/aarch64-linux-gnu']
cpp_link_args = ['--sysroot=$sysroot', '-Wl,-rpath-link,$sysroot/usr/lib/aarch64-linux-gnu']
EOF
export PKG_CONFIG_PATH="$sysroot$prefix/lib/pkgconfig:$sysroot$prefix/lib/aarch64-linux-gnu/pkgconfig"
cd "$work/src/libplacebo"
run libplacebo-configure meson setup build --cross-file "$work/aarch64.cross" \
    --prefix="$prefix" -Dopengl=enabled -Dvulkan=disabled -Ddemos=false -Dtests=false
run libplacebo ninja -C build -j"$jobs"
run libplacebo-install env DESTDIR="$sysroot" ninja -C build install

cat > "$work/bin/cxx" <<EOF
#!/usr/bin/env bash
exec aarch64-linux-gnu-g++ --sysroot="$sysroot" -Wl,-rpath-link,"$sysroot/usr/lib/aarch64-linux-gnu" "\$@"
EOF
chmod 755 "$work/bin/cxx"
run renderer env SYSROOT="$sysroot" OUT="$work/renderer" CXX="$work/bin/cxx" \
    bash "$repo/scripts/build-render.sh"
install -d "$sysroot$prefix/lib/pkgconfig" "$sysroot$prefix/include"
install -m 755 "$work/renderer/libzion_render.so" "$sysroot$prefix/lib/"
install -m 644 "$repo/native/render/zion_render.h" "$repo/native/render/info_bitmap.h" \
    "$sysroot$prefix/include/"
cat > "$sysroot$prefix/lib/pkgconfig/zion_render.pc" <<EOF
prefix=$prefix
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: zion_render
Description: Unplugged renderer
Version: 1.0.0
Libs: -L\${libdir} -lzion_render -lGLESv2
Cflags: -I\${includedir}
EOF

checkout mpv "$MPV_REPO" "$MPV_COMMIT"
cd "$work/src/mpv"
export LDFLAGS="-Wl,-rpath,$prefix/lib -Wl,-rpath,$prefix/lib/aarch64-linux-gnu"
run mpv-configure meson setup build --cross-file "$work/aarch64.cross" --prefix="$prefix" \
    -Dgpl=false -Dx11=disabled -Dwayland=enabled -Ddmabuf-wayland=enabled \
    -Degl-wayland=enabled -Dvulkan=disabled -Dgbm=enabled -Ddrm=enabled -Degl-drm=enabled \
    -Dlibbluray=enabled -Dpipewire=enabled -Dpulse=enabled -Dsndio=enabled \
    -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled
run mpv ninja -C build -j"$jobs"
run mpv-install env DESTDIR="$sysroot" ninja -C build install
run shell env SYSROOT="$sysroot" SDK_PREFIX="$sysroot$prefix" OUT="$work/shell" \
    CXX="$work/bin/cxx" bash "$repo/scripts/build-shell.sh"

test -x "$sysroot$prefix/bin/mpv"
test -f "$sysroot$prefix/lib/libzion_render.so"
test -x "$work/shell/unplugged_shell"
(cd "$work" && sha256sum "sysroot$prefix/bin/mpv" "sysroot$prefix/lib/libzion_render.so" \
    shell/unplugged_shell > SHA256SUMS)
echo "SDK and shell built in $work"
