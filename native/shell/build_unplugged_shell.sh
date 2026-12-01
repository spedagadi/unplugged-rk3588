#!/bin/bash
# Build the Unplugged shell.
#
# The renderer is NOT compiled here any more: everything from the unpack onward
# is libzion_render (the same code the player VO uses), loaded from the SDK
# prefix. What the shell owns is the UI, the input, the mode switch, the V4L2
# capture, the mpv child and the control surface.
#
# If ../render/*.cpp ever reappears in this compile line, the shell has its own
# copy of the renderer again and can drift from the library â€” that is the thing
# this layout exists to prevent.
set -u
cd "$HOME/shell" || exit 1
pkill -x unplugged_shell 2>/dev/null
SDK=/opt/unplugged-sdk/arm64
CF="$(pkg-config --cflags sdl2 cairo pangocairo pango) -I$SDK/include -I. \
    $(pkg-config --cflags libdrm 2>/dev/null || echo -I/usr/include/libdrm)"
LF="$(pkg-config --libs sdl2 cairo pangocairo pango) -ljpeg -l:libsqlite3.so.0 \
    -lGLESv2 -lEGL -lmpv -lzion_render \
    $(pkg-config --libs libdrm 2>/dev/null || echo -ldrm) \
    -L$SDK/lib -L$SDK/lib/aarch64-linux-gnu \
    -Wl,-rpath,$SDK/lib -Wl,-rpath,$SDK/lib/aarch64-linux-gnu"

# The 2.1.0 library screen is now part of the product shell (migrated from the
# old media shell): catalog/artwork/facts + the Cairo Ui. The old app's
# playback and mpv-overlay publisher are NOT here.
SOURCE_LIST="unplugged_shell.cpp vp_engine.cpp ui_osd.cpp \
schema_dump.cpp capabilities.cpp router.cpp http_api.cpp config_store.cpp mpv_ipc.cpp bdmv_lang.cpp sub_place.cpp \
wifi.cpp catalog.cpp artwork.cpp facts.cpp ui.cpp info_card.cpp \
third_party/qrcodegen/qrcodegen.cpp"

if echo "$SOURCE_LIST" | grep -q 'render/'; then
    echo "FAIL: renderer sources in the shell build"; exit 1
fi

if ! g++ -O2 -std=c++17 -pthread -o unplugged_shell $SOURCE_LIST $CF $LF; then
    echo BUILD_FAILED
    exit 1
fi
echo BUILT
ls -l unplugged_shell
echo "renderer: $(ls -l "$SDK/lib/libzion_render.so" | awk '{print $5" bytes"}')"