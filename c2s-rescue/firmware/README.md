# Optional WLAN Runtime Firmware Inputs (Gitignored)

This directory holds **gitignored** local runtime inputs for `c2s` (`BCM4375` PCIe `14e4:4475`).
Nothing under `c2s/` or any `.bin`, `.clm_blob`, or `.txt` file is ever committed or redistributed in git.

When supplied locally by the coordinator under `c2s-rescue/firmware/c2s/`:

- `brcmfmac4375b1-pcie.bin` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.bin`
- `brcmfmac4375b1-pcie.clm_blob` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.clm_blob`
- `brcmfmac4375b1-pcie.txt` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.txt` (c2s stock board NVRAM)

If any of these files are absent at build time, `c2s-rescue/scripts/build.sh` still succeeds, logs the missing runtime input(s), and `c2s-rescue/scripts/verify.sh` reports their status (including `nvram: missing`) without failing the host build.
Never copy firmware or NVRAM from `z3s` or another device.
