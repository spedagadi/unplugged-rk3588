# ML grade models

The three XGBoost-style model files used by the auto-grade (`auto_grade.cpp`,
`native/ml/plxgb.*`):

| file | sha256 |
|---|---|
| `xgb_gamma_model.plxgb` | `f00b3bf191bc2ce7f5170e62f726a08b663968d2d5ad75ce400735ce15261391` |
| `xgb_highlight_rolloff.plxgb` | `ecb36d97968b29449f12d0132e93ae0b9e1cb56a9abedb5266d07ecab7d9f95f` |
| `xgb_shadow_recovery.plxgb` | `96763cba545755a985692e0992d9a64c966f2144172e668ae8546eff0bbc45ba` |

These bytes are identical to what the application payload installs at
`/home/pi/models` (verified against the 1.0.0 image, `96a6b4ec…`). The
project's own trained models in this tree are licensed under GPL-3.0-only;
see [LICENSE](../../LICENSE). This does not revoke grants made for earlier
versions.

`native/cm3588/image/package-app.sh` copies `/home/pi/models` into the app
payload; point `MODELS_SRC` at this directory when packaging from a checkout.