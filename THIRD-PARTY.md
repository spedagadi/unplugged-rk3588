# Credits and third-party components

The image combines independently licensed components. This is a starting
inventory, not an exhaustive licence or corresponding-source manifest for a
specific image. Verify the actual release and preserve upstream notices.
SDK source pins are recorded in [sdk/MANIFEST.txt](sdk/MANIFEST.txt).

| Component | Credits and applicable terms | Use |
|---|---|---|
| Unplugged application and Zion models | Original project-owned work in this tree: GPL-3.0-only, [LICENSE](LICENSE); existing earlier grants remain valid | Shell, renderer, indexer and trained models, subject to third-party terms below |
| MPC-BE | MPC-BE contributors; GPL-3.0-or-later notices in [tone_spline.cpp](native/ml/tone_spline.cpp) and [ml_features.cpp](native/ml/ml_features.cpp); [deband_pass.cpp](native/render/deband_pass.cpp) identifies its MPC-BE origin | Tone/feature code and debanding |
| KrigBilateral | Shiandow, published by igv; LGPL-3.0-or-later; notices and licence texts in [native/render/third_party/krig](native/render/third_party/krig) | Experimental chroma reconstruction |
| mpv | mpv contributors; upstream GPL-2.0-or-later; patched `vo_zion` links the renderer | Player |
| FFmpeg / ffmpeg-rockchip | FFmpeg and ffmpeg-rockchip contributors; the tested 1.0.0 SDK's `libavutil` reports GPL version 3 or later, with `--enable-gpl --enable-version3` | Decode and demux |
| libplacebo | libplacebo contributors; LGPL-2.1-or-later | Tone-map and colour helpers, including adapted code |
| Linux kernel | Linux and Rockchip/FriendlyElec contributors; GPL-2.0; kernel patches retain applicable kernel terms | Board support and HDMI |
| Nayuki QR Code generator | Project Nayuki; MIT; notice in [qrcodegen.cpp](native/shell/third_party/qrcodegen/qrcodegen.cpp) | On-screen QR code |
| Inter | The Inter Project Authors; SIL Open Font License 1.1, [font licence](src/unplugged_mpv/assets/brand/fonts/Inter-LICENSE.txt) | Font assets |
| SDL2 | SDL contributors; zlib licence | Shell window and input |
| cairo, Pango and GLib | Their respective contributors; component-specific LGPL/MPL terms must be verified against shipped packages | Text and drawing |
| libdrm | Contributors; MIT | KMS |
| RTL8821CU driver | morrownr fork and contributors; GPL-2.0 | Optional Wi-Fi module |
| Rockchip/FriendlyElec boot components | Rockchip and FriendlyElec; verify the terms and contents of the exact distributed image | Boot firmware and tools |

Brand artwork has separate terms and is not automatically licensed by the
application code licence. Other image packages, firmware and assets are not
enumerated above. `LICENSES/GPL-2.0.txt` preserves the previously supplied
GPL-2.0 text; its presence does not change any component's licence.

Before distributing an image, verify its full component inventory, notices,
licence texts and complete corresponding source, including applicable build
and installation information. The source pins and patches alone do not prove
that these obligations have been satisfied. See [docs/BUILD.md](docs/BUILD.md).