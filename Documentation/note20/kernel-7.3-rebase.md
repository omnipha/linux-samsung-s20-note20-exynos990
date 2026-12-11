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

## Replay

```sh
tools/rebase-to.sh v7.3.8 v7.1-rc4
```

`tools/rebase-to.sh` prepares the rebase branch (`rebase-7.3.x`), checks the target and old base, prints commit/file counts, and prints the `git rebase --onto` command without running it. Commits stay grouped by topic (`T1`..`T9`). A commit is dropped only when upstream already provides the behavior, and the upstream commit is cited in this document and in the rebase notes. Board-specific changes stay in `arch/arm64/boot/dts/exynos/exynos990-c2s.dts`, not in shared drivers.

## Boot and rollback

The device has a single boot slot: `/dev/block/by-name/boot` is `/dev/sda13`. There is no A/B slot and `CONFIG_KEXEC` is not set, so there is no second kernel entry beside the running kernel. Flashing replaces the running kernel.

Rollback is the known-good image written back to the same partition:

- flash only `/dev/sda13`, with `sudo -n c2s-flash-boot <img> <sha256>`
- after every flash, verify the full readback hash of `/dev/sda13`
- `/dev/sda14` (recovery) must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`

Do NOT flash or reboot to test 7.3 unless an independently verified one-shot test path is established that preserves the known-good default. `main` moves to the 7.3 base only after parity measurements pass. Until then the old base stays reachable as `rollback/7.1-rc4`.

## Parity

Measured on the device, each marked tested or `untested` with numbers: boot, storage mount, display, touch, rotation, Wi-Fi, Bluetooth, GPU, USB, camera, sensors, and kernel errors (`dmesg` Oops/panic/lockup). Untested is not passed.
