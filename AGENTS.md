# Agent Guidelines

## Hard Rules

1. **Flash & Partition Safety:**
   - Write only the `boot` partition (`/dev/block/by-name/boot`, `/dev/sda13`) from rescue/Debian with `sudo -n c2s-flash-boot <img> <sha256>`.
   - **NEVER** write `recovery` (`/dev/sda14`, must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`) or any other partition.
   - No pre-flash backups or human approval gates needed.
   - Verify the full readback hash of `/dev/sda13` (and confirm `/dev/sda14` unchanged) after every flash.
2. **Git & Secrets:**
   - Never commit WLAN credentials, keys, or firmware blobs.
   - Reference the issue in commit messages (e.g., `(issue #21)`), push after committing, and keep git network commands bounded with `timeout 30` and `</dev/null`.
3. **Device Access & Bounded Commands:**
   - Host NCM `192.168.42.2/24` <-> phone `192.168.42.1`; RNDIS `192.168.62.2/24` <-> phone `192.168.62.1`. Reassign via `sudo -n ip` after reboots (`cdc_ncm`/`rndis_host` in `/sys/class/net/enx*/device/driver`).
   - Debian SSH: `timeout 30 ssh -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes -o UserKnownHostsFile=/tmp/mb008_known_hosts.bak-1909 -o StrictHostKeyChecking=yes -o ConnectTimeout=8 rescue@192.168.42.1`.
   - Keep every `ssh`, `dmesg`, and `journalctl` command bounded with `timeout`.
   - No broad `/dev/mem` sweeps over CMU blocks (especially never `CMU_G3D` or `CMU_HSI1`); prefer `dmesg`, DT, sysfs/debugfs, and driver code.

## Working Loop

- Flash, boot, and measure directly on `mb008` (`dmesg`, `clk_summary`, Phosh on GPU, WLAN, UFS health).
- Decide flashes and analysis depth based on engineering evidence; if a hypothesis fails, revert or fix forward based on data.
- Distinguish static firmware carveouts (`no-map;`, e.g., `s2mpu_table`, `seclog_mem`, `el3mon_reserve`, `el2_code`, `cp_rmem`, `secure_camera`) from dynamic driver/CMA allocations in stock `/proc/iomem`.
- Merge verified working changes to `main`, update the GitHub issue concisely (what was tried, what is measured, what remains), and keep unverified issues open.

## Kernel base moves

Document the current kernel base version in `README.md` (update it only after the new kernel is measured and promoted). Track each step in its own GitHub issue, and write all repository docs, commit messages, and issue comments in English. Move the base with `tools/rebase-to.sh <target-tag> <old-base>`, which prepares the rebase branch and prints the `git rebase --onto` command without running it. Do not copy a source tree over a new base. Drop a commit only when upstream already provides the behavior, and cite the upstream commit. Keep board-specific changes in `arch/arm64/boot/dts/exynos/exynos990-c2s.dts`. Commit and push before every reboot. The known-good boot image stays the rollback until the new kernel is measured equal or better.
