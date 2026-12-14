# Note20 Ultra status

![Model](https://img.shields.io/badge/model-SM--N986B-1428A0?logo=samsung&logoColor=white)
![SoC](https://img.shields.io/badge/SoC-Exynos%20990-1428A0?logo=samsung&logoColor=white)
![State](https://img.shields.io/badge/state-measured--7.3.8-brightgreen)
![Units](https://img.shields.io/badge/units-1-lightgrey)

Galaxy Note20 Ultra 5G, `c2s`, measured on one unit (`mb008`). Parity rows measured on 2026-12-12 with `7.3.8-c2s-rescue #1` (`main` `35e1ff23adf9`), suspend on 2026-12-14 with `7.3.8-c2s-rescue+ #14` (`fa1ef388a2eb8`), cameras and ToF on 2026-12-14 with `7.3.8-c2s-rescue+ #22` to `#26` (issue #41). Rows citing `7.1` carry the build from their linked issue and were not remeasured on 7.3.8.

- ✅ measured on this unit within the scope stated
- 🟡 partially measured, or not fully tested
- ⚪ not working yet, or not measured

A row changes only when a new measurement on `mb008` supports it. Name the kernel build and the evidence. Do not copy another board's result onto `c2s`.

## Boot and storage

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Boot | ✅ | Linux `7.3.8-c2s-rescue` (`#1`, `+ #14`) boots on `mb008` | [Boot](kernel-7.3-rebase.md#boot-and-rollback) |
| Storage | ✅ | UFS mounts and reads/writes (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Suspend | 🟡 | `s2idle` (`freeze`) passed (`7.3.8-c2s-rescue+ #14`, `fa1ef388a2eb8`; UFS/WLAN/USB/GPU resumed); `deep`, unplugged drain, and physical keys open | [issue #50](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/50#issuecomment-7683644538) |

## Display and input

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Display | ✅ | deck, keel and rudder on `7.3.8-c2s-rescue #1` | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Touch | 🟡 | `s6sy761` detected and synthetic `Unknown-1` taps verified (`7.3.8-c2s-rescue #1`); real finger input unmeasured | [issue #57](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/57), [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97) |
| S-Pen | 🟡 | `wacom_i2c` probe and event path measured (`7.3.8-c2s-rescue #1`); physical stroke unmeasured | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97) |
| Buttons | 🟡 | Power, volume up, volume down mapped to `gpio-keys` (`7.3.8-c2s-rescue #1`); wake and volume under keel/deck unmeasured | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97) |
| Rotation | 🟡 | Manual output transform works (`7.3.8-c2s-rescue #1`); no IMU, no auto rotation | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Backlight | 🟡 | `panel0-backlight` `314 -> 400 -> 314` measured (`7.3.8-c2s-rescue+ #26`); visual brightness check needs hands at device | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97#issuecomment-7702549079) |

## Connectivity

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Wi-Fi | ✅ | BCM4375 associated, `195/130` MBit/s link, HTTPS and `git push` over >=15 min (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Bluetooth | 🟡 | `hci0` up and BLE scan measured (`7.3.8-c2s-rescue #1`); pairing and audio transfer unmeasured | [issue #99](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/99) |
| USB gadget | ✅ | NCM, RNDIS and ACM bound (`7.3.8-c2s-rescue #1`); USB SSH data path verified on 7.1 | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| USB host | 🟡 | Role switch `device -> host -> device` and `xhci` `usb1`/`usb2` measured (`7.3.8-c2s-rescue+ #26`); physical device attach blocked on hardware | [issue #94](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/94#issuecomment-7702480029) |
| Modem | ⚪ | Shannon CPIF open | [issue #42](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/42) |
| GPS | ⚪ | No GNSS device; sits behind BCM4773 | [issue #96](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/96) |
| NFC | 🟡 | `nxp-nci` device up, `NCI_CORE_INIT` and poll measured (`7.3.8-c2s-rescue+ #26`); tag read blocked on hardware | [issue #98](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/98#issuecomment-7702439674) |

## Sensors

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Light | ✅ | `tcs3407` live `in_illuminance_raw` (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66), [issue #44](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/44) |
| Proximity | 🟡 | `sx9360` grip live values (`7.3.8-c2s-rescue #1`); no display blank on approach | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66), [issue #44](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/44) |
| Hall | 🟡 | `hall-sensors` registered (`7.3.8-c2s-rescue #1`); cover open/close unmeasured | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97) |
| Thermal | ✅ | `exynos-acpm-tmu` zones read (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66), [issue #14](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/14) |
| IMU | ⚪ | Accel, gyro, magnetometer, barometer sit behind BCM4773; no mainline driver, no firmware | [issue #96](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/96) |
| ToF | 🟡 | `vl53l5` chip id and power cycling measured (`7.3.8-c2s-rescue+ #25`); ranging unmeasured | [issue #41](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/41) |

## Power

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Fuel gauge | ✅ | `max17050` capacity and voltage read (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66), [issue #30](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/30) |
| Charging | 🟡 | `max77705-charger` online; current and charge state measured under load on 7.1 (`5b2b0ce0003d`); unplugged discharge needs hands on the device | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97) |
| Power off | ✅ | `PS_HOLD` cuts power and cold boots back to Debian on 7.1 (`07f0f49d`); not remeasured on 7.3.8 | [issue #14](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/14) |

## Media

| Component | Status | Notes | Evidence |
|---|---|---|---|
| GPU | ✅ | Panfrost Mali-G77, GLES2 accepted (`7.3.8-c2s-rescue #1`) | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Camera, main 108 MP | 🟡 | `s5khm1` chip id and power cycling measured (`7.3.8-c2s-rescue+ #23`); no image capture | [issue #41](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/41), [issue #95](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/95) |
| Camera, telephoto | 🟡 | `s5k3m5` chip id and power cycling measured (`7.3.8-c2s-rescue+ #23`); no image capture | [issue #41](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/41), [issue #95](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/95) |
| Camera, ultrawide | 🟡 | `s5k2l3` chip id and power cycling measured (`7.3.8-c2s-rescue+ #24`); no image capture | [issue #41](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/41), [issue #95](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/95) |
| Camera, front | 🟡 | `s5k3j1` chip id and power cycling measured (`7.3.8-c2s-rescue+ #22`); no image capture | [issue #41](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/41), [issue #95](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/95) |
| Audio, speaker | ⚪ | ABOX and CS35L41 open | [issue #15](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/15) |
| Audio, earpiece | ⚪ | Not measured | [issue #15](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/15) |
| Audio, microphone | ⚪ | Not measured | [issue #15](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/15) |
| Haptics | 🟡 | `cs40l25a` `EVIOCSFF`/`EV_FF`/`EVIOCRMFF` measured (`7.3.8-c2s-rescue+ #26`); felt vibration needs hands at device | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97#issuecomment-7702549079) |
| Torch | 🟡 | `white:torch` `0 -> 1 -> 0` measured via `tcs3407` ALS (`7.3.8-c2s-rescue+ #26`); eye check needs hands at device | [issue #97](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/97#issuecomment-7702549079) |
| Fingerprint | ⚪ | `qbt2000` on `spi4`; no mainline driver, runs inside Samsung TEEGRIS | [issue #48](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/48) |
