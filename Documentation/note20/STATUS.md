# Note20 Ultra status

![Model](https://img.shields.io/badge/model-SM--N986B-1428A0?logo=samsung&logoColor=white)
![SoC](https://img.shields.io/badge/SoC-Exynos%20990-1428A0?logo=samsung&logoColor=white)
![State](https://img.shields.io/badge/state-measured--7.3.8-brightgreen)
![Units](https://img.shields.io/badge/units-1-lightgrey)

Galaxy Note20 Ultra 5G, `c2s`, measured on one unit (`mb008`) on 2026-12-13 with `7.3.8-c2s-rescue+ #7` (`wip/issue-50-pm-debug` `a620dd84c610`, current boot) and on 2026-12-12 with `7.3.8-c2s-rescue #1` (`main` `35e1ff23adf9`). Evidence: [kernel-7.3-rebase.md](kernel-7.3-rebase.md).

- ✅ measured on this unit within the scope stated
- 🟡 partially measured, or not fully tested
- ⚪ not working yet, or not measured

## Core

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Boot | ✅ | Linux `7.3.8-c2s-rescue` (`#1`, `+ #7`) boots on `mb008` | [Boot](kernel-7.3-rebase.md#boot-and-rollback) |
| Storage | ✅ | UFS mounts and reads/writes | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Sensors | ✅ | Light, proximity, hall, thermal | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Battery | ⚪ | Fuel gauge reads; charging not claimed | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Suspend | 🟡 | `pm_test=devices` passed (`7.3.8-c2s-rescue+ #7`, `a620dd84c610`); full suspend and volume keys open | [issue #50](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/50#issuecomment-7663877933) |

## Display and connectivity

| Component | Status | Notes | Evidence |
|---|---|---|---|
| Display | ✅ | Phosh on 7.1; deck, keel and rudder on 7.3.8 | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Touch | ✅ | `s6sy761` and Wacom detected; synthetic `Unknown-1` taps verified (`7.3.8-c2s-rescue #1`); real finger input unmeasured | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66), [issue #57](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/57#issuecomment-7659857185) |
| Rotation | ✅ | Manual output transform; no IMU | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Wi-Fi | ✅ | BCM4375 associated | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Bluetooth | ✅ | `hci0` up | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| USB | ✅ | Gadget bound; host data attach and OTG untested | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Modem | ⚪ | Shannon CPIF open | [issue #42](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/42) |

## Media

| Component | Status | Notes | Evidence |
|---|---|---|---|
| GPU | ✅ | Panfrost Mali-G77, GLES2 accepted | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Camera | 🟡 | Sensor probes, no V4L2 capture | [Parity](kernel-7.3-rebase.md#parity-738-vs-71-rc4-issue-66) |
| Audio | ⚪ | ABOX and speaker amp open | [issue #15](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues/15) |
