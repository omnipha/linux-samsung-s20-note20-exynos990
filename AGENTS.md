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

## 4. Hardware Boundary & Runtime Measurement Caution

1. **Hardware Ownership:**
   - Development is host-only unless explicitly requested. Image flashing, reboots, and physical cable/hardware operation belong to the device coordinator.
   - Write candidate deliverables and metadata to `/tmp/c2s-worker-ready.txt` (including `IMAGE`, `SHA256`, `VERSION`, `DESCRIPTION`, `TEST_PROCEDURE`).
2. **Caution on Runtime Measurements (`/proc/iomem` vs. Firmware Carveouts):**
   - Stock `/proc/iomem` is evidence of memory reservations *at runtime in the stock kernel*, NOT definitive proof that every region is a firmware-locked Stage-2 MPU region or requires `no-map;`.
   - Distinguish carefully between:
     - **Static firmware carveouts:** Defined with fixed `reg` in device tree (e.g., `s2mpu_table`, `seclog_mem`, `el3mon_reserve`, `el2_code`, `cp_rmem`, `secure_camera`). These MUST never be handed to the Linux buddy allocator.
     - **Dynamic driver/CMA allocations:** Allocated at boot by drivers via `alloc-ranges` / CMA (e.g., `ion_crypto`, `ion_npu_fw`, `camera`, `debug_snapshot`).
   - Diagnostic candidate images may temporarily use conservative `no-map;` reservations to isolate faults, but candidate fixes are **not proven until verified under hardware testing**.
