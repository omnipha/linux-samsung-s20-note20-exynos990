# Agent Guidelines & Standing Workflow

This document records the durable engineering and automation rules for AI agents and human contributors working in this repository.

---

## 1. Issue-Driven Workflow Loop

All work must be strictly issue-driven:
```
Scoped Issue -> Scoped Branch / PR -> Verifiable Tests (Gates & Negative Controls) -> Measured Acceptance on Hardware -> Merge into Main -> Issue Closure -> Documented Result
```

1. **Work Only Against a Scoped GitHub Issue:**
   - Every task must link to an active issue (e.g., `#21`, `#20`).
   - If a new task or defect emerges without an issue, **create the issue first** defining:
     - **Problem:** Clear description of failure mode or requirement.
     - **Measured Facts:** Evidence, registers, logs, physical measurements.
     - **Tasks:** Scoped, testable sub-tasks (one variable per step).
     - **Acceptance Criteria:** Concrete, measurable on-device or host-testable gates.

2. **Branching & Pull Requests:**
   - Work on a scoped feature branch referencing the issue.
   - Respect existing branches and dependencies.
   - Check existing open PRs (e.g., PR `#6`) and diff/dependencies before deciding between updating an existing PR or opening a separate scoped PR.
   - Do not imply existing PRs are merged until they are actually merged.
   - **Do not merge unrelated or unverified diagnostic changes into `main` just to close an issue.**

3. **Verifiable Tests (Gates & Negative Controls):**
   - Every candidate image or change must be gated by `c2s-rescue/scripts/verify.sh`.
   - Add positive verification gates AND sensitive negative controls for each new property, symbol, or configuration.
   - Source-backed values only: do not invent register values or magic constants without hardware or upstream driver evidence.

4. **Measured Acceptance & Merge Authority:**
   - Verified PRs are authorized for merge once measured acceptance criteria are met and confirmed on device.
   - Do NOT invent artificial human approval gates when tests and measurements pass.
   - **Never close an issue based solely on a host build:** an issue remains open until hardware acceptance is verified on the physical device.

---

## 2. Issue Progress & Step Documentation

For every candidate image or significant diagnostic step, post a concise comment in the issue with:
1. **What Changed:** Exact description of the change (one variable at a time).
2. **Commit Hash:** Short commit hash and branch.
3. **Image Path & SHA-256:** Path and exact byte checksum of the deliverable `boot.img`.
4. **Measured vs. Unproven:**
   - *Measured:* Host-side verification gates, negative controls, compile facts.
   - *Unproven:* Hardware behavior, stability, live switch_root, awaiting coordinator device test.

---

## 3. Git & Network Operations

1. **Commit Hygiene:**
   - Every commit message must reference the corresponding issue (e.g., `(diag24, issue #21)`).
   - Push after every commit. Nothing stays unpushed locally.
2. **Remote Verification:**
   - Verify that origin reflects local HEAD using `timeout 30 git ls-remote origin <branch>`.
3. **Network Command Rules:**
   - **Always run git network commands with `timeout 30`**.
   - If running non-interactively or in piped subshells, pass `-c credential.helper=` or redirect stdin (`</dev/null`) to prevent credential helpers from blocking indefinitely on terminal input.

---

## 4. Hardware Access (owner override 2026-12-04)

The earlier host-only boundary is lifted by the owner. The worker flashes, reboots and measures on mb008 itself and does not wait for a coordinator or a human approval gate.

1. **Device access:** USB NCM `192.168.42.1` (host `192.168.42.2`), RNDIS `192.168.62.1`. Debian SSH as `rescue` with `sudo -n`, key `~/.ssh/id_ed25519`, pinned host key `/tmp/mb008_known_hosts.bak-1909`. Rescue initramfs SSH as `root`; its host key is new on every boot. Reach Debian from rescue with `/run/go-rootfs`. Flash only from rescue with `/usr/sbin/c2s-flash-boot` after streaming the image to `/run`, then verify the full readback hash.
2. **Hard limits, not gates:** write only the `boot` partition (`/dev/block/by-name/boot`). Never write `recovery` (must stay `4d5f4b584a30a490a4235ad5d19fb8a4f4662193db88b10c6efce66c49d34982`). Save the old boot image with its SHA-256 before every flash. Never commit WLAN credentials, keys or firmware blobs. Keep every SSH, `dmesg` and `journalctl` command bounded with `timeout`.
3. **Continuity:** one variable per image, `verify.sh` with negative controls before flashing, measured results recorded in the issue, merge to `main` once measured on the device, then continue with the next issue without waiting.
2. **Caution on Runtime Measurements (`/proc/iomem` vs. Firmware Carveouts):**
   - Stock `/proc/iomem` is evidence of memory reservations *at runtime in the stock kernel*, NOT definitive proof that every region is a firmware-locked Stage-2 MPU region or requires `no-map;`.
   - Distinguish carefully between:
     - **Static firmware carveouts:** Defined with fixed `reg` in device tree (e.g., `s2mpu_table`, `seclog_mem`, `el3mon_reserve`, `el2_code`, `cp_rmem`, `secure_camera`). These MUST never be handed to the Linux buddy allocator.
     - **Dynamic driver/CMA allocations:** Allocated at boot by drivers via `alloc-ranges` / CMA (e.g., `ion_crypto`, `ion_npu_fw`, `camera`, `debug_snapshot`).
   - Diagnostic candidate images may temporarily use conservative `no-map;` reservations to isolate faults, but candidate fixes are **not proven until verified under hardware testing**.
