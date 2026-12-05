# Legacy patches — do not apply

- `rock5itx-kernel.patch` — the original combined board + SoC port. It is
  superseded by
  [native/rk3588/patches/common/0001-hdmirx-hdr-capture.patch](../../../../rk3588/patches/common/0001-hdmirx-hdr-capture.patch)
  and [../0001-rock5itx-dts.patch](../0001-rock5itx-dts.patch). The split was
  verified byte-for-byte against the pinned Radxa commit.
- `hdmirx-colorimetry.patch` — obsolete. The pinned Radxa commit
  `3e26818dcaaac53f3d21d1de4cae17b1566c8ff4` already carries the colorimetry
  fix (`AVI_COLORIMETRY`, `HDMIRX_BT601/BT709`), so this patch no longer
  applies and is not part of the build.