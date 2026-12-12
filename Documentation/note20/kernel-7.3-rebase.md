# Note20 kernel rebase: 7.1-rc4 to 7.3.8

Measured 2026-12-11 on the `c2s` (Galaxy Note20 Ultra 5G, SM-N986B, device `mb008`) tree.

## Bases and verified git delta

| | tag / ref | commit |
|---|---|---|
| Old base | `v7.1-rc4` | `5200f5f493f79f14bbdc349e402a40dfb32f23c8` |
| Upstream pre-fork point | — | `4bf5d3da79c48e1df4bab82c9680c53adeff7820` |
| Target | `v7.3.8` | `5c986616994475d0e5f56f22dfddd2fadcd2c07b` |
| `origin/main` (`rollback/7.1-rc4`) | `main` | `2c669ff20c235773563d1c7d25c6150b6bcc535c` |
| Separate untested WIP above `main` | `wip/issue-42-multipdp-dt-demux` | `d46df9006e524785d6eff699c73c533f24954a3e` |

Fresh `git` comparison (`5200f5f493f79f14bbdc349e402a40dfb32f23c8..2c669ff20c235773563d1c7d25c6150b6bcc535c`):

- `git rev-list --left-right --count 5200f5f493f79f14bbdc349e402a40dfb32f23c8...2c669ff20c235773563d1c7d25c6150b6bcc535c`: **0 behind, 250 ahead** (226 non-merge commits, 24 merge commits).
- `git diff --name-status 5200f5f493f79f14bbdc349e402a40dfb32f23c8..2c669ff20c235773563d1c7d25c6150b6bcc535c`: **221 changed files** (**95 Added**, **126 Modified**).
- `v7.1-rc5` is not an ancestor of `main`; the histories diverge from mainline `v7.1-rc4` at `4bf5d3da79c4` (`Merge tag 'media/v7.1-3'`).
  - Upstream pre-fork range (`5200f5f493f7..4bf5d3da79c4`): **35 commits** (32 non-merge + 3 merges), **45 files** (**1 Added**, **44 Modified**).
  - Repository-authored range (`4bf5d3da79c4..2c669ff20c23`): **215 commits** (194 non-merge + 21 clean merges), **176 files** (**94 Added**, **82 Modified**).
  - The 45 upstream pre-fork files and the 176 repository-authored files are completely disjoint (`45 + 176 = 221`).
  - All 21 repository merge commits have empty `git diff-tree --cc` output (zero conflict-resolution hunks); only upstream merge `5dfa01ef37a8` carries a conflict resolution (`fs/smb/client/smb2ops.c`).
- `wip/issue-42-multipdp-dt-demux` (`d46df9006e52`) is 1 commit above `main` (`drivers/soc/samsung/exynos-cpboot.c`) and is untested on hardware; replay `main` first and handle it separately afterward.

## Commits by topic and explicit rebase order (issue #62)

| Order | Topic ID | Topic | Commits | Merges | Notes & dependencies |
|---|---|---|---|---|---|
| 0 (eval) | `U1` | Upstream VFS, netfs, afs, cachefiles, fuse, jfs, statmount, nsfs, media rc (`5200f5f493f7..4bf5d3da79c4`) | 32 | 0 | Evaluate per commit against `v7.3.8` in #68; disjoint from repo files |
| 0 (eval) | `U0` | Upstream merges (`45205929a3a3`, `5dfa01ef37a8`, `4bf5d3da79c4`) | 3 | 3 | Drop if `U1` patches are upstream in `v7.3.8` |
| 1 | `T1` | `c2s` base DTS, rescue initramfs, rootfs builder, diag ladder, defconfigs, build/verify tooling | 46 | 0 | Foundation (`13e4b531bcc1`, `8a7dac6262cc`); required by all later topics |
| 2 | `T2` | Exynos 990 UFS PHY & host stability (`phy-exynos990-ufs`, `ufs-exynos`, HS Gear 3, 32-bit DMA) | 8 | 0 | Depends on `T1` (`exynos990-c2s.dts`, `c2s_rescue_defconfig`) |
| 3 | `T3` | ACPM mailbox, S2MPS19 PMIC, CMU clocks, power domains, cpufreq, TMU, syscon power-off, watchdog | 14 | 0 | Depends on `T1`; provides regulators/clocks/TMU needed by `T4`, `T5`, `T7`, `T9` |
| 4 | `T4` | Board peripherals (display, backlight, touch, S-Pen, haptics, LEDs, sensors, NFC, audio, BT, charger, Type-C) | 22 | 0 | Depends on `T1` + `T3`; commit `#160` adds `leds-s2mpb02.c` needed by `T7` |
| 5 | `T5` | Mali-G77 GPU (`drm/panfrost`), pstore/ramoops, and GPU thermal cooling | 13 | 0 | Depends on `T1` + `T3` (ACPM TMU `#143`, `pd_g3d`) |
| 6 | `T6` | Wi-Fi (`brcmfmac` + PCIe0/HSI1 + S2MPU) | 8 | 0 | Depends on `T1` + `T3`; introduces `pci-exynos.c` changes extended by `T9` |
| 7 | `T7` | Camera (`s5k3m5`, `s2mpb02` LDOs, USI cam, pinctrl bisect/diag) | 13 | 0 | Depends on `T1`, `T3`, and `T4` (`#160` `leds-s2mpb02.c`) |
| 8 | `T8` | `exynos990-c2s.dts` reserved-memory audit, docs, and `AGENTS.md` | 9 | 0 | `#85`/`#135` finalize `reserved-memory` nodes referenced by `T9` (`cp_rmem`) |
| 9 | `T9` | Shannon 5123 modem (`exynos-cpboot`, `exynos-cpboot-spi`, PCIe2/HSI2, CMGP wakeup EINT) | 61 | 0 | Depends on `T1`, `T3` (`pmic_dump`), `T6` (`pci-exynos.c`), `T8` (`cp_rmem`) |
| — | `T10` | Repository merge commits (all clean, empty `diff-tree --cc`) | 21 | 21 | Dropped automatically by `git rebase --onto` |
| **Total** | | **All commits (`v7.1-rc4..main`)** | **250** | **24** | `35` upstream (`U0`+`U1`) + `215` repo (`T1`..`T10`) = `250` |

## Changed files inventory (221 files: 95 Added, 126 Modified)

| Category | Total | Added (`A`) | Modified (`M`) |
|---|---|---|---|
| Drivers & Kernel (`drivers/`, `sound/`, `arch/arm64/` non-DTS, `include/`, `init/`) | 97 | 20 | 77 |
| Device Trees (`arch/arm64/boot/dts/`) | 5 | 2 | 3 |
| Userspace Tools & Rescue/Build (`c2s-rescue/` non-docs, `.gitignore`) | 66 | 65 | 1 |
| Documentation (`Documentation/`, `AGENTS.md`, `README.md`, `c2s-rescue/docs/`) | 8 | 7 | 1 |
| Upstream pre-fork (`v7.1-rc4..4bf5d3da79c4`: `fs/`, `drivers/media/rc/`, `include/`) | 45 | 1 | 44 |
| **Total** | **221** | **95** | **126** |

### 1. Drivers & Kernel (97 files: 20 Added, 77 Modified)

| Status | Path | Scope |
|---|---|---|
| `M` | `arch/arm64/Kconfig` | shared / subsystem (modified) |
| `A` | `arch/arm64/configs/c2s_rescue_defconfig` | c2s-specific |
| `A` | `arch/arm64/configs/c2s_rescue_diag_defconfig` | c2s-specific |
| `M` | `arch/arm64/include/asm/kernel-pgtable.h` | shared / subsystem (modified) |
| `M` | `arch/arm64/kernel/Makefile` | shared / subsystem (modified) |
| `A` | `arch/arm64/kernel/c2s_diag_bands.c` | c2s-specific |
| `M` | `arch/arm64/kernel/head.S` | shared / subsystem (modified) |
| `M` | `arch/arm64/kernel/pi/map_range.c` | shared / subsystem (modified) |
| `M` | `arch/arm64/kernel/setup.c` | shared / subsystem (modified) |
| `M` | `drivers/clk/samsung/clk-exynos-clkout.c` | shared / subsystem (modified) |
| `M` | `drivers/clk/samsung/clk-exynos990.c` | shared / subsystem (modified) |
| `M` | `drivers/cpufreq/Kconfig.arm` | shared / subsystem (modified) |
| `M` | `drivers/cpufreq/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/cpufreq/exynos990-acpm-cpufreq.c` | shared / subsystem (added) |
| `M` | `drivers/firmware/samsung/Makefile` | shared / subsystem (modified) |
| `M` | `drivers/firmware/samsung/exynos-acpm-dvfs.c` | shared / subsystem (modified) |
| `A` | `drivers/firmware/samsung/exynos-acpm-tmu.c` | shared / subsystem (added) |
| `A` | `drivers/firmware/samsung/exynos-acpm-tmu.h` | shared / subsystem (added) |
| `M` | `drivers/firmware/samsung/exynos-acpm.c` | shared / subsystem (modified) |
| `A` | `drivers/firmware/samsung/exynos990-pmic-probe.c` | shared / subsystem (added) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_device.c` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_device.h` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_drv.c` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_features.h` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_gem.c` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_gpu.c` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_issues.h` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/panfrost/panfrost_mmu.c` | shared / subsystem (modified) |
| `M` | `drivers/gpu/drm/sysfb/simpledrm.c` | shared / subsystem (modified) |
| `M` | `drivers/iio/light/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/iio/light/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/iio/light/tcs3407.c` | shared / subsystem (added) |
| `M` | `drivers/input/keyboard/gpio_keys.c` | shared / subsystem (modified) |
| `M` | `drivers/input/misc/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/input/misc/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/input/misc/cs40l25a.c` | shared / subsystem (added) |
| `M` | `drivers/input/touchscreen/s6sy761.c` | shared / subsystem (modified) |
| `M` | `drivers/input/touchscreen/wacom_i2c.c` | shared / subsystem (modified) |
| `M` | `drivers/leds/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/leds/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/leds/leds-s2mpb02.c` | shared / subsystem (added) |
| `M` | `drivers/mailbox/exynos-mailbox.c` | shared / subsystem (modified) |
| `M` | `drivers/media/i2c/s5k3m5.c` | shared / subsystem (modified) |
| `M` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/Makefile` | shared / subsystem (modified) |
| `M` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/bus.h` | shared / subsystem (modified) |
| `M` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/chip.c` | shared / subsystem (modified) |
| `M` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c` | shared / subsystem (modified) |
| `A` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/s2mpu.c` | shared / subsystem (added) |
| `A` | `drivers/net/wireless/broadcom/brcm80211/brcmfmac/s2mpu.h` | shared / subsystem (added) |
| `M` | `drivers/net/wireless/broadcom/brcm80211/include/brcm_hw_ids.h` | shared / subsystem (modified) |
| `M` | `drivers/nfc/nxp-nci/core.c` | shared / subsystem (modified) |
| `M` | `drivers/nfc/nxp-nci/i2c.c` | shared / subsystem (modified) |
| `M` | `drivers/pci/controller/dwc/pci-exynos.c` | shared / subsystem (modified) |
| `M` | `drivers/pci/controller/dwc/pcie-designware-host.c` | shared / subsystem (modified) |
| `M` | `drivers/pci/controller/dwc/pcie-designware.h` | shared / subsystem (modified) |
| `M` | `drivers/phy/samsung/Makefile` | shared / subsystem (modified) |
| `M` | `drivers/phy/samsung/phy-exynos5-usbdrd.c` | shared / subsystem (modified) |
| `A` | `drivers/phy/samsung/phy-exynos990-ufs.c` | shared / subsystem (added) |
| `M` | `drivers/phy/samsung/phy-samsung-ufs.c` | shared / subsystem (modified) |
| `M` | `drivers/phy/samsung/phy-samsung-ufs.h` | shared / subsystem (modified) |
| `M` | `drivers/pinctrl/samsung/pinctrl-exynos.c` | shared / subsystem (modified) |
| `M` | `drivers/pinctrl/samsung/pinctrl-samsung.c` | shared / subsystem (modified) |
| `M` | `drivers/pmdomain/samsung/exynos-pm-domains.c` | shared / subsystem (modified) |
| `M` | `drivers/power/reset/syscon-poweroff.c` | shared / subsystem (modified) |
| `M` | `drivers/power/supply/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/power/supply/max77705_charger.c` | shared / subsystem (modified) |
| `M` | `drivers/regulator/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/regulator/Makefile` | shared / subsystem (modified) |
| `M` | `drivers/regulator/s2dos05-regulator.c` | shared / subsystem (modified) |
| `A` | `drivers/regulator/s2mps19-acpm-regulator.c` | shared / subsystem (added) |
| `M` | `drivers/soc/samsung/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/soc/samsung/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/soc/samsung/exynos-cpboot-spi.c` | shared / subsystem (added) |
| `A` | `drivers/soc/samsung/exynos-cpboot.c` | shared / subsystem (added) |
| `M` | `drivers/soc/samsung/exynos-usi.c` | shared / subsystem (modified) |
| `M` | `drivers/spi/spi-s3c64xx.c` | shared / subsystem (modified) |
| `M` | `drivers/spi/spidev.c` | shared / subsystem (modified) |
| `M` | `drivers/thermal/samsung/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/thermal/samsung/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/thermal/samsung/exynos990-acpm-thermal.c` | shared / subsystem (added) |
| `M` | `drivers/ufs/host/ufs-exynos.c` | shared / subsystem (modified) |
| `M` | `drivers/usb/gadget/function/f_acm.c` | shared / subsystem (modified) |
| `M` | `drivers/usb/gadget/function/u_ether.c` | shared / subsystem (modified) |
| `M` | `drivers/usb/gadget/function/u_serial.c` | shared / subsystem (modified) |
| `M` | `drivers/usb/gadget/function/u_serial.h` | shared / subsystem (modified) |
| `M` | `drivers/usb/typec/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/usb/typec/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/usb/typec/max77705_r8s_typec.c` | shared / subsystem (added) |
| `M` | `drivers/video/backlight/Kconfig` | shared / subsystem (modified) |
| `M` | `drivers/video/backlight/Makefile` | shared / subsystem (modified) |
| `A` | `drivers/video/backlight/exynos990_dsim_bl.c` | shared / subsystem (added) |
| `M` | `include/dt-bindings/clock/samsung,exynos990.h` | shared / subsystem (modified) |
| `A` | `include/linux/c2s_diag.h` | c2s-specific |
| `M` | `include/linux/firmware/samsung/exynos-acpm-protocol.h` | shared / subsystem (modified) |
| `M` | `include/linux/power/max77705_charger.h` | shared / subsystem (modified) |
| `M` | `init/main.c` | shared / subsystem (modified) |
| `M` | `sound/soc/codecs/cs35l41.c` | shared / subsystem (modified) |

### 2. Device Trees (5 files: 2 Added, 3 Modified)

| Status | Path | Scope |
|---|---|---|
| `M` | `arch/arm64/boot/dts/exynos/Makefile` | shared / subsystem (modified) |
| `A` | `arch/arm64/boot/dts/exynos/c2s-overlay-anchors.dtsi` | c2s-specific |
| `A` | `arch/arm64/boot/dts/exynos/exynos990-c2s.dts` | c2s-specific |
| `M` | `arch/arm64/boot/dts/exynos/exynos990-pinctrl.dtsi` | shared / subsystem (modified) |
| `M` | `arch/arm64/boot/dts/exynos/exynos990.dtsi` | shared / subsystem (modified) |

### 3. Userspace Tools & Rescue/Build (66 files: 65 Added, 1 Modified)

| Status | Path | Scope |
|---|---|---|
| `M` | `.gitignore` | c2s-specific |
| `A` | `c2s-rescue/dropbear/localoptions.h` | c2s-specific |
| `A` | `c2s-rescue/firmware/.gitignore` | c2s-specific |
| `A` | `c2s-rescue/firmware/README.md` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/e2fsck.conf` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/group` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/issue` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/pam.d/sudo` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/passwd` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/rescue.conf` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/shells` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/sudoers` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/sudoers.d/90-rescue` | c2s-specific |
| `A` | `c2s-rescue/initramfs/etc/systemd/network/10-gadget.link` | c2s-specific |
| `A` | `c2s-rescue/initramfs/init` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/bin/rescue-menu` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/bin/rescue-telnet` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/lib/c2s-gadget.sh` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/lib/c2s-pcie.sh` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-blockmap` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-flash-boot` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-gadget-init` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-go-rootfs` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-gpu-probe` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-pcie-init` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-pcie-probe` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-reboot-recovery` | c2s-specific |
| `A` | `c2s-rescue/initramfs/usr/sbin/c2s-touch-probe` | c2s-specific |
| `A` | `c2s-rescue/mesa/.gitignore` | c2s-specific |
| `A` | `c2s-rescue/mesa/README.md` | c2s-specific |
| `A` | `c2s-rescue/mesa/build-mesa-g77.sh` | c2s-specific |
| `A` | `c2s-rescue/mesa/mesa-26.1-panfrost-mali-g77.patch` | c2s-specific |
| `A` | `c2s-rescue/scripts/build-rootfs.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/build.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/c2s-gpu-accept.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/capture-usb-console.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/check-c-milestone-bands.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/check-c2s-paint-paths.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/check-marker-reachability.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/check-panfrost-coherency-enable.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/check-platform-device-collisions.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/cpio-listing.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/fault-injection.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/fdt.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/gen-overlay-anchors.py` | c2s-specific |
| `A` | `c2s-rescue/scripts/package-bootimg.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/prove-authorized-keys.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/test-flash-boot.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/test-gadget-init.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/test-gpu-accept.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/test-pcie-init.sh` | c2s-specific |
| `A` | `c2s-rescue/scripts/verify.sh` | c2s-specific |
| `A` | `c2s-rescue/src/rescue-menu-keys.c` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/c2s_diag_bands.no-console-registration.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/c2s_diag_bands.no-font-ref.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/c2s_diag_bands.skip-fb2-and-abort.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/c2s_late_init.wrong-row.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/gether_connect.wrong-row.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/kernel_init.wrong-row.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/panfrost_gpu_power_on.pre-coherency-enable.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/platform-device-collision.diag12.dts` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/primary_entry.prefix-m1b-unreachable.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/setup_arch.band-in-forbidden-window.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/setup_arch.s3-wrong-row.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/start_kernel.scanout-wrong-colour.txt` | c2s-specific |
| `A` | `c2s-rescue/tests/fixtures/start_kernel.scanout-wrong-row.txt` | c2s-specific |

### 4. Documentation (8 files: 7 Added, 1 Modified)

| Status | Path | Scope |
|---|---|---|
| `A` | `AGENTS.md` | c2s-specific |
| `M` | `Documentation/devicetree/bindings/net/nfc/nxp,nci.yaml` | shared / subsystem (modified) |
| `A` | `README.md` | c2s-specific |
| `A` | `c2s-rescue/docs/boot-and-open-points.md` | c2s-specific |
| `A` | `c2s-rescue/docs/build-record.md` | c2s-specific |
| `A` | `c2s-rescue/docs/diag-milestones.md` | c2s-specific |
| `A` | `c2s-rescue/docs/evidence.md` | c2s-specific |
| `A` | `c2s-rescue/docs/gpu-gles2-acceptance.md` | c2s-specific |

### 5. Upstream pre-fork (`v7.1-rc4..4bf5d3da79c4`, 45 files: 1 Added, 44 Modified)

| Status | Path | Scope |
|---|---|---|
| `M` | `drivers/media/rc/ttusbir.c` | shared / subsystem (modified) |
| `M` | `fs/9p/v9fs_vfs.h` | shared / subsystem (modified) |
| `M` | `fs/9p/vfs_inode.c` | shared / subsystem (modified) |
| `M` | `fs/9p/vfs_inode_dotl.c` | shared / subsystem (modified) |
| `M` | `fs/afs/Makefile` | shared / subsystem (modified) |
| `M` | `fs/afs/dir.c` | shared / subsystem (modified) |
| `M` | `fs/afs/file.c` | shared / subsystem (modified) |
| `M` | `fs/afs/fsclient.c` | shared / subsystem (modified) |
| `M` | `fs/afs/inode.c` | shared / subsystem (modified) |
| `M` | `fs/afs/internal.h` | shared / subsystem (modified) |
| `A` | `fs/afs/symlink.c` | shared / subsystem (added) |
| `M` | `fs/afs/validation.c` | shared / subsystem (modified) |
| `M` | `fs/afs/write.c` | shared / subsystem (modified) |
| `M` | `fs/afs/yfsclient.c` | shared / subsystem (modified) |
| `M` | `fs/cachefiles/namei.c` | shared / subsystem (modified) |
| `M` | `fs/fuse/file.c` | shared / subsystem (modified) |
| `M` | `fs/inode.c` | shared / subsystem (modified) |
| `M` | `fs/jfs/namei.c` | shared / subsystem (modified) |
| `M` | `fs/mnt_idmapping.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/buffered_read.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/buffered_write.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/direct_read.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/direct_write.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/internal.h` | shared / subsystem (modified) |
| `M` | `fs/netfs/iterator.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/misc.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/read_collect.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/read_retry.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/read_single.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/write_collect.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/write_issue.c` | shared / subsystem (modified) |
| `M` | `fs/netfs/write_retry.c` | shared / subsystem (modified) |
| `M` | `fs/nsfs.c` | shared / subsystem (modified) |
| `M` | `fs/orangefs/namei.c` | shared / subsystem (modified) |
| `M` | `fs/select.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/cifsfs.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/cifssmb.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/file.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/inode.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/readdir.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/smb2ops.c` | shared / subsystem (modified) |
| `M` | `fs/smb/client/smb2pdu.c` | shared / subsystem (modified) |
| `M` | `include/linux/list.h` | shared / subsystem (modified) |
| `M` | `include/linux/netfs.h` | shared / subsystem (modified) |
| `M` | `include/trace/events/netfs.h` | shared / subsystem (modified) |

## Commit classification against v7.3.8 (issue #68)

Verification method (shallow fetches are refused by host policy in this clone, so `git cherry` could not be run against a fetched `v7.3.8` history):

1. **Upstream ancestry via GitHub API:** `gh api repos/torvalds/linux/compare/4bf5d3da79c48e1df4bab82c9680c53adeff7820...v7.3` returned `status: "ahead"`, `behind_by: 0`, `ahead_by: 39883`, `merge_base_commit: "4bf5d3da79c48e1df4bab82c9680c53adeff7820"`. Every commit in `5200f5f493f7..4bf5d3da79c4` (commits 1–35) is an upstream mainline commit already in `v7.3` and `v7.3.8`.
2. **Tree & API verification against `v7.3.8` (`~/github_repos/.upstream-linux`, `5c9866169944`):**
   - Confirmed all 32 non-merge upstream commits (`U1`) are present in `v7.3.8`.
   - Compared all 176 repository-authored files (`4bf5d3da79c4..2c669ff20c23`) against `v7.3.8`: 94 Added (`exynos-acpm-tmu.h` identical upstream; `exynos-acpm-tmu.c` already upstream with `acpm_set_xfer(..., true)`), 28 Modified unchanged upstream, 54 Modified also touched upstream (`18` with line overlaps + `1` `exynos-acpm-tmu.c` + API changes in `exynos-acpm-protocol.h` `acpm_ops` -> `const struct acpm_ops *ops` with `.dvfs`/`.pmic`/`.tmu`, `exynos-mailbox.c` `exynos_mbox_driver_data`, `panfrost_drv.c` `pm_runtime`/shrinker, `panfrost_mmu.c` `panfrost_mmu_enable_interrupts()`, `clk-exynos990.c` `nMUX`/`TMU_SUB_PCLK`).
   - Verified 21 repository merges (`T10`) have empty `git diff-tree --cc` and 2 revert pairs (`#150`/`#152`, `#187`/`#188`) have empty net diffs.

Summary of the 250 commits:
- **`drop`: 60** (32 upstream `U1` + 3 upstream merges `U0` + 21 empty repo merges `T10` + 4 zero-net-diff reverted pairs)
- **`adapt`: 22** (repo commits requiring upstream `v7.3.8` API/file conflict adaptation)
- **`retain`: 168** (repo commits not present in `v7.3.8`)
- **Total: 250**
- **Separate post-`main` WIP:** `d46df9006e52` (`wip/issue-42-multipdp-dt-demux`) -> `adapt` / handle separately after `main` replay.

| # | Commit | Topic | Disposition | Subject | Upstream evidence / rationale |
|---|---|---|---|---|---|
| 1 | `646ebdd31058` | `U1` | `drop` | media: rc: ttusbir: fix inverted error logic | Upstream commit `646ebdd31058` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 2 | `a3bf0f28d4ba` | `U1` | `drop` | fs/statmount: fix slab out-of-bounds write in statmount_mnt_idmap | Upstream commit `a3bf0f28d4ba` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 3 | `a7cf1da7ac01` | `U1` | `drop` | fs: Fix return in jfs_mkdir and orangefs_mkdir | Upstream commit `a7cf1da7ac01` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 4 | `c3880a7b10e4` | `U1` | `drop` | fuse: fix writeback array overflow when max_pages is one | Upstream commit `c3880a7b10e4` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 5 | `834e98acb748` | `U1` | `drop` | fs: fix forced iversion increment on lazytime timestamp updates | Upstream commit `834e98acb748` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 6 | `725ecd80688b` | `U1` | `drop` | nsfs: fix wrong error code returned for pidns ioctls | Upstream commit `725ecd80688b` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 7 | `859c199bb3a9` | `U1` | `drop` | fs/select: reject negative timeval components in kern_select() | Upstream commit `859c199bb3a9` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 8 | `6f0f7ac1915a` | `U1` | `drop` | netfs: Fix cancellation of a DIO and single read subrequests | Upstream commit `6f0f7ac1915a` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 9 | `cce18c263e96` | `U1` | `drop` | netfs: Fix missing locking around retry adding new subreqs | Upstream commit `cce18c263e96` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 10 | `b5782e2d462c` | `U1` | `drop` | netfs: Fix missing barriers when accessing stream->subrequests locklessly | Upstream commit `b5782e2d462c` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 11 | `8a8c0cfdf465` | `U1` | `drop` | netfs: Fix netfs_read_to_pagecache() to pause on subreq failure | Upstream commit `8a8c0cfdf465` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 12 | `2c8f4742bb76` | `U1` | `drop` | netfs: Fix potential for tearing in ->remote_i_size and ->zero_point | Upstream commit `2c8f4742bb76` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 13 | `4543a4d73794` | `U1` | `drop` | netfs: Fix zeropoint update where i_size > remote_i_size | Upstream commit `4543a4d73794` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 14 | `dc7832d05deb` | `U1` | `drop` | netfs: fix VM_BUG_ON_FOLIO() issue in netfs_write_begin() call | Upstream commit `dc7832d05deb` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 15 | `7e3d8db899d5` | `U1` | `drop` | netfs: Fix potential uninitialised var in netfs_extract_user_iter() | Upstream commit `7e3d8db899d5` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 16 | `0aad5704c6b4` | `U1` | `drop` | netfs: fix error handling in netfs_extract_user_iter() | Upstream commit `0aad5704c6b4` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 17 | `0ef37eef83fa` | `U1` | `drop` | netfs: Fix overrun check in netfs_extract_user_iter() | Upstream commit `0ef37eef83fa` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 18 | `156ac2ec2ee7` | `U1` | `drop` | netfs: Fix netfs_invalidate_folio() to clear dirty bit if all changes gone | Upstream commit `156ac2ec2ee7` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 19 | `daeb443b9281` | `U1` | `drop` | netfs: Defer the emission of trace_netfs_folio() | Upstream commit `daeb443b9281` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 20 | `7b4dcf1b9455` | `U1` | `drop` | netfs: Fix streaming write being overwritten | Upstream commit `7b4dcf1b9455` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 21 | `b6a4ae1634b3` | `U1` | `drop` | netfs: Fix potential deadlock in write-through mode | Upstream commit `b6a4ae1634b3` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 22 | `a41168aef634` | `U1` | `drop` | netfs: Fix read-gaps to remove netfs_folio from filled folio | Upstream commit `a41168aef634` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 23 | `70a7b9193bbb` | `U1` | `drop` | netfs: Fix write streaming disablement if fd open O_RDWR | Upstream commit `70a7b9193bbb` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 24 | `3e5dd91b87a8` | `U1` | `drop` | netfs: Fix early put of sink folio in netfs_read_gaps() | Upstream commit `3e5dd91b87a8` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 25 | `5046a34f0643` | `U1` | `drop` | netfs: Fix leak of request in netfs_write_begin() error handling | Upstream commit `5046a34f0643` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 26 | `dbe556972100` | `U1` | `drop` | netfs: Fix potential UAF in netfs_unlock_abandoned_read_pages() | Upstream commit `dbe556972100` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 27 | `6d91acc7fb85` | `U1` | `drop` | netfs: Fix partial invalidation of streaming-write folio | Upstream commit `6d91acc7fb85` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 28 | `ccde2ac757c7` | `U1` | `drop` | netfs: Fix folio->private handling in netfs_perform_write() | Upstream commit `ccde2ac757c7` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 29 | `ded0c6f16060` | `U1` | `drop` | netfs: Fix netfs_read_folio() to wait on writeback | Upstream commit `ded0c6f16060` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 30 | `9871938f99cc` | `U1` | `drop` | netfs, afs: Fix write skipping in dir/link writepages | Upstream commit `9871938f99cc` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 31 | `c0410adf3da6` | `U1` | `drop` | afs: Fix the locking used by afs_get_link() | Upstream commit `c0410adf3da6` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 32 | `45205929a3a3` | `U0` | `drop` | Merge patch series "netfs: Miscellaneous fixes" | Upstream commit `45205929a3a3` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 33 | `8a220d1c312c` | `U1` | `drop` | cachefiles: Fix error return when vfs_mkdir() fails | Upstream commit `8a220d1c312c` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 34 | `5dfa01ef37a8` | `U0` | `drop` | Merge tag 'vfs-7.1-rc5.fixes' of git://git.kernel.org/pub/scm/linux/kernel/git/vfs/vfs | Upstream commit `5dfa01ef37a8` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 35 | `4bf5d3da79c4` | `U0` | `drop` | Merge tag 'media/v7.1-3' of git://git.kernel.org/pub/scm/linux/kernel/git/mchehab/linux-media | Upstream commit `4bf5d3da79c4` (ancestor of `v7.3` via `4bf5d3da79c4...v7.3`, verified in `v7.3.8` tree) |
| 36 | `13e4b531bcc1` | `T1` | `retain` | arm64: dts: exynos: add initial Note20 Ultra c2s | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 37 | `8a7dac6262cc` | `T1` | `retain` | arm64: dts: exynos: c2s rescue kernel, initramfs and build/verify tooling | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 38 | `94aa5ebf555e` | `T1` | `retain` | c2s-rescue: pin release string and build epoch for reproducible artifacts | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 39 | `fe86d422c013` | `T10` | `drop` | Merge pull request #2 from omnipha/feature/issue-1-c2s-minimal-kernel-rescue | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 40 | `5cdeda3df9ad` | `T1` | `retain` | README: drop the trailing blank line at EOF | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 41 | `35145a35178e` | `T10` | `drop` | Merge pull request #3 from omnipha/fix/issue-1-readme-eof-blank | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 42 | `50d913a786a8` | `T1` | `retain` | c2s: diag kernel M1+M2 (idmap FB access after MMU on), rescue menu/verify additions | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 43 | `ae019d96b197` | `T1` | `retain` | c2s: USB-C rescue channel - ACM/ttyGS serial console independent of display and network | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 44 | `2edceddbe123` | `T1` | `retain` | c2s: minimal USB baseline - drop C2S_DIAG, ACM independent of NCM/RNDIS, signed AVB | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 45 | `f732bf00034a` | `T1` | `retain` | c2s: bake the operator SSH key into the packaged image (issue #4 blocker) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 46 | `8b45338c198d` | `T1` | `retain` | c2s: fix USB PHY vbus supplies and DTBO label collision on the live DWC3 | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 47 | `b84633324e93` | `T1` | `retain` | c2s: make the defconfig selectable and the C2S_DIAG gate build-mode aware | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 48 | `6cd1ea16185e` | `T1` | `retain` | c2s: add the DECON command-mode refresh trigger after the M1/M2 paints | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 49 | `04b9bd6f5840` | `T1` | `retain` | c2s: fix the M2 band colour and add the M1b/M3/M4 marker ladder | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 50 | `4d738dd17875` | `T1` | `retain` | c2s: add a band-colour gate that catches striped/faint marker bands | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 51 | `9722d2426e66` | `T1` | `retain` | c2s: record candidate 4 - marker ladder, colour defect, build 5 artifacts | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 52 | `269ccf4b39e9` | `T1` | `retain` | c2s: fix the M1b entry-path control flow and add passwordless sudo (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 53 | `3fb7c52b5ba3` | `T1` | `adapt` | c2s: add the C-level milestone ladder for the M2->USB window (issue #5) | init/main.c context shifted by upstream xbc_snprint_cmdline removal in v7.3.8 |
| 54 | `642658dfce44` | `T1` | `retain` | c2s: reserve fb2, add the scanout discriminator and cap the gadget at HS (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 55 | `0c8dd40d3116` | `T1` | `retain` | c2s: repaint fb2 through the linear map and re-lay the milestone ladder (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 56 | `58bc8b6b2c00` | `T1` | `retain` | c2s: bisect the C2..C3 window and fix the pre-workqueue kick (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 57 | `0a7236ffe5e3` | `T1` | `retain` | c2s: userspace gadget stage bands U1-U5 with failure colors (issue #5, diag11 step 1) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 58 | `75c75158ca7a` | `T1` | `retain` | c2s: kernel-side stage bands K1-K4, fbcon enabled and diag11 gates (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 59 | `177593d3fc9e` | `T1` | `retain` | c2s: standalone panel text console (dmesg on panel) and diag12 gates (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 60 | `8ed4eff78899` | `T1` | `retain` | c2s: resolve DWC3 gadget UDC registration collision and diag13 gates (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 61 | `4d9c6e5b4d23` | `T1` | `retain` | c2s: enable CONFIG_UNIX for passwordless sudo-rs and diag14 gates (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 62 | `4e10ac37e8af` | `T2` | `adapt` | c2s: add Exynos 990 UFS PHY driver and host support (issue #5) | ufs-exynos.c context adjacent to exynosautov920 additions in v7.3.8 |
| 63 | `2a9e8e0c016d` | `T2` | `retain` | c2s: enable UFS nodes, regulators, and kernel configs (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 64 | `b3ddc9a6dca0` | `T1` | `retain` | c2s: initramfs partition mapping, safe boot flashing, and verification gates (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 65 | `fa841ab6e1bf` | `T1` | `retain` | c2s: record diag15 storage bring-up, artifacts, and reboot-mode findings (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 66 | `4a8f1dd18bc8` | `T1` | `retain` | c2s: remove trailing blank line at EOF in c2s-reboot-recovery | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 67 | `1bb303222696` | `T1` | `retain` | c2s: prevent unused clock and power domain disable in cmdline (issue #5) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 68 | `28c0a0a1d5af` | `T3` | `adapt` | c2s: port ACPM mailbox and S2MPS19 PMIC regulator stack (issue #13) | exynos-mailbox.c refactored to exynos_mbox_driver_data in v7.3.8; acpm_ops->pmic API |
| 69 | `1158b016dc8e` | `T4` | `adapt` | c2s: add S2DOS05 touchscreen regulators and s6sy761 touch support (issue #12) | s2dos05-regulator.c s2dos05_pmic_id updated upstream; adapt touch-only driver |
| 70 | `d09c0a954ccd` | `T4` | `retain` | c2s: expose DRM/KMS simpledrm display card0 on bootloader framebuffer (issue #9) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 71 | `e48b5201de36` | `T5` | `retain` | c2s: add Panfrost Mali-G77 GPU and G3D power domain support (issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 72 | `37ae11fc3c34` | `T4` | `retain` | c2s: fix touchscreen axis initialization, pinctrl, and add touch probe (issue #17) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 73 | `bee289de4165` | `T5` | `retain` | c2s: add G3D supply regulator, OPP table, and GPU probe (issue #18) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 74 | `8c2663a1f3a6` | `T3` | `adapt` | c2s: verify and document S2MPS19 PMIC chip-id offset against z3s findings (issue #19) | exynos990-pmic-probe.c uses ops.pmic_ops -> adapt to ops->pmic in v7.3.8 |
| 75 | `ff052bbfbbee` | `T8` | `retain` | c2s: record diag19 on-device test results for issues #17, #18, #19 | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 76 | `c517837df59f` | `T4` | `retain` | c2s: update touch live capture measurements for diag19 (issue #17) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 77 | `a36cccb49d9a` | `T1` | `retain` | c2s: add Debian rootfs builder, kernel configs, and switch_root initramfs path (issue #8) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 78 | `2ff871879d9a` | `T2` | `retain` | c2s: fix UFS fatal bus error during heavy writes with manual WB flush and req list quirks (issue #20) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 79 | `8b5be1bd8b16` | `T2` | `retain` | c2s: fix UFS OCS=1 and timeouts (issue #20) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 80 | `ef715af6519e` | `T2` | `retain` | c2s: match exynos990 UFS driver 1:1 with z3s reference (diag22a, issue #20) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 81 | `cbf7804331ef` | `T2` | `adapt` | c2s: stock UFS IO coherency and rescue boot menu default (diag22b, issue #20) | ufs-exynos.c UFS_EXYNOS990_SHARABLE adjacent to UFS_EXYNOSAUTOV920_SHARABLE in v7.3.8 |
| 82 | `5d3dc5a6f93b` | `T2` | `retain` | c2s: cap UFS link negotiation to HS Gear 3 (diag22c, issue #20) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 83 | `cc7b552e54d0` | `T2` | `retain` | c2s: force 32-bit UFS DMA mask with SWIOTLB bounce buffers (diag22d, issue #20) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 84 | `b79f200b6d06` | `T1` | `retain` | c2s: poll init supervision loop every 1s for responsive rootfs trigger | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 85 | `b69f19da56a7` | `T8` | `retain` | c2s: add stock firmware reserved-memory nodes to exynos990-c2s.dts (diag24, issue #21) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 86 | `80df2397384b` | `T8` | `retain` | docs: document diag23 fallback (issue #20) and diag24 candidate (issue #21) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 87 | `f30a2e0bd24b` | `T8` | `retain` | docs: record standing issue-driven agent workflow and measurement guidelines (issue #21) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 88 | `2ba99a612f89` | `T1` | `retain` | c2s: rootfs handoff instrumentation and recovery (diag25, issue #8, issue #21) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 89 | `fa762428b736` | `T1` | `retain` | c2s: rootfs gadget network discovery and auto-sync (diag26, issue #8) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 90 | `672a70360cd1` | `T5` | `retain` | c2s: disable gpu@18500000 to isolate post-switch_root hang (diag27, issue #22) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 91 | `a2ea8824a3cb` | `T5` | `retain` | c2s: re-enable gpu@18500000 and keep pd_g3d always-on (diag28, issue #22) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 92 | `4740baa65c5f` | `T5` | `retain` | c2s: enable CONFIG_PSTORE and ramoops@eb308000 in stock debug_snapshot region (diag28b, issue #23) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 93 | `586ae4f128a6` | `T1` | `retain` | c2s: rootfs carries display trigger, scale 3, unlocked Phosh, touch calibration, power-key ignore, GPU renderer (issues #9, #17, #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 94 | `83bc40fbf8b4` | `T10` | `drop` | c2s: hardware-accepted intermediate state (display, touch, GPU, unlocked Phosh, rescue chain) (#24) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 95 | `40c694488685` | `T1` | `retain` | c2s: default to software rendering for the Phosh session (issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 96 | `5a469345eb68` | `T10` | `drop` | Merge pull request #28 from omnipha/fix/issue-10-pixman-session | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 97 | `dd95e2d4d2fa` | `T6` | `adapt` | c2s: add post-SSH staged Exynos990 PCIe0 bring-up with S1-S8 safeguards (diag29c, stage a3, issue #11) | pci-exynos.c header context shifted (mod_devicetable.h removed in v7.3.8) |
| 98 | `e114a1af2e8a` | `T6` | `retain` | c2s: mask Root Port ASPM L0s/L1 and split PCIe scan/probe into stages 4-6 (diag29d, stage a4, issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 99 | `ffa3f8222071` | `T6` | `adapt` | c2s: add built-in brcmfmac, stage 6 endpoint probe gate, and stage 7 trigger (diag29e, stage a5, issue #11) | pcie-designware-host.c dw_pcie_host_init use_imsi_rx moved in v7.3.8 |
| 100 | `886acf8cb76b` | `T6` | `retain` | c2s: stage stock BCM4375 firmware/NVRAM and rescue iw tool (diag29f, stage a6, issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 101 | `c0e335eeafc9` | `T6` | `retain` | c2s: update stage-a6 NVRAM docs to Murata 1rh_es43_b1 and verify boot.img ramdisk SHA (diag29f, stage a6, issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 102 | `a9a28288a4cf` | `T6` | `retain` | c2s: enable built-in CONFIG_PACKET=y for wpa_supplicant PF_PACKET (diag29h, stage a7, issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 103 | `4e870b483d34` | `T5` | `retain` | drm/panfrost: program GPU_COHERENCY_ENABLE after reset (diag29g, issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 104 | `68c997c92f0f` | `T8` | `retain` | AGENTS: lift host-only hardware boundary, worker flashes and measures itself (owner override, issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 105 | `15d4cb4b34db` | `T10` | `drop` | Merge pull request #39 from omnipha/chore/agents-autonomous-hardware | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 106 | `9c94f34ce227` | `T8` | `retain` | AGENTS: drop backup-before-flash and gate ceremony (owner decision, issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 107 | `b387866cdc13` | `T6` | `retain` | c2s: add bounded idempotent post-USB-SSH PCIe stage 1-7 activation (stage a8, issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 108 | `252c5e47de77` | `T10` | `drop` | Merge pull request #40 from omnipha/chore/agents-no-backups | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 109 | `f777803c7ef2` | `T6` | `retain` | c2s: provision BCM4375 fw, NM profile, timesyncd in rootfs and log rescue hostkey (issue #11) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 110 | `b4a4ea6d43d4` | `T1` | `retain` | c2s: default boot_menu to rootfs with bounded rescue fallback (issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 111 | `4eb0e77da9fe` | `T1` | `retain` | c2s: add rescue linger, greetd runtime ordering, and fb0 unblank to rootfs (issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 112 | `5fa63f54c1ae` | `T5` | `adapt` | drm/panfrost: map BOs cacheable on Exynos 990 and add clean Mesa G77 + Phosh Panfrost fallback (issue #10) | panfrost_drv.c shrinker_lock removed and pm_runtime flow changed in v7.3.8 |
| 113 | `3fd82e4f2b39` | `T5` | `retain` | c2s: add non-destructive GPU/GLES2 acceptance and failure capture helper (stage b2, issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 114 | `1690f90d5c86` | `T5` | `retain` | c2s: support c2s-phosh-session fallback and /opt/mesa-g77 in gpu-accept helper (issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 115 | `915a5545456b` | `T10` | `drop` | Merge verified WiFi, direct Debian/Phosh boot, and Panfrost Mali-G77 support (issues #7, #10, #11) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 116 | `65e60303102a` | `T4` | `retain` | c2s: enable HSI2C7 bus behind USI7 (gpp1-6/7) for MAX77705 (step A, issue #30) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 117 | `416193057d97` | `T4` | `retain` | c2s: enable MAX17050 fuel gauge on HSI2C7 @0x36 with 5 mOhm shunt (step C, issue #30) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 118 | `bf1103bb0520` | `T10` | `drop` | Merge verified HSI2C7 bus and MAX17050 fuel gauge support (issue #30) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 119 | `0446e60d5648` | `T4` | `retain` | power: supply: max77705_charger: support standalone I2C on c2s HSI2C7 @0x69 (issue #14) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 120 | `7642e676c607` | `T10` | `drop` | Merge verified standalone MAX77705 charger support (issue #14) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 121 | `c5b8a214f7b1` | `T3` | `adapt` | c2s: add ACPM CPU DVFS driver and single-slot response polling (issue #14) | exynos990-acpm-cpufreq.c (ops->dvfs) and exynos-acpm.c (acpm_rx_data) in v7.3.8 |
| 122 | `3c5176f8ddac` | `T3` | `adapt` | firmware: exynos-acpm: serialize single-slot wait under tx_lock (issue #14) | exynos-acpm.c single-slot wait on v7.3.8 acpm_do_xfer |
| 123 | `633bc77baaf6` | `T10` | `drop` | Merge branch 'feature/issue-14-acpm-cpufreq' (ACPM CPU DVFS, issue #14) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 124 | `1fa288ca804d` | `T3` | `adapt` | c2s: add syscon power-off via PS_HOLD and ACPM WTSR/SMPL prep (issue #14) | exynos-acpm.c poweroff prep on v7.3.8 exynos-acpm.c |
| 125 | `e40e0641a5f4` | `T3` | `retain` | c2s: silence secondary stock DTBO gpio_keys shadow node (issue #14) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 126 | `5b2f699683a7` | `T3` | `adapt` | firmware: exynos-acpm: clear WTSR/SMPL in SYS_OFF_MODE_POWER_OFF_PREPARE (issue #14) | exynos-acpm.c clear WTSR/SMPL on v7.3.8 exynos-acpm.c |
| 127 | `85da8e3eeda0` | `T10` | `drop` | Merge branch 'feature/issue-14-poweroff' (power-off & gpio_keys shadow fix, issue #14) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 128 | `1075b4ee1972` | `T3` | `adapt` | c2s: wire real CMU clocks, filter S2MPS19 by DT, retire pd_ignore_unused (issue #13) | clk-exynos990.c MUX->nMUX refactor in v7.3.8; s2mps19 ops->pmic |
| 129 | `4386f39c05d8` | `T8` | `retain` | chore: revert verify.sh changes and trim AGENTS.md gates per owner steer | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 130 | `ea562c80ad3d` | `T8` | `retain` | chore: withdraw AGENTS.md flash/analysis time-box rule per owner correction | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 131 | `6b828f95933b` | `T5` | `retain` | arm64: dts: exynos990: drop CLK_GOUT_CMU_G3D_SWITCH bus clock on gpu to restore Panfrost (issue #10) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 132 | `c9276fc0e8ce` | `T10` | `drop` | Merge branch 'fix/gpu-panfrost-regression' (restore Panfrost GLES2, issue #10) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 133 | `7eb8711eff0f` | `T1` | `retain` | c2s: add no-userspace ttyGS0 Magic SysRq reboot and panic=10 timeout (issue #22) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 134 | `1fe2e9dbe454` | `T10` | `drop` | Merge branch 'feature/boot-robustness-sysrq-panic' (ttyGS0 SysRq + panic=10) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 135 | `55e15efe7bdc` | `T8` | `retain` | arm64: dts: exynos990-c2s: prune dynamic ION/TWRP nodes from reserved-memory (issue #21) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 136 | `eea053fa7d11` | `T10` | `drop` | Merge branch 'feature/issue-21-reserved-memory-audit' (reserved-memory audit, issue #21) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 137 | `a5151ca4f280` | `T3` | `adapt` | firmware: exynos990-pmic-probe: read CHIPID from S2MPS19_TYPE_COMMON (issue #19) | exynos990-pmic-probe.c ops.pmic_ops -> ops->pmic in v7.3.8 |
| 138 | `e08951a7cfb5` | `T10` | `drop` | Merge branch 'fix/issue-19-acpm-pmic-chipid' (read PMIC CHIPID 0x55 via TYPE_COMMON, issue #19) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 139 | `0dd4bcbcccff` | `T4` | `retain` | c2s: fix max77705 charger bugs and wire Bluetooth UART1/USI (issue #14, issue #31) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 140 | `e4e16a431f76` | `T10` | `drop` | Merge branch 'feature/issue-14-31-charger-bt' (max77705 charger fixes + BT UART1/USI, issue #14, issue #31) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 141 | `decfb5323d29` | `T4` | `retain` | c2s-rescue: add c2s-charge.service for >500mA max77705 limit (issue #14) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 142 | `10d88d949079` | `T3` | `adapt` | c2s: add CMU_AUD/pd_aud from z3s and retire clk_ignore_unused (issue #13) | clk-exynos990.c & samsung,exynos990.h CLK_GOUT_PERIS_TMU_SUB_PCLK=20 in v7.3.8 |
| 143 | `c149b588dd74` | `T3` | `adapt` | c2s: add ACPM TMU thermal zones and cpufreq cooling (issue #14) | drop upstream exynos-acpm-tmu.{c,h}/Makefile/tmu_ops in v7.3.8; adapt thermal to ops->tmu |
| 144 | `e5378afdbe60` | `T4` | `retain` | c2s: wire CS35L41 speaker amps on USI/HSI2C31 (issue #15) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 145 | `b52d20df607b` | `T1` | `retain` | c2s-rescue: add librsvg2-common to rootfs package list for Phosh SVG icons (issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 146 | `47458e170f7e` | `T4` | `retain` | c2s: add Exynos 990 DSIM0 DCS backlight driver for s6e3hac (issue #43) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 147 | `5b2b0ce0003d` | `T1` | `retain` | c2s-rescue: add wireless-regdb and upstream regdb reload service (issue #7) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 148 | `a96ccf6a81fd` | `T1` | `retain` | c2s: enable CONFIG_USER_NS and CONFIG_IPC_NS for Chromium sandbox (issue #51) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 149 | `3cab93166cea` | `T10` | `drop` | Merge branch 'fix/issue-51-user-ns' (enable USER_NS/IPC_NS for Chromium sandbox, issue #51) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 150 | `9b9772f985b9` | `T1` | `drop` | c2s-rescue: sync mb008 userspace (chromium, node, wlr-randr, git, c2s-touch-rotate) (issue #51) | Reverted pair (`#150` + `#152`, `git diff 3cab93166cea..9a46878634d5` is empty) |
| 151 | `0e5514ef7c41` | `T10` | `drop` | Merge branch 'chore/rootfs-sync-mb008' (sync mb008 userspace provisioning, issue #51) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 152 | `9a46878634d5` | `T1` | `drop` | Revert rootfs provisioning sync per owner directive (userspace lives on mb008 rootfs, issue #51) | Reverted pair (`#150` + `#152`, `git diff 3cab93166cea..9a46878634d5` is empty) |
| 153 | `ac9c55358837` | `T5` | `adapt` | drm/panfrost: prevent cold-boot shader/L2 power-off wedge on Exynos 990 (issue #10) | panfrost_drv.c pm_runtime_forbid adapted to v7.3.8 probe pm_runtime flow |
| 154 | `43ce4ceb3b07` | `T4` | `retain` | WIP issue #48: wire NXP NCI NFC on hsi2c_25 (untested; fingerprint qbt2000 blocked by TEEGRIS) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 155 | `574bab19c3b2` | `T4` | `retain` | c2s: add Hall GPIO switches and enable IIO without sx9360 (issue #44) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 156 | `41c385bae3be` | `T4` | `retain` | WIP issue #49: MAX77705 Type-C role switch, OTG VBUS, usbdrd set_mode, u_ether fix (untested on hardware) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 157 | `1629c69b2a1c` | `T4` | `retain` | c2s: enable CONFIG_USB=y for DWC3 dual-role and xHCI (issue #49) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 158 | `2aed6a872be2` | `T1` | `retain` | c2s-rescue: run offline e2fsck before switch_root and reserve sec_debug_magic (issue #52) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 159 | `4851bf3948d6` | `T4` | `retain` | input: wacom_i2c: add Samsung W90xx EMR protocol and c2s i2c-gpio bus (issue #45) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 160 | `fa00f35bad8a` | `T4` | `retain` | input/leds: wire CS40L25A ROM haptics and S2MPB02 torch LED on c2s (issue #46) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 161 | `b0c46caa3715` | `T5` | `adapt` | drm/panfrost: restore Exynos 990 SYSREG_G3D coherency, pd_g3d TZPC SMC, and MMU IRQ mask (issue #53) | panfrost_mmu.c MMU IRQ enable already in v7.3.8 (panfrost_mmu_enable_interrupts); keep SYSREG_G3D/TZPC |
| 162 | `27c33a0d04e1` | `T4` | `retain` | usb: typec: max77705_r8s: harden non-PD host role + CTRL1 init and enable USB audio (issue #49) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 163 | `04cfc69f4519` | `T4` | `retain` | iio: proximity: sx9360: wire c2s SAR grip sensor on i2c-gpio and S2MPS19 LDO24M (issue #44) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 164 | `9bf8f22c45c2` | `T5` | `retain` | arm64: dts: exynos990-c2s: add staged thermal trips and GPU devfreq cooling (issue #54) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 165 | `2bc708289e12` | `T4` | `adapt` | nfc: nxp-nci: wire c2s LDO22 power, PMU oscclk_nfc, and coldreset/clk_req (issue #48) | nxp-nci/i2c.c request_threaded_irq irqflags + nxp_nci_remove added in v7.3.8 |
| 166 | `526aeb8e901e` | `T4` | `retain` | iio: light: add tcs3407 ALS driver and c2s I2C wiring (issue #44) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 167 | `4303f5d6918f` | `T4` | `retain` | nfc: nxp-nci: drain power-on CORE_RESET_NTF before NCI reset (issue #48) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 168 | `58926d7a8e26` | `T7` | `retain` | leds: s2mpb02: register DT regulators child as LDO supplies (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 169 | `f2cc3b62550c` | `T7` | `retain` | media/i2c: s5k3m5: allow 26 MHz MCLK and log chip ID at probe (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 170 | `bf02ff9bf348` | `T7` | `retain` | arm64: dts: exynos990-c2s: enable camera USI buses, s2mpb02 LDOs, tele cam 2.8V rail (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 171 | `0c14b76de5ad` | `T7` | `retain` | arm64: c2s_rescue: enable MEDIA/V4L2, s5k3m5 and ak7375 (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 172 | `f9d1c45193d6` | `T7` | `retain` | arm64: dts: exynos990-c2s: add sysreg to usi_cam1 and usi_cam13 (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 173 | `68e9b4905b97` | `T7` | `retain` | arm64: dts/driver: enable camera rails and log USI/s5k3m5 state (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 174 | `d87bb607a4a2` | `T7` | `retain` | bisect(#41): isolate ac524d099150 hunk 1 - s5k3m5 CLK_DOUT_CMU_CIS_CLK0 (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 175 | `5ca10ad449fb` | `T7` | `retain` | bisect(#41): isolate ac524d099150 hunk 2 - s5k3m5 settle/logging (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 176 | `d8eb43fe2d9c` | `T7` | `retain` | bisect(#41): isolate ac524d099150 hunk 3 - pinctrl-samsung logging (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 177 | `a7fbd3b96de0` | `T7` | `retain` | media/i2c: s5k3m5: log MCLK clock-framework parent chain at power_on (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 178 | `b6ffad18028e` | `T7` | `retain` | leds/dts: s2mpb02: wire BUCK2 1.3V supply for 1.05V camera LDOs and log writes (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 179 | `c8901de3fea9` | `T7` | `retain` | media/dts: s5k3m5: sequence MCLK pinmux and reset after supplies (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 180 | `41a46b5c8c43` | `T7` | `retain` | leds: s2mpb02: wire .supply_name = "vin" on LDO descriptors (issue #41) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 181 | `345922c2f791` | `T3` | `retain` | watchdog/dts: enable Exynos990 s3c2410_wdt with 30s timeout | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 182 | `3dc493217b11` | `T9` | `retain` | arm64: dts: exynos990-c2s: add disabled USI16/cpboot SPI anchor (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 183 | `82bf1ad13ddc` | `T9` | `retain` | arm64: dts/spi: enable usi_cpboot/spi_cpboot (cpboot_spi@0) and probe logging (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 184 | `25856513448b` | `T9` | `retain` | soc: samsung: add boot-inert Shannon 5123 cpboot-ctrl GPIO driver (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 185 | `67b7caac3b14` | `T9` | `retain` | soc: samsung: cpboot-ctrl: rename sysfs power attr to cp_power (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 186 | `d7efe88ad25b` | `T9` | `retain` | pci: exynos: add boot-inert Exynos990 PCIe2 (HSI2) anchor for modem (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 187 | `116ad207df27` | `T9` | `drop` | pci: exynos: treat absent vpcie supply as external power on Exynos990 (issue #42) | Reverted pair (`#187` + `#188`, `git diff d7efe88ad25b..b6e1c09cf9aa` is empty) |
| 188 | `b6e1c09cf9aa` | `T9` | `drop` | Revert "pci: exynos: treat absent vpcie supply as external power on Exynos990 (issue #42)" | Reverted pair (`#187` + `#188`, `git diff d7efe88ad25b..b6e1c09cf9aa` is empty) |
| 189 | `b320d727ff4b` | `T10` | `drop` | Merge wip/issue-42-pcie2-probe: PCIe2 anchor d7efe88ad25b + revert 116ad207df27 (issue #42) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 190 | `7f13c4c1160d` | `T9` | `retain` | pci: exynos: defer PCIe2 (HSI2) resources and absent-vpcie handling to stage > 0 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 191 | `311796c2914a` | `T9` | `retain` | pci: exynos: enable HSI2 clocks before pinctrl/PERST in stage 2 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 192 | `d089e871f5a3` | `T9` | `retain` | soc: samsung: cpboot-ctrl: wire deferred stock active pinctrl (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 193 | `fdec1f8d65fb` | `T9` | `retain` | pci: exynos: implement PCIe2 (HSI2) stage 3 local CMU, Gen4 PHY, and DBI check (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 194 | `53ece4ae8894` | `T9` | `retain` | pci: exynos: implement PCIe2 (HSI2) stage 4 RC and LTSSM support (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 195 | `2e305e30aaef` | `T9` | `retain` | pci: exynos: enable PCIe2 (HSI2) stages 5-7 bus scan and RC probe (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 196 | `32e839a1c4b5` | `T9` | `retain` | arm64: dts: exynos990: set pcie_modem num-lanes to 2 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 197 | `ae5562dc155c` | `T9` | `retain` | pci: exynos: add opt-in relink and bus rescan for PCIe2 (HSI2) (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 198 | `1171e374b4aa` | `T9` | `retain` | soc: samsung: add boot-inert cpboot_spi driver for contiguous BOOT load (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 199 | `766fb0d436d3` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in ap2cp_wake sysfs control (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 200 | `8aead188131c` | `T9` | `retain` | soc: samsung: cpboot-spi: add opt-in clk_2m15 sysfs runtime clock scaling (issue #56) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 201 | `fc7ae45f9997` | `T3` | `adapt` | firmware: exynos990: add boot-inert pmic_dump sysfs attribute (issue #42) | exynos990-pmic-probe.c ops.pmic_ops -> ops->pmic in v7.3.8 |
| 202 | `c112750a451b` | `T9` | `retain` | soc: samsung: cpboot-spi: add opt-in rx_capture MISO sysfs diagnostics (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 203 | `7fe6b261a5d3` | `T10` | `drop` | Merge wip/issue-42-cpboot-spi-rx into main (issue #42, SPI16 RX MISO opt-in diagnostics) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 204 | `a4a87e100db3` | `T9` | `retain` | soc: samsung: cpboot-spi: add opt-in loopback SPI_LOOP sysfs control (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 205 | `2135aa75aa6b` | `T10` | `drop` | Merge wip/issue-42-cpboot-spi-loopback into main (issue #42, boot-inert SPI_LOOP sysfs) | Empty repo merge commit (`git diff-tree --cc` = 0 files); dropped by `git rebase --onto` |
| 206 | `acdfbb1a00ef` | `T3` | `adapt` | firmware: exynos990: extend pmic_dump to s2mps19 0x10..0x1f and 0x40..0x45 (issue #42) | exynos990-pmic-probe.c ops.pmic_ops -> ops->pmic in v7.3.8 |
| 207 | `9ba87a3ad9e8` | `T9` | `retain` | soc: samsung: cpboot-spi: add opt-in miso_pull pinctrl diagnostic (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 208 | `0f0d558eeace` | `T9` | `retain` | soc: samsung: cpboot-spi: add opt-in hw_cs pinctrl diagnostic (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 209 | `e9f3b96da990` | `T9` | `retain` | pci: exynos: override Shannon 5123 BOOT class code for BAR assignment (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 210 | `df984b4706b1` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in shmem_dump sysfs diagnostic (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 211 | `85c33c3b6986` | `T9` | `retain` | soc: samsung: cpboot: add opt-in Shannon PCI MSI probe (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 212 | `91193c920d27` | `T9` | `retain` | arm64: dts: exynos990-c2s: add cp_rmem inbound dma-ranges on pcie_modem (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 213 | `28f555b6759f` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in HSI2 S2MPU grant for cp_rmem (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 214 | `e86c0ba01ac6` | `T9` | `retain` | soc: samsung: cpboot: add opt-in BAR0 read and MSI IRQ probe (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 215 | `34c01d427b05` | `T9` | `retain` | pci: exynos: clear HSI2 Root Port DBI2 BAR masks (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 216 | `e901b9f94df1` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in shmem_boot_prep and ring dump (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 217 | `1599f8c8d92c` | `T9` | `retain` | pci: exynos: add opt-in PCIe2 (HSI2) msi_diag sysfs diagnostic (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 218 | `8195aa978ad2` | `T9` | `retain` | pci: exynos: add opt-in PCIe2 (HSI2) irq2_msi_en MSI dispatch with storm guard (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 219 | `514c9235b8f9` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in /dev/cpboot_shmem transport (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 220 | `86ab21ad41a6` | `T9` | `retain` | soc: samsung: cpboot: add opt-in bar0_write sysfs control (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 221 | `8357f1155a50` | `T9` | `retain` | arm64: dts: exynos990-c2s: add cp_rmem_2 inbound dma-ranges on pcie_modem (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 222 | `0a299dfbfd9d` | `T9` | `retain` | soc: samsung: cpboot-ctrl: extend opt-in s2mpu_grant to cp_rmem_2 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 223 | `d7f82d8f7713` | `T9` | `retain` | soc: samsung: cpboot-ctrl: add opt-in /dev/cpboot_pktproc for cp_rmem_2 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 224 | `6ad7322ad8fe` | `T1` | `retain` | arm64: c2s_rescue_defconfig: enable TASKSTATS, TASK_XACCT and TASK_IO_ACCOUNTING (issue #58) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 225 | `c6d7d6792184` | `T1` | `retain` | arm64: c2s: enable io cgroup, cpuset and high-res timers (issue #59, #60) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 226 | `fcea3d88331c` | `T1` | `retain` | c2s-rescue: add verify.sh gates for CONFIG_HIGH_RES_TIMERS (issue #60) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 227 | `b6daf09d39b3` | `T9` | `retain` | pci: exynos: add opt-in cp_msi_rmem target for PCIe2 (HSI2) (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 228 | `f426db30da88` | `T9` | `retain` | soc: samsung: cpboot: notify msi_count sysfs on Shannon MSI (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 229 | `9a339ade6a71` | `T9` | `retain` | soc: samsung: cpboot: add opt-in CPIF SBD char devices (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 230 | `c67ef1798d22` | `T9` | `retain` | soc: samsung: cpboot: add opt-in rmnet0 netdev on SBD ch=10 (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 231 | `e598fc77c3bb` | `T9` | `retain` | soc: samsung: cpboot: add opt-in PktProc v2 initialization and status (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 232 | `541898e3039d` | `T9` | `retain` | soc: samsung: cpboot: add MSI-driven poll() on cpboot_shmem (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 233 | `f9546ec9cf64` | `T9` | `retain` | pinctrl: samsung: mask and ack wakeup EINTs before attaching handlers (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 234 | `2f339b710aa1` | `T9` | `retain` | arm64: dts: exynos990: add wakeup-interrupt-controller to pinctrl_cmgp (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 235 | `a8f0ab85b98e` | `T9` | `retain` | soc: samsung: cpboot: add opt-in phone-active/cp2ap-wake IRQs and cp_events (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 236 | `85c0e2d83730` | `T9` | `retain` | soc: samsung: exynos-cpboot: add pda_active, cp_mbox, and kerneltime sync (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 237 | `72b56ecbdb5d` | `T9` | `retain` | soc: samsung: cpboot: add ap_status, lcd_status, ap2cp_msg, and cp_mbox notify (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 238 | `c32eb2443437` | `T9` | `retain` | soc: samsung: cpboot: add umts_ipc1, umts_router, umts_dm0, umts_csd SBD channels (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 239 | `5697afad0c2f` | `T9` | `retain` | soc: samsung: cpboot: add opt-in ds_det and cp_mbox ap_ds_det (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 240 | `6fdb62c03fb5` | `T9` | `retain` | soc: samsung: cpboot: add opt-in uart_noti and cp_mbox ap_uart_noti (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 241 | `21a0250967c7` | `T9` | `retain` | soc: samsung: cpboot: enable multi-vector MSI dispatch and per-vector stats (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 242 | `96b833fe641f` | `T9` | `retain` | soc: samsung: cpboot: wire ap2cp_wake BIT(1) doorbell and opt-in pcie_link_ack (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 243 | `7b8fe44581ad` | `T9` | `retain` | soc: samsung: cpboot: add umts_cass and rmnet1..3 SBD channels (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 244 | `30b264e53815` | `T9` | `retain` | soc: samsung: cpboot: add rmnet4..7, smd4, and umts_ciq0 SBD channels (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 245 | `247f76d963f5` | `T9` | `retain` | pci: exynos: reset HSI2 core and re-init RC/RP on PCIe2 relink (issue #42, #55) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 246 | `5e4cc35d302c` | `T9` | `retain` | pci: exynos: preserve irq2_msi_en across PCIe2 relink (issue #42, #55) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 247 | `d69a2fd5052a` | `T9` | `retain` | soc: samsung: cpboot: align SBD ring sizes with DT iodevs (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 248 | `3cabb0c87a9b` | `T9` | `retain` | soc: samsung: cpboot: add opt-in cp_ps_hold EINT IRQ to cp_events (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 249 | `63c9d424120d` | `T9` | `retain` | soc: samsung: cpboot: tear down SBD and PktProc on cp_power off/reset (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |
| 250 | `2c669ff20c23` | `T9` | `retain` | soc: samsung: cpboot: align PktProc v2 ring ptrs and SKTBUF pool (issue #42) | Not in `v7.3.8` (`c2s`/Exynos990-specific or unmerged driver/rescue work) |

## Replay

```sh
tools/rebase-to.sh -n v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
tools/rebase-to.sh v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
```

`tools/rebase-to.sh` prepares the rebase branch (`rebase-7.3.x`), checks the target and old base, prints commit/file counts, and prints the `git rebase --onto` command without running it. Commits stay grouped by topic (`T1`..`T9`). A commit is dropped only when upstream already provides the behavior, and the upstream commit is cited in this document and in the rebase notes. Board-specific changes stay in `arch/arm64/boot/dts/exynos/exynos990-c2s.dts`, not in shared drivers.

### Completed replay onto `v7.3.8` on `mb008` (issue #64)

1. **Tag import without shallow fetches or policy bypasses:** `git multi-pack-index write` indexed the 11,119 partial-clone packfiles in `.git/objects/pack/`, after which a non-shallow partial delta fetch (`git fetch --filter=blob:none --no-tags https://github.com/gregkh/linux.git refs/tags/v7.3.8:refs/tags/v7.3.8`, 55.97 MiB, 265,157 objects) imported `v7.3.8` (`5c986616994475d0e5f56f22dfddd2fadcd2c07b`) in 27 seconds. Verified `5200f5f493f7` (`v7.1-rc4`) and `4bf5d3da79c4` are direct ancestors of `v7.3.8`.
2. **Replay (`git rebase -i --onto 5c986616994475d0e5f56f22dfddd2fadcd2c07b 5200f5f493f79f14bbdc349e402a40dfb32f23c8`):**
   - Dropped all `60` classified drop commits (`32` upstream `U1` + `3` upstream `U0` merges + `21` empty `T10` merges + `4` zero-net-diff reverted commits `#150`/`#152` and `#187`/`#188`).
   - Replayed all `190` retained/adapted commits (`168` `retain` + `22` `adapt`) onto `v7.3.8` on `rebase-7.3.x`.
   - Resolved replay conflicts in place across `init/main.c` (`kernel_clone(&init_args)` + `init_userspace_fs()`), `drivers/mailbox/exynos-mailbox.c` (`exynos_mbox_driver_data` + `exynos990_mbox_data`), `drivers/regulator/s2dos05-regulator.c` (standalone LDO2/LDO3 I2C driver), `drivers/pci/controller/dwc/pcie-designware-host.c` (`pci_lock_rescan_remove` + `pp->bridge` guard), `drivers/firmware/samsung/exynos-acpm.c` / `exynos-acpm-tmu.c` / `exynos-acpm-protocol.h` (retained upstream `exynos-acpm-tmu` and `const struct acpm_ops *ops`, adapted `exynos990-acpm-thermal.c` to `ops->tmu`), `drivers/clk/samsung/clk-exynos990.c` (`CLK_GOUT_PERIS_TMU_SUB_PCLK` + `CMU_AUD` + `CLK_IGNORE_UNUSED`), `drivers/gpu/drm/panfrost/panfrost_mmu.c` (upstream `panfrost_mmu_enable_interrupts()`), `drivers/nfc/nxp-nci/i2c.c` (`nxp_nci_remove` error path), and `drivers/pci/controller/dwc/pci-exynos.c` (`slab.h`).
   - Added topic adaptation and DT isolation commits on `rebase-7.3.x`:
     - `firmware: exynos: adapt ACPM ops callers to v7.3.8 pointer API (issue #64)` (`exynos990-acpm-cpufreq.c`, `exynos990-pmic-probe.c`, `s2mps19-acpm-regulator.c`, `exynos990-acpm-thermal.c`).
     - `arm64: dts: exynos: isolate c2s board nodes from exynos990.dtsi (issue #64, #69)` (moved `amp_va`, `amp_vp`, `acpm_pmic_regulators` board rails, `s2dos05`, `touchscreen@48` `1440x3088`, `pcie_modem` `num-lanes = <2>`, and `status = "okay"` properties for `usi_dp`/`usi_touch`/`usi_pmic`/`gpu` into `exynos990-c2s.dts`; verified sorted `dtc -s` output of `exynos990-c2s.dtb` is identical).
3. **Build verification on `mb008` (`nice -n 19`, `-j2`, `big-thermal` <= 81000 mC, 0 pauses):**
   - `c2s_rescue_defconfig`: full `Image` (`17M`, `7.3.8-c2s-rescue+`) and all 5 Exynos 990 DTBs (`exynos990-c1s.dtb`, `exynos990-c2s.dtb`, `exynos990-r8s.dtb`, `exynos990-x1s.dtb`, `exynos990-x1slte.dtb`) compiled cleanly (exit 0); `check-panfrost-coherency-enable.py` passed on `Image`/`vmlinux`, and `check-platform-device-collisions.py` passed (`0` collisions across `80` platform devices on `c2s` and `45` on each sibling DTB).
   - `c2s_rescue_diag_defconfig`: `arch/arm64/kernel/head.o` and `arch/arm64/kernel/c2s_diag_bands.o` compiled cleanly (exit 0).
   - `defconfig`: full generic `defconfig` `Image` (`41M`), all 5 Exynos 990 DTBs, and the modified `=m` shared subsystems (`panfrost`, `firmware/samsung`, `exynos-mailbox`, `clk-exynos990`, `brcmfmac`) compiled cleanly (exit 0, `MAX_TEMP=81000` mC, `PAUSES=0`).
   - Pre-replay Kconfig check (`172` unique `CONFIG_*` symbols across `c2s_rescue_defconfig` and `c2s_rescue_diag_defconfig`): `161` upstream symbols unchanged + `11` repository-added symbols; `98/99` `c2s-rescue/scripts/verify.sh` `require_cfg` symbols match (`USB_DWC3_DUAL_ROLE=y` supersedes `USB_DWC3_GADGET=y` since commit `1629c69b2a1c`).
4. **Separate post-`main` WIP (`wip/issue-42-multipdp-dt-demux`, `d46df9006e52`):**
   - Cherry-picked cleanly after `rebase-7.3.x` onto separate branch `wip/issue-42-multipdp-dt-demux-7.3`; `drivers/soc/samsung/exynos-cpboot.o` compiled cleanly against `v7.3.8` (untested on hardware).

## Boot and rollback

The device (`mb008`) has a single boot slot: `/dev/block/by-name/boot` is `/dev/sda13`. There is no A/B slot (`boot_a`/`boot_b` absent in `/dev/block/by-name/`) and `# CONFIG_KEXEC is not set` (`CONFIG_KEXEC_FILE`, `CONFIG_KEXEC_HANDOVER`, and `CONFIG_HIBERNATION` also unset in `/proc/config.gz`), so there is no one-shot boot path that preserves the known-good default.

Pre-flash known-good state (measured 2026-12-11 on `mb008`, `Linux c2s 7.1.0-rc4-c2s-rescue+ #87 SMP PREEMPT Fri Dec 11 11:19:33 UTC 2026`):

- `~/fallback/boot-13c6bcc4.img` sha256: `13c6bcc498d1012681d546919aa8be068c20b545895e5064fc2a436245156058`
- `/dev/sda13` (`boot`) pre-flash sha256: `13c6bcc498d1012681d546919aa8be068c20b545895e5064fc2a436245156058`
- `/dev/sda14` (`recovery`) sha256: `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`

Authorized single-flash `7.3.8` boot attempts and root-cause fix on `mb008`:

1. **First `7.3.8` attempt (`2026-12-11` ~22:33 UTC, `b03313ca` — stalled before `journald`/SSH):**
   - Flashed `/home/user/c2s-build-7.3/boot.img` (`7.3.8-c2s-rescue+`, built from `rebase-7.3.x` `2887d6a04e03`, sha256 `b03313ca9709986df13013d9fd79b674b78e4b06a1b3c93289737c436a1eae62`) to `/dev/sda13` and rebooted at `2026-12-11 22:48:54 UTC` (`boot_id=b9d1eecaedcc445db099bc445c927d0a`).
   - Did **not** reach `systemd-journald` or USB SSH (`sudo -n journalctl --list-boots` had no entry between `-1` `b9d1eeca` and recovery boot `0` `c013134e`; `/sys/fs/pstore/` empty).
   - Manually recovered via TWRP on `/dev/sda14` (`4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`) back to `7.1.0-rc4-c2s-rescue #1` (`~/fallback/boot-58235eee.img`, sha256 `58235eee26fa6641d880574942bdbafe2f33b6b2a579cbfae61c873eca61bbee`).

2. **Diagnostic `7.3.8` boot (`2026-12-12` ~13:48 UTC, `d7269c38` — booted, isolated root cause):**
   - Built `/home/user/c2s-build-7.3-diag/boot.img` (`sha256: d7269c389e0354948cf0a74590b652dfe34df3e79021fd91535c68c3424dedf6`) from `rebase-7.3.x` (`99e9ca097a1f`) with `CONFIG_C2S_DIAG=y` and `clk_ignore_unused pd_ignore_unused`.
   - Booted cleanly (`Startup finished in 43.903s (kernel) + 24.691s (userspace)`), isolating the non-diag `b03313ca` stall: `CLK_GOUT_PERIS_TMU_SUB_PCLK` in `drivers/clk/samsung/clk-exynos990.c` lacked `CLK_IGNORE_UNUSED` and was gated off by `clk_disable_unused` while ACPM firmware polls TMU over channel 9 without a Linux clock consumer.
   - Fixed in `b9c5cefac49be` (`clk: samsung: exynos990: keep gout_peris_tmu_sub_pclk enabled across clk_disable_unused (issue #65)`).

3. **Clean `c2s_rescue_defconfig` `7.3.8` boot (`2026-12-12` 14:09 UTC, `b1828100` — booted cleanly):**
   - Built `/home/user/c2s-build-7.3/boot.img` (`61865984` bytes, `sha256: b182810054c1a753dad3e5ba61b8f982e4bf366ff9b5426a3d7373e110d10bb1`; `Image` `sha256: 2e0bd8e920fed4e880158bd65e8b8a250c8372d8428c1a40ad72d9e4a5320233`; `exynos990-c2s.dtb` `sha256: 6567c62588547f92dbe29072d12bfd8056484271eec901e40614bff0e2f219e3`; `initramfs.cpio.gz` `sha256: 89dc9377e527c384e4eddad3e1a5f2966f1910d0aa97aabfca26a2a1cd6a68dd`; AVB `SHA256_RSA4096` rollback index `13`) from `rebase-7.3.x` (`b9c5cefac49be`) without `CONFIG_C2S_DIAG` and without `clk_ignore_unused`.
   - Flashed to `/dev/sda13` via `sudo -n timeout 300 c2s-flash-boot` at `2026-12-12 14:09:23 UTC`, rebooted at `14:09:42 UTC`, and verified readback `/dev/sda13` = `b182810054c1a753dad3e5ba61b8f982e4bf366ff9b5426a3d7373e110d10bb1` and `/dev/sda14` = `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982` (unchanged).
   - Booted cleanly on `mb008`: `Linux c2s 7.3.8-c2s-rescue #1 SMP PREEMPT 1794605179 aarch64 GNU/Linux` (`boot_id=ff3fc1a0-8f22-4980-b34b-a9576abacc8d`, `Startup finished in 10.471s (kernel) + 19.502s (userspace) = 29.974s`, `0` failed systemd units, `/sys/fs/pstore/` empty).

Rollback remains the known-good `7.1-rc4` image (`~/fallback/boot-13c6bcc4.img` or `~/fallback/boot-58235eee.img`) written back to `/dev/sda13`:

- flash only `/dev/sda13`, with `sudo -n c2s-flash-boot <img> <sha256>`
- after every flash, verify the full readback hash of `/dev/sda13`
- `/dev/sda14` (recovery) must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`

`main` is promoted from `7.1-rc4` to `v7.3.8` (`rebase-7.3.x`) via pull request after `#66` parity measurements passed; `rollback/7.1-rc4` remains preserved at `2c669ff20c23` alongside `~/fallback/boot-13c6bcc4.img` and `~/fallback/boot-58235eee.img` (issue `#67`).

## Parity (7.3.8 vs 7.1-rc4, issue #66)

Status: **passed** (`7.3.8-c2s-rescue` image `b182810054c1a753dad3e5ba61b8f982e4bf366ff9b5426a3d7373e110d10bb1` built from `rebase-7.3.x` `b9c5cefac49be`, measured on `mb008` over `>= 15` minutes uptime `14:10:05` to `14:25:41+ UTC`, `boot_id=ff3fc1a0-8f22-4980-b34b-a9576abacc8d`). Unstimulated sub-cases lacking physical external inputs remotely are explicitly marked `untested`.

| Item | 7.1-rc4 Baseline (`mb008`, 2026-12-11) | 7.3.8 Measured (`mb008`, 2026-12-12, >= 15 min) | Status & Notes |
|---|---|---|---|
| Boot | `7.1.0-rc4-c2s-rescue+ #87`, uptime 3h55m | `7.3.8-c2s-rescue #1`, uptime `15m+` (`14:10:05`–`14:25:41+ UTC`), `systemd-analyze` `10.471s` kernel + `19.502s` userspace = `29.974s`, `0` failed units | **measured / passed** (`CLK_GOUT_PERIS_TMU_SUB_PCLK` fix `b9c5cefac49be`) |
| Storage mount | `exynos-ufshc` HS G3 L2 (`DMA mask 32`), `/dev/sda32` (`223G`, 21% used) on `/` | `exynos-ufshc 13100000.ufs` HS G3 L2 (`FAST series_B G_3 L_2`, `UFS DMA mask 32`), `/dev/sda32` (`223G`, 22% used) r/w on `/`; 4 MiB write+fsync (`0.003s`) + read (`0.004s`) SHA-256 matched | **measured / passed** |
| Display | `simpledrm` `card0` (`1440x3088`, 32 bpp), `panel0-backlight` (`314/1023`), Phosh active | `simpledrm` `card0` (`1440x3088 @ 60.000 Hz`, `381x817 mm`), `panel0-backlight` `314/1023`, `fb0/blank=0`, `keel`/`deck`/`rudder` active; `wlr-randr --output Unknown-1 --on` verified `Enabled: yes`, `card0-Unknown-1` `enabled`/`On` | **measured / passed** |
| Touch | `s6sy761 3-0048` (`input0`, `devid=0x79a1`, `1439x3087`), `wacom_i2c 0-0056` (`input2`, `fw=0x4158`) | `s6sy761 3-0048` (`input0`, `devid=0x79a1`, `1439x3087`, `input_open: sensing ON ret=0`, `11` IRQs on `s6sy761_irq`, `tsp_io=1800000uV`, `tsp_avdd=3000000uV`), `wacom_i2c 0-0056` (`input2`, `15811x7373`, `pressure=4095`, `fw=0x4158`, `pdct=1`), `cs40l25a` (`input1`), `libinput` `event0`/`event2` | **measured (parity)**; live physical finger/pen tap `untested` remotely (same as `7.1-rc4`) |
| Rotation | Software/manual (`wlr-randr`); no accelerometer/IMU (`iio-sensor-proxy` inactive) | `wlr-randr --output Unknown-1 --transform 90` and back to `--transform normal` succeeded cleanly; `hall-sensors` (`input4`) active; no accelerometer/IMU | **measured / passed** |
| Wi-Fi | `brcmfmac 0000:01:00.0` (`BCM4375/5`, `wl0` 18.41.117), `wlp1s0` `UP`, connected | `brcmfmac 0000:01:00.0` (`BCM4375/5`, `wl0` `18.41.117`), `wlp1s0` `UP` (`192.168.178.147/24`), connected `MINDSTORMS` (`2472 MHz`, `-67 dBm`, `rx 195.0` / `tx 130.0 MBit/s`), HTTPS (`api.github.com` HTTP/2 200) + `git push` verified | **measured / passed** |
| Bluetooth | `hci0` (Broadcom HCI 5.0), `UP RUNNING`, `bluetoothd` active | `hci0` (`43:75:B1:00:1F:AC`, `BCM4375B1`/`BCM4362A2` build `0173`, HCI 5.0), `UP RUNNING` (`RX events: 1438 err=0`, `TX cmd: 1391 err=0`), `bluetoothd 5.82`, `bluetoothctl --timeout 5 scan on` discovered 26+ BLE devices | **measured / passed** |
| GPU | `panfrost 18500000.gpu` (`card1`/`renderD128`, Mali-G77 `0x9080`, 800 MHz, cacheable BOs) | `panfrost 18500000.gpu` (`card1`/`renderD128`, `mali-g77 id 0x9080`, `800 MHz`, `Exynos 990 cacheable BO mapping active`), `keel` on `Mali-G77 MC11 (Panfrost)`, `c2s-gpu-accept.sh` passed two-burst GLES2 FBO draw + `glReadPixels` (`0` fault delta across 150ms PM gap; only `usb-ssh-degraded` flagged because no USB host cable attached) | **measured / passed** |
| USB | `dwc3` gadget (`ttyGS0`, `ncm0`, `rndis0`), `max77705-typec-r8s 4-0066` (`hw 1a fw 61`) | `10e00000.dwc3` bound (`acm.usb2`/`ttyGS0`, `ncm0` `192.168.42.1/24`, `rndis0` `192.168.62.1/24` in configfs `c2s`), `max77705-typec-r8s 4-0066` (`hw 1a fw 61`, `cc=sink pin=2 rp=3 psrdy=1 vbus=1 chgtyp=3`) | **measured (parity with `7.1-rc4` PD state)**; USB host data attach (`udc state=not attached`, `NO-CARRIER`) & OTG `untested` on PD charger |
| Camera | `s5k3m5 10-002d` `chip_id=0x30d5` (`mclk=26 MHz`); `/sys/class/video4linux/` empty | `s5k3m5 10-002d` `chip_id=0x30d5` (`mclk=26000000 Hz`), `s2mpb02` (`buck2`/`ldo4`/`ldo6`/`ldo7`/`ldo12`) verified; `/sys/class/video4linux/` empty | **measured (parity)**; V4L2/CSI capture `untested` (same as `7.1-rc4`) |
| Sensors | `tcs3407 6-0029` (`iio:device0`), `sx9360` (`iio:device1`), `hall-sensors` (`input4`) | `tcs3407 6-0029` (`iio:device0`, `in_illuminance_raw` `431`->`428`), `sx9360` (`iio:device1`, `in_proximity0_raw` `125`->`124`, `in_proximity1_raw` `109`->`116`), `hall-sensors` (`input4`), `exynos990-acpm-tmu` (6 zones, `big-thermal` `47000` mC) + `max170xx_battery` (`29000` mC, `100%`) | **measured / passed** |
| Kernel errors (`dmesg` Oops/panic/lockup) | `0` Oops, panic, soft/hard lockup, or `BUG:` | `0` Oops, panic, soft/hard lockup, `BUG:`, or `WARNING:` across `>= 15` min uptime; `/sys/fs/pstore/` empty | **measured / passed** |

Additional `v7.3.8` verification on `rebase-7.3.x` (`0b48bad35abe`):

- `check-panfrost-coherency-enable.py`: `PASS` on `/home/user/c2s-build-7.3/kbuild/arch/arm64/boot/Image` and `vmlinux` (`GPU_COHERENCY_ENABLE` `0x304` guarded by `tbz w0, #6` before `L2_PWRON_LO`).
- `check-platform-device-collisions.py`: `PASS` (`0` collisions, `80` unique platform devices on `exynos990-c2s.dtb`).
- `defconfig` shared `drivers/clk/samsung/clk-exynos990.o` + all 5 Exynos 990 DTBs (`c1s`, `c2s`, `r8s`, `x1s`, `x1slte`): `RC=0` (`MAX_TEMP=77000` mC, `PAUSES=0`) after `b9c5cefac49be`.
- Host test suites: `test-flash-boot.sh` (`14/14` passed), `test-gadget-init.sh` (`8/8` passed), `test-pcie-init.sh` (`14/14` passed), `test-gpu-accept.sh` (`13/14` passed; `case 11a` fails only because `shellcheck` is not installed on `mb008`, `bash -n` passed).

## Other Exynos 990 boards (issue #69)

Checked `c1s`, `r8s`, `x1s`, and `x1slte` on `v7.3.8` (`rebase-7.3.x`):

| Board | `defconfig` `Image` + DTB (`v7.3.8`) | Board `.dts` diff vs `v7.3.8` | Dedicated defconfig | Hardware status |
|---|---|---|---|---|
| `c1s` (Galaxy Note20 5G) | Built (`41M` `Image` + `47K` `exynos990-c1s.dtb`, `0` platform collisions / `45` devices) | `0` lines (`exynos990-c1s.dts` identical to `v7.3.8`) | Missing (blocker) | No hardware available (blocker); `c2s` measurements do not cover `c1s` |
| `r8s` (Galaxy S20 FE) | Built (`41M` `Image` + `47K` `exynos990-r8s.dtb`, `0` platform collisions / `45` devices) | `0` lines (`exynos990-r8s.dts` identical to `v7.3.8`) | Missing (blocker) | No hardware available (blocker); `c2s` measurements do not cover `r8s` |
| `x1s` (Galaxy S20 5G) | Built (`41M` `Image` + `47K` `exynos990-x1s.dtb`, `0` platform collisions / `45` devices) | `0` lines (`exynos990-x1s.dts` + `x1s-common.dtsi` identical to `v7.3.8`) | Missing (blocker) | No hardware available (blocker); `c2s` measurements do not cover `x1s` |
| `x1slte` (Galaxy S20 LTE) | Built (`41M` `Image` + `47K` `exynos990-x1slte.dtb`, `0` platform collisions / `45` devices) | `0` lines (`exynos990-x1slte.dts` + `x1s-common.dtsi` identical to `v7.3.8`) | Missing (blocker) | No hardware available (blocker); `c2s` measurements do not cover `x1slte` |

- **7.3.8 kernel and DTB build status:** full generic `defconfig` (`Image` `41M`, modified `=m` shared drivers `panfrost`/`firmware/samsung`/`exynos-mailbox`/`clk-exynos990`/`brcmfmac`, and all five Exynos 990 DTBs) plus `c2s_rescue_defconfig` (`Image` `17M` and all five DTBs) compile cleanly on `v7.3.8` (`BUILD_RC=0`, `MAX_TEMP=81000` mC, `PAUSES=0`).
- **DT isolation and remaining shared DT differences (recorded separately from the shared rebase result):**
  - `c2s`-specific nodes/properties (`amp_va`, `amp_vp`, `acpm_pmic_regulators` board rails, `s2dos05`, `touchscreen@48` `1440x3088`, `pcie_modem` `num-lanes = <2>`, and `status = "okay"` on `usi_dp`, `usi_touch`, `usi_pmic`, `gpu`) were moved out of `exynos990.dtsi` into `arch/arm64/boot/dts/exynos/exynos990-c2s.dts` (`dedad80a72f8a`).
  - `arch/arm64/boot/dts/exynos/exynos990.dtsi` retains SoC-level additions (`firmware/acpm_ipc` with `pmic_probe`/`acpm_dvfs`/`acpm_tmu`/`acpm_pmic_regulators`, `pd_aud`, `pd_g3d`, `cmu_aud`, `apm_sram`, `ap2apm_mailbox`, `sysreg_hsi1`, `sysreg_hsi2`, `pmu_system_controller` `#clock-cells` + `syscon-poweroff`, `pinctrl_cmgp/wakeup-interrupt-controller`, CPU `capacity-dmips-mhz`/`#cooling-cells`, fixed clocks `ufs_unipro`/`ufs_core_clock`/`apm_mbox_pclk`/`tsp_i2c_clk`/`gpu_clk`, `serial1 = &bt_uart;` alias, and disabled `status = "disabled"` peripheral nodes `ufs_0` with `limit-hs-gear = <3>`, `ufs_0_phy`, `pcie_wifi`, `pcie_modem`, `usi_dp`, `usi_touch`, `usi_pmic`, `amp_usi`, `usi_bt` with `uart1_bus_norts`, `usi_nfc`, `gpu` with `gpu_clk`). It also renames the `usbdrd` child node from `usbdrd_dwc3: usb@0` to `usbdrd_dwc3_live: dwc3@0` (`c1s`, `r8s`, `x1s`, `x1slte` reference `&usbdrd` and `&usbdrd_phy`, not `&usbdrd_dwc3`).
  - `arch/arm64/boot/dts/exynos/exynos990-pinctrl.dtsi` adds only inert pin groups (`uart1_bus_norts`, `cpboot_*`, `spi16_bus_mosi_clk`, `spi16_miso_pu`, `cpboot_ap2cp_wake`).
  - `arch/arm64/boot/dts/exynos/Makefile` adds `exynos990-c2s.dtb` and `DTC_FLAGS_exynos990-c2s := -@` (`c2s`-only).
- **Missing defconfigs (blocker):** `arch/arm64/configs/` contains only `c2s_rescue_defconfig`, `c2s_rescue_diag_defconfig`, and generic `defconfig`; no board-specific defconfigs exist for `c1s`, `r8s`, `x1s`, or `x1slte`, so dedicated board kernel builds cannot be configured.
- **Missing hardware (blocker):** no `c1s`, `r8s`, `x1s`, or `x1slte` hardware is available here; `c2s` measurements do not authorize support claims for other boards.
