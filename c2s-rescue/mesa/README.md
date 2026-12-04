# Mesa Mali-G77 (`0x9080`) Support for `c2s` (Issue #10)

The Samsung Galaxy Note20 Ultra 5G (`c2s`, Exynos 990) has an Arm Mali-G77 MP11
(Valhall gen1, JM) reporting `GPU_ID 0x90800011` (`PAN_PROD_ID(9, 0, 0)`).

Upstream Mesa 26.1.x includes `PAN_PROD_ID(9, 0, 1)` and `(9, 0, 3)` (Mali-G57)
in `src/panfrost/model/pan_model.c`, but omits `PAN_PROD_ID(9, 0, 0)`.

- `mesa-26.1-panfrost-mali-g77.patch`: adds `VALHALL_MODEL(PAN_PROD_ID(9, 0, 0), 0, "G77", "TTRx", ...)` cleanly to `src/panfrost/model/pan_model.c`.
- `build-mesa-g77.sh`: downloads Mesa `26.1.6`, applies `mesa-26.1-panfrost-mali-g77.patch` with `--fuzz=0`, builds Panfrost Gallium/GBM/EGL/GLES2 (Wayland platform, no LLVM), and installs side-by-side to `/opt/mesa-g77` without modifying distribution packages.

`/usr/local/bin/c2s-phosh-session` selects `/opt/mesa-g77` when present and healthy, and automatically falls back to Pixman/software rendering (`/usr/lib/aarch64-linux-gnu` untouched) if `/dev/dri/renderD128` is missing, Panfrost probe fails, or kernel GPU faults appear.
