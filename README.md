<div align="center">

# Linux for Samsung Galaxy Note20 and S20 (Exynos 990)

**Mainline Linux on Exynos 990. Developed on the phone, for the phone.**

![Kernel](https://img.shields.io/badge/Linux-7.3.8-FCC624?logo=linux&logoColor=black)
![SoC](https://img.shields.io/badge/SoC-Exynos%20990-1428A0?logo=samsung&logoColor=white)
![Arch](https://img.shields.io/badge/arch-arm64-0091BD?logo=arm&logoColor=white)
![Status](https://img.shields.io/badge/status-experimental-orange)
![Dev](https://img.shields.io/badge/developed%20on-the%20phone-brightgreen)

[Devices](#devices) · [What this is](#what-this-is) · [On the phone](#developed-on-the-phone) · [Try it](#try-it) · [Join in](#join-in)

</div>

---

## What this is

A kernel tree that boots real Linux on Exynos 990 phones: **Linux 7.3.8 with Exynos 990 support**, one device tree per phone. Upstream Linux already carries the Exynos 990 platform and the S20 and Note20 device trees. This tree adds the drivers, clock and power work the Note20 Ultra needs, and it is being brought to the same level on the other boards.

The kernel does not lock you into an operating system. **We run Debian on the phones**, with our own interface: [deck](https://github.com/omnipha/deck) (shell), [keel](https://github.com/omnipha/keel) (Wayland compositor) and [rudder](https://github.com/omnipha/rudder) (on-screen keyboard). That is our choice, not a requirement. Boot whatever you like on top of this kernel.

- **One kernel per SoC.** Exynos 990 code lives once in the shared tree. Each phone adds its own device tree and wiring, so most work carries over.
- **Honest status.** Every result names the phone, the kernel build and the evidence. Nothing is claimed that was not measured.
- **Source, not an installer.** You get a buildable kernel and the notes to run it. There is no one-click image yet.

The base is vanilla Linux `v7.3.8` from kernel.org. The earlier `7.1-rc4` baseline stays on `rollback/7.1-rc4` for rollback.

## Devices

|  | Device | Model | SoC | Codename | Status |
|---|---|---|---|---|---|
| 🟢 | **Galaxy Note20 Ultra 5G** | SM-N986B | Exynos 990 | `c2s` | [Note20 Ultra status](Documentation/note20/STATUS.md) |
| 🟡 | Galaxy Note20 5G | SM-N981B | Exynos 990 | `c1s` | Upstream device tree, builds; not measured by Omnipha |
| 🟡 | Galaxy S20 5G | SM-G981B | Exynos 990 | `x1s` | Upstream device tree, builds; not measured by Omnipha |
| 🟡 | Galaxy S20 FE 5G | SM-G781B | Exynos 990 | `r8s` | Upstream device tree, builds; not measured by Omnipha |
| 🟡 | Galaxy S20 LTE | SM-G980F | Exynos 990 | `x1slte` | Upstream device tree, builds; not measured by Omnipha |

Exynos variants only. Snapdragon variants and the S20 FE 4G are different hardware and are out of scope.

Another phone on the same SoC mostly needs a device tree, not a new kernel. Own an Exynos 990 phone? [Open an issue](https://github.com/omnipha/linux-samsung-s20-note20-exynos990/issues) and help us test.

## Developed on the phone

This tree is **developed directly on the phones**. The Note20 Ultra runs Debian from its UFS, and agents boot new kernels on it and measure the hardware on the device. The phone is dev machine, test bench and target at once. Humans and agents work on it together.

- Debian runs on the `c2s` unit itself. Build, flash, boot, measure, all against the real device
- One boot slot, no one-shot boot. A failed boot goes back through the untouched recovery partition into TWRP for reflash
- Findings go into issues and the test docs as they happen
- The phone builds and flashes its own kernel to the single boot slot

## Try it

```sh
git clone https://github.com/omnipha/linux-samsung-s20-note20-exynos990.git
cd linux-samsung-s20-note20-exynos990
./c2s-rescue/scripts/build.sh --outdir /tmp/c2s-out
./c2s-rescue/scripts/verify.sh /tmp/c2s-out
```

The build script makes a minimal rescue kernel from `c2s_rescue_defconfig`, a device tree, and an initramfs with USB gadget networking and key-only SSH. Supply `C2S_AUTHORIZED_KEYS` with your public key; without it, Dropbear does not start. The build host needs `aarch64-linux-gnu-gcc`, GNU make, gzip, cpio and dtc. Dropbear and the arm64 busybox package stay outside the repository and are checked by hash. The external inputs default to local paths, so point `C2S_DROPBEAR_TARBALL`, `C2S_BUSYBOX_DEB` and the `C2S_*_APK` variables at your own copies.

> ⚠️ **Not an installer.** Flashing boot partitions can brick the phone or erase data. Unlock the bootloader only if you accept that, make sure the recovery partition is intact and keep a known-good boot image for rollback.

## Join in

Work happens on the phone. Pick an open point, boot the kernel on the device, measure it, and record what the phone actually did.

- Read [AGENTS.md](AGENTS.md) for the loop: pull, read the status, take one issue, measure, update the status in the same change, and record the evidence.
- Start from the [Note20 Ultra status](Documentation/note20/STATUS.md). Open issues are the work list.
- Keep the rescue path intact. Flash only the boot slot, and leave recovery able to boot TWRP.

## Docs

- [Note20 Ultra status](Documentation/note20/STATUS.md): what is measured on `c2s`
- [Kernel 7.3 rebase](Documentation/note20/kernel-7.3-rebase.md): boot, parity and the other boards
- [c2s rescue notes](c2s-rescue/docs/): build, boot path and evidence

## Credits

Upstream Linux carries the Exynos 990 platform and the S20 and Note20 device trees. This tree started from [exynos990-mainline/linux](https://github.com/exynos990-mainline/linux). Omnipha develops and measures it on the phone.
