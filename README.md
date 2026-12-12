# Linux for Samsung Galaxy S20 and Note20 (Exynos 990)

Mainline-based Linux kernel for Exynos 990 Samsung phones. **Experimental.**

## Devices

| Device | Codename | Status |
|---|---|---|
| Galaxy Note20 Ultra 5G | `c2s` | Linux `7.3.8-c2s-rescue` booted and measured on `mb008` (issues #65, #66) |
| Galaxy Note20 5G | `c1s` | upstream DTS; not tested by Omnipha (issue #69) |
| Galaxy S20 5G | `x1s` | upstream DTS; not tested by Omnipha (issue #69) |
| Galaxy S20 FE | `r8s` | upstream DTS; not tested by Omnipha (issue #69) |

Exynos variants only. Snapdragon variants are not covered.

## Base

`main`: Linux 7.3.8 (`v7.3.8`, `5c986616994475d0e5f56f22dfddd2fadcd2c07b`), rebased from Linux 7.1-rc4 (`5200f5f493f79f14bbdc349e402a40dfb32f23c8`, preserved on `rollback/7.1-rc4` at `2c669ff20c235773563d1c7d25c6150b6bcc535c`; initially started at `4bf5d3da79c4` from [exynos990-mainline/linux](https://github.com/exynos990-mainline/linux) `master`). See [Documentation/note20/kernel-7.3-rebase.md](Documentation/note20/kernel-7.3-rebase.md) for the rebase inventory, parity measurements, and known-good `7.1-rc4` rollback images (`~/fallback/boot-13c6bcc4.img` and `~/fallback/boot-58235eee.img`). The parent is retained for attribution and selective patch review. Other parent branches remain available there, not in this repository.

## First goal

Boot a `c2s` kernel with USB gadget networking and SSH access. USB controller/PHY nodes exist in the SoC tree; hardware operation on `c2s`, its boot path, and the DTS values are **not verified**. No flash or boot attempt has been made.

## Minimal rescue kernel and USB recovery image (issue #1)

Delivered under `c2s-rescue/`:

- `arch/arm64/configs/c2s_rescue_defconfig`: minimal ARM64 config with USB
  gadget (configfs NCM/RNDIS/ACM), DWC3 + Exynos990 PHY glue, simple
  framebuffer console, gpio-keys, no modules.
- `c2s-rescue/initramfs/`: PID 1 that brings up the gadget with static
  addresses, starts pubkey-only dropbear and keeps a console shell alive.
  Telnet exists but is double-gated and off by default.
- `c2s-rescue/dropbear/localoptions.h`: password/PAM auth compiled out.
- `c2s-rescue/scripts/build.sh`: builds `Image`, `exynos990-c2s.dtb` and the
  initramfs archive outside the repository, byte-reproducible.
- `c2s-rescue/scripts/verify.sh`: 79 host-side verification gates.
- `c2s-rescue/docs/`: evidence log, build record, boot instructions and open
  points.

```sh
./c2s-rescue/scripts/build.sh --outdir /tmp/opencode/c2s-out
./c2s-rescue/scripts/verify.sh /tmp/opencode/c2s-out
```

See `c2s-rescue/docs/boot-and-open-points.md` for what is and is not
verified (bootloader image packaging, UART console, USB3 and PMIC support
remain open).

Remaining work:
- `arch/arm64/boot/dts/exynos/exynos990-c2s.dts`: memory map fixed against
  device measurements in issue #1; framebuffer size, key pins and power
  supplies still need device validation.
- Bootloader, image packaging and recovery: pending; do not use S10 images
  or partition layouts.

No keys, firmware blobs, serials or other private data belong in this public repository.
