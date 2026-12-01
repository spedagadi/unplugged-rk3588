# Unplugged webpage setup guide

Use this guide to connect to your device, configure its display and picture,
set up HDMI video processing or media playback, and check that it is working
correctly. No terminal commands are required.

**Applies to:** the CM3588 webpage with REMOTE, PLAYBACK, HDR, ZION, OUTPUT and
DEVICE tabs, including the Input/Renderer comparison table and automatic VP
profiles. Older firmware may show different controls.

**Choose your route:** everyone completes sections 1-3. For an external HDMI
source, continue with section 4; for library playback, use section 5. Finish
with the signal checks, backup and completion checklist in sections 6-8.

> **Current performance qualification:** 4K50 HDR10 VP has passed zero-fault
> testing with the Lean profile, including NLS off/on changes. 4K59.94/60 HDR10
> is not yet hardware-qualified. Selecting Strict Lean does not certify 60 fps
> operation. Long-run stability after repeated player/VP mode switching also
> remains under investigation.

The mobile screenshots below are real examples captured during player
playback. Device and network details are obscured. Settings and counters shown
are not factory defaults, recommendations or zero-drop qualification results.
In particular, post-FX enabled in an image is not the recommended starting
baseline. Follow the instructions and performance qualifications in this guide.

## 1. Connect the device and open the webpage

Before powering on, connect an **MT7612U chipset Wi-Fi dongle to the bottom
blue USB 3.0 port**, if using wireless networking. For example, use the
[MT7612U dual-band adapter from The Pi Hut](https://thepihut.com/products/dual-band-usb-wifi-adapter-for-raspberry-pi-5ghz-2-4ghz-mt7612u).
Connect a **USB media drive to the port immediately above it**, not the
Wi-Fi port. Connect the device's recommended power adapter through your
configured smart plug for remote power control.

1. Connect the device's HDMI output to your display or AVR.
2. For VP use, connect your external video source to the device's HDMI input.
   The input and output connections are not interchangeable.
3. Connect the device to your router with Ethernet for initial setup. Connect
   your phone, tablet or computer to the same local network.
4. Power on the display and AVR if used, then turn on the smart plug to power
   the device. Press the physical power button if required by your board.
   Select the correct display input and wait for the Home screen.
5. Scan the QR code on the Home screen, or open the control address shown
   there in your browser. The address uses this form:

   ```text
   http://<device-address>:8080/
   ```

   Replace `<device-address>` with your device's actual IP address. Do not copy
   an address from someone else's installation. If necessary, find the device
   in your router's connected-device list.
6. Confirm that the webpage responds and its live status updates. Bookmark it.

![Unplugged Home dashboard captured directly using the built-in PNG function](images/dashboard.png)

*The TV's Home/library screen. Device connection details are hidden in this
public example; scan the QR code displayed on your own TV.*

Use the webpage only on a trusted local network. Do not expose its control port
to the Internet. If your router changes the device's address, reopen the address
currently shown on the TV; a router DHCP reservation can keep it consistent.

The QR code opens the webpage; it does not join your wireless network or
create a hotspot. Use Ethernet to reach the page for first-time Wi-Fi setup.

### Optional: configure Wi-Fi

Keep Ethernet connected while setting up wireless access.

1. Open **DEVICE > NETWORK**.
2. Select **Scan**, choose your network, enter its password and select
   **Connect**.
3. Wait for the connected status and note the wireless **Address**.
4. Put your phone/computer on a network that can reach that address, then open
   `http://<wireless-address>:8080/`.
5. Confirm that the page works over the new connection before removing
   Ethernet, if you intend to use Wi-Fi alone.

NETWORK is hidden when the device has no wireless adapter. A network change
may disconnect the browser temporarily; reconnect using the new address rather
than repeatedly pressing Connect.

<details>
<summary>View DEVICE &gt; NETWORK</summary>

<img src="images/mobile-device-network.png" width="320" alt="Device network status and scan controls with network details obscured">
</details>

## 2. Learn the controls and choose an editable preset

| Tab | What you use it for |
|---|---|
| REMOTE | Navigate the library shown on the TV; control playback, volume and mute. |
| PLAYBACK | Add media sources; choose audio, subtitle and playback preferences. |
| HDR | Tone mapping, display brightness target, gamut, transfer and post-processing. |
| ZION | Enable ML grading, select Auto/Manual/Off, chroma and LUT settings. |
| OUTPUT | Select the display mode, configure NLS and integer refresh behaviour. |
| DEVICE | Inspect input/output signals, performance, network, maintenance and support. |

Select a section heading to expand it. On a narrow screen, scroll the tab rail
if the tab you need is off-screen.

Before changing the picture:

1. Open the **PRESET** menu near the top of the page.
2. Select an editable preset, or select **New preset...** and give it a name.
3. Make adjustments. Changes are saved automatically; allow the pending-save
   marker beside the preset name to clear before restarting or removing power.

**Default is read-only.** Select or create an editable preset if picture
controls are locked by Default.

Display-target settings and playback-language preferences are device/global
preferences, not different looks to be changed by switching picture presets.
An automatic performance lock is different from the Default lock: choosing
another preset cannot bypass it.

<details>
<summary>View the REMOTE tab</summary>

<img src="images/mobile-remote.png" width="320" alt="Remote tab during player playback">

This example shows Player active, so library navigation is unavailable.
Return Home to navigate the TV library.
</details>

## 3. Set up the connected display

Do this before starting performance tests or tuning a title.

1. Open **OUTPUT > DISPLAY**.
2. Check the detected display name and **In use now** mode.
3. Start with **Automatic (display preferred)**, or select an advertised
   resolution/rate that your complete HDMI chain supports.
4. Expect a brief picture interruption and possible app restart while the
   display re-locks. Wait for the page to reconnect.
5. Recheck **In use now** and, once video is running, the Renderer row under
   **DEVICE > LIVE**.

For the qualified 4K50 VP setup, the chain must support 3840x2160 at 50 Hz.
The advertised modes describe display compatibility, not a processing
performance certification. A 60 Hz entry does not mean 4K60 VP has been
qualified.

The device matches refresh to the content where supported. The chosen setup
mode and the mode actually in use during playback may therefore differ.

Leave **OUTPUT > ADVANCED > Use integer refresh rates** enabled initially.
This accommodates HDMI audio stability on this platform: for example, a
23.976 fps file can be presented at 24 Hz. Source fps and display Hz need not
be numerically identical.

<details>
<summary>View OUTPUT &gt; DISPLAY</summary>

<img src="images/mobile-output-display.png" width="320" alt="Output display and advertised modes">
</details>

### Configure the normal tone-mapped SDR output

The normal setup tone-maps HDR sources to an SDR display target. Do not force
the TV/projector into HDR just because the input material is HDR.
These are conservative setup recommendations, not a list of factory defaults.

| Location and control | Starting point |
|---|---|
| HDR > Tonemap > Tone map | On. |
| HDR > Tonemap > Tone curve | Unplugged. |
| HDR > Tonemap > SDR display nits | Your measured/calibrated SDR peak brightness. If unknown, retain the supplied setting until calibrated. This is not the display's advertised HDR peak. |
| HDR > Tonemap > Output gamut | BT.709 (standard), unless your display has a deliberately matched wide-gamut calibration. |
| HDR > DISPLAY TARGET > Display transfer | Match the display calibration; Gamma 2.2 is a straightforward starting point for a display calibrated to it. |
| ZION > Enable ML grade | On for automatic grading. |
| ZION > TONE CURVE > Mode | Auto. |
| ZION > TONE CURVE > Grade LUT | 96 for the qualified starting configuration. |
| ZION > CHROMA > Mode | Default initially. |
| HDR > POST-FX > 10-bit dither | On. |
| HDR > POST-FX > Deband | Off while establishing the initial baseline; VP may enforce this automatically. |
| HDR > POST-FX > Micro-contrast | Off while establishing the initial baseline; enable later only after testing the intended content. |
| OUTPUT > NON-LINEAR STRETCH > Enable NLS | Off for initial setup. |

Keep the display's own transfer/gamma and colour-gamut settings consistent
with the device's output target. Do not select BT.2020 solely because the
source is HDR10. **Follow source** is not a measurement of your display:
with HDR tone mapping active, its native output transfer is Gamma 2.2.

Leave exposure, shadow, contrast, chroma and deband-detail adjustments at the
supplied values until the basic signal path is verified. In Auto grading mode,
the automatic system owns the grade; use Manual only for deliberate tuning.
Leave **HDR passthrough** and **Tone curve passthrough** off during normal setup.

<details>
<summary>View HDR and ZION picture controls</summary>

HDR: tone mapping, display target and post-FX:

<img src="images/mobile-hdr-tonemap.png" width="320" alt="HDR tone-mapping controls">
<img src="images/mobile-hdr-display-target.png" width="320" alt="HDR display target and transfer selection">
<img src="images/mobile-hdr-post-fx.png" width="320" alt="HDR post-processing controls, example with enhancements enabled">

ZION: grade, tone curve, Dolby Vision and chroma:

<img src="images/mobile-zion-grade.png" width="320" alt="ZION grade controls">
<img src="images/mobile-zion-tone-curve.png" width="320" alt="ZION tone curve controls">
<img src="images/mobile-zion-dolby-vision.png" width="320" alt="ZION Dolby Vision controls">
<img src="images/mobile-zion-chroma.png" width="320" alt="ZION chroma controls">
</details>

## 4. Set up HDMI video processor mode

1. Set the external source to a format supported by the complete input/output
   chain. For the currently qualified performance setup, use **3840x2160,
   50 fps, HDR10**.
2. Select **HDMI Input** in the webpage's mode bar.
3. Allow the HDMI signal to lock. A waiting/re-negotiating message during a
   source-format change is not the final running state.
4. Open **DEVICE > LIVE** and verify:
   - **Mode:** HDMI Input.
   - **Input:** the expected resolution, HDR format, colour space, format and
     source frame rate.
   - **Pipeline profile:** the profile appropriate to that input.
   - **Renderer:** the expected output resolution, RGB processing target and
     actual display refresh.
5. Expand **DEVICE > PIPELINE** to confirm which stages are actually running.

The VP profile is automatic. You do not select it by choosing a picture preset
or changing the output refresh. It follows stable **input** dimensions and
timing, not the fluctuating rendered-fps status.

### Automatic VP profiles

| Input | Profile | Debanding | Micro-contrast | NLS |
|---|---|---|---|---|
| Unknown dimensions/rate or acquiring | Safe acquisition | Locked off | Locked off | Locked off |
| Below 3840x2160, up to 60 fps | Full Quality | User choice | User choice | User choice |
| 4K, nominal 23.976-25 fps | Cinema Quality | User choice | User choice | User choice |
| 4K, nominal 29.97-30 fps | Balanced | Optional; iterations locked to 1 | Locked off | User choice |
| 4K, above 30 through nominal 50 fps | Lean | Locked off | Locked off | Optional |
| 4K, above 50 fps, including 59.94/60 | Strict Lean | Locked off | Locked off | Locked off |

Fractional rates are grouped with their nominal families. Small timing
tolerances accommodate measured input clocks; an input reading such as
50.001 fps still selects Lean. Intermediate rates up to the 25/30 fps family
boundaries use Cinema/Balanced respectively. Sources above 60.1 fps also use
Strict Lean, but are not qualified by that selection.

These policies leave tone mapping, AUTO grading, chroma, the grade LUT and
10-bit dither available; retain the recommended configuration above for
performance testing. Do not change LUTs to computational reference modes
while expecting the same qualified performance.

**A locked control is intentional.** For example, `Off - VP Lean (4K50)` means
that the running input's policy is enforcing Off. The page and backend both
enforce it. Your saved preference is retained and returns when the restriction
ends; it is not erased by the VP profile.

Cinema, Balanced and Strict Lean are workload policies, not blanket
zero-drop certifications. If uninterrupted delivery is your priority, leave
optional deband/MC off until you have tested your particular source.

**Audio out displays N/A in VP mode.** This is not an audio mute indicator or
a claim that audio routing has been verified. Arrange and check the external
source's audio path separately.

### Optional NLS

NLS redistributes image stretching to reduce visible bars. It is not required
for tone mapping or correct playback.

After confirming normal operation, open **OUTPUT > NON-LINEAR STRETCH**.
Enable NLS only if desired, choose an axis appropriate to the picture and
adjust gradually while checking faces and geometry. Retain the supplied
centre-protection and other settings initially. Start with it off if unsure.
It is optional in Lean and locked off in Strict Lean.

<details>
<summary>View OUTPUT &gt; NON-LINEAR STRETCH</summary>

<img src="images/mobile-output-nls.png" width="320" alt="Non-linear stretch controls with NLS off">
</details>

## 5. Set up media-player mode

Select **Home** to return to the on-TV library. If a title is playing, confirm
the stop prompt. Use the REMOTE tab's arrows, OK and Back to navigate the TV;
the webpage is a controller, not an embedded copy of the TV library.

### Add media

- **USB/local media:** connect the media drive and allow it to mount and index.
  If titles do not appear, open **PLAYBACK > SOURCES** and select **Index now**.
- **Network media:** open **PLAYBACK > SOURCES > Add a source...** and choose
  an available type:

  | Type | What to enter |
  |---|---|
  | SMB / Windows share | A source name; Server as a host/IP only; Share as the share name; account details if required. Leave Read-only enabled for normal playback. |
  | NFS export | A source name; Server as a host/IP only; Export as the server's absolute export path, beginning with `/`. |
  | Plex server | Select Link with Plex, enter the displayed code at `https://plex.tv/link`, then select Add this server for your server. |

Source names accept 1-24 letters, digits, hyphens or underscores, without
spaces. For SMB, enter Server `192.168.1.10` and Share `Movies`, not a combined
`smb://192.168.1.10/Movies` address. These are examples, not your actual values.
Plex uses direct play, not transcoding.

Wait for the source/index status to update. **Re-acquire posters** requests
missing artwork; it is not necessary to wipe or rebuild the library for that.

> Do not use **Remove all sources and wipe the library...** as a normal setup
> or rescan step. It removes sources, title records, watch progress and the
> hidden list. The action is irreversible.

<details>
<summary>View the Add a source dialog</summary>

<img src="images/mobile-playback-add-source.png" width="320" alt="Add a source dialog with SMB, NFS and Plex options">
</details>

### Audio and subtitles

1. Under **PLAYBACK > AUDIO**, set **Preferred language** and select a current
   **Track** if needed.
2. Choose **HD audio > PCM** for decoded audio, or **Bitstream** when the
   connected HDMI audio endpoint advertises the required compressed formats.
3. Check **DEVICE > LIVE > Audio out** for the actual output. A 7.1 source
   can correctly produce PCM 2.0 when the HDMI endpoint advertises stereo only.
   If the page says the display reports LPCM only, do not assume HD bitstream
   audio is reaching the AVR.
4. Leave audio **Delay** at zero initially; adjust in milliseconds only if
   lip-sync correction is needed. Check mute and AVR volume separately.
5. Under **SUBTITLES**, choose **Show** (Auto, Always or Never), a preferred
   language and, when needed, a current Track.

<details>
<summary>View PLAYBACK &gt; AUDIO</summary>

<img src="images/mobile-playback-audio.png" width="320" alt="Playback audio controls with track chooser expanded">
</details>

Start a title using the on-TV library. During playback, the webpage exposes
play/pause, chapter, seek and PNG capture controls. Capturing a player frame
pauses playback; resume afterwards if you intend to continue watching.
For a BDMV disc folder, retain its disc-folder structure and launch the disc's
library entry rather than choosing an individual transport-stream file.

For Dolby Vision file playback, retain **ZION > DOLBY VISION > DV MMR reshape
96** initially. Its Off option disables LUT acceleration, not Dolby Vision
itself. HDMI input does not use this file-decoder setting.

The VP profile table does not certify media-player combinations. Known-P7
playback can impose its own deband lock. Civil War BDMV P7 FEL passed a lean
baseline with deband and MC off; both enabled together were **not** zero-drop
qualified. Start with both off when establishing a high-load playback baseline.

## 6. Read the Input/Renderer comparison

Open **DEVICE > LIVE** while video is running. On phones, swipe the table
sideways to see all columns; Input/Renderer labels remain pinned. The wider
desktop view shows the comparison across the page.

| Column | What it tells you |
|---|---|
| Resolution | Captured/decoded input dimensions versus rendered output dimensions. |
| Container / transport | File container and codec when known, or live HDMI; renderer transport is DRM/KMS. Live HDMI has no file container. |
| HDR format | Detected source format versus the renderer's processing target. |
| Colour space | Primaries, matrix and range, such as BT.2020 NCL limited versus BT.709 RGB full. |
| TRC | Transfer characteristic, such as PQ (ST 2084) versus Gamma 2.2. Inferred values are labelled. |
| Pixel format | Captured/decoded format, bit depth and chroma versus rendered RGB. |
| Rate | **fps** for the input; **Hz** for the actual display refresh. |

Expected examples with the normal BT.709/Gamma 2.2 target:

| | 4K50 HDR10 VP input | Civil War BDMV playback input | Renderer output |
|---|---|---|---|
| HDR | HDR10 | DV P7 FEL | SDR (tone-mapped) |
| Format | NV20, 10-bit, 4:2:2 | NV15, 10-bit, 4:2:0 | RGB, 10-bit, 4:4:4 |
| Colour/TRC | BT.2020 / PQ | BT.2020 / PQ | BT.709 / Gamma 2.2 |
| Rate | About 50 fps | 23.976 fps | 50 Hz for VP; 24 Hz for this player example |

The renderer row describes the **RGB framebuffer and processing target**,
not a measurement of the electrical HDMI-wire encoding. It must not be used
to conclude that the HDMI wire is necessarily RGB 4:4:4.

HDR10+ requires positive metadata detection; PQ alone does not establish it.
Detecting HDR10+ does not mean its dynamic metadata is applied: the renderer
tone-maps the PQ base. A sampled file-header check cannot certify the entire
title. The HDMI receiver does not expose equivalent HDR10+ dynamic metadata
or the original file's Dolby Vision profile. Unknown information stays unknown.

<details>
<summary>View DEVICE live information and pipeline</summary>

The comparison example is from a Dolby Vision player session; swipe sideways
on the actual table to see the remaining columns. The counters and pipeline
stages shown are snapshots of that session, not a performance guarantee.

<img src="images/mobile-device-live-comparison.png" width="320" alt="Live input and renderer signal comparison for a player session">
<img src="images/mobile-device-live-statistics.png" width="320" alt="Live player statistics and system status">
<img src="images/mobile-device-pipeline.png" width="320" alt="Pipeline stages active during a player session">
</details>

## 7. Check smooth delivery before finishing

1. Start with the recommended picture configuration and NLS off.
2. Let acquisition/startup settle. Note the profile and starting counters in
   **DEVICE > LIVE**.
3. Observe representative content for at least two minutes.
4. In VP, check **Capture drops**, **Capture DMA errors**, **Display repeats**
   and **Display errors** (flips/timeouts). For the matched 50 fps input /
   50 Hz output baseline, they should not increase.
5. If you intend to use optional NLS, enable it, repeat the observation and
   confirm **LIVE > NLS** reports on, not just that its checkbox changed.
6. Save a settings backup after confirming the intended configuration.

For a clean zero-fault test, the counters should start and remain at zero.
An already non-zero but stable counter still records an earlier event.
Counters can restart when the capture pipeline restarts; record source changes
and mode changes when reporting a result. Player Drops and VP Capture drops
refer to different parts of their respective pipelines.

Different-rate output needs a cadence-aware interpretation: 25 fps input
shown at 50 Hz necessarily holds pictures across display refreshes. Do not
equate every repeated refresh with a discarded source frame.

**Present work is not total pipeline time or spare GPU budget.** A reading
under 10 ms does not prove that a 20 ms frame deadline cannot be missed.
Likewise, a rendered-fps estimate above 50 does not mean the display scans
above its reported 50 Hz. Zero fault counters are useful checks, not a
numbered-picture identity test or a guarantee for every title and installation.

## 8. Back up, maintain and recover

Under **DEVICE > MAINTENANCE**, optionally set a friendly **Name**, select your
**Time zone**, and check the board's displayed time. Use **Reboot the Device**
or **Shut down** rather than removing power during operation. After shutdown,
the device cannot wake through this page. Use its physical power button or
restore power with the smart plug. Test locally that your board starts after
a full power-off/on cycle before relying on unattended remote startup; some
power configurations still require the physical button. Wait for shutdown to
complete before switching the plug off, and never interrupt updates or writes.

Under **DEVICE > SUPPORT**:

- **Back up settings > Download backup:** keep a copy before major changes.
  Treat backups as private configuration files.
- **Restore settings > Choose file...:** select a compatible settings backup.
  Restoration restarts the app and replaces settings; back up the current
  configuration first. Do not treat a settings backup as a backup of media
  files or all library/watch-progress data.
- **Software update > Check now:** check the configured update channel.
  "No channel" means automatic update checks are not configured, not that the
  device has no network connection.
- **Install update file > Choose file...:** use only a signed update supplied
  for this device. Allow installation/restart to finish without cutting power.
- **Previous version > Revert:** appears only when a previous version is
  available.
- **Diagnostics > Download bundle:** collect this when requesting support.
  Bundles may include media paths and network information; share privately
  with trusted support.

<details>
<summary>View DEVICE maintenance and support</summary>

<img src="images/mobile-device-maintenance.png" width="320" alt="Device maintenance controls and time zone">
<img src="images/mobile-device-support.png" width="320" alt="Support controls for updates, diagnostics and settings backups">
</details>

### Troubleshooting

| Symptom | Check or action |
|---|---|
| Webpage will not open | Confirm power, the current address and port 8080, the same reachable LAN, and router guest-network/client-isolation settings. |
| Table missing or old layout | Refresh the webpage after an update; open DEVICE > LIVE with video running. |
| Only some table columns are visible | Scroll the table horizontally. The page itself need not scroll sideways. |
| Picture control is locked | Read its reason. Default needs an editable preset; a VP/content policy cannot be bypassed with another preset. |
| HDMI input waits for a signal | Check HDMI input versus output cabling, source power, source format and display/AVR compatibility; allow re-negotiation to settle. |
| Picture disappears after a display change | Wait for re-lock/restart, reopen the page and check OUTPUT > DISPLAY. Try Automatic (display preferred) or a known-supported mode. |
| Picture looks washed out or too dark | Compare source versus renderer gamut/TRC, match the display calibration, check SDR display nits and confirm normal tone mapping/grade settings. |
| Stutter or counters increase | Check source timing, the selected profile, active stages and output refresh. Restore the recommended LUT/post-processing settings, record counter changes and collect diagnostics. Do not assume a low Present work reading rules out a stall. |
| No audio or unexpected channel count | Check mute, selected track, PCM/Bitstream, actual Audio out, and the HDMI endpoint's advertised capabilities. VP Audio out is N/A by design. |
| Library is empty | Check the connected drive or source status, network access and Index now; do not wipe the library to rescan it. |
| Problems after many Home/HDMI switches | Repeated-mode-switch memory stability is not yet qualified. Avoid mode cycling as a diagnostic loop; collect diagnostics and contact support. |

## Setup completion checklist

- [ ] Webpage opens at the device's current address and updates live.
- [ ] Display mode and tone-mapped output target match the connected display.
- [ ] An editable picture preset is selected; changes have finished saving.
- [ ] VP input format and automatic profile, or player source/track choices,
      match the intended use.
- [ ] Input and Renderer rows show the expected differences.
- [ ] Actual audio output is checked for player use.
- [ ] Representative playback is observed and fault counters do not increase.
- [ ] A settings backup is downloaded.
- [ ] Any unqualified requirement, especially 4K60 VP, is not mistaken for a
      successfully tested configuration.
