# Note20 kernel rebase: 7.1-rc4 to 7.3.8

Measured 2026-12-11 on the `c2s` (Galaxy Note20 Ultra 5G, SM-N986B, device mb008) tree.

## Bases

| | tag | commit |
|---|---|---|
| Old base | `v7.1-rc4` | `5200f5f493f79f14bbdc349e402a40dfb32f23c8` |
| Target | `v7.3.8` | `5c986616994475d0e5f56f22dfddd2fadcd2c07b` |
| `main` at measurement | | `2c669ff20c235773563d1c7d25c6150b6bcc535c` |

`v7.1-rc4` is an ancestor of `main` and the merge base (`git merge-base` and the GitHub compare API both return it, status `ahead`). `main` is 250 commits and 221 changed files above it. The next official tag, `v7.1-rc5`, is not an ancestor: the histories diverge at `4bf5d3da79c4`.

The target tag was taken from kernel.org (stable 7.3.8). Its commit object was not yet in the local clone at measurement time; the fetch of `v7.3.8` was running when this document was written. Which of the 250 commits upstream already contains is therefore not yet proven commit by commit. The grouping below is by subject and author only.

## Commits by topic

| topic | commits | disposition |
|---|---|---|
| `c2s` board, rescue, initramfs, build and verify tooling | 87 | keep; board-specific, no upstream equivalent |
| `soc: samsung` Shannon CPIF / cpboot | 38 | keep; our modem driver, tracked in issue #42 |
| `pci: exynos` PCIe2 (HSI2) modem link | 15 | keep; issue #42 and #55 |
| `arm64: dts` exynos990 / c2s | 17 | keep; board device tree |
| GPU (`drm/panfrost`, Exynos 990) | 5 | keep; issue #10 |
| `firmware` (exynos-acpm, pmic) | 5 | keep; issues #14, #19, #42 |
| sensors, NFC, haptics, LEDs, camera, Type-C, input | 15 | keep; board wiring, issues #41, #44, #45, #46, #48, #49 |
| netfs, afs, cachefiles, fuse, jfs, statmount, nsfs, media rc | 33 | candidate to drop: stable fixes authored by upstream (22 by David Howells), expected to be in 7.3.8. Drop only after `git cherry` confirms the patch is upstream, and cite that commit |
| merges, docs, reverts, WIP markers | 35 | replay only where they carry a change; empty merges drop |

The drop decision is made per commit during the rebase, never from this table alone.

## Replay

```
tools/rebase-to.sh v7.3.8 v7.1-rc4
```

The script fetches the target tag (commits and trees only), checks it, creates `rebase-7.3.x` from the tag, prints the commit and file counts, and prints the rebase command. It does not run the rebase. The printed command is `git rebase --onto <tag> <old-base>` on a branch started at `main`. Commits stay grouped by topic. A commit is dropped only when upstream already provides the behavior, and the upstream commit is cited in the rebase notes. Board-specific changes stay in the `c2s` device tree (`arch/arm64/boot/dts/exynos/exynos990-c2s.dts`), not in shared drivers.

## Boot and rollback

The device has a single boot slot: `/dev/block/by-name/boot` is `/dev/sda13`. There is no A/B slot and no second kernel entry. A new kernel therefore replaces the running one; it cannot be installed beside it.

Rollback is the known-good image written back to the same partition:

- flash only `/dev/sda13`, with `sudo -n c2s-flash-boot <img> <sha256>`
- after every flash, verify the full readback hash of `/dev/sda13`
- `/dev/sda14` (recovery) must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`

The known-good image and its hash are recorded in the device log before the first 7.3 flash. `main` moves to the 7.3 base only after the parity measurement passes. Until then the old base stays reachable as `rollback/7.1-rc4`.

## Parity

Measured on the device, each marked tested or untested: boot, storage, display, touch, rotation, Wi-Fi, Bluetooth, GPU, USB, camera, sensors, and kernel errors (`dmesg`). Untested is not passed.
