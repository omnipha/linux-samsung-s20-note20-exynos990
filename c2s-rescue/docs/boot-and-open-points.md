# c2s rescue: boot instructions and open points (issue #1)

## What this branch delivers

- `arch/arm64/configs/c2s_rescue_defconfig` - minimal ARM64 config
  for the c2s board (Exynos990). No modules, no distro baggage; USB
  gadget (configfs NCM/RNDIS/ACM), DWC3 + exynos990 PHY glue, simple
  framebuffer console, gpio-keys, devtmpfs, IKCONFIG.
- `arch/arm64/boot/dts/exynos/exynos990-c2s.dts` - the c2s board DT.
  Fixed in this branch: the last memory block now matches the measured
  RAM end at `0xb00000000`, and the root uses the stock cell format
  (`#address-cells = <2>`, `#size-cells = <1>`; every root-level
  `reg` is 3-cell) so lk3rd's 3-cell `/memory` surgery is accepted
  (see `evidence.md`, "lk3rd RAM-boot failure root cause").
- `c2s-rescue/initramfs/` - PID 1 (`/init`) plus its `/etc` config and
  `rescue-telnet` helper.
- `c2s-rescue/dropbear/localoptions.h` - build options that compile
  out password/PAM auth (public key only).
- `c2s-rescue/scripts/build.sh` - builds `Image`, `exynos990-c2s.dtb`
  and the initramfs archive outside the repo.
- `c2s-rescue/scripts/verify.sh` - 140 host-side verification gates.
- `c2s-rescue/docs/evidence.md` - evidence log and artifact hashes.

## Building

```sh
./c2s-rescue/scripts/build.sh --outdir /tmp/opencode/c2s-out
./c2s-rescue/scripts/verify.sh /tmp/opencode/c2s-out
```

Requirements on the build host: `aarch64-linux-gnu-gcc`, GNU make,
gzip, cpio, dtc, plus two external binary inputs whose sha256 are
checked by the script (dropbear tarball and the Ubuntu arm64
busybox-static package; see `evidence.md`). Nothing from those
packages is committed to this repo.

Output (per build):

| Artifact | Notes |
|---|---|
| `$OUT/kbuild/arch/arm64/boot/Image` | kernel with the initramfs built in |
| `$OUT/kbuild/arch/arm64/boot/dts/exynos/exynos990-c2s.dtb` | board DTB |
| `$OUT/work/initramfs.cpio.gz` | same archive that is embedded |
| `$OUT/build-record.txt`, `$OUT/build.log` | sizes, sha256, commands |

Adding an SSH key (before or after the build):

```sh
C2S_AUTHORIZED_KEYS=~/.ssh/id_ed25519.pub \
  ./c2s-rescue/scripts/build.sh --outdir /tmp/opencode/c2s-out
```

Without it the archive ships **without** any `authorized_keys` file and
dropbear is never started by `/init` (it logs
"no authorized_keys for rescue or root: dropbear NOT started"). The key
can also be added later by mounting the rescue system from an already
running rescue instance.

**The deliverable must be built WITH the key.** A packaged image
without an `authorized_keys` file cannot provide SSH even if USB works -
that is the blocker that disqualified candidate `4b823391…`.
`verify.sh` now proves the key from the packaged `boot.img` itself
(section "packaged boot.img: root/.ssh/authorized_keys"): the ramdisk
slot is sliced out of the image, the cpio entry is read directly, and
its OpenSSH fingerprint must equal the source key's fingerprint with
mode 0600. Use
`c2s-rescue/scripts/prove-authorized-keys.sh boot.img ~/.ssh/id_ed25519.pub`
to check an artifact by hand.

The same key is installed for **two** accounts, because dropbear is
started without `-D` and therefore resolves `~/.ssh/authorized_keys`
per login account:

* `/root/.ssh/authorized_keys` (uid 0, mode 0600) - the root login.
* `/home/rescue/.ssh/authorized_keys` (uid 1000, mode 0600) - the
  unprivileged login account.

The `rescue` account exists so an SSH session is not root. It has
passwordless sudo, so the documented acceptance command works from
either account:

```sh
ssh rescue@192.168.42.2    # or .62
sudo -n id                  # -> uid=0(root) gid=0(root) groups=0(root)
```

`sudo -n` is sudo-rs 0.2.15 (not the original sudo) and is unusually
strict: `/usr/bin/sudo` must be setuid root, `/etc/sudoers` and
`/etc/sudoers.d/90-rescue` must be root-owned mode 0440, the
`@includedir` in `/etc/sudoers` must be active (not commented), and
`/etc/pam.d/sudo` must exist or sudo-rs aborts with a PAM error. All of
these are shipped in the image and re-proven inside the **signed**
`boot.img` by `verify.sh` (section "packaged boot.img: sudo payload").
`Defaults !authenticate` must not be used: sudo-rs rejects it as an
unknown setting.

## Booting (manual, not performed here)

The build produces the artifacts the vendor bootloader consumes. Since
issue #4 they are packaged into a flashable candidate by
`c2s-rescue/scripts/package-bootimg.sh` (Android boot image v2 with the
Samsung DT table in the dt slot - format documented in
`build-record.md`):

```
Image                     -> boot image kernel slot
exynos990-c2s.dtb         -> dt slot, wrapped in the Samsung DT table
initramfs                 -> boot image ramdisk slot
boot.img                  -> partition-sized, AVB hash footer
```

AVB form of the current candidate (see `build-record.md`): the footer is
`Algorithm: SHA256_RSA4096`, rollback index 13, signed with the
authorized host key (`C2S_AVB_KEY`, never part of the repository) and
verified on the build host with
`avbtool verify_image --image boot.img --key $C2S_AVB_KEY`. The earlier
candidate `69702078…` had `Algorithm: NONE` - structure and hash only,
no signature - and is superseded. Host AVB verification proves the
image's cryptographic self-consistency and its match to the recorded
policy; it does **not** prove the device accepts the image (hardware
test, coordinator).
```

**No boot or flash attempt was made as part of this issue.** This is
deliberate: device I/O (ADB fastboot, Heimdall, flashing, rebooting)
belongs to the coordinator. A boot attempt therefore requires a
separate, explicit task with its own risk assessment, including a
recovery path (download mode / Odin).

## Rescue system behaviour at boot

1. `/init` mounts proc, sysfs, devtmpfs, devpts, configfs, tmpfs.
2. It creates the configfs gadget `c2s` (state machine in
   `/usr/lib/c2s-gadget.sh`): the ACM function `acm.usb2` first and
   mandatory (its creation registers the `ttyGS` console), then the
   optional network functions `ncm.usb0` / `rndis.usb1` (each pinned to
   a fixed interface name, `ncm%d` / `rndis%d`, so host-side naming is
   predictable). A network function that cannot be set up is skipped
   only - it never removes ACM. The gadget is then bound to the single
   DWC3 UDC (`10e00000.dwc3`); if the full bind fails, the network
   functions are dropped and an ACM-only bind is retried on the same
   UDC. There is exactly one UDC and one gadget - ACM is *not* a second
   independent UDC, it is an independent *function* that enumerates
   within the same device.

   Stage reporting (kernel log, also on the USB console):

   | Status | Stage | Meaning |
   |---|---|---|
   | 0 | `bound` / `bound-acm-fallback` | gadget bound; USB enumerates (ACM always, network if linked) |
   | 1 | `acm-instance-fail`, `acm-link-fail`, `cfgfs-fail` | setup failed before bind - nothing enumerated, no console |
   | 2 | `udc-absent` | no UDC present - nothing enumerated (ACM function exists, waiting for a UDC) |
   | 3 | `bind-failed-all` | UDC present but every bind attempt failed - nothing enumerated |

   "Stage reached" and "no USB" are therefore distinguishable in the
   log: statuses 2 and 3 mean no USB device appears at all.
3. Static addresses (only for interfaces that exist; both up
   simultaneously when both functions linked):

   | Link | Rescue side | Host side |
   |---|---|---|
   | NCM (Linux/macOS) | 192.168.42.1/24 | 192.168.42.2 |
   | RNDIS (Windows) | 192.168.62.1/24 | 192.168.62.2 |

4. If `/home/rescue/.ssh/authorized_keys` or
   `/root/.ssh/authorized_keys` is non-empty **and** at least one USB
   network interface exists, dropbear starts on `192.168.42.1:22` and
   `192.168.62.1:22` (pubkey only, per-user `~/.ssh/authorized_keys`).
   With no network interface (console-only stage) dropbear is
   deliberately not started - it would have nothing to bind to.
5. A shell on the framebuffer console is kept alive and is respawned
   if it dies; dropbear and (if enabled) telnetd are supervised the
   same way.
6. At boot, a menu on the framebuffer console + USB ACM serial (via
   `/usr/bin/rescue-menu` and its input helper `rescue-menu-keys`) asks
   for the mode: volume-up/power/Enter or timeout -> rescue (SSH only,
   telnet off); volume-down or serial line `telnet` -> rescue + USB
   telnet (explicit opt-in only). Telnet stays off unless *both* `RESCUE_ENABLE_TELNET="1"` in
   `/etc/rescue.conf` **and** the `/etc/enable-telnet` marker file are
   present. From an SSH session: `rescue-telnet arm` /
   `rescue-telnet disarm`.

All addresses/ports are configurable in `/etc/rescue.conf`
(`RESCUE_NCM_ADDR`, `RESCUE_RNDIS_ADDR`, `RESCUE_PREFIX`,
`RESCUE_SSH_PORT`, `RESCUE_TELNET_PORT`, `RESCUE_ENABLE_TELNET`).

## Host-only evidence and verification

Everything asserted about the device was obtained with read-only ADB;
see `evidence.md`. The verification gates in `verify.sh` cover kernel
config, initramfs content, DTB sanity, image format, static linkage,
secret scanning and a functional smoke test of the exact dropbear
binary that ships in the initramfs (key login works, unlisted key
rejected, password auth refused), plus the issue #4 gates: shipped
applet symlinks, the TER16x32 console font, the boot-menu input helper
(qemu-user regressions over representative event streams), the
Samsung DT table in the packaged boot.img, and a host replay of sboot's
DTBO merge (`fdtoverlay` of all 9 stock entries onto the built DTB,
with positive/negative controls; the anchor nodes this requires come
from `arch/arm64/boot/dts/exynos/c2s-overlay-anchors.dtsi`, generated
by `c2s-rescue/scripts/gen-overlay-anchors.py`).

## Open points (out of scope for issue #1)

These are known and documented rather than solved:

1. **Bootloader packaging (resolved for issue #4, not yet proven on
   hardware).** The stock bootloader reads the dt slot of an Android
   boot image v2 and expects a Samsung DT table (magic `0xd7b7ab1e`);
   `c2s-rescue/scripts/package-bootimg.sh` produces it and documents
   the exact template and sboot offset formula (see
   `build-record.md`). The overlay merge itself is now replayed on the
   host for all 9 stock dtbo entries (`fdtoverlay` gate in
   `verify.sh`); what remains unverified until a coordinator
   flash/boot test: which entry sboot selects for this board's
   hw_rev, the DTB-partition side of sboot's overlay step,
   probe behaviour of the disabled anchor nodes the overlay re-enables,
   and the font rendering on the real framebuffer.
   Further open hardware questions from the lk3rd analysis (see
   `evidence.md`): which lk3rd path actually ran for the previous
   candidates (quirks flag default in the `lk3rd` partition at
   offset 0x175000 is unknown from the host; `fastboot oem
   enable-mainline-quirks` / `disable-kaslr` read it out), and
   whether the kernel ever started (no pstore/ramoops: `CONFIG_PSTORE`
   is unset and non-destructive post-reset DRAM retrieval is
   unproven — next observable signals are the lk3rd LCD text,
   `enter_reason` and the USB re-enumeration ladder lk3rd
   18d1:4d00 vs. kernel gadget).
2. **No UART/console binding.** The vendor DT's
   `samsung,exynos-uart` compatible has no mainline driver for
   exynos990, so there is no serial console; rescue relies on the
   framebuffer console (`console=tty0`) and USB.
3. **No exynos990 PMIC driver.** The DTS carries vendor regulator
   nodes that mainline does not drive; USB-related rails are backed
   by placeholder `regulator-dummy` supplies, which is enough for a
   gadget-only rescue but not for a complete power-management story.
4. **USB3/SuperSpeed path.** Vendor DT declares
   `maximum-speed = "super-speed-plus"`; the mainline dwc3-exynos +
   exynos990 usbdrd-phy combination has not been exercised at
   SuperSpeed, so the gadget is expected to enumerate at USB2 speeds
   initially. Also, SS tuning/lane bring-up may need DT work.
5. **Host-side driver support.** NCM/RNDIS work on stock kernels; a
   Windows host may need the RNDIS path first (hence both functions
   are created).
6. **No CI.** The repository has no GitHub workflows; `verify.sh` is
   the local equivalent and must be run manually before merging.
7. **authorized_keys is not baked in by default** (by design - no
   private keys in the repo). The operator must supply a public key at
   build time or inject one into a running rescue system.

## Security notes

- Password and PAM authentication are compiled out of dropbear
  (`DROPBEAR_SVR_PASSWORD_AUTH 0`, `DROPBEAR_SVR_PAM_AUTH 0`,
  `DROPBEAR_SVR_PUBKEY_AUTH 1`); `/etc/shadow` is absent on purpose,
  so neither account is usable for password login even if the build
  option were ever flipped.
- The image ships an unprivileged login account (`rescue`, uid 1000) in
  addition to `root`, and both have `NOPASSWD: ALL` in
  `/etc/sudoers.d/90-rescue`. Passwordless sudo is a deliberate
  property of a *rescue* image: the only credential is the SSH public
  key and the operator is expected to need root to fix the device. It
  is not a general-purpose multi-user system.
- sudo-rs is configured with a `pam_permit` stack because sudo-rs
  aborts if `/etc/pam.d/sudo` is missing; `pam_permit` never
  authenticates anything, which is consistent with the NOPASSWD rules
  and with dropbear having no password auth at all.
- The sudo binary is setuid root, which is what sudo-rs requires in
  order to load. `verify.sh` proves the setuid bit in the packed
  archive and has a negative control showing sudo-rs refuses to run
  without it.
- Telnet has no authentication; it is doubly gated (config flag +
  marker file) and defaults off.
- `/etc/rescue.conf` and `/init` keep both subnets and ports in one
  place so a reviewer can audit the exposure surface at a glance.
- The initramfs ships no private keys, no device serial and no
  serial-bearing cmdline tokens (enforced by the verify secret scan).

## Hardware test checklist (coordinator; not performed on this host)

Host verification cannot substitute for a device run. To capture what
the host-side evidence cannot show:

1. Console first, cable only: run
   `c2s-rescue/scripts/capture-usb-console.sh console.log /dev/ttyACM0`
   on the host *before* the device is powered so the `CON_PRINTBUFFER`
   replay of the ring buffer is not missed. Expect (in order): kernel
   boot log, then init lines with the `c2s-rescue:` prefix, including
   `gadget stage=0:acm-linked`, `ncm-linked`/`rndis-linked` (or
   `ncm-skipped`/`rndis-skipped`), `gadget stage=0:bound udc=10e00000.dwc3`.
   Remember the console buffer is 8 KiB and drops overflow, so a late
   open loses early lines - `dmesg` over SSH is the full buffer.
2. Stage vs absence of USB: if the host sees **no** USB device at all,
   the log must contain `stage=2:udc-absent` or `stage=3:bind-failed-all`
   (neither enumerates); if it sees a device, status 0 was reached.
   Without any capture at all, "no USB" is indistinguishable from
   "did not boot" - that gap can only be closed on the device.
3. Networking + SSH (only when the network functions linked):
   host NCM 192.168.42.2, RNDIS 192.168.62.2; then key-only SSH to
   192.168.42.1 / 192.168.62.1. Confirm telnet is NOT listening (needs
   config flag + marker + menu selection).
4. Fallback cases to reproduce on hardware if the coordinator injects
   faults (e.g. a gadget config with NCM/RNDIS removed): ACM must still
   enumerate and the console must still stream - that is the claim the
   host fault-injection tests support but cannot prove.
5. Close issue #4 only after these device observations; host
   verification (170 gates + 5 fault cases) is necessary evidence, not
   sufficient.

## Current candidate (diag15 UFS storage bring-up & safe boot flasher)

| Artifact | Size | sha256 |
|---|---|---|
| `boot.img` (diag15) | 61,865,984 B | `025ab1e8adde443fb5ba46029f6cd38f3ee55f2626618f1d0f99599c3a7bfa51` |
| `Image` (diag15) | 13,285,888 B | `fb9bd8b27e9ab9d7500b2116f1deef3887692a07cd4245b2cf9dfa1a185393ea` |
| `boot.img` (baseline) | 61,865,984 B | `472206dbfbd7dd7cf44c879fb2bb8fa016c3281fb1db794c650ca9c1fdd85571` |
| `Image` (baseline) | 13,154,816 B | `289af0434ae3c880903f9e223848500a2d60ae0c78092118bcff60cf286f476d` |
| `initramfs.cpio.gz` | 3,371,888 B | `8ec27e4575cac1f7d5cb6206c73807ba964740dadaea47bd2432fe08020d4e63` |

Packaged with the operator's public key (fingerprint
`SHA256:kX1/T8o7ReIa9OJgX0ADSD03lf/XvAFw5lqbAAUonAE`, mode 0600 inside
the initramfs, proven from the image) for **both** `root` and the
unprivileged `rescue` login account, plus a `SHA256_RSA4096` /
rollback 13 AVB footer signed with the authorized host key.

Host verification: **306 passed, 0 failed** on diag15; **306 passed, 0 failed**
on baseline (`verify.sh`), plus 10/10 host fault-injection checks for the ACM-independent
fallback, 14/14 checks in test-flash-boot.sh covering negative controls, 34/34 paint path / console checks, negative control platform device collision check, negative control CONFIG_SCSI check, and negative control CONFIG_UNIX check. Nothing here demonstrates a boot, USB enumeration, serial
console output, SSH login or physical UFS probing on the device - those need
the coordinator's hardware run.

Stage A (diag17, issues #13, #12): ACPM mailbox + S2MPS19 PMIC regulators and S2DOS05 + s6sy761 touch ported; 337/337 host gates passed.
Stage B (diag18, issues #9, #10): DRM/KMS simpledrm (card0) and Panfrost Mali-G77 GPU ported; 351/351 host gates passed.
Stage C (diag19, issues #17, #18, #19, #16): Flashed and booted on hardware over SSH via c2s-flash-boot; panfrost dummy supply resolved, mali-supply linked to s_vdd_buck1 (devfreq 156-832 MHz), s6sy761 touch axes configured (1440x3088), sensing enabled, ACPM chipid=0x00 verified; 380/380 host gates passed.
Stage D (diag20, issue #8): Package 4 Debian arm64 rootfs + switch_root initramfs path + EXT4/CGROUP kernel configs; default rootfs boot menu with 20s rescue fallback; 409/409 host gates passed.
Stage E (diag21, issue #20): UFS SYSTEM_BUS_FATAL_ERROR (0x20000) during heavy write to userdata (sda32) tested; UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL resolved 0x20000 on hardware; 411/411 host gates passed.
Stage F (diag22, issue #20): Hardware log from diag21 showed UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL eliminated SYSTEM_BUS_FATAL_ERROR (saved_err=0x0), but UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR inverted slot clearing semantics, triggering OCS error 1 (OCS_INVALID_CMD_TABLE_ATTR) and timeouts on parallel requests. Removed UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR, dropped GS101 post_link/pre_pwr_change hooks, connected hardware device_reset in ufs_hba_exynos_ops; 417/417 host gates passed.
Stage G (diag22a, issue #20): Restored exynos990_ufs_drvs to 100% z3s reference identity. Removed both unsourced extra quirks (UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR and UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL); post_link and pre_pwr_change omitted; pd_ignore_unused retained in cmdline; 417/417 host gates passed. Boot image ebf6f17c... ready for staged read check (dd 6 GiB).
Stage H (diag22b, issue #20): Stock-matching UFS IO coherency (dma-coherent on ufs_0 DT node + UFS_EXYNOS990_SHARABLE 0x00c00000 setting sysreg_hsi1 0x700 shareability bits 22 and 23 via iocc_mask); boot menu default set to rescue mode for isolated 6 GiB read verification over SSH (dd if=/dev/sda32 bs=4M count=1536 of=/dev/null) and live rootfs transition via /usr/sbin/c2s-go-rootfs; 426/426 host gates passed. Hardware test failed at ~131s uptime with saved_err 0x20000 under Gear 4 link.
Stage I (diag22c, issue #20): Cap UFS link power mode negotiation to HS Gear 3 (FAST series_B G_3 L_2), aligning with z3s mainline reference (736 MB/s stable). Mainline 7.1-rc4 exynos_ufs_get_hs_gear() capped to UFS_HS_G3 for exynos990 and limit-hs-gear = <3>; set in ufs_0 DT node; 430/430 host gates passed. Hardware test failed at ~8s into 6 GiB read with saved_err 0x20000 when DMA buffers allocated above 4 GiB (0x880000000+).
Stage J (diag22d, issue #20): Force UFS controller DMA mask to 32 bits (dma_set_mask_and_coherent(hba->dev, DMA_BIT_MASK(32))) for samsung,exynos990-ufs via set_dma_mask callback in ufs_hba_exynos_ops; CONFIG_SWIOTLB=y enabled for bouncing high-memory transfers; log "UFS DMA mask 32" added; 436/436 host gates passed. Hardware single 6 GiB read ran cleanly without 0x20000; 3 parallel 6 GiB reads stalled due to unreserved firmware/S2MPU memory overlap and init supervision wait -n blocked live trigger.
Stage K (diag23 fallback, issue #20): SWIOTLB pool expanded to 256 MiB (swiotlb=131072 in chosen bootargs) + 1s polling supervision loop in /init; retain diag22d 32-bit DMA mask, Gear 3, and stock IO coherency; preserved in branch fallback/diag23-swiotlb-256m and /tmp/opencode/c2s-diag23-out/boot.img (38745a14...).
Stage L (diag24, issue #21): Stock firmware reserved-memory coverage in exynos990-c2s.dts covering all 35 stock firmware/S2MPU regions measured from TWRP (~850 MiB, no-map); 1s polling supervision loop in /init; retain diag22d 32-bit DMA mask, Gear 3, stock IO coherency, and default swiotlb size; 441/441 host gates passed. Boot image cd227edb... tested on hardware: 1x 6 GiB and 3x parallel 6 GiB reads completed cleanly without saved_err/OCS/RCU errors; live c2s-go-rootfs triggered loss of ping and port 22 while USB gadget remained enumerated.
Stage M (diag25, issues #8, #21): Rootfs handoff instrumentation & recovery. In init: /run moved via mount -o move /run /sysroot/run, switch_root invoked with -c /dev/console, fail-safe recovery remounts mounts back on switch_root failure; operator warning in c2s-go-rootfs before dropbear termination; in build-rootfs.sh: dynamic interface discovery in c2s-gadget-init (handling standard and enx* names), 10-gadget.link prevents predictable renaming, emergency dropbear binds wildcard -p 2222, journald forwards logs to kmsg/console; capture-usb-console.sh gains reconnect loop across re-enumerations; 447/447 host gates passed. Boot image 2739c595... ready for hardware testing.

Stage N (diag26, issue #8): Rootfs gadget network discovery & auto-sync. Standalone /usr/sbin/c2s-gadget-init discovers interface names from kernel configfs ifname (u_ether real-time netdev name) with sysfs fallback (ncm*, rndis*, usb*, enx*, DEVTYPE=gadget) assigning 192.168.42.1/24 and 192.168.62.1/24; 10-gadget.link without Driver= restriction; init automatically syncs c2s-gadget-init and 10-gadget.link to rootfs before switch_root; host fake sysfs test harness test-gadget-init.sh exercises standard names, enx* names, and isolation (8 passed); 461/461 host gates passed. Boot image 589d90ba... measured on hardware 29 Nov: rescue ok, switch_root to Debian 13 ok, SSH reachable ~10 s then hang at t=66.7 s ("panfrost 18500000.gpu: gpu soft reset timed out, attempting hard reset").
Stage O (diag27, issue #22, related #10/#18/#8/#21): GPU isolation build (strictly one variable: status="disabled" on &gpu in exynos990-c2s.dts; Image and initramfs byte-identical to diag26, DTB diff strictly 1 line). Added FDT gate + negative controls (status="okay" and omitted status) in verify.sh; 464/464 host gates passed. Hardware-accepted 29 Nov (boot 847d4313...): Debian 13 + systemd + SSH 22/2222 continuously reachable >2 min, greetd/phoc/phosh running on tty1 without GPU.
Stage P (diag28, issue #22, related #10/#18): Re-enabled &gpu (status="okay"; DTB byte-identical to diag26, initramfs byte-identical to diag26/27) and kept samsung,exynos990-pd (pd_g3d) always-on via GENPD_FLAG_ALWAYS_ON with pre-init power-on in drivers/pmdomain/samsung/exynos-pm-domains.c so Panfrost 50 ms runtime-PM autosuspend cannot power-cycle G3D without CMU_G3D/TZPC restore. Added positive gates + negative controls in verify.sh; 467/467 host gates passed. Signed boot image 588695ad... ready for coordinator hardware test. Separate pstore/ramoops workstream tracked under issue #23 (branch feature/issue-23-pstore-ramoops, diag28b).
Stage P-wifi3 (diag29c, issue #11 Stage a3, branch feature/issue-11-wifi-pcie-staged off origin/main 5a469345): Rebased Exynos990 PCIe0 DT/defconfig/driver onto main (preserving Phosh software rendering default, pd_g3d always-on, pstore/ramoops, USB SSH, sudo, partition policy). Converted probe to stage 0 inert (zero MMIO reads/writes, clocks unenabled, pinctrl-names="active" without "default", vpcie-supply unenabled, PERST GPIOD_ASIS, no IRQ requested) and exposed root-only (0600/0400 + CAP_SYS_ADMIN) sequential post-SSH stages 1..4 on /sys/bus/platform/devices/133b0000.pcie/stage with S1 (ELBI IRQ mask/clear before request_irq), S2 (DBI vendor/PCIE_ATU_VIEWPORT liveness check before dw_pcie_iatu_detect), S5 (explicit vpcie-supply consumer), S6 (deferred active pinctrl), S7 (IRQ_NONE on idle), and S8 (regmap return checks + .deinit), plus read-only /usr/sbin/c2s-pcie-probe; 499/499 host gates passed. Signed boot image def08cd0... passed Stage 0..3 on hardware (`id=0xa598144d iatu_vp=0`) and reached `PCIe Gen.1 x1 link up` + `pci 0000:01:00.0 [14e4:4475]` in Stage 4, then hung immediately after `[708.806485] pci 0000:01:00.0: ASPM: default states L1` before resource assignment (`BAR ...: assigned`) or Stage 4 completion (USB NCM/RNDIS ping alive, SSH TCP accepts without banner).
Stage P-wifi4 (diag29d, issue #11 Stage a4, branch feature/issue-11-wifi-pcie-stage-a4 off diag29c dd95e2d4): Isolated the post-endpoint Stage 4 hang against Linux 7.1 `pcie_aspm_override_default_link_state()` (`drivers/pci/pcie/aspm.c`, absent in `z3s` 6.12 where `CONFIG_PCIEASPM_DEFAULT=y` left ASPM inactive): `exynos990_pcie_disable_aspm()` clears `PCI_EXP_LNKCAP_ASPM_L0S | PCI_EXP_LNKCAP_ASPM_L1` on the Root Port (`dw_pcie_dbi_ro_wr_en`/`dis`) before link scan, and `pp->defer_probe = true` in `drivers/pci/controller/dwc/pcie-designware-host.c` splits Stage 4 cleanly into Stage 4 (RC init + ASPM mask + link up, scan deferred), Stage 5 (`dw_pcie_host_scan_bus()` with `PCIe stage5 marker:` logs), and Stage 6 (`dw_pcie_host_finish_probe()` with `PCIe stage6a..6e marker:` logs for resource assign, MPS config, `pci_bus_add_devices`, bridge `pm_runtime`, and completion). Signed boot image a07b6cc2... measured on coordinator hardware across stages `0 -> 1 -> 2 -> 3 -> 4 -> 5 -> 6`: SSH stayed alive throughout, endpoint `0000:01:00.0 [14e4:4475]` appeared at stage 5, resources assigned at stage 6, driver unbound (`CONFIG_MODULES`/`CONFIG_CFG80211` unset).
Stage P-wifi5 (diag29e, issue #11 Stage a5, branch feature/issue-11-wifi-brcmfmac-stage-a5 off diag29d e114a1af): Enabled built-in `CONFIG_CFG80211=y`, `CONFIG_NETDEVICES=y`, `CONFIG_WLAN=y`, `CONFIG_WLAN_VENDOR_BROADCOM=y`, `CONFIG_BRCMUTIL=y`, `CONFIG_BRCMFMAC=y`, `CONFIG_BRCMFMAC_PCIE=y` (keeping `CONFIG_MODULES` unset and `exynos990-c2s.dts` unchanged), added BCM4375 (`0x4475`/`0x4375`, `brcmfmac4375b1-pcie`, Exynos990 HSI1 S2MPU DMA grants in `s2mpu.c`, legacy INTx bypass, and `host_cap`) in `brcmfmac`, gated Stage 6 endpoint probe via `pp->defer_ep_bind` (`device_set_driver_override(..., "_c2s_defer_")` before `pci_bus_add_devices`), and added `echo 7 > stage` (`dw_pcie_host_bind_endpoints()` clearing `driver_override` and calling `device_attach`) so built-in `brcmfmac` cannot auto-probe at boot or Stages `0..6`. Added gitignored optional `c2s-rescue/firmware/c2s/` runtime staging (`brcmfmac4375b1-pcie.{bin,clm_blob,txt}`); currently all three runtime inputs are missing (`linux-firmware` has no 4375b1 blobs, and `c2s` stock blobs/NVRAM are not yet supplied). `verify.sh`: 533/533 passed. Signed boot image `9819258f...` ready for coordinator hardware test; Stage 7 bind, firmware load, and WLAN remain unproven on device.

Stage P-wifi6 (diag29f, issue #11 Stage a6, branch feature/issue-11-wifi-fw-iw-stage-a6 off diag29e ffa3f822): Measured on `diag29e` hardware (`boot_id=93e51c07-38f1-44d1-b0f6-ce781c047e41`): Stage 7 bound `brcmfmac` after RAM-staged firmware (`host_cap=0x00821407`, S2MPU grants enabled, legacy INTx, `BCM4375/5 18.41.117` `FWID 01-1b4772fd`), `wlan0` MAC `28:c2:1f:09:40:0f` came up (`ip link set wlan0 up` returned 0 with benign `WLC_SET_ROAM_TRIGGER error (-52)` and `no txcap_blob available (err=-2)`), and passive scan returned 30 BSS entries (`global` country `00`, `phy#1` country `99`). Staged local `mb008` stock `vendor.img` firmware (`bcmdhd_sta.bin_b1`, `bcmdhd_clm.blob`, and Murata `nvram.txt_1rh_es43_b1` SHA-256 `a2a5a405...` used in `diag29e`) in gitignored `c2s-rescue/firmware/c2s/` into `/lib/firmware/brcm/`, added rescue `/usr/sbin/iw` (`iw-6.17-r0.apk`) + `libnl3` (`libnl3-3.12.0-r0.apk`), and added strict `verify.sh` gates (including direct `boot.img` ramdisk SHA-256 checks) + missing-input/mismatch/dynamic-link negative controls (`565/565` passed). Zero kernel, PCIe, roam-trigger, or txcap changes. Signed `boot.img` `17333dd4...` ready; Stage 7 firmware auto-load, rescue `iw` scan/reg/phy, device-specific module/CID and RF calibration (firmware init + scan do not prove it correct), association, DHCP, and WLAN SSH remain unproven on hardware.

Stage P-wifi7 (diag29h, issue #11 Stage a7, branch feature/issue-11-wifi-packet-stage-a7 off diag29f c0e335ee): Measured on `diag29f` hardware by coordinator: Stage 7 firmware autoload, `wlan0` up, and `iw` scan (24 BSS) succeeded, while `wpa_supplicant` 2.10 (musl bundle in `/run/wpa`) with `-Dnl80211` exited with `"wlan0: Failed to initialize driver interface"` right after `"nl80211: RFKILL status not available"` (`# CONFIG_PACKET is not set`, `# CONFIG_RFKILL is not set`, `CONFIG_CFG80211=y`, `CONFIG_BRCMFMAC=y`, `CONFIG_MODULES` off, `/proc/net/packet` absent). Enabled strictly one kernel config change: `CONFIG_PACKET=y` built-in in `arch/arm64/configs/c2s_rescue_defconfig` (keeping `CONFIG_RFKILL` off; zero DTB, driver, PCIe stage, NVRAM, initramfs, or tool changes; DTB and initramfs byte-identical to `diag29f`). Added `verify.sh` `CONFIG_PACKET=y` positive gates (`require_cfg` + `scripts/extract-ikconfig` on both built `Image` and packaged `Image` sliced out of `boot.img`) with missing-option negative controls (`571/571` passed; `prove-authorized-keys.sh` PASS). Signed `boot.img` `a6fb4a46...` ready; association, `/proc/net/packet` runtime check, DHCP, and WLAN SSH remain unproven until the coordinator runs `wpa_supplicant` on hardware.

Stage Q (diag29g, issue #10 stage b1, branch feature/issue-10-gpu-coherency-enable-diag29g off origin/main 5a469345): Single kernel change in drivers/gpu/drm/panfrost/panfrost_gpu.c (`panfrost_gpu_init_quirks()`): write `GPU_COHERENCY_ENABLE` (0x304) with `pfdev->features.selected_coherency` gated on `HW_FEATURE_COHERENCY_REG` (bit 6) after reset/quirk setup and before L2/shader/tiler power-on (`dma-coherent` omitted from `gpu@18500000`, runtime PM untouched; DTB and initramfs byte-identical to diag28b). Added Image symbol+disassembly positive gate (`check-panfrost-coherency-enable.py`) and sensitive negative controls (pre-patch listing, unguarded write, tampered Image, injected `dma-coherent`) in `verify.sh`; 481/481 host gates passed, `prove-authorized-keys.sh` passed. Signed boot image `128efce1...` ready for coordinator hardware test (hardware effect unproven; coordinator tests Debian + GLES2 with existing Mesa G77 model entry).

Stage P-wifi8 (issue #11 Stage a8, branch feature/issue-11-wifi-pcie-auto-stage off diag29h a9a28288): Implemented reproducible post-USB-SSH Exynos990 PCIe0 stage 1..7 activation in the rescue initramfs (`c2s-rescue/initramfs/usr/lib/c2s-pcie.sh`, `/usr/sbin/c2s-pcie-init`, `RESCUE_PCIE_AUTO="1"` / `RESCUE_PCIE_TIMEOUT="15"` in `/etc/rescue.conf`, invoked in `/init` strictly after USB gadget + `start_dropbear` + `scan_storage` and before `boot_menu`, bounded by `timeout` and non-fatal so USB/SSH is never compromised). Advances `stage` sequentially (`cur + 1`..`7`) with per-stage readback verification, zero arbitrary sleeps, zero invented registers, zero WLAN credentials, and idempotent handling of already-active (`stage=7`) or partial (`3 -> 7`) state. Added host test harness `c2s-rescue/scripts/test-pcie-init.sh` (14 passed, 0 failed across direct write, strict 1..7 sequential trace, partial resume, idempotence, missing device, missing/0444 stage, stage 4 write failure, stage 4 readback mismatch, invalid stage/target, timeout, and `/init` ordering) and wired into `verify.sh` + `build.sh`. No simultaneous kernel build was performed during coordinator hardware testing; on-device execution of automated stage 1..7 activation, `wlan0` / `wpa_supplicant` association, and WLAN SSH remain unproven on hardware.

Stage Q-accept (issue #10 stage b2, branch feature/issue-10-gpu-gles2-capture off feature/diag30-wifi-gpu-combined 4e870b48): Prepared non-destructive, timeout-bounded Mesa EGL/GLES2 acceptance and failure-capture helper (`c2s-rescue/scripts/c2s-gpu-accept.sh`) and coordinator procedure (`c2s-rescue/docs/gpu-gles2-acceptance.md`) without restarting `greetd`, touching the Pixman fallback in `/etc/greetd/config.toml` / `/etc/environment`, poking magic registers, or equating idle `/dev/dri/renderD128` probe with rendering. Exercises two offscreen GBM+EGL+GLES2 FBO draw + `glReadPixels()` bursts across a `150 ms` runtime-PM gap (with software-override vars cleared in the test child only) and captures `GL_RENDERER`, kernel fault deltas (`GPU_SHAREABILITY_FAULT`, `AS_ACTIVE bit stuck`, `shader/l2 power transition timeout`, soft-reset/page/job faults), GPU power/devfreq/regulator/`pd_g3d` state, USB-SSH health, `greetd`/`phoc` PID stability, and `/sys/fs/pstore` crash evidence. Host test suite `c2s-rescue/scripts/test-gpu-accept.sh` passed (`14 passed, 0 failed`, covering positive + llvmpipe + idle/no-readback + fault-delta + power-timeout + render-timeout + missing-renderD128 + Pixman/greetd-restart + USB-SSH-drop + pstore controls). No simultaneous kernel build run; hardware GLES2 acceptance remains unproven until coordinator executes on `mb008`.
