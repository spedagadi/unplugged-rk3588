# Unplugged for RK3588 - CM3588 setup guide

Unplugged firmware turns a supported CM3588 device into an HDMI video processor
and media player. Use this guide to connect the hardware, power it on, open the
configuration webpage using the on-screen QR code, and set up your display,
network and media.

**First-time setup order:** connect the hardware -> connect Ethernet -> power
on -> scan the TV's QR code -> configure the webpage -> test playback.

No terminal commands are needed for normal setup.

For the full control-by-control walkthrough, see the
[webpage setup guide](docs/WEBPAGE-SETUP-GUIDE.md).
Developers: see [Building the image](#building-the-image) below and the
[build index](docs/BUILD.md).

![Unplugged Home dashboard and movie library captured using the built-in PNG function](docs/images/dashboard.png)

*The TV's Home dashboard, captured directly at 3840x2160 using Unplugged's
built-in PNG function. Device connection details are hidden in this public
image. Scan the QR code on your own TV to open your device's configuration.*

## Building the image

This tree builds Unplugged RK3588 images for three boards: **FriendlyElec
CM3588** (the customer setup guide below), **Radxa ROCK 5 ITX**, and **Orange
Pi 5 Plus** (validation, not release-grade). Device owners can skip this
section. The build index with the shared stages, pins and current artifact
hashes is [docs/BUILD.md](docs/BUILD.md).

### Build host

- Ubuntu 24.04 on x86-64 or WSL2, with loop mounts and passwordless `sudo`.
- Several tens of GiB free, plus network access for the pinned sources and
  packages unless a verified cache is supplied.
- `git`, `make`, an AArch64 cross toolchain, `qemu-aarch64-static`, `meson`,
  `ninja`, `pkg-config`, `rsync`, `simg2img`, `sgdisk`, `e2fsck`,
  `device-tree-compiler`, `openssl` and the tools each stage checks.
- Use a **new, non-existent** work directory per build. The scripts mount,
  replace and clean files inside it.
- Release images mask SSH and lock accounts. A ROCK 5 ITX debug image can be
  built with `SSH_AUTHORIZED_KEY`; never distribute one.

### FriendlyElec CM3588

The CM3588 keeps the FriendlyElec sd-fuse pipeline and does not use the shared
board stages. The complete input list is in
[docs/boards/cm3588.md](docs/boards/cm3588.md).

Prepare the FriendlyElec base/boot inputs, the sd-fuse and kernel trees, and
verified SDK and app tarballs. The 1.0.1 candidate used the validated 1.0.0
SDK tree with the new renderer and the 1.0.1 shell; a clean SDK rebuild from
the shared stages is outstanding.

```sh
export SD_FUSE=/path/to/sd-fuse_rk3588
export KERNEL_SRC=/path/to/kernel-rockchip
ENABLE_SSH=0 VERSION=1.0.1 \
  bash native/cm3588/image/build-image.sh /path/to/sdk.tgz /path/to/app.tgz
```

The raw image is written under `$SD_FUSE/out`. Keep `ENABLE_SSH=0` for a
customer image; the build runs its own image/app verification.

### Radxa ROCK 5 ITX

Inputs are the FriendlyElec Noble rootfs and the Radxa rsdk-b3 boot image; the
URLs and SHA-256 pins are in `native/boards/rock5itx/board.conf`.

```sh
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_IMAGE="$HOME/downloads/rock-5-itx_bookworm_kde_b3.output.img.xz" \
JOBS=4 bash native/boards/rock5itx/build-image.sh "$HOME/rock5itx-build"
```

The pipeline builds the pinned Radxa kernel, the sysroot, the SDK and then the
image. Output:
`$HOME/rock5itx-build/image/unplugged-rock5itx-source-7gb.img` plus
`SHA256SUMS`. The 1.0.1 release artifact is this build renamed; see the
[board guide](docs/boards/rock5itx.md). The work directory must not exist.

### Orange Pi 5 Plus

Inputs are not in the repository. You need the FriendlyElec Noble rootfs, the
Orange Pi 5 Plus 1.2.2 vendor image, and `rtw89/rtw8852b_fw.bin`. Extract:

- the **first 30 MiB** of the vendor image as the boot head
  (`dd if=<vendor>.img of=opi-sd-head.img bs=512 count=61440`);
- the vendor `/boot` files `uInitrd-6.1.99-rockchip-rk3588`,
  `initrd.img-6.1.99-rockchip-rk3588`, `boot.scr` and `boot.cmd` into a
  boot-stage directory;
- `rtw89/rtw8852b_fw.bin` into a firmware directory.

```sh
VENDOR="$HOME/downloads/ubuntu-noble-minimal-arm64-images-20280806.tgz" \
BOOT_HEAD="$HOME/inputs/opi5plus/opi-sd-head.img" \
BOOT_STAGE="$HOME/inputs/opi5plus/boot" \
FIRMWARE="$HOME/inputs/opi5plus/firmware" \
JOBS=8 bash native/boards/opi5plus/build-image.sh "$HOME/opi5plus-build"
```

Omit `SDK` to build the shared sysroot and SDK from source. The 2026-12-05
validation image reused the ROCK 5 ITX 1.0.1 SDK and compiled only the OPi
kernel; the clean from-scratch path has not been exercised end-to-end.
Output: `image/unplugged-opi5plus-1.0.1-validation-4gb.img` plus
`SHA256SUMS`. This board is a validation target, not release-grade.

### Verify and flash

- Artifacts are raw `.img` files; do not xz them for flashing.
- Check the image's SHA-256 against the adjacent `.sha256` or `SHA256SUMS`.
- Offline gates: the ROCK 5 ITX assembler runs its own checks; the Orange Pi
  5 Plus profile has `native/boards/opi5plus/verify-image.sh <image>`; the
  CM3588 build runs its image/app verification.
- Flash to a separate card, verify the write, and boot the exact image.
  Filenames and a successful build are not acceptance tests.

### Signed updates

Every image carries `/etc/unplugged/release_pub.pem`, the Ed25519 public key
used by `unplugged-update.sh`. Its DER SHA-256 is
`bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a` and is
shared by CM3588, ROCK 5 ITX and Orange Pi 5 Plus. The private key never
exists on a board. Sign the channel manifest with the matching release key;
a different key fails closed. See
[BUILD.md](docs/BUILD.md#update-signing).

## CM3588 specifications

### Video input and playback

| Specification | Capability |
|---|---|
| Operating modes | HDMI video processor and media player |
| HDMI input | External HDMI video source |
| Tested HDMI input | 3840 x 2160, 50 fps, HDR10, 10-bit 4:2:2 |
| HDR formats | HDR10; HDR10+ PQ base tone mapping |
| Dolby Vision playback | Profiles 5, 7 and 8, including Profile 7 FEL/MEL |
| Media sources | USB, SMB, NFS and Plex direct play |
| Disc folders | BDMV folder playback |
| Media library | On-screen movie and TV library with artwork |

### Picture processing

| Specification | Capability |
|---|---|
| Tone mapping | Unplugged tone curve; HDR to a configurable SDR display target |
| Display target | Adjustable SDR peak brightness, output gamut and transfer |
| Zion ML grading | Three models for gamma, highlight roll-off and shadow recovery |
| Grading modes | Auto, Manual and Off |
| Chroma | Chroma adjustment and selectable processing modes |
| Post-processing | Debanding, micro-contrast and 10-bit dithering |
| Performance profiles | Automatic HDMI processing profiles based on input resolution and frame rate |

### Display, aspect ratio and subtitles

| Specification | Capability |
|---|---|
| Display connection | HDMI output to TV, projector or AVR |
| Renderer | 10-bit RGB processing target; actual HDMI output depends on the display and connection |
| SDR output gamut | BT.709, BT.2020 or DCI-P3 (D65); configurable display transfer |
| Refresh | Content-aware display refresh where supported; optional integer refresh |
| Aspect ratio | Non-linear stretch with horizontal, vertical and split-axis controls |
| NLS controls | Center protection, strength, curve, bar removal and crop |
| Subtitles | Track, language and visibility selection |
| Subtitle placement | Playback placement adapts to picture area and NLS where detected |

### Audio, networking and control

| Specification | Capability |
|---|---|
| Player audio | PCM or bitstream, depending on the connected HDMI endpoint |
| Audio controls | Track and language selection, volume, mute and delay |
| Network | Ethernet; Wi-Fi using an MT7612U USB adapter |
| Remote control | Browser-based remote for phone, tablet or computer |
| Setup | On-screen QR code; webpage-based configuration |
| Monitoring | Live input/renderer comparison, pipeline status and performance counters |
| Presets | Editable picture presets with automatic saving |
| Maintenance | Settings backup and signed software-update support |

## Contents

- [Building the image](#building-the-image)
  - [Build host](#build-host)
  - [FriendlyElec CM3588](#friendlyelec-cm3588)
  - [Radxa ROCK 5 ITX](#radxa-rock-5-itx)
  - [Orange Pi 5 Plus](#orange-pi-5-plus)
  - [Verify and flash](#verify-and-flash)
  - [Signed updates](#signed-updates)
- [CM3588 specifications](#cm3588-specifications)
- [1. What you need](#1-what-you-need)
- [2. Connect the hardware](#2-connect-the-hardware)
- [3. Install firmware if needed](#3-install-firmware-if-needed)
- [4. Power on and scan the QR code](#4-power-on-and-scan-the-qr-code)
- [5. Connect to Wi-Fi](#5-connect-to-wi-fi)
- [6. Configure the display and picture](#6-configure-the-display-and-picture)
- [7. Choose HDMI processing or media playback](#7-choose-hdmi-processing-or-media-playback)
- [8. Check the input and renderer signals](#8-check-the-input-and-renderer-signals)
- [9. Use the smart plug and shut down safely](#9-use-the-smart-plug-and-shut-down-safely)
- [10. Back up, update and get help](#10-back-up-update-and-get-help)
- [Licensing and credits](#licensing-and-credits)
- [Troubleshooting](#troubleshooting)
- [Setup checklist](#setup-checklist)

## 1. What you need

| Item | Purpose |
|---|---|
| Supported CM3588 device, suitable cooling and its recommended power adapter | Runs Unplugged. Keep ventilation unobstructed. |
| TV, projector or AVR and suitable HDMI cable(s) | Displays the library and processed video. The entire chain must support the selected resolution and refresh rate. |
| **MediaTek MT7612U chipset USB Wi-Fi adapter**, if using Wi-Fi | Wireless network connection. Buy by chipset, not just by brand or appearance. |
| Ethernet cable and router connection | Recommended wired connection; also used to reach the webpage for first-time Wi-Fi configuration. |
| **Smart plug with remote on/off control** | Remotely controls power to the CM3588's power adapter. |
| Phone, tablet or computer on the same local network | Scans the on-screen QR code and runs the control webpage. |
| USB media drive, if using local media | Holds your movies. |
| External HDMI source and another HDMI cable, if using video processor mode | Feeds video into the CM3588's HDMI input. |
| Firmware boot media, if the device is not already prepared | Use the correct CM3588 firmware image and installation instructions. |

### Required Wi-Fi chipset

For the Wi-Fi setup described here, use an **MT7612U-based adapter**, such as
[The Pi Hut Dual-Band USB WiFi Adapter (5GHz/2.4GHz MT7612U)](https://thepihut.com/products/dual-band-usb-wifi-adapter-for-raspberry-pi-5ghz-2-4ghz-mt7612u).

Check that the actual adapter you order uses **MT7612U**. A similarly named or
similar-looking adapter may contain a different chipset.

**The Wi-Fi dongle must go in the bottom blue USB 3.0 port. The USB media
drive must go in the port immediately above it.**

## 2. Connect the hardware

Make the connections before switching on the device.

### USB port assignment

Use the following assignment for the stacked USB ports:

```text
Port immediately above the blue USB 3.0 port  -> USB media drive
Bottom blue USB 3.0 port                     -> MT7612U Wi-Fi dongle
```

Do not swap the Wi-Fi dongle and media drive between these two ports.

### HDMI, network and power connections

1. Connect the CM3588's **HDMI OUT** to your display, or to the appropriate
   input of your AVR/display chain.
2. For video processor use, connect your external player's/source's HDMI
   output to the CM3588's **HDMI IN**. Skip this connection if you only want
   to play media from USB or a network source.
3. If using Wi-Fi, insert the **MT7612U adapter into the bottom blue USB 3.0
   port**.
4. If using a USB media drive, connect it to the **USB port immediately above
   that blue USB 3.0 port**.
5. Connect an Ethernet cable from the CM3588 to your router or network switch.
   Keep this connected until wireless setup is complete, even if you intend
   to use Wi-Fi afterwards.
6. Configure the smart plug using its manufacturer's app. Connect the CM3588's
   power adapter through that plug, then connect the adapter to the CM3588.
   Leave the smart plug off until you are ready to boot.
7. Connect your phone/tablet/computer to the same reachable local network.
   A phone on your router's normal Wi-Fi can control a CM3588 connected to
   that router by Ethernet.

HDMI input and output are not interchangeable. Do not connect your display
to HDMI IN.

> **Why Ethernet first?** The Wi-Fi dongle does not automatically know your
> wireless network or password. Ethernet lets you open the configuration
> webpage and enter those details. The on-screen QR code opens the webpage;
> it does not provision Wi-Fi or create a hotspot.

## 3. Install firmware if needed

If your device already has Unplugged installed, skip to the next section.

1. Obtain the **CM3588-specific Unplugged image** and its checksum from the
   maintainer or the applicable [published release](https://github.com/spedagadi/unplugged-rk3588/releases),
   when available. Do not substitute an image for another RK3588 board.
2. Follow that release's boot-media instructions. For the 1.0.0 raw image
   dated 2026-12-01, use a **16 GB or larger card**.
3. Verify the download checksum. Flash the raw `.img` using balenaEtcher and
   allow its verification to finish.
4. Check the selected target carefully: flashing erases it. Preserve an
   existing working card and back up any settings you need.
5. With the CM3588 powered off, insert the prepared boot media as directed by
   the release instructions.

For the 2026-12-01 image, use the raw image rather than an `.xz` archive.
The `4gb` suffix in that image's filename refers to the **RAM configuration**,
not the required card capacity.

## 4. Power on and scan the QR code

1. Turn on the display and AVR, if used, and select the connected HDMI input.
2. Turn on the smart plug to supply power to the CM3588. If required by your
   board's power configuration, press its physical power button.
3. Wait for Unplugged's **Home/library screen** to appear on the TV.
4. Find the **QR code near the clock in the Home screen's top banner**.
5. Scan it with your phone's camera and open the link.
6. Confirm that the configuration webpage loads and its live status updates.
   Bookmark the page.

If scanning is inconvenient, enter the device's displayed address manually:

```text
http://<device-address>:8080/
```

Replace `<device-address>` with the actual address shown on your TV or in
your router's connected-device list. Do not use another installation's address.

If no usable address appears, check Ethernet and wait for your router to assign
one. Your browser must be able to reach the device on the local network;
guest-network isolation, a VPN or mobile data alone may prevent this.

The webpage is a remote controller. The library and video appear on the TV,
not as a video stream inside your phone's browser.

**Keep the control page on a trusted LAN. Do not forward port 8080 to the
Internet.** Use the smart plug's supported remote-control method for remote
power, rather than exposing the Unplugged webpage publicly.

## 5. Connect to Wi-Fi

Skip this section if you will keep using Ethernet.

1. Keep Ethernet connected and confirm the **MT7612U dongle is in the bottom
   blue USB 3.0 port**.
2. In the webpage, open **DEVICE > NETWORK**.
3. Select **Scan**, choose your wireless network, enter its password and
   select **Connect**.
4. Wait for the connected status. Note the wireless **Address**.
5. Open `http://<wireless-address>:8080/` from a phone/computer that can reach
   that network.
6. Confirm the page works through the wireless address before unplugging
   Ethernet.
7. Bookmark the wireless address. If the address changes later, use the QR
   code/current address on the TV again.

A network change can temporarily disconnect your browser. Reopen the current
address instead of repeatedly selecting Connect. A DHCP reservation in your
router can keep the address consistent.

The NETWORK section is hidden if no wireless adapter is detected. If it is
missing, check the chipset and designated USB port, then see Troubleshooting.
For high-bitrate network media, prefer Ethernet when available; wireless
performance depends on your network and reception.

## 6. Configure the display and picture

### Find your way around

| Webpage tab | Main use |
|---|---|
| REMOTE | Navigate the TV library; control playback, volume and mute. |
| PLAYBACK | Configure media sources, audio and subtitles. |
| HDR | Tone mapping, display brightness target, gamut, transfer and post-processing. |
| ZION | Automatic/manual grading, chroma and LUT settings. |
| OUTPUT | Display mode, refresh behaviour and non-linear stretch (NLS). |
| DEVICE | Live input/output signals, pipeline status, network, maintenance and support. |

Select section headings to expand them. On phones, scroll the tab rail if
necessary.

<details>
<summary>Preview the mobile control webpage</summary>

These are real player-mode examples, not recommended defaults or performance
certification. Device and network details are obscured. The remote's library
navigation is unavailable during playback; return Home to navigate the library.

<img src="docs/images/mobile-remote.png" width="270" alt="Remote controls during media playback">
<img src="docs/images/mobile-playback-audio.png" width="270" alt="Playback audio and track selection">
<img src="docs/images/mobile-hdr-tonemap.png" width="270" alt="HDR tone-mapping controls">
<img src="docs/images/mobile-zion-grade.png" width="270" alt="ZION grading controls">
<img src="docs/images/mobile-output-display.png" width="270" alt="Output display modes">
<img src="docs/images/mobile-device-live-comparison.png" width="270" alt="Device live input and renderer comparison">

See the [webpage setup guide](docs/WEBPAGE-SETUP-GUIDE.md) for more views,
including Wi-Fi, source setup, pipeline and maintenance.
</details>

### Choose an editable preset

Open **PRESET** and select an editable preset, or choose **New preset...**.
**Default is read-only.** Changes save automatically; wait for the pending-save
marker to clear before restarting or shutting down.

A performance-policy lock is different from the Default lock: changing presets
cannot bypass a restriction imposed by the running input format.

### Set the display mode

1. Open **OUTPUT > DISPLAY**.
2. Check the detected display and **In use now** mode.
3. Start with **Automatic (display preferred)**, or select a mode advertised
   by your complete HDMI chain.
4. After changing modes, allow the picture to re-lock and the webpage to
   reconnect.
5. Leave **OUTPUT > ADVANCED > Use integer refresh rates** enabled initially.

The actual refresh can change to match content. For example, a 23.976 fps file
may be presented at 24 Hz. A display advertising 60 Hz does not certify the
device's processing performance at 4K60.

### Set the picture target

The normal configuration tone-maps HDR content to an **SDR output target**.
Do not force the display into HDR just because the source is HDR.

- Leave **HDR > Tonemap > Tone map** on and start with the supplied tone curve.
- Set **SDR display nits** to the display's measured/calibrated SDR peak, not
  its advertised HDR peak. Retain the supplied value if unsure.
- Use **BT.709** output gamut unless you have a deliberately matched
  wide-gamut calibration.
- Match **Display transfer** to the display calibration; Gamma 2.2 is a
  starting point for a display calibrated to it.
- Retain the supplied AUTO grading, LUT and 10-bit dither settings initially.
- Leave HDR/curve passthrough off for normal tone-mapped operation.
- Start with NLS off; enable it later only if you want its geometry changes.

Keep the display's own gamut and transfer settings consistent with this target.
The supplied movie preferences may have debanding and microcontrast enabled;
those quality preferences are not a guarantee of zero drops on every title.
For a high-load performance baseline, test with those optional enhancements
off before adding them back.

## 7. Choose HDMI processing or media playback

### A. HDMI video processor

1. Connect and turn on the external HDMI source.
2. Choose a source format supported by the complete chain.
3. Select **HDMI Input** in the webpage's mode bar.
4. Allow the input to lock, then open **DEVICE > LIVE**.
5. Check the Input row and automatic **Pipeline profile**.

The profile follows stable **input resolution and frame rate**, not the
fluctuating rendered-fps estimate or your chosen picture preset.

| Input | Automatic profile | Main restrictions |
|---|---|---|
| Unknown/acquiring | Safe acquisition | Deband, microcontrast and NLS off. |
| Below 4K, up to 60 fps | Full Quality | User preferences. |
| 4K, nominal 23.976-25 fps | Cinema Quality | User preferences. |
| 4K, nominal 29.97-30 fps | Balanced | Microcontrast off; deband iterations limited to 1. |
| 4K, above 30 through nominal 50 fps | Lean | Deband and microcontrast off; NLS optional. |
| 4K, above 50 fps, including 59.94/60 | Strict Lean | Deband, microcontrast and NLS off. |

Small tolerances accommodate measured/fractional rates. Inputs above 60.1 fps
also select Strict Lean; this does not qualify those formats.

Disabled controls explain their policy lock. Your requested movie preferences
are retained and return when the restriction ends.

**Performance status for the current 1.0.0 test build:** 4K50 HDR10 VP passed
the recorded zero-fault Lean test, including NLS off/on. **4K59.94/60 HDR10
is not hardware-qualified.** Strict Lean is a workload policy, not a 60 fps
certification. Long-duration mode-switch memory stability and numbered-frame
identity testing also remain release gates. Check the notes for your exact
firmware before relying on an unqualified format.

**Audio out is N/A in VP mode.** This does not certify external-source audio
routing. Arrange and test that audio path separately.

### B. Media player

1. Select **Home** to return to the on-TV library. Confirm the stop prompt if
   a title is already playing.
2. Connect your media drive to the **port above the bottom blue USB 3.0 port**.
   Allow it to mount and index.
3. If needed, use **PLAYBACK > SOURCES > Index now**.
4. Use the **REMOTE** tab's arrows, OK and Back to select a title on the TV.

For network media, open **PLAYBACK > SOURCES > Add a source...**:

| Source | Setup |
|---|---|
| SMB / Windows share | Enter the server host/IP and share name separately; provide account details if required. Leave Read-only enabled for normal playback. |
| NFS | Enter the server host/IP and absolute export path beginning with `/`. |
| Plex | Select Link with Plex, enter the displayed code at [plex.tv/link](https://plex.tv/link), then add your server. Playback uses direct play, not transcoding. |

Source names use 1-24 letters, digits, hyphens or underscores, without spaces.
For SMB, enter a host and share separately, not a combined `smb://...` URL.

Preserve BDMV folder structure and launch the disc's library entry, rather than
an individual transport-stream file. Do not use the library-wipe action to
perform a routine rescan: it removes library state and sources.

Under **PLAYBACK > AUDIO**, choose language, track and PCM/Bitstream as
appropriate for the connected HDMI audio endpoint. Check mute and volume.
A multichannel source can correctly produce stereo PCM if the sink advertises
only stereo. Check actual **Audio out** under DEVICE > LIVE.

Choose subtitle language, track and visibility under **SUBTITLES**. Leave audio
delay at zero until you have checked lip sync.

## 8. Check the input and renderer signals

With video running, open **DEVICE > LIVE**. The Input and Renderer rows compare:

- Resolution.
- Container/codec or live transport.
- HDR format.
- Colour primaries, matrix and range.
- Transfer characteristic (TRC).
- Pixel format, bit depth and chroma subsampling.
- Source frame rate in **fps**, versus display refresh in **Hz**.

On phones, swipe the table sideways to see every column; row labels remain
pinned.

For normal tone mapping, **HDR10 / BT.2020 / PQ input** can correctly produce
**SDR / BT.709 / Gamma 2.2 output**. Those rows are not supposed to be identical.
The Renderer row describes the RGB framebuffer/processing target, **not a
measurement of the electrical HDMI-wire encoding**.

Source labels distinguish supported metadata such as HDR10, detected HDR10+
and Dolby Vision profiles when available. Detection is not a promise that
every dynamic-metadata format is processed: HDR10+ currently uses the PQ base.
HDMI input does not expose the original file's Dolby Vision profile. Unknown
information must not be interpreted as a verified format.

For the recorded 4K50 HDR10 VP baseline:

1. Confirm the source really reports **3840x2160, approximately 50 fps, HDR10**.
2. Confirm **Lean** and a **50 Hz** renderer, with NLS initially off.
3. Let acquisition settle, record the starting counters, and observe
   representative content for at least two minutes.
4. Check that capture drops, DMA errors, display repeats and flip/time-out
   errors do not increase in this matched-rate test.
5. If you want NLS, enable it and repeat the check.

Do not apply the matched-rate repeat rule blindly to different-rate output:
25 fps input presented at 50 Hz necessarily holds pictures across refreshes.
Capture loss and repeated display refreshes are different observations.
Counter checks and a low processing-time reading are not proof of unlimited
zero-drop operation or numbered-picture identity.

## 9. Use the smart plug and shut down safely

Keep the smart plug available for remotely restoring power, but **do not use
routine hard power cuts as a substitute for shutdown**.

### Turn off

1. Stop playback and wait for pending settings saves, media indexing, backups
   and updates to finish.
2. Select **DEVICE > MAINTENANCE > Shut down** and confirm.
3. Allow shutdown to complete before turning the smart plug off. A disconnected
   webpage by itself is not proof that shutdown has finished; establish the
   normal shutdown behaviour locally during initial setup.

Never cut power while flashing, updating or writing settings/media.

### Turn on remotely

Turn the smart plug on. After a software shutdown, a plug that is still on
must be switched off and then back on to restore power.

**Test this once while you are physically present.** Confirm your CM3588 boots
when power is restored. If its board/power configuration requires the physical
power button, the smart plug alone cannot provide unattended startup; resolve
that before relying on remote use. The Unplugged webpage cannot wake a
powered-off device.

To restart without removing power, use **DEVICE > MAINTENANCE >
Reboot the Device**.

## 10. Back up, update and get help

In **DEVICE > MAINTENANCE**, optionally set a friendly device name, select your
time zone and check the displayed time.

Under **DEVICE > SUPPORT**:

- **Back up settings > Download backup:** keep a copy after setup and before
  major changes. Treat it as private configuration, not a complete backup of
  your media or library/watch progress.
- **Restore settings:** back up first; restoration replaces configuration and
  restarts the app.
- **Software update > Check now:** use the configured update channel. "No
  channel" means update checks are not configured.
- **Install update file:** use only a signed update supplied for your device.
  Do not interrupt installation or restart.
- **Diagnostics > Download bundle:** collect this for support and share it
  privately; it can contain network information and media paths.

Customer images may have **SSH disabled**. Normal setup uses the webpage and
local display; SSH access is not required.

## Licensing and credits

Unplugged is a community project, provided without commercial support.
Original Unplugged application code and Zion models in the current source
tree, where the project controls the rights, are licensed under
**[GPL-3.0-only](docs/GPL-3.0.txt)**. Earlier licence grants remain valid. Image components and
third-party material retain their own licences; no single licence covers the
entire image.

| Credits | Licence or terms |
|---|---|
| MPC-BE contributors | GPL-3.0-or-later notices on incorporated tone/feature code |
| mpv contributors | Upstream GPL-2.0-or-later; the patched player links the renderer |
| FFmpeg and ffmpeg-rockchip contributors | The tested 1.0.0 SDK identifies its FFmpeg library as GPL-3.0-or-later |
| libplacebo contributors | LGPL-2.1-or-later |
| Linux, Rockchip and FriendlyElec contributors | Linux kernel GPL-2.0; other components have their own terms |
| Shiandow and igv, KrigBilateral | LGPL-3.0-or-later |
| Project Nayuki, QR Code generator | MIT |
| Inter Project Authors | SIL Open Font License 1.1 |

These are selected credits, not a complete list of image components.

The 1.0.0 image's release-specific licence notices and corresponding source
still need verification and provision before redistribution; this setup
repository does not itself contain the complete image source.

## Troubleshooting

| Problem | What to check |
|---|---|
| No Home screen | Check power, the selected TV/AVR input, HDMI OUT cabling and the correct CM3588 firmware/boot media. |
| No QR code or usable address | Connect Ethernet to the router, allow address assignment and check the router's device list. The QR needs a usable control-page address. |
| QR scans but webpage will not open | Confirm the current address, port 8080 and a reachable local network. Check guest/client isolation, VPN and mobile-data routing. |
| No NETWORK section | Check that the adapter is MT7612U and in the bottom blue USB 3.0 port. Keep Ethernet available. If still undetected after a safe reboot, collect diagnostics; do not install random driver packages. |
| Page disconnects after joining Wi-Fi | Reopen the wireless address. Verify that connection before removing Ethernet. |
| USB library is empty | Put the drive in the port above the blue USB 3.0 port; allow mounting/indexing, then use Index now. Do not wipe the library to rescan. |
| HDMI Input is waiting | Check source power, HDMI IN versus OUT and source-format compatibility; allow re-negotiation to settle. |
| Picture controls are disabled | Select an editable preset if Default is active; otherwise read the automatic profile/content lock reason. |
| Wrong brightness or colours | Match the configured SDR nits, gamut and transfer to the display; check Input versus Renderer rather than forcing HDR on the TV. |
| Stutter or increasing fault counters | Check the actual input format, output refresh, profile and optional processing. Restore the baseline and collect diagnostics. |
| No audio | Check mute, volume, track, PCM/Bitstream and the HDMI endpoint's capabilities. VP Audio out is N/A; verify that path separately. |
| Device will not restart from the smart plug | Confirm that power was actually removed after shutdown and restored. A physical power button may still be required by the board configuration. |

## Setup checklist

- [ ] HDMI OUT reaches the display; HDMI IN is connected only for VP use.
- [ ] MT7612U Wi-Fi dongle is in the **bottom blue USB 3.0 port**, if used.
- [ ] USB media drive is in the **port immediately above it**, if used.
- [ ] Smart plug controls the CM3588 power adapter; safe shutdown/startup has
      been tested locally.
- [ ] QR code opens the configuration webpage.
- [ ] Wi-Fi works through its own address before Ethernet is disconnected,
      if switching to wireless.
- [ ] Editable preset, display mode and picture target are configured.
- [ ] Media source or HDMI input, audio and subtitles are checked.
- [ ] Input/Renderer comparison and representative playback are verified.
- [ ] Settings backup is saved.
- [ ] Unqualified formats or remaining release gates are not mistaken for
      completed performance testing.
