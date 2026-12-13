# AGENTS.md

## Loop

1. Pull `main` before changing anything.
2. Read [Documentation/note20/STATUS.md](Documentation/note20/STATUS.md).
3. Take one open issue.
4. Measure it on the phone.
5. Update `STATUS.md` in the same change when the measurement changes a row.
6. Record what was tried, what was measured, and what remains.

## STATUS ownership

- `Documentation/note20/STATUS.md` is the device status. The README links to it and does not repeat the component table.
- A row changes only when a new measurement on the named unit supports the new mark.
- ✅ means measured and working. 🟡 means partial or untested. ⚪ means open or not measured.
- Name the kernel build and the evidence. Do not copy another board's result onto `c2s`, or a `c2s` result onto another board.
- Keep the status tables short. Long logs stay in the issue and in [Documentation/note20/kernel-7.3-rebase.md](Documentation/note20/kernel-7.3-rebase.md).

## README

- The README is the landing page: what the tree is, the device table, how to build, and where the docs are.
- Device status lives in `Documentation/note20/STATUS.md`, not in a component matrix on the landing page.
- Do not list sibling trees, and do not pin issue numbers in the README.
- Update the kernel version in the README only after the new kernel is measured and promoted.

## Source policy

- Shared Exynos 990 material stays in `arch/arm64/boot/dts/exynos/exynos990.dtsi`.
- `c2s` board wiring stays in `arch/arm64/boot/dts/exynos/exynos990-c2s.dts`.
- The base is vanilla Linux `v7.3.8`. Move it with `tools/rebase-to.sh <target-tag> <old-base>`, which prepares the branch and prints the rebase command without running it.
- Do not copy a source tree over a new base. Drop a commit only when upstream already has the behavior, and cite the upstream commit.
- `rollback/7.1-rc4` stays the rollback branch. The known-good boot image stays the rollback until the new kernel is measured equal or better.
- Commit and push before every reboot.

## Device facts (`c2s`)

- Device: Galaxy Note20 Ultra 5G, SM-N986B, unit `mb008`.
- One boot slot: `/dev/block/by-name/boot` is `/dev/sda13`. There is no A/B slot and no one-shot boot.
- Recovery is `/dev/sda14`. Its sha256 must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`.
- Flash only with `sudo -n c2s-flash-boot <img> <sha256>`. Write no other partition.
- After every flash, verify the full readback hash of `/dev/sda13` and confirm `/dev/sda14` is unchanged.
- Stock facts measured on the unit: Android 11 `RP1A.200720.012`, build `N986BXXSDHXH1`, `samsung/c2sxxx/c2s:11`. Firmware, keys and credentials from that build stay out of git.
- Host NCM `192.168.42.2/24` to phone `192.168.42.1`. RNDIS `192.168.62.2/24` to phone `192.168.62.1`. Reassign with `sudo -n ip` after reboot.
- Debian SSH: `timeout 30 ssh -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes -o UserKnownHostsFile=/tmp/mb008_known_hosts.bak-1909 -o StrictHostKeyChecking=yes -o ConnectTimeout=8 rescue@192.168.42.1`.
- Bound every `ssh`, `dmesg` and `journalctl` command with `timeout`. No broad `/dev/mem` sweep over CMU blocks, and never `CMU_G3D` or `CMU_HSI1`.

## Rules

- No claim without a measurement on the named device and kernel build.
- Privacy: no WLAN credentials, keys, serials or firmware blobs in this public repository.
- UI on the phone is deck, keel and rudder. That is the measured interface, not a kernel requirement.
- Distinguish static firmware carveouts (`no-map;`, for example `s2mpu_table`, `seclog_mem`, `el3mon_reserve`, `el2_code`, `cp_rmem`, `secure_camera`) from dynamic driver and CMA allocations in stock `/proc/iomem`.
- If a hypothesis fails, revert or fix forward from the measurement. Keep an unverified issue open.

## Where things live

| What | Path |
|---|---|
| Landing page | `README.md` |
| Agent rules | `AGENTS.md` |
| Note20 Ultra status | `Documentation/note20/STATUS.md` |
| Boot, parity, other boards | `Documentation/note20/kernel-7.3-rebase.md` |
| Shared SoC device tree | `arch/arm64/boot/dts/exynos/exynos990.dtsi` |
| `c2s` board wiring | `arch/arm64/boot/dts/exynos/exynos990-c2s.dts` |
| Rescue build | `c2s-rescue/scripts/build.sh` |
| Rescue verification | `c2s-rescue/scripts/verify.sh` |
| Rescue notes | `c2s-rescue/docs/` |
| Kernel base move | `tools/rebase-to.sh` |
