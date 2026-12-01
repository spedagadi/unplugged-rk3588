# libzion_render â€” THE fused renderer, built once and shared by every mode.
#
# Consumers:
#   - vo_zion (mpv player mode)   links -lzion_render
#   - the VP shell (V4L2 ingest)  links -lzion_render
#
# Nothing may compile these sources a second time into another tree: the mpv
# side keeps a thin VO and this library. A build check must fail if
# fused_pass.* / fused_shader.h / pq_lut.* ever appear inside the mpv tree.
#
# Increment 1a compiles the colour core only. The post chain (nls/deband/mc/
# sdr_targets/orchestrate) is added to SRC in 1b once it is wired through the
# same C API â€” it is listed here already so the link is ready.
#
#   make -f native/render/Makefile            # libzion_render.so in place
#   make -f native/render/Makefile install    # into the SDK prefix
CXX      ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -fPIC -I/usr/include/libdrm
PREFIX   ?= /opt/unplugged-sdk/arm64

CORE := fused_pass.cpp pq_lut.cpp zion_render.cpp yuv_input.cpp krig_pass.cpp \
        scene_features.cpp auto_grade.cpp ../ml/ml_features.cpp \
        ../ml/tone_spline.cpp ../ml/plxgb.cpp ../ml/scene_state.cpp
POST := nls_pass.cpp nls_geometry.cpp nls_bars.cpp sub_lift.cpp deband_pass.cpp \
        mc_pass.cpp sdr_targets.cpp orchestrate.cpp render_types.cpp \
        present_kms.cpp overlay_pass.cpp post_field.cpp
SRC  := $(CORE) $(POST)
HDR  := fused_pass.h fused_shader.h pq_lut.h zion_render.h yuv_input.h \
        krig_pass.h krig_shader.h \
        deband_pass.h mc_pass.h nls_pass.h nls_geometry.h sdr_targets.h \
        orchestrate.h render_types.h scene_features.h nls_bars.h auto_grade.h \
        present_kms.h overlay_pass.h post_field.h prof.h skin_lut_data.h \
        ../ml/ml_features.h

LIB := libzion_render.so

all: $(LIB)

$(LIB): $(SRC) $(HDR) Makefile
	$(CXX) $(CXXFLAGS) -shared -Wl,-soname,$(LIB) -o $@ $(SRC) -lEGL -lGLESv2 -ldrm -lz

install: $(LIB)
	install -d $(PREFIX)/lib $(PREFIX)/include $(PREFIX)/lib/pkgconfig
	install -m 644 $(LIB) $(PREFIX)/lib/$(LIB)
	install -m 644 zion_render.h info_bitmap.h $(PREFIX)/include/
	printf 'prefix=%s\nexec_prefix=$${prefix}\nlibdir=$${prefix}/lib\nincludedir=$${prefix}/include\n\nName: zion_render\nDescription: Zion fused renderer (DV compose, tone map, grade, post chain)\nVersion: 1.0.0\nLibs: -L$${libdir} -lzion_render -lGLESv2\nCflags: -I$${includedir}\n' \
	    "$(PREFIX)" > $(PREFIX)/lib/pkgconfig/zion_render.pc
	sed -i 's|^prefix=.*|prefix=$(PREFIX)|' $(PREFIX)/lib/pkgconfig/zion_render.pc

clean:
	rm -f $(LIB)

.PHONY: all install clean
