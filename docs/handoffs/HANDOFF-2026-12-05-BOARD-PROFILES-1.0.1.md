# Handoff: RK3588 board profiles and 1.0.1 images

Date: 2026-12-05. This records the work done in the session that added the
ROCK 5 ITX board profile, fixed fan control and the 4 GB RAM cap, restructured
the build into shared RK3588 stages plus board profiles, bumped the release to
1.0.1, and built and verified images for both supported boards.

Read this together with [BUILD.md](../BUILD.md) and
[boards/rock5itx.md](../boards/rock5itx.md). The earlier
[HANDOFF-ROCK5ITX-2026-12-05.md](HANDOFF-ROCK5ITX-2026-12-05.md) remains the
record of the original 1.0.0 port; its build-layout sections are superseded by
this document.

## Status at handoff

> Post-handoff update (2026-12-07): the CM3588, ROCK 5 ITX and Orange Pi 5 Plus
> images have been tested on their boards.

- Branch `rk3588/rock5itx-board`, **8 commits ahead of `main` at `eba677f`**
  (seven code/docs commits plus this handoff), working tree clean, **not
  pushed**. `main` still tracks `origin/main`.
- Both 1.0.1 images built and verified offline; **hardware testing on the two
  boards is the next step**. Push and PR were deliberately deferred until the
  user has tested them.
- All firmware inputs, SDK sources and build host artefacts are retained.

## 1. What changed

### 1.1 Fan control (ROCK 5 ITX)

The 4-pin fan ran at 100% regardless of load. Two mechanisms combined:

- `pwm-fan`'s probe writes PWM 255 (`set_pwm(ctx, MAX_PWM)`) and caches
  `pwm_fan_state = max_state`. Only a thermal cooling-device update or the
  Rockchip system-monitor notifier can lower it afterwards.
- `soc-thermal` runs the `power_allocator` governor (the kernel config
  default). IPA only drives cooling devices that implement power-actor
  operations (`get_requested_power` / `state2power` / `power2state`);
  `pwm-fan` implements none, so `allow_maximum_power()` and `allocate_power()`
  both skip it. The board DTS had no `rockchip,temp-trips`, so the
  system-monitor notifier was never registered either.

**The fix** is in the board device tree patch,
`native/boards/rock5itx/patches/0001-rock5itx-dts.patch`, on the `fan0`
node:

```
- cooling-levels = <0 64 128 192 255>;
- pwms = <&pwm14 0 10000 0>;
+ cooling-levels = <32 64 128 192 255>;
+ pwms = <&pwm14 0 50000 0>;
+ rockchip,temp-trips = <
+     45000 1
+     52000 2
+     58000 3
+     64000 4
+ >;
```

and the fan-only `map4`/`map5` cooling maps are removed from `&soc_thermal`.

Why each piece:

- **`rockchip,temp-trips`** makes the system monitor poll `soc-thermal` every
  200 ms and set the PWM directly through `pwm_fan_thermal_notifier_call`,
  bypassing the thermal governor that ignored the fan. The driver returns
  before registering a cooling device on this path, so the old maps were dead
  code and were removed.
- **12.5% floor at level 0**: `__set_pwm(0)` calls `pwm_fan_power_off` and
  disables the PWM channel. A line that is not actively toggled is read by a
  4-wire fan as 100%, so level 0 must still drive the pin. 32/255 is a quiet
  idle with a guaranteed signal.
- **20 kHz period** (was 100 kHz): the 25 kHz-class signal 4-wire fans expect;
  100 kHz was an outlier versus Radxa's own boards (16.7–20 kHz).
- **`soc-thermal` keeps `power_allocator`**: CPU/GPU throttling is unchanged;
  only the fan left the thermal governor.

Measured on the board before the restructure:

| Point | `pwm1` | fan `cur_state` | soc temp |
|---|---|---|---|
| before the fix | 255 | 4 (max) | 25 °C |
| after the fix, idle | 32 | cooling device no longer exists | 27 °C |
| test DTB, 33.3 °C (trip 32 °C) | 128 | — | 33.3 °C |
| test DTB, 34.2 °C (trip 34 °C) | 192 | — | 34.2 °C |
| test DTB, ~36 °C (trip 36 °C) | 255 | — | ~36 °C |
| test DTB, cooled to 29.6 °C | 64 | — | 29.6 °C |

The test DTB used temporary trips at 28/32/34/36 °C purely to prove the
notifier steps up and down; the production trips are 45/52/58/64 °C. Eight-core
CPU load only reaches about 38–40 °C, below the 45 °C first trip, so the fan
stays at the floor there. GPU/decode loads still need watching.

How to check a booted 1.0.1 image:

```sh
cat /sys/class/hwmon/hwmon*/name            # pwmfan
cat /sys/class/hwmon/hwmon*/pwm1            # 32 at idle
cat /sys/class/thermal/thermal_zone0/temp   # soc-thermal, millidegrees
cat /sys/class/thermal/thermal_zone0/policy # still power_allocator
dmesg | grep -i pwm-fan
```

`/sys/class/thermal/cooling_device*/type` will **not** list `pwm-fan` on this
path; that is expected, not a failure.

To tune the curve, edit `temp-trips` / `cooling-levels` in the board DTS,
rebuild the DTB with `build-kernel.sh`, then either replace
`/usr/lib/linux-image-6.1.43+/rockchip/rk3588-rock-5-itx.dtb` and reboot or
rebuild the image. Keep level 0 nonzero.

### 1.2 4 GB RAM cap

The image is clamped to the CM3588 4 GB product budget on a 24 GiB module:
`mem=4G` on the extlinux append line, and `/etc/unplugged-release` reports
`RAM=4G`. The DTS still reserves a 1 GiB CMA pool, so roughly 3 GiB is usable.
Do **not** add `cma=` on this board's command line: the DTS already defines
`linux,cma-default`, and the kernel skips the cmdline CMA when a default area
exists.

`MemTotal` has **not yet been confirmed on hardware**; it is part of the test
checklist below.

### 1.3 Repository restructured into board profiles

```
native/
  rk3588/                     shared RK3588 layer
    prepare-sysroot.sh        vendor rootfs -> cross-build sysroot (VENDOR_SHA)
    build-sdk.sh              FFmpeg-rockchip, libplacebo, mpv, renderer, shell
    ubuntu-build-packages.lock
    8821cu-linux-6.1.patch    shared Wi-Fi driver patch
    mt7612u.config            shared Wi-Fi kernel fragment
    patches/common/0001-hdmirx-hdr-capture.patch
    image/020-unplugged.sudoers   (moved from native/cm3588/image)
  boards/
    rock5itx/
      board.conf              every pin, geometry, cmdline, runtime env, stamp
      kernel.config
      patches/0001-rock5itx-dts.patch    board device tree only
      patches/legacy/         original combined port + obsolete colorimetry
      build-kernel.sh         common patches, then board patches
      assemble-image.sh       board image assembly
      build-image.sh          full pipeline orchestrator
      asound.conf, unplugged-rock5itx-cpufreq.conf, README.md
    cm3588/                   unchanged pipeline (sd-fuse + vendor images)
docs/
  BUILD.md                    build index (was the CM3588 guide)
  boards/rock5itx.md          ROCK 5 ITX pins/build/traps/verification
  boards/cm3588.md            previous CM3588 guide, links adjusted
  handoffs/                   this file and the 1.0.0 handoff
```

The kernel port was split into shared SoC/vendor patches (rk_hdmirx HDR
capture, counters, UVC, uapi headers) and a board-only DTS patch. The split
was verified byte-for-byte against the pinned Radxa commit, and the patches
apply in order to the pristine tree.

**Colorimetry finding:** the pinned Radxa commit
`3e26818dcaaac53f3d21d1de4cae17b1566c8ff4` already contains the HDMI
colorimetry fix (`AVI_COLORIMETRY`, BT.601/709). The old standalone
`hdmirx-colorimetry.patch` is obsolete, does not apply, and is kept only under
`patches/legacy/`. Do not apply it.

### 1.4 Application and renderer changes

- NV15 (10-bit 4:2:0) accepted through capture, unpack and the fused pass.
- HDMI signal classification moved to `capture_signal.h`; receiver timing
  validation in `capture_timing.h`; capture node selected by `SH_VIDEO_DEVICE`.
- Input matrix (BT.709 vs BT.2020) passed to the shader.
- Unavailable telemetry reported as `-1` so the page shows a dash.
- The shell's Cairo info panel and action toasts were removed; the OSD is now
  drawn by the renderer.
- Hostname prefix derives from `UNPLUGGED_IDENTITY_PREFIX`.
- New unit tests for capture classification, timings and the HTTP action path.
- Application version bumped to **1.0.1**.

### 1.5 Images

Version 1.0.1 images were built for both boards; see §4 and §5.

## 2. Branch and commits

Branch `rk3588/rock5itx-board` (local only):

| Commit | Subject |
|---|---|
| `92b357d` | rk3588: share the sysroot, SDK and Wi-Fi build stages |
| `d9e34b9` | board/rock5itx: pin the inputs and split the kernel port |
| `6a7e9c8` | board/rock5itx: assemble the image from the board profile |
| `22f7509` | shell/renderer: add RK3588 capture formats and move the OSD to the renderer |
| `8352447` | docs: split the build guide per board and document the ROCK 5 ITX |
| `11a2b13` | docs: correct relative links after the board-profile move |
| `1013ffd` | release: bump the application version to 1.0.1 |

This handoff is the eighth commit on the branch.

## 3. Build outputs (1.0.1)

| Board | Artifact name | SHA-256 |
|---|---|---|
| ROCK 5 ITX | `unplugged-rock5itx-1.0.1-20261205-4gb.img` | `e5d0e6c799350ba69c333623ea295c0b73029b3f53ab9bd7c805a04ce4960321` |
| CM3588 | `unplugged-cm3588-1.0.1-20261205-4gb.img` | `4f91d71b47b9945a658fa7723a3807b2bc6c2e2ad07535ac54aa1381ee920378` |

Both are raw `.img` files (do not xz them for balenaEtcher). Copy hashes
matched the build hashes exactly.

ROCK 5 ITX contents verified inside the image: app 1.0.1, `mem=4G` cmdline,
`HW=ROCK5ITX / RAM=4G` stamp, fan DTB
`27f0899c3a17406896f246428113f4189988e78b019d955c1539a8d9034eccd4`,
1 GiB CMA pool, SSH masked, root locked, shell
`2ea628cab970a897ac23bfae93e783e259840281c028b8993e8067b149428392`.
Build gates: every input/SDK hash OK, sudoers parsed, `e2fsck` clean, final
GPT check clean.

CM3588 gates: `IMAGE VERIFIED`, `APP VERIFIED` (app version 1.0.1), SDK
injected, dtbo carries `mem=4G cma=1G`, SSH masked with no host keys.

## 4. How the images were built

### ROCK 5 ITX (new pipeline, full clean build)

Inputs: the retained FriendlyElec Noble archive
(`ebed81a933400550ea6aa17ceb18e640a373fc737a9b314923e6c401001627f9`) and the
Radxa rsdk-b3 boot image
(`3b31837f0845aca54567402f00d5a470b2afe5f7fce8418f79c7af176641ae90`).

```sh
VENDOR="$HOME/inputs/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_IMAGE="$HOME/inputs/rock-5-itx_bookworm_kde_b3.output.img.xz" \
JOBS=8 bash native/boards/rock5itx/build-image.sh "$HOME/rock5itx-1.0.1-build"
```

Stages: kernel (pinned Radxa source + common/board patches), sysroot, SDK
(FFmpeg-rockchip, libplacebo, renderer, mpv+vo_zion, shell), image. All work
is under `$HOME/rock5itx-1.0.1-build/{kernel,sysroot-build,sdk,image}`.

### CM3588 (original sd-fuse pipeline, staged 1.0.1 inputs)

The CM3588 pipeline was not restructured. To build 1.0.1 the release inputs
were derived from the validated 1.0.0 artefacts:

- **SDK**: the 1.0.0 release SDK tree with only the new renderer replaced
  (`libzion_render.so`, SHA-256
  `d89aecd2037cc26ea1e36be6f64559a94c824022fda53a67ce866f444ac77a1e`);
  manifests updated. Artifact:
  `unplugged-sdk-arm64-ffe6fd228e1e2b-lp9fabf6d5057c-mpv55d3feb45c3d-mmr-dt-vp20261205.tgz`,
  SHA-256 `32549d91608bfda529c4de971acdf56dc36e6ba5d15b3b0ee8b769b82b00deaa`.
- **App**: rebuilt with `package-app.sh 1.0.1` from the validated 1.0.0
  seed/system/module payload, the new cross-built shell and the preserved
  masked OMDb key. Artifact `unplugged-app-arm64-1.0.1.tgz`, SHA-256
  `ceb1c5c0d59b82c633080ffddbe1a43da84cc476911158674e0232f7a9b54953`.
- Kernel tree: the retained 6.1.141 tree with the CM3588 patches applied.

```sh
VERSION=1.0.1 ENABLE_SSH=0 BOARD=ubuntu-noble-minimal-arm64 \
  bash native/cm3588/image/build-image.sh <sdk.tgz> <app.tgz>
```

with `SD_FUSE` and `KERNEL_SRC` at their retained locations. The final image
was produced by the sd-fuse `mk-sd-image.sh` stage.

**Provenance caveats:** the CM3588 SDK is a hybrid — the natively built 1.0.0
release tree plus the new cross-built renderer — not a clean SDK rebuild from
the new `build-sdk.sh`. The app manifest's `board:` line reports the
packaging host (WSL x86_64) because `package-app.sh` ran there. A fully clean
CM3588 SDK build with the shared stages remains outstanding. The kernel is
unchanged from 1.0.0.

## 5. What remains

### 5.1 Hardware test (next step; user tests)

ROCK 5 ITX:

1. Home bar / `/state` reports app **1.0.1**.
2. `MemTotal` ≈ 3.9 GiB and `CmaTotal` 1048576 kB in `/proc/meminfo` (also in
   the diagnostics bundle's `display.txt`); 4K Home/VP still comes up.
3. Fan: `pwm1` = 32 at idle (hwmon `pwmfan`), no full-speed at idle; ramps
   with a real 4K/GPU load.
4. HDMI capture on `/dev/video0` (NV20; NV15 only if a source provides it),
   INFO OSD drawn by the renderer, audio, web UI, Wi-Fi, updates, reboot.

CM3588:

1. App 1.0.1; `mem=4G` visible as `MemTotal` ≈ 3.9 GiB.
2. Capture, audio, Wi-Fi, renderer OSD and updates at 1.0.0 parity.

### 5.2 Push and PR (only after testing passes)

- Push `rk3588/rock5itx-board` and open a PR into `main`.
- Suggested title: "RK3588 board profiles: add ROCK 5 ITX support".
- PR body: the commit series, the shared/board layout, the fan fix and 4 GB
  cap, the application changes, the verification evidence above, the 1.0.1
  artifact hashes, and the hardware test results.
- The repository is public: keep bench addresses, SSH key material and debug
  access details out of the PR and docs.
- No history rewrite; the branch is local and unpublished, but prefer adding
  a commit over amending once it is pushed.

### 5.3 Open points

- `MemTotal` under `mem=4G` is unconfirmed until the 1.0.1 image boots.
- The fan stays at the 12.5% floor under CPU-only load; watch GPU/decode
  temperatures and tune the trips in the board DTS if needed.
- NV15 capture is implemented but not hardware-validated; HLG, HDR10+ dynamic
  metadata and LLDV/EDID negotiation remain open as recorded in the 1.0.0
  handoff.
- CM3588: clean SDK rebuild from the shared stages, and a fresh capture/audio
  regression pass on the new renderer, are still outstanding.
- If SSH is needed while testing 1.0.1, rebuild the ROCK 5 ITX image with
  `SSH_AUTHORIZED_KEY=<key.pub>` (documented in the build index). Do not commit
  keys or document debug access in the public repo.

## 6. Where things live

Repository:

- Shared stages and patches: `native/rk3588/`
- Board profile: `native/boards/rock5itx/` (`board.conf` is the single source
  of pins and geometry)
- CM3588 pipeline and patches: `native/cm3588/`
- Build index and board guides: `docs/BUILD.md`, `docs/boards/`
- Handoffs: `docs/handoffs/`

Build host (retained):

- `$HOME/rock5itx-1.0.1-build/` — kernel, sysroot-build, sdk, image
- `$HOME/cm3588-1.0.1-input/` — staged 1.0.1 SDK and app tarballs
- `$HOME/cm3588-1.0.1-staging/` — SDK/app staging trees
- CM3588 sd-fuse tree and its `out/` image directory

Artifacts (image share): the two `1.0.1-20261205-4gb.img` files named in §3,
each with a `.sha256` beside it.

## 7. Pick-up checklist

1. Read this handoff, [BUILD.md](../BUILD.md) and
   [boards/rock5itx.md](../boards/rock5itx.md).
2. Confirm `git status` is clean and the branch is still `rk3588/rock5itx-board`
   at `1013ffd` (or later); **do not push before the test confirmation**.
3. Flash and test both 1.0.1 images (§5.1); record `MemTotal`, fan behaviour,
   the 1.0.1 display, OSD, capture and CM3588 parity.
4. If the tests pass: push the branch and open the PR (§5.2). If a fix is
   needed, edit the board profile (`board.conf`, DTS patch, assembler) and
   rebuild — do not hot-patch the image by hand.
5. After merge: tag the release, and only then decide whether the CM3588 SDK
   needs a clean rebuild for the next release.