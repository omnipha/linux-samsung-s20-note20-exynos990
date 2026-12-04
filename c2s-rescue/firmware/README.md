# Optional WLAN Runtime Firmware Inputs (Gitignored)

This directory holds **gitignored** local runtime inputs for `c2s` (`BCM4375` PCIe `14e4:4475`).
Nothing under `c2s/` or any `.bin`, `.clm_blob`, or `.txt` file is ever committed or redistributed in git.

When supplied locally by the coordinator under `c2s-rescue/firmware/c2s/`:

- `brcmfmac4375b1-pcie.bin` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.bin`
- `brcmfmac4375b1-pcie.clm_blob` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.clm_blob`
- `brcmfmac4375b1-pcie.txt` -> staged as `/lib/firmware/brcm/brcmfmac4375b1-pcie.txt` (c2s stock board NVRAM)

If any of these files are absent at build time, `c2s-rescue/scripts/build.sh` still succeeds (unless `C2S_REQUIRE_WLAN_FW=1`), logs the missing runtime input(s), and `c2s-rescue/scripts/verify.sh` reports their status (including `nvram: missing`) without failing a clean CI build when no local inputs are present; when all three files exist under `c2s-rescue/firmware/c2s/` (or `C2S_REQUIRE_WLAN_FW=1`), `verify.sh` enforces exact byte-for-byte / SHA-256 presence in the packaged initramfs and `boot.img` ramdisk.
Never copy firmware or NVRAM from `z3s` or another device.
Never print or commit NVRAM contents, credentials, or firmware bytes.

## Verified Local Stock `c2s` (`mb008`) Input Inventory (`diag29f` / Stage a6)

Source: `mb008` stock `vendor.img` (`samsung/c2sxxx/c2s:11/RP1A.200720.012/N986BXXSDHXH1:user/release-keys`, extracted under `~/phone-second-life-data/mb008/diagnostics/2026-12-02-super-lp/extracted/fw/`):

| Staged Target | Source Filename | Size (B) | SHA-256 | Notes |
|---|---|---:|---|---|
| `brcmfmac4375b1-pcie.bin` | `bcmdhd_sta.bin_b1` | 1297036 | `1676f46ce56b96f58dc70de08beaab4ab3362ee6dd751465a8d6a0023c3c54ad` | B1 STA firmware |
| `brcmfmac4375b1-pcie.clm_blob` | `bcmdhd_clm.blob` | 29004 | `05b0fe5004b4dd78814b4a06fab10bbe59103839de677690feeab2af78676455` | CLM regulatory blob |
| `brcmfmac4375b1-pcie.txt` | `nvram.txt_1rh_es43_b1` | 14200 | `a2a5a405ba809910932334139891561c86a69c2802071d8ea32b2a40ea8399ab` | Murata `1rh_es43` candidate used in `diag29e` firmware init + passive scan |
| `BCM4362A2.hcd` / `BCM4375B1.hcd` | `bcm4375B1_murata.hcd` | 176757 | `4f905434d56b4ac9dd0c58a73f3896f39871e6ee43bb040401c865a36d49d26c` | Bluetooth UART patchram (`BCM4375B1 Canvas 1RH Ant0`, extracted from `vendor.img`, issue #31) |

Untested alternative stock `c2s` NVRAM present in the same extracted `vendor` directory (not staged): `nvram.txt_CS01_semco_b1` (`13435` B, SHA-256 `4bdfb769bd526d8bb0a227f37be2d19b37ac9a5e561341a313b474d7728ba064`), and alternative BT patchrams `bcm4375B1_semco.hcd` (`176757` B, `135f38afecef7f4800a0bde663022f01fcd2764fc8fca191d6a7815eea6b0d49`) / `bcm4375B1_semco_sem.hcd` (`176770` B, `a52a6fc7a77c45ac313d1c22000c609e10b0e6a2c164897191cafa0f245ba396`). Device-specific module/CID and RF calibration remain **UNPROVEN**; firmware init and scan do not prove NVRAM/RF correctness.
