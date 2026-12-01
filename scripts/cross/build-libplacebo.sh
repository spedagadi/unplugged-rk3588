#!/bin/bash
# Cross-build libplacebo for aarch64 on x86_64. Validated 2026-11-30.
# Submodules are fetched at the commits pinned in the parent (codeload tarballs
# omit them). Needs meson/ninja on the host.
set -eu
S=${SYSROOT:-/home/builder/arm64-dev/sysroot}
W=${W:-/home/builder/cross}
PREFIX=$W/sdk/arm64
SRC=$W/src
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
export PATH=$W/bin:$PATH
export PKG_CONFIG_SYSROOT_DIR=$S
export PKG_CONFIG_LIBDIR=$S/usr/lib/aarch64-linux-gnu/pkgconfig:$S/usr/share/pkgconfig
export PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig:$PREFIX/lib/aarch64-linux-gnu/pkgconfig
mkdir -p $SRC $PREFIX
cat > "$W/aarch64.cross" <<EOF
[binaries]
c = 'aarch64-linux-gnu-gcc'
cpp = 'aarch64-linux-gnu-g++'
ar = 'aarch64-linux-gnu-ar'
strip = 'aarch64-linux-gnu-strip'
pkgconfig = 'aarch64-linux-gnu-pkg-config'
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
[properties]
c_args = ['-I$S/usr/include']
cpp_args = ['-I$S/usr/include']
c_link_args = ['-L$S/usr/lib/aarch64-linux-gnu', '-Wl,-rpath-link,$S/usr/lib/aarch64-linux-gnu']
cpp_link_args = ['-L$S/usr/lib/aarch64-linux-gnu', '-Wl,-rpath-link,$S/usr/lib/aarch64-linux-gnu']
EOF
cd $SRC
rm -rf libplacebo libplacebo-*
curl -fsSL --retry 3 -o libplacebo.tar.gz \
  https://codeload.github.com/haasn/libplacebo/tar.gz/9fabf6d5057c40089afb020017c6347002b07308
tar xzf libplacebo.tar.gz
mv libplacebo-* libplacebo
cd libplacebo
fetch() { local n=$1 r=$2 s=$3; rm -rf "3rdparty/$n"; mkdir -p "3rdparty/$n"
  curl -fsSL --retry 3 "https://codeload.github.com/$r/tar.gz/$s" -o "/tmp/$n.tgz"
  tar xzf "/tmp/$n.tgz" -C "3rdparty/$n" --strip-components=1; }
fetch glad Dav1dde/glad 73db193f853e2ee079bf3ca8a64aa2eaf6459043
fetch Vulkan-Headers KhronosGroup/Vulkan-Headers 74d8a6cb930c68ef617b202c3ff3c59d919e086b
fetch fast_float fastfloat/fast_float 97b54ca9e75f5303507699d27c6b4f4efe4641a1
fetch jinja pallets/jinja 15206881c006c79667fe5154fe80c01c65410679
fetch markupsafe pallets/markupsafe 297fc8e356e6836a62087949245d09a28e9f1b13
PYTHONPATH=3rdparty/glad python3 -c 'import glad; print("glad", glad.__version__)'
for p in "$REPO"/sdk/patches/libplacebo/*.patch; do
  echo "apply $(basename "$p")"; patch -p1 --batch -i "$p" || exit 1
done
rm -rf build
meson setup build --cross-file "$W/aarch64.cross" --prefix="$PREFIX" \
  -Dopengl=enabled -Dvulkan=disabled -Ddemos=false -Dtests=false \
  > "$W/libplacebo-configure.log" 2>&1 || { tail -40 "$W/libplacebo-configure.log"; exit 1; }
ninja -C build -j"$(nproc)" > "$W/libplacebo-build.log" 2>&1 || { tail -60 "$W/libplacebo-build.log"; exit 1; }
ninja -C build install > "$W/libplacebo-install.log" 2>&1 || { tail -20 "$W/libplacebo-install.log"; exit 1; }
echo "LIBPLACEBO CROSS BUILD OK"