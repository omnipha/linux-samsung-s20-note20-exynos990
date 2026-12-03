# Issue #10: Non-Destructive GPU / GLES2 Acceptance & Failure Capture Procedure (`mb008`)

This procedure verifies `GPU_COHERENCY_ENABLE` (`0x304`, commit `4e870b483d34` / `diag29g`) and Panfrost Mali-G77 (`0x9080`) GLES2 rendering on `mb008` **without** restarting `greetd`, **without** altering the stable Pixman Phosh fallback, and **without** assuming an idle `/dev/dri/renderD128` probe proves accelerated rendering.

## Rules Before & During the Run

1. **Preserve the Pixman fallback:** Do not edit `/etc/greetd/config.toml` or `/etc/environment`, and do not run `systemctl restart greetd`. If hardware GLES2 faults or hangs, Phosh remains on Pixman across boots.
2. **Do not invent or poke magic GPU registers:** Do not use `devmem` on GPU registers during acceptance testing; the kernel driver (`panfrost_gpu_init_quirks()` in `drivers/gpu/drm/panfrost/panfrost_gpu.c`) owns `GPU_COHERENCY_ENABLE`.
3. **Idle is not proof:** `panfrost` probe + `/dev/dri/renderD128` existence only proves probe/idle. Acceptance requires **non-software `GL_RENDERER`**, **two active GLES2 FBO render bursts + `glReadPixels()` verification across a runtime-PM idle gap**, **zero new kernel/GPU faults**, and **intact USB-SSH**.
4. **Gate for issue #10:** Leave issue #10 and PRs open until physical acceptance passes on hardware.

## Coordinator Run Procedure (via USB-SSH on Booted `mb008` Debian)

1. **Pre-flight checks (read-only):**
   ```sh
   uname -a
   ls -la /dev/dri/renderD128 /sys/fs/pstore/
   test ! -e /proc/device-tree/soc@0/gpu@18500000/dma-coherent && echo "OK: dma-coherent absent"
   grep -E 'WLR_RENDERER|LIBGL_ALWAYS_SOFTWARE|GSK_RENDERER' /etc/greetd/config.toml /etc/environment
   ```

2. **Copy helper onto the phone (no reboot, no rootfs reflash):**
   ```sh
   scp c2s-rescue/scripts/c2s-gpu-accept.sh rescue@192.168.42.1:/tmp/c2s-gpu-accept.sh
   ```

3. **Run bounded offscreen GBM + EGL + GLES2 acceptance & capture:**
   ```sh
   ssh rescue@192.168.42.1 'chmod +x /tmp/c2s-gpu-accept.sh && sudo /tmp/c2s-gpu-accept.sh --timeout 15 --pm-wait-ms 150 --out /tmp/gpu-accept-run1'
   ```
   - Runs strictly inside a timeout-bounded child process with `LIBGL_ALWAYS_SOFTWARE`, `WLR_RENDERER`, and `GSK_RENDERER` unset and `PAN_MESA_DEBUG=noafbc` set.
   - Executes two 15-frame GLES2 triangle + FBO draw + `glFinish()` + `glReadPixels()` bursts separated by `150 ms` (spanning Panfrost's `50 ms` runtime-PM autosuspend window).
   - Archives `summary.txt`, `meta.txt`, `render.log`, `gpu_power.txt`, `faults_before.txt`, `faults_after.txt`, `fault_delta.txt`, `usb_ssh.txt`, `dmesg_before.log`, `dmesg_after.log`, and `pstore/`.
   - Note: if `/sys/fs/pstore/` holds crash files from an earlier boot (before `4e870b483d34`), inspect them first, then re-run with `--ignore-prior-pstore` so only the current run's faults fail the gate.

4. **Failure / Crash Capture (if the run fails or the device reboots):**
   - Pull `/tmp/gpu-accept-run1/` back over SSH if USB-SSH stayed alive:
     ```sh
     scp -r rescue@192.168.42.1:/tmp/gpu-accept-run1 ./gpu-accept-run1
     ```
   - If the kernel hung or rebooted into rescue/Debian, collect `/sys/fs/pstore/*` (`console-ramoops*`, `dmesg-ramoops*`) after reboot and attach them to issue #10.

## Acceptance Criteria (All Must Pass)

- `RESULT=PASS` from `c2s-gpu-accept.sh` (exit `0`).
- `GL_RENDERER` identifies Panfrost / Mali (not `llvmpipe`, `softpipe`, `swrast`, or `pixman`).
- `READBACK_BURST1`, `READBACK_BURST2`, and `READBACK_OK=1` recorded.
- `fault_delta.txt` shows `0` delta across all fault classes (`GPU_SHAREABILITY_FAULT`, `AS_ACTIVE bit stuck`, `power transition timeout`, `soft reset timed out`, `sched timeout`, `JOB_CONFIG_FAULT`, `DATA_INVALID_FAULT`, `Unhandled Page fault`, `kernel_oops_panic`).
- `usb_ssh.txt` shows USB gadget netdev up + SSH listening before and after.
- `greetd` / `phoc` PIDs unchanged and Pixman fallback intact in `/etc/greetd/config.toml` and `/etc/environment`.
