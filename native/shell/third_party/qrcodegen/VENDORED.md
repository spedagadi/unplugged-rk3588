# Vendored: Nayuki QR Code generator (C++)

- Upstream: https://github.com/nayuki/QR-Code-generator
- Commit:   9a217d443937f60cc56c1458c39a211d7f2d3af5 (2026-11-03)
- Files:    cpp/qrcodegen.hpp, cpp/qrcodegen.cpp
- Licence:  MIT (Copyright © 2024 Project Nayuki) — see README-nayuki.markdown

Used by `ui.cpp` to draw the control-page URL as a QR in the Home top bar. The
library is unmodified; do not patch it here. To update, replace both files from
the pinned upstream commit and record the new commit above.

The alternative (writing a QR encoder in-house) was rejected because a wrong
Reed-Solomon or format-bit is only discovered by a phone that will not scan it.