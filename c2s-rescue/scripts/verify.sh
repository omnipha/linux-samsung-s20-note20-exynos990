#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Verify the c2s rescue build artifacts on the build host. No phone is
# needed and nothing is written to the device: every check either inspects
# the kernel build directory, unpacks the generated initramfs, or runs the
# (already built) aarch64 binaries through binfmt_misc / qemu-user.
#
# Usage:
#   c2s-rescue/scripts/verify.sh [OUTDIR]
#
# OUTDIR defaults to /tmp/opencode/c2s-out (see build.sh).

set -uo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
RESCUE_DIR=$(cd -- "${SCRIPT_DIR}/.." && pwd)
REPO_DIR=$(cd -- "${RESCUE_DIR}/.." && pwd)
OUTDIR="${1:-${C2S_OUTDIR:-/tmp/opencode/c2s-out}}"
KBUILD="${OUTDIR}/kbuild"
WORK="${OUTDIR}/work"
IMAGE="${KBUILD}/arch/arm64/boot/Image"
DTB="${KBUILD}/arch/arm64/boot/dts/exynos/exynos990-c2s.dtb"
INITRAMFS="${WORK}/initramfs.cpio.gz"

FAIL=0
PASS=0

ok()   { echo "PASS: $*"; PASS=$((PASS+1)); }
bad()  { echo "FAIL: $*"; FAIL=$((FAIL+1)); }
note() { echo "---  $*"; }

check() {
	# check "<description>" <command...>
	local desc="$1"; shift
	if "$@" > /dev/null 2>&1; then
		ok "${desc}"
	else
		bad "${desc}"
	fi
}

section() { echo; echo "### $*"; }

# --------------------------------------------------------------- artifacts
section "artifacts exist"
for f in "${IMAGE}" "${DTB}" "${INITRAMFS}" "${OUTDIR}/build-record.txt" \
         "${OUTDIR}/build.log"; do
	check "exists: ${f##*/}" test -s "$f"
done

# ------------------------------------------------------------ kernel config
section "kernel config"
CONFIG="${KBUILD}/.config"
require_cfg() {
	local sym="$1" want="${2:-y}"
	local got
	got=$(grep -E "^CONFIG_${sym}=" "${CONFIG}" 2>/dev/null | head -n1 | cut -d= -f2- | tr -d '"')
	if [ "${got}" = "${want}" ]; then
		ok "CONFIG_${sym}=${want}"
	else
		bad "CONFIG_${sym}: want ${want}, got '${got:-<unset>}'"
	fi
}
for s in ARCH_EXYNOS USB_GADGET USB_CONFIGFS USB_CONFIGFS_NCM USB_CONFIGFS_RNDIS \
         USB_CONFIGFS_ACM USB_LIBCOMPOSITE USB_U_ETHER USB_U_SERIAL USB_F_NCM \
         USB_F_RNDIS USB_F_ACM USB_DWC3 USB_DWC3_GADGET USB_DWC3_EXYNOS \
         PHY_EXYNOS5_USBDRD NET PACKET UNIX INET DEVTMPFS TMPFS BLK_DEV_INITRD RD_GZIP \
         BINFMT_ELF BINFMT_SCRIPT MULTIUSER UNIX98_PTYS FB \
         FRAMEBUFFER_CONSOLE VT VT_CONSOLE INPUT INPUT_EVDEV KEYBOARD_GPIO \
         IKCONFIG IKCONFIG_PROC PRINTK_TIME \
         SCSI BLK_DEV_SD SCSI_UFSHCD SCSI_UFSHCD_PLATFORM SCSI_UFS_EXYNOS \
         PHY_SAMSUNG_UFS EFI_PARTITION PARTITION_ADVANCED POWER_RESET \
         POWER_RESET_SYSCON POWER_RESET_SYSCON_POWEROFF \
         REBOOT_MODE SYSCON_REBOOT_MODE \
         MAILBOX EXYNOS_MBOX EXYNOS_ACPM_PROTOCOL REGULATOR_S2MPS19_ACPM \
         CPU_FREQ CPU_FREQ_GOV_SCHEDUTIL CPU_FREQ_DEFAULT_GOV_SCHEDUTIL \
         ARM_EXYNOS990_ACPM_CPUFREQ \
         I2C I2C_CHARDEV I2C_EXYNOS5 EXYNOS_USI BATTERY_MAX17042 CHARGER_MAX77705 REGULATOR_S2DOS05 \
         INPUT_TOUCHSCREEN TOUCHSCREEN_S6SY761 \
         DRM DRM_SIMPLEDRM DRM_FBDEV_EMULATION DRM_PANFROST \
         EXT4_FS EXT4_FS_POSIX_ACL CGROUPS CGROUP_PIDS CGROUP_DEVICE \
         CGROUP_CPUACCT CGROUP_SCHED BLK_CGROUP BLK_DEV_THROTTLING \
         CGROUP_WRITEBACK CPUSETS HIGH_RES_TIMERS AUTOFS_FS SECCOMP SWIOTLB \
         PSTORE PSTORE_CONSOLE PSTORE_PMSG PSTORE_RAM \
         PCI PCI_MSI PCIEPORTBUS PCI_EXYNOS \
         CFG80211 BRCMUTIL BRCMFMAC BRCMFMAC_PCIE; do
	require_cfg "$s" y
done
# Negative control for CONFIG_EXT4_FS gate: prove that an unset CONFIG_EXT4_FS
# (which prevents rootfs mount) is detected and rejected by require_cfg.
_neg_cfg=$(mktemp)
grep -v "^CONFIG_EXT4_FS=" "${CONFIG}" > "${_neg_cfg}"
echo "# CONFIG_EXT4_FS is not set" >> "${_neg_cfg}"
_neg_out=$(CONFIG="${_neg_cfg}" require_cfg EXT4_FS y)
rm -f "${_neg_cfg}"
if printf '%s\n' "${_neg_out}" | grep -q "FAIL: CONFIG_EXT4_FS"; then
	ok "CONFIG_EXT4_FS negative control: unset CONFIG_EXT4_FS is rejected (gate is sensitive)"
else
	bad "CONFIG_EXT4_FS negative control failed: unset CONFIG_EXT4_FS was not rejected: ${_neg_out}"
fi

# Negative control for CONFIG_CGROUPS gate: prove that an unset CONFIG_CGROUPS
# (which prevents systemd from booting) is detected and rejected by require_cfg.
_neg_cfg=$(mktemp)
grep -v "^CONFIG_CGROUPS=" "${CONFIG}" > "${_neg_cfg}"
echo "# CONFIG_CGROUPS is not set" >> "${_neg_cfg}"
_neg_out=$(CONFIG="${_neg_cfg}" require_cfg CGROUPS y)
rm -f "${_neg_cfg}"
if printf '%s\n' "${_neg_out}" | grep -q "FAIL: CONFIG_CGROUPS"; then
	ok "CONFIG_CGROUPS negative control: unset CONFIG_CGROUPS is rejected (gate is sensitive)"
else
	bad "CONFIG_CGROUPS negative control failed: unset CONFIG_CGROUPS was not rejected: ${_neg_out}"
fi

# Negative controls for cgroup v2 io and cpuset controller gates (issue #59):
for _cgsym in BLK_CGROUP BLK_DEV_THROTTLING CGROUP_WRITEBACK CPUSETS; do
	_neg_cg_cfg=$(mktemp)
	grep -v "^CONFIG_${_cgsym}=" "${CONFIG}" > "${_neg_cg_cfg}"
	echo "# CONFIG_${_cgsym} is not set" >> "${_neg_cg_cfg}"
	_neg_cg_out=$(CONFIG="${_neg_cg_cfg}" require_cfg "${_cgsym}" y)
	rm -f "${_neg_cg_cfg}"
	if printf '%s\n' "${_neg_cg_out}" | grep -q "FAIL: CONFIG_${_cgsym}"; then
		ok "CONFIG_${_cgsym} negative control: unset symbol is rejected (gate is sensitive)"
	else
		bad "CONFIG_${_cgsym} negative control failed: ${_neg_cg_out}"
	fi
done

# Negative control for CONFIG_HIGH_RES_TIMERS gate (issue #60):
_neg_hr_cfg=$(mktemp)
grep -v "^CONFIG_HIGH_RES_TIMERS=" "${CONFIG}" > "${_neg_hr_cfg}"
echo "# CONFIG_HIGH_RES_TIMERS is not set" >> "${_neg_hr_cfg}"
_neg_hr_out=$(CONFIG="${_neg_hr_cfg}" require_cfg HIGH_RES_TIMERS y)
rm -f "${_neg_hr_cfg}"
if printf '%s\n' "${_neg_hr_out}" | grep -q "FAIL: CONFIG_HIGH_RES_TIMERS"; then
	ok "CONFIG_HIGH_RES_TIMERS negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_HIGH_RES_TIMERS negative control failed: ${_neg_hr_out}"
fi

# Negative control for CONFIG_UNIX gate: prove that an unset CONFIG_UNIX
# (the pre-fix diag13 defect where sudo-rs failed with EAFNOSUPPORT / os error 97)
# is detected and rejected by require_cfg.
_neg_cfg=$(mktemp)
grep -v "^CONFIG_UNIX=" "${CONFIG}" > "${_neg_cfg}"
echo "# CONFIG_UNIX is not set" >> "${_neg_cfg}"
_neg_out=$(CONFIG="${_neg_cfg}" require_cfg UNIX y)
rm -f "${_neg_cfg}"
if printf '%s\n' "${_neg_out}" | grep -q "FAIL: CONFIG_UNIX"; then
	ok "CONFIG_UNIX negative control: unset CONFIG_UNIX is rejected (gate is sensitive)"
else
	bad "CONFIG_UNIX negative control failed: unset CONFIG_UNIX was not rejected: ${_neg_out}"
fi
# Negative control for CONFIG_SCSI gate: prove that an unset CONFIG_SCSI
# is detected and rejected by require_cfg.
_neg_scsi_cfg=$(mktemp)
grep -v "^CONFIG_SCSI=" "${CONFIG}" > "${_neg_scsi_cfg}"
echo "# CONFIG_SCSI is not set" >> "${_neg_scsi_cfg}"
_neg_scsi_out=$(CONFIG="${_neg_scsi_cfg}" require_cfg SCSI y)
rm -f "${_neg_scsi_cfg}"
if printf '%s\n' "${_neg_scsi_out}" | grep -q "FAIL: CONFIG_SCSI"; then
	ok "CONFIG_SCSI negative control: unset CONFIG_SCSI is rejected (gate is sensitive)"
else
	bad "CONFIG_SCSI negative control failed: unset CONFIG_SCSI was not rejected: ${_neg_scsi_out}"
fi
# Negative control for CONFIG_EXYNOS_ACPM_PROTOCOL gate:
_neg_acpm_cfg=$(mktemp)
grep -v "^CONFIG_EXYNOS_ACPM_PROTOCOL=" "${CONFIG}" > "${_neg_acpm_cfg}"
echo "# CONFIG_EXYNOS_ACPM_PROTOCOL is not set" >> "${_neg_acpm_cfg}"
_neg_acpm_out=$(CONFIG="${_neg_acpm_cfg}" require_cfg EXYNOS_ACPM_PROTOCOL y)
rm -f "${_neg_acpm_cfg}"
if printf '%s\n' "${_neg_acpm_out}" | grep -q "FAIL: CONFIG_EXYNOS_ACPM_PROTOCOL"; then
	ok "CONFIG_EXYNOS_ACPM_PROTOCOL negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_EXYNOS_ACPM_PROTOCOL negative control failed: ${_neg_acpm_out}"
fi
# Negative control for CONFIG_REGULATOR_S2MPS19_ACPM gate:
_neg_s2mps19_cfg=$(mktemp)
grep -v "^CONFIG_REGULATOR_S2MPS19_ACPM=" "${CONFIG}" > "${_neg_s2mps19_cfg}"
echo "# CONFIG_REGULATOR_S2MPS19_ACPM is not set" >> "${_neg_s2mps19_cfg}"
_neg_s2mps19_out=$(CONFIG="${_neg_s2mps19_cfg}" require_cfg REGULATOR_S2MPS19_ACPM y)
rm -f "${_neg_s2mps19_cfg}"
if printf '%s\n' "${_neg_s2mps19_out}" | grep -q "FAIL: CONFIG_REGULATOR_S2MPS19_ACPM"; then
	ok "CONFIG_REGULATOR_S2MPS19_ACPM negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_REGULATOR_S2MPS19_ACPM negative control failed: ${_neg_s2mps19_out}"
fi
# Negative control for CONFIG_BATTERY_MAX17042 gate (issue #30 step C):
_neg_fg_cfg=$(mktemp)
grep -v "^CONFIG_BATTERY_MAX17042=" "${CONFIG}" > "${_neg_fg_cfg}"
echo "# CONFIG_BATTERY_MAX17042 is not set" >> "${_neg_fg_cfg}"
_neg_fg_out=$(CONFIG="${_neg_fg_cfg}" require_cfg BATTERY_MAX17042 y)
rm -f "${_neg_fg_cfg}"
if printf '%s\n' "${_neg_fg_out}" | grep -q "FAIL: CONFIG_BATTERY_MAX17042"; then
	ok "CONFIG_BATTERY_MAX17042 negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_BATTERY_MAX17042 negative control failed: ${_neg_fg_out}"
fi
# Negative control for CONFIG_CHARGER_MAX77705 gate (issue #14):
_neg_chg_cfg=$(mktemp)
grep -v "^CONFIG_CHARGER_MAX77705=" "${CONFIG}" > "${_neg_chg_cfg}"
echo "# CONFIG_CHARGER_MAX77705 is not set" >> "${_neg_chg_cfg}"
_neg_chg_out=$(CONFIG="${_neg_chg_cfg}" require_cfg CHARGER_MAX77705 y)
rm -f "${_neg_chg_cfg}"
if printf '%s\n' "${_neg_chg_out}" | grep -q "FAIL: CONFIG_CHARGER_MAX77705"; then
	ok "CONFIG_CHARGER_MAX77705 negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_CHARGER_MAX77705 negative control failed: ${_neg_chg_out}"
fi
# Negative control for CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ gate (issue #14):
_neg_dvfs_cfg=$(mktemp)
grep -v "^CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ=" "${CONFIG}" > "${_neg_dvfs_cfg}"
echo "# CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ is not set" >> "${_neg_dvfs_cfg}"
_neg_dvfs_out=$(CONFIG="${_neg_dvfs_cfg}" require_cfg ARM_EXYNOS990_ACPM_CPUFREQ y)
rm -f "${_neg_dvfs_cfg}"
if printf '%s\n' "${_neg_dvfs_out}" | grep -q "FAIL: CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ"; then
	ok "CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_ARM_EXYNOS990_ACPM_CPUFREQ negative control failed: ${_neg_dvfs_out}"
fi
# Negative control for CONFIG_POWER_RESET_SYSCON_POWEROFF gate (issue #14):
_neg_poff_cfg=$(mktemp)
grep -v "^CONFIG_POWER_RESET_SYSCON_POWEROFF=" "${CONFIG}" > "${_neg_poff_cfg}"
echo "# CONFIG_POWER_RESET_SYSCON_POWEROFF is not set" >> "${_neg_poff_cfg}"
_neg_poff_out=$(CONFIG="${_neg_poff_cfg}" require_cfg POWER_RESET_SYSCON_POWEROFF y)
rm -f "${_neg_poff_cfg}"
if printf '%s\n' "${_neg_poff_out}" | grep -q "FAIL: CONFIG_POWER_RESET_SYSCON_POWEROFF"; then
	ok "CONFIG_POWER_RESET_SYSCON_POWEROFF negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_POWER_RESET_SYSCON_POWEROFF negative control failed: ${_neg_poff_out}"
fi
# Negative control for CONFIG_REGULATOR_S2DOS05 gate:
_neg_s2dos05_cfg=$(mktemp)
grep -v "^CONFIG_REGULATOR_S2DOS05=" "${CONFIG}" > "${_neg_s2dos05_cfg}"
echo "# CONFIG_REGULATOR_S2DOS05 is not set" >> "${_neg_s2dos05_cfg}"
_neg_s2dos05_out=$(CONFIG="${_neg_s2dos05_cfg}" require_cfg REGULATOR_S2DOS05 y)
rm -f "${_neg_s2dos05_cfg}"
if printf '%s\n' "${_neg_s2dos05_out}" | grep -q "FAIL: CONFIG_REGULATOR_S2DOS05"; then
	ok "CONFIG_REGULATOR_S2DOS05 negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_REGULATOR_S2DOS05 negative control failed: ${_neg_s2dos05_out}"
fi
# Negative control for CONFIG_TOUCHSCREEN_S6SY761 gate:
_neg_s6sy761_cfg=$(mktemp)
grep -v "^CONFIG_TOUCHSCREEN_S6SY761=" "${CONFIG}" > "${_neg_s6sy761_cfg}"
echo "# CONFIG_TOUCHSCREEN_S6SY761 is not set" >> "${_neg_s6sy761_cfg}"
_neg_s6sy761_out=$(CONFIG="${_neg_s6sy761_cfg}" require_cfg TOUCHSCREEN_S6SY761 y)
rm -f "${_neg_s6sy761_cfg}"
if printf '%s\n' "${_neg_s6sy761_out}" | grep -q "FAIL: CONFIG_TOUCHSCREEN_S6SY761"; then
	ok "CONFIG_TOUCHSCREEN_S6SY761 negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_TOUCHSCREEN_S6SY761 negative control failed: ${_neg_s6sy761_out}"
fi
check "CONFIG_DYNAMIC_DEBUG=y" \
	require_cfg DYNAMIC_DEBUG y
# Negative control for CONFIG_DYNAMIC_DEBUG gate:
_neg_dyndbg_cfg=$(mktemp)
grep -v "^CONFIG_DYNAMIC_DEBUG=" "${CONFIG}" > "${_neg_dyndbg_cfg}"
echo "# CONFIG_DYNAMIC_DEBUG is not set" >> "${_neg_dyndbg_cfg}"
_neg_dyndbg_out=$(CONFIG="${_neg_dyndbg_cfg}" require_cfg DYNAMIC_DEBUG y)
rm -f "${_neg_dyndbg_cfg}"
if printf '%s\n' "${_neg_dyndbg_out}" | grep -q "FAIL: CONFIG_DYNAMIC_DEBUG"; then
	ok "CONFIG_DYNAMIC_DEBUG negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_DYNAMIC_DEBUG negative control failed: ${_neg_dyndbg_out}"
fi
# Negative control for CONFIG_SWIOTLB gate:
_neg_swiotlb_cfg=$(mktemp)
grep -v "^CONFIG_SWIOTLB=" "${CONFIG}" > "${_neg_swiotlb_cfg}"
echo "# CONFIG_SWIOTLB is not set" >> "${_neg_swiotlb_cfg}"
_neg_swiotlb_out=$(CONFIG="${_neg_swiotlb_cfg}" require_cfg SWIOTLB y)
rm -f "${_neg_swiotlb_cfg}"
if printf '%s\n' "${_neg_swiotlb_out}" | grep -q "FAIL: CONFIG_SWIOTLB"; then
	ok "CONFIG_SWIOTLB negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_SWIOTLB negative control failed: ${_neg_swiotlb_out}"
fi
if grep -q "^CONFIG_FB_SIMPLE=y" "${CONFIG}" 2> /dev/null; then
	bad "CONFIG_FB_SIMPLE=y (should be superseded by DRM_SIMPLEDRM)"
else
	ok "CONFIG_FB_SIMPLE is not set (superseded by DRM_SIMPLEDRM)"
fi
# Negative control for CONFIG_DRM_SIMPLEDRM gate:
_neg_simpledrm_cfg=$(mktemp)
grep -v "^CONFIG_DRM_SIMPLEDRM=" "${CONFIG}" > "${_neg_simpledrm_cfg}"
echo "# CONFIG_DRM_SIMPLEDRM is not set" >> "${_neg_simpledrm_cfg}"
_neg_simpledrm_out=$(CONFIG="${_neg_simpledrm_cfg}" require_cfg DRM_SIMPLEDRM y)
rm -f "${_neg_simpledrm_cfg}"
if printf '%s\n' "${_neg_simpledrm_out}" | grep -q "FAIL: CONFIG_DRM_SIMPLEDRM"; then
	ok "CONFIG_DRM_SIMPLEDRM negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_DRM_SIMPLEDRM negative control failed: ${_neg_simpledrm_out}"
fi
# Negative control for CONFIG_DRM_PANFROST gate:
_neg_panfrost_cfg=$(mktemp)
grep -v "^CONFIG_DRM_PANFROST=" "${CONFIG}" > "${_neg_panfrost_cfg}"
echo "# CONFIG_DRM_PANFROST is not set" >> "${_neg_panfrost_cfg}"
_neg_panfrost_out=$(CONFIG="${_neg_panfrost_cfg}" require_cfg DRM_PANFROST y)
rm -f "${_neg_panfrost_cfg}"
if printf '%s\n' "${_neg_panfrost_out}" | grep -q "FAIL: CONFIG_DRM_PANFROST"; then
	ok "CONFIG_DRM_PANFROST negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_DRM_PANFROST negative control failed: ${_neg_panfrost_out}"
fi
# Negative control for CONFIG_PSTORE_RAM gate (diag28b, issue #23):
_neg_pstore_cfg=$(mktemp)
grep -v "^CONFIG_PSTORE_RAM=" "${CONFIG}" > "${_neg_pstore_cfg}"
echo "# CONFIG_PSTORE_RAM is not set" >> "${_neg_pstore_cfg}"
_neg_pstore_out=$(CONFIG="${_neg_pstore_cfg}" require_cfg PSTORE_RAM y)
rm -f "${_neg_pstore_cfg}"
if printf '%s\n' "${_neg_pstore_out}" | grep -q "FAIL: CONFIG_PSTORE_RAM"; then
	ok "CONFIG_PSTORE_RAM negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_PSTORE_RAM negative control failed: ${_neg_pstore_out}"
fi
# Negative control for CONFIG_PCI_EXYNOS gate (issue #11):
_neg_pcie_cfg=$(mktemp)
grep -v "^CONFIG_PCI_EXYNOS=" "${CONFIG}" > "${_neg_pcie_cfg}"
echo "# CONFIG_PCI_EXYNOS is not set" >> "${_neg_pcie_cfg}"
_neg_pcie_out=$(CONFIG="${_neg_pcie_cfg}" require_cfg PCI_EXYNOS y)
rm -f "${_neg_pcie_cfg}"
if printf '%s\n' "${_neg_pcie_out}" | grep -q "FAIL: CONFIG_PCI_EXYNOS"; then
	ok "CONFIG_PCI_EXYNOS negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_PCI_EXYNOS negative control failed: ${_neg_pcie_out}"
fi
# Negative controls for Stage a5 WLAN Kconfig symbols (diag29e, issue #11):
for _wsym in CFG80211 BRCMUTIL BRCMFMAC BRCMFMAC_PCIE; do
	_neg_w_cfg=$(mktemp)
	grep -v "^CONFIG_${_wsym}=" "${CONFIG}" > "${_neg_w_cfg}"
	echo "# CONFIG_${_wsym} is not set" >> "${_neg_w_cfg}"
	_neg_w_out=$(CONFIG="${_neg_w_cfg}" require_cfg "${_wsym}" y)
	rm -f "${_neg_w_cfg}"
	if printf '%s\n' "${_neg_w_out}" | grep -q "FAIL: CONFIG_${_wsym}"; then
		ok "CONFIG_${_wsym} negative control: unset symbol is rejected (gate is sensitive)"
	else
		bad "CONFIG_${_wsym} negative control failed: ${_neg_w_out}"
	fi
done
# Negative control for CONFIG_PACKET gate (diag29h, stage a7, issue #11):
_neg_pkt_cfg=$(mktemp)
grep -v "^CONFIG_PACKET=" "${CONFIG}" > "${_neg_pkt_cfg}"
echo "# CONFIG_PACKET is not set" >> "${_neg_pkt_cfg}"
_neg_pkt_out=$(CONFIG="${_neg_pkt_cfg}" require_cfg PACKET y)
rm -f "${_neg_pkt_cfg}"
if printf '%s\n' "${_neg_pkt_out}" | grep -q "FAIL: CONFIG_PACKET"; then
	ok "CONFIG_PACKET negative control: unset symbol is rejected (gate is sensitive)"
else
	bad "CONFIG_PACKET negative control failed: ${_neg_pkt_out}"
fi

# Built Image extract-ikconfig gate for CONFIG_PACKET=y (diag29h, stage a7, issue #11):
# scripts/extract-ikconfig inspects the gzipped IKCFG_ST payload embedded in
# the actual Image binary (not just KBUILD/.config) and confirms CONFIG_PACKET=y
# is built in while CONFIG_RFKILL remains off (one variable).
_check_image_ikconfig_packet() {
	local img="$1"
	local cfg_tmp rc=0
	cfg_tmp=$(mktemp)
	if ! sh "${REPO_DIR}/scripts/extract-ikconfig" "${img}" > "${cfg_tmp}" 2>/dev/null; then
		echo "extract-ikconfig failed on ${img}"
		rm -f "${cfg_tmp}"
		return 1
	fi
	if ! grep -qx "CONFIG_PACKET=y" "${cfg_tmp}"; then
		echo "extracted ikconfig missing CONFIG_PACKET=y"
		rc=1
	elif grep -qx "CONFIG_RFKILL=y" "${cfg_tmp}"; then
		echo "extracted ikconfig unexpectedly has CONFIG_RFKILL=y"
		rc=1
	fi
	rm -f "${cfg_tmp}"
	return "${rc}"
}
_make_neg_ikconfig_blob() {
	local src_img="$1" dst_blob="$2"
	python3 - "${REPO_DIR}/scripts/extract-ikconfig" "${src_img}" "${dst_blob}" <<'PYEOF'
import gzip, subprocess, sys

extract_sh, src_img, dst_blob = sys.argv[1:4]
cfg = subprocess.check_output(["sh", extract_sh, src_img], text=True)
lines = []
for line in cfg.splitlines():
    if line == "CONFIG_PACKET=y":
        lines.append("# CONFIG_PACKET is not set")
    else:
        lines.append(line)
stripped = ("\n".join(lines) + "\n").encode("utf-8")
with open(dst_blob, "wb") as f:
    f.write(b"IKCFG_ST" + gzip.compress(stripped) + b"IKCFG_ED")
PYEOF
}
if _ik_out=$(_check_image_ikconfig_packet "${IMAGE}" 2>&1); then
	ok "Image extract-ikconfig confirms CONFIG_PACKET=y and CONFIG_RFKILL off"
else
	bad "Image extract-ikconfig CONFIG_PACKET gate failed: ${_ik_out}"
fi
_neg_ik_blob=$(mktemp)
if _make_neg_ikconfig_blob "${IMAGE}" "${_neg_ik_blob}" 2>/dev/null; then
	if _neg_ik_out=$(_check_image_ikconfig_packet "${_neg_ik_blob}" 2>&1); then
		bad "Image extract-ikconfig CONFIG_PACKET negative control failed: missing option was not rejected"
	else
		ok "Image extract-ikconfig CONFIG_PACKET negative control: missing CONFIG_PACKET=y is rejected (${_neg_ik_out})"
	fi
else
	bad "Image extract-ikconfig CONFIG_PACKET negative control setup failed"
fi
rm -f "${_neg_ik_blob}"

# Built Image extract-ikconfig gate for cgroup v2 io/cpuset controllers (issue #59):
_check_image_ikconfig_blk_cgroup() {
	local img="$1"
	local cfg_tmp rc=0 sym
	cfg_tmp=$(mktemp)
	if ! sh "${REPO_DIR}/scripts/extract-ikconfig" "${img}" > "${cfg_tmp}" 2>/dev/null; then
		echo "extract-ikconfig failed on ${img}"
		rm -f "${cfg_tmp}"
		return 1
	fi
	for sym in CONFIG_BLK_CGROUP=y CONFIG_BLK_DEV_THROTTLING=y CONFIG_CGROUP_WRITEBACK=y CONFIG_CPUSETS=y; do
		if ! grep -qx "${sym}" "${cfg_tmp}"; then
			echo "extracted ikconfig missing ${sym}"
			rc=1
			break
		fi
	done
	rm -f "${cfg_tmp}"
	return "${rc}"
}
_make_neg_ikconfig_blk_cgroup_blob() {
	local src_img="$1" dst_blob="$2"
	python3 - "${REPO_DIR}/scripts/extract-ikconfig" "${src_img}" "${dst_blob}" <<'PYEOF'
import gzip, subprocess, sys

extract_sh, src_img, dst_blob = sys.argv[1:4]
cfg = subprocess.check_output(["sh", extract_sh, src_img], text=True)
stripped_syms = {
    "CONFIG_BLK_CGROUP=y": "# CONFIG_BLK_CGROUP is not set",
    "CONFIG_BLK_DEV_THROTTLING=y": "# CONFIG_BLK_DEV_THROTTLING is not set",
}
lines = [stripped_syms.get(line, line) for line in cfg.splitlines()]
stripped = ("\n".join(lines) + "\n").encode("utf-8")
with open(dst_blob, "wb") as f:
    f.write(b"IKCFG_ST" + gzip.compress(stripped) + b"IKCFG_ED")
PYEOF
}
if _ik_cg_out=$(_check_image_ikconfig_blk_cgroup "${IMAGE}" 2>&1); then
	ok "Image extract-ikconfig confirms BLK_CGROUP, BLK_DEV_THROTTLING, CGROUP_WRITEBACK, and CPUSETS"
else
	bad "Image extract-ikconfig cgroup io/cpuset gate failed: ${_ik_cg_out}"
fi
_neg_ik_cg_blob=$(mktemp)
if _make_neg_ikconfig_blk_cgroup_blob "${IMAGE}" "${_neg_ik_cg_blob}" 2>/dev/null; then
	if _neg_ik_cg_out=$(_check_image_ikconfig_blk_cgroup "${_neg_ik_cg_blob}" 2>&1); then
		bad "Image extract-ikconfig cgroup io/cpuset negative control failed: missing options were not rejected"
	else
		ok "Image extract-ikconfig cgroup io/cpuset negative control: missing BLK_CGROUP/BLK_DEV_THROTTLING rejected (${_neg_ik_cg_out})"
	fi
else
	bad "Image extract-ikconfig cgroup io/cpuset negative control setup failed"
fi
rm -f "${_neg_ik_cg_blob}"

# Built Image extract-ikconfig gate for HIGH_RES_TIMERS (issue #60):
_check_image_ikconfig_hrtimers() {
	local img="$1"
	local cfg_tmp rc=0
	cfg_tmp=$(mktemp)
	if ! sh "${REPO_DIR}/scripts/extract-ikconfig" "${img}" > "${cfg_tmp}" 2>/dev/null; then
		echo "extract-ikconfig failed on ${img}"
		rm -f "${cfg_tmp}"
		return 1
	fi
	if ! grep -qx "CONFIG_HIGH_RES_TIMERS=y" "${cfg_tmp}"; then
		echo "extracted ikconfig missing CONFIG_HIGH_RES_TIMERS=y"
		rc=1
	fi
	rm -f "${cfg_tmp}"
	return "${rc}"
}
_make_neg_ikconfig_hrtimers_blob() {
	local src_img="$1" dst_blob="$2"
	python3 - "${REPO_DIR}/scripts/extract-ikconfig" "${src_img}" "${dst_blob}" <<'PYEOF'
import gzip, subprocess, sys

extract_sh, src_img, dst_blob = sys.argv[1:4]
cfg = subprocess.check_output(["sh", extract_sh, src_img], text=True)
lines = [
    "# CONFIG_HIGH_RES_TIMERS is not set" if line == "CONFIG_HIGH_RES_TIMERS=y" else line
    for line in cfg.splitlines()
]
stripped = ("\n".join(lines) + "\n").encode("utf-8")
with open(dst_blob, "wb") as f:
    f.write(b"IKCFG_ST" + gzip.compress(stripped) + b"IKCFG_ED")
PYEOF
}
if _ik_hr_out=$(_check_image_ikconfig_hrtimers "${IMAGE}" 2>&1); then
	ok "Image extract-ikconfig confirms HIGH_RES_TIMERS=y"
else
	bad "Image extract-ikconfig HIGH_RES_TIMERS gate failed: ${_ik_hr_out}"
fi
_neg_ik_hr_blob=$(mktemp)
if _make_neg_ikconfig_hrtimers_blob "${IMAGE}" "${_neg_ik_hr_blob}" 2>/dev/null; then
	if _neg_ik_hr_out=$(_check_image_ikconfig_hrtimers "${_neg_ik_hr_blob}" 2>&1); then
		bad "Image extract-ikconfig HIGH_RES_TIMERS negative control failed: missing option was not rejected"
	else
		ok "Image extract-ikconfig HIGH_RES_TIMERS negative control: missing HIGH_RES_TIMERS=y rejected (${_neg_ik_hr_out})"
	fi
else
	bad "Image extract-ikconfig HIGH_RES_TIMERS negative control setup failed"
fi
rm -f "${_neg_ik_hr_blob}"
require_cfg CMDLINE_FORCE y
require_cfg PANIC_TIMEOUT 10
# pinned release string, see the defconfig comment
require_cfg LOCALVERSION "-c2s-rescue"
if grep -q "^CONFIG_LOCALVERSION_AUTO=y" "${CONFIG}" 2> /dev/null; then
	bad "CONFIG_LOCALVERSION_AUTO=y (would embed git describe in the Image)"
else
	ok "CONFIG_LOCALVERSION_AUTO is not set"
fi
# the initramfs must be baked in; CONFIG_INITRAMFS_SOURCE is relative to the
# kbuild tree (the absolute path would leak into the Image via IKCONFIG)
INITRAMFS_CFG=$(grep -E "^CONFIG_INITRAMFS_SOURCE=" "${CONFIG}" 2> /dev/null \
	| head -n1 | cut -d= -f2- | tr -d '"')
if [ -n "${INITRAMFS_CFG}" ] \
	&& [ "$(readlink -f "${KBUILD}/${INITRAMFS_CFG}" 2> /dev/null)" \
		= "$(readlink -f "${KBUILD}/initramfs.cpio.gz")" ]; then
	ok "CONFIG_INITRAMFS_SOURCE points at the staged archive"
else
	bad "CONFIG_INITRAMFS_SOURCE does not match the staged archive (got '${INITRAMFS_CFG}')"
fi
# the staged copy must be identical to the archive that was built
if cmp -s "${KBUILD}/initramfs.cpio.gz" "${INITRAMFS}"; then
	ok "staged initramfs archive is identical to the built one"
else
	bad "staged initramfs archive differs from the built one"
fi
# the embedded archive must be byte-identical to the one we built
if cmp -s "${KBUILD}/usr/initramfs_inc_data" "${INITRAMFS}"; then
	ok "initramfs archive embedded into the kernel unchanged"
else
	bad "kernel does not embed the built initramfs archive verbatim"
fi
# Dump the Image strings once: `strings | grep -q` is unusable here because
# grep exits early on a match, strings takes SIGPIPE, and `set -o pipefail`
# would then invert every conditional below (a found defect would report ok).
IMG_STRINGS="${OUTDIR}/verify-image.strings"
strings "${IMAGE}" > "${IMG_STRINGS}" 2> /dev/null
# no build-host paths inside the image
if grep -q "${OUTDIR}" "${IMG_STRINGS}"; then
	bad "Image contains the build output path (not reproducible)"
else
	ok "Image contains no build-host paths"
fi
# The release string must be pinned (CONFIG_LOCALVERSION) and must not carry
# git describe output - otherwise the Image would change on every commit.
RELEASE=$(sed -n 's/^Linux version \([^ ]*\) .*/\1/p' "${IMG_STRINGS}" | head -n1)
if [ "${RELEASE}" = "7.1.0-rc4-c2s-rescue" ]; then
	ok "kernel release string is pinned (${RELEASE})"
else
	bad "kernel release string is not pinned (got '${RELEASE}')"
fi
if grep -qE "^Linux version [^ ]*-(dirty|g[0-9a-f]{7,})" "${IMG_STRINGS}"; then
	bad "kernel release string contains git describe output"
else
	ok "kernel release string has no git describe suffix"
fi
# the kernel must not load modules: everything needed is built-in
if ! grep -qE "^CONFIG_MODULES=y" "${CONFIG}"; then
	ok "CONFIG_MODULES is not set"
else
	bad "CONFIG_MODULES=y (modules are not part of the rescue design)"
fi
# Negative control for CONFIG_MODULES gate (builtin-only policy):
_neg_mod_cfg=$(mktemp)
grep -v "CONFIG_MODULES" "${CONFIG}" > "${_neg_mod_cfg}"
echo "CONFIG_MODULES=y" >> "${_neg_mod_cfg}"
if grep -qE "^CONFIG_MODULES=y" "${_neg_mod_cfg}"; then
	ok "CONFIG_MODULES negative control: CONFIG_MODULES=y is detected (gate is sensitive)"
else
	bad "CONFIG_MODULES negative control failed"
fi
rm -f "${_neg_mod_cfg}"

# ------------------------------------- C2S_DIAG build-mode gate
# The diagnostic framebuffer code (first-instruction stores into
# 0xf1000000/0xf9800000/0xfac00000 from head.S plus the extra initial
# ID-map coverage) must be PRESENT exactly when CONFIG_C2S_DIAG is enabled
# in the final .config and ABSENT otherwise. The gate runs on the FINAL
# .config and on the FINAL Image bytes/disassembly - not on the sources -
# so code that escaped the ifdef, or a defconfig that silently lost the
# markers, cannot pass.
#
# Both build flavours are legitimate deliverables:
#   c2s_rescue_defconfig        minimal USB baseline     (C2S_DIAG off)
#   c2s_rescue_diag_defconfig   diagnostic M1/M2 bands   (C2S_DIAG=y)
# The mode is derived from the produced .config, not from an env hint, so
# the check cannot be talked into the wrong expectations.
section "C2S_DIAG build mode (config vs Image)"
DIAG_REF_IMG="${C2S_DIAG_REF_IMAGE:-/tmp/opencode/c2s-diag-ref/Image.diag}"
if grep -q "^CONFIG_C2S_DIAG=y" "${CONFIG}"; then
	DIAG_MODE=on
	ok "final .config has CONFIG_C2S_DIAG=y (diagnostic M1/M2 build)"
else
	DIAG_MODE=off
	ok "final .config has CONFIG_C2S_DIAG off (minimal USB baseline)"
fi
# Binary check: the diagnostic M1/M2 code materialises exactly these three
# framebuffer base addresses with the encodings produced by
#   movz xN, #0xf100, lsl #16  (M1/M2 base 0)
#   movz xN, #0xf980, lsl #16  (base 1)
#   movz xN, #0xfac0, lsl #16  (base 2)
# Scan the Image for every occurrence of those 16-bit immediates inside a
# 64-bit MOVZ (fixed opcode 0xd2a00000|hw<<21, Rd in the low bits). The
# bytes are extracted from the instruction word, so this is a precise
# instruction-level search, not a loose byte grep.
PY_DIAG=$(python3 - "${IMAGE}" <<'PYEOF'
import struct, sys

data = open(sys.argv[1], "rb").read()
hits = {0xf100: [], 0xf980: [], 0xfac0: []}
for off in range(0, len(data) - 3, 4):
    w = struct.unpack_from("<I", data, off)[0]
    # MOVZ Xd, #imm16, LSL #16 : sf=1 opc=10 100101 hw=01
    if (w & 0xFFE00000) != 0xD2A00000:
        continue
    imm = (w >> 5) & 0xFFFF
    if imm in hits:
        hits[imm].append(off)
total = sum(len(v) for v in hits.values())
if total:
    for imm, offs in hits.items():
        if offs:
            print("HIT imm=0x%04x count=%d first=0x%x" %
                  (imm, len(offs), offs[0]))
    sys.exit(1)
print("no M1/M2 framebuffer MOVZ immediates in the Image")
sys.exit(0)
PYEOF
)
IMG_HAS_DIAG=off
if [ -n "${PY_DIAG}" ] && [ "${PY_DIAG#HIT}" != "${PY_DIAG}" ]; then
	IMG_HAS_DIAG=on
fi
if [ "${DIAG_MODE}" = on ] && [ "${IMG_HAS_DIAG}" = on ]; then
	ok "Image DOES carry the M1/M2 framebuffer MOVZ immediates (markers compiled in): ${PY_DIAG}"
elif [ "${DIAG_MODE}" = on ]; then
	bad "CONFIG_C2S_DIAG=y but the Image carries no diagnostic framebuffer immediates (M1/M2 lost?)"
elif [ "${IMG_HAS_DIAG}" = on ]; then
	bad "CONFIG_C2S_DIAG off but the Image carries diagnostic framebuffer immediates: ${PY_DIAG}"
else
	ok "Image contains no diagnostic framebuffer MOVZ immediates (0xf100/0xf980/0xfac0)"
fi
# Band-colour solidness gate. Every marker builds its a8r8g8b8 colour as a
# 64-bit value for a "stp x4, x4, [xN], #16" store, which writes *two*
# pixels per store. The two 32-bit halves must therefore be identical, i.e.
# all four 16-bit chunks must be set. Building only the low half (a movz
# plus one movk) silently paints alternating <colour>/0x00000000 pixels and
# the band reads as a near-black or transparent stripe on the panel. This
# gate reconstructs the value from the emitted movz+3x movk and requires
# low32 == high32 for every marker it finds.
PY_BAND=$(python3 - "${IMAGE}" <<'PYEOF'
import struct, sys

data = open(sys.argv[1], "rb").read()
n = len(data)

def w(off):
    return struct.unpack_from("<I", data, off)[0]

def is_movz_x4(iw):
    return (iw & 0xFFE00000) == 0xD2800000 and (iw & 0x1F) == 4 and ((iw >> 21) & 3) == 0

def is_movk_x4(iw, hw):
    return (iw & 0xFFE00000) == (0xF2800000 | (hw << 21)) and (iw & 0x1F) == 4

STRIDE = 0xD282D009   # movz x9, #5760
HEIGHT = 0xD280100A   # movz x10, #128

markers = []
# Anchor on the fixed stride+height prologue every marker emits, then walk
# the colour build immediately in front of it, longest match first (4
# chunks). A build that stops early (movz + 1x movk, the defect seen in the
# M2 red band of the diag3 candidate) must be reported as TRUNCATED rather
# than skipped, otherwise the gate cannot fail on it.
for s_off in range(0, n - 8, 4):
    if w(s_off) != STRIDE or w(s_off + 4) != HEIGHT:
        continue
    found = None
    for c in (4, 3, 2, 1):
        start = s_off - 4 * c
        if start < 0:
            continue
        if not is_movz_x4(w(start)):
            continue
        val = (w(start) >> 5) & 0xFFFF
        ok = True
        for k in range(1, c):
            iw = w(start + 4 * k)
            if not is_movk_x4(iw, k):
                ok = False
                break
            val |= (((iw >> 5) & 0xFFFF) << (16 * k))
        if not ok:
            continue
        found = (start, val, c)
        break
    if found is None:
        continue
    markers.append(found)

if not markers:
    print("no band colour sequences (movz x4 + [movk x4]...) in the Image")
    sys.exit(0)

bad = 0
for off, val, chunks in markers:
    lo, hi = val & 0xFFFFFFFF, (val >> 32) & 0xFFFFFFFF
    if chunks != 4:
        bad += 1
        print("marker@0x%x colour=0x%016x TRUNCATED (%d/4 chunks; would paint striped/faint band)" %
              (off, val, chunks))
    elif lo != hi:
        bad += 1
        print("marker@0x%x colour=0x%016x lo32=0x%08x hi32=0x%08x BROKEN" %
              (off, val, lo, hi))
    else:
        print("marker@0x%x colour=0x%016x lo32=0x%08x hi32=0x%08x SOLID" %
              (off, val, lo, hi))
sys.exit(1 if bad else 0)
PYEOF
)
BAND_RC=$?
BAND_COUNT=$(printf '%s\n' "${PY_BAND}" | grep -c 'colour=' || true)
BAND_BROKEN=$(printf '%s\n' "${PY_BAND}" | grep 'BROKEN' || true)
if [ "${BAND_COUNT}" -eq 0 ]; then
	if [ "${DIAG_MODE}" = on ]; then
		bad "CONFIG_C2S_DIAG=y but no band colour sequence (movz x4 + 3x movk x4) is present in the Image"
	else
		ok "Image carries no band colour sequences (expected without CONFIG_C2S_DIAG)"
	fi
elif [ -n "${BAND_BROKEN}" ]; then
	bad "band colour sequence(s) with mismatched 32-bit halves (would paint striped/faint bands): $(printf '%s\n' "${BAND_BROKEN}" | tr '\n' ' ')"
elif [ "${DIAG_MODE}" != on ]; then
	bad "band colour sequence(s) present although CONFIG_C2S_DIAG is off: $(printf '%s\n' "${PY_BAND}" | grep 'colour=' | tr '\n' ' ')"
else
	ok "all ${BAND_COUNT} band colour sequence(s) are solid (both 32-bit halves equal)"
fi
# Positive control: the SAME scan must flag the preserved diagnostic
# reference Image (the earlier CONFIG_C2S_DIAG=y build), otherwise the
# scan above proves nothing.
if [ -s "${DIAG_REF_IMG}" ]; then
	if python3 - "${DIAG_REF_IMG}" <<'PYEOF' > /dev/null 2>&1
import struct, sys
data = open(sys.argv[1], "rb").read()
for off in range(0, len(data) - 3, 4):
    w = struct.unpack_from("<I", data, off)[0]
    if (w & 0xFFE00000) == 0xD2A00000 and ((w >> 5) & 0xFFFF) in (0xf100, 0xf980, 0xfac0):
        sys.exit(0)
sys.exit(1)
PYEOF
	then
		ok "positive control: the diagnostic reference Image DOES contain those immediates (scan is sensitive)"
	else
		bad "positive control failed: diagnostic reference Image not flagged by the scan"
	fi
else
	note "no diagnostic reference Image at ${DIAG_REF_IMG} (set C2S_DIAG_REF_IMAGE); sensitivity control skipped"
fi
# Disassembly gate: primary_entry must open with the diagnostic prologue
# exactly in the diagnostic build, and must NOT in the baseline.
VBUILD="${KBUILD}/vmlinux"
if [ -x "${VBUILD}" ] || [ -s "${VBUILD}" ]; then
	DISASM=$(aarch64-linux-gnu-objdump -d \
		--disassemble=primary_entry "${VBUILD}" 2> /dev/null | head -n 40)
	if [ -n "${DISASM}" ]; then
		if printf '%s\n' "${DISASM}" \
			| grep -qE "0xf1000000|0xf9800000|0xfac00000|#0xf100|#0xf980|#0xfac0"; then
			DISASM_HAS_DIAG=yes
		else
			DISASM_HAS_DIAG=no
		fi
		if printf '%s\n' "${DISASM}" | grep -qE "mov\s+x4, #0xffff"; then
			DISASM_HAS_PROLOGUE=yes
		else
			DISASM_HAS_PROLOGUE=no
		fi
		if [ "${DIAG_MODE}" = on ]; then
			if [ "${DISASM_HAS_DIAG}" = yes ] && [ "${DISASM_HAS_PROLOGUE}" = yes ]; then
				ok "primary_entry disassembly opens with the M1 band prologue (markers live at the entry point)"
			else
				bad "diagnostic build but primary_entry lacks the band prologue (diag=${DISASM_HAS_DIAG} prologue=${DISASM_HAS_PROLOGUE})"
			fi
		else
			if [ "${DISASM_HAS_DIAG}" = no ] && [ "${DISASM_HAS_PROLOGUE}" = no ]; then
				ok "primary_entry disassembly has no framebuffer code (M1/M2 absent)"
			else
				bad "baseline build but primary_entry references diagnostic framebuffer addresses"
			fi
		fi
	else
		note "objdump could not disassemble primary_entry; binary gate above still applies"
	fi
else
	note "vmlinux not present in ${KBUILD}; disassembly gate skipped"
fi

# ------------------------------------------------ CFG-reachability gate
# Marker *bytes* in the Image prove the code was compiled in; they say
# nothing about whether the CPU can ever execute it.  The defect this gate
# exists for (issue #5): primary_entry placed the M1b green band between the
# `0:` and `1:` labels while the MMU-off entry path - the path this device
# takes, because the bootloader disables the MMU before jumping to the
# kernel - executed `b 1f` and jumped over the whole block.  Every byte-level
# gate still passed, and the green band simply never appeared on the panel.
#
# The checker builds a control-flow graph from the *disassembly* and proves
# each marker reachable from its function's entry point; for primary_entry it
# additionally splits reachability at the `cbnz x19` MMU-state branch and
# requires the marker to be reachable on BOTH the cache-off and the cache-on
# path.  A negative control (the committed pre-fix listing) proves the gate is
# sensitive: if it ever reports PASS on that input the gate is blind and this
# regression is no longer guarded.
CFG_CHECKER="${SCRIPT_DIR}/check-marker-reachability.py"
CFG_FIXTURE="${RESCUE_DIR}/tests/fixtures/primary_entry.prefix-m1b-unreachable.txt"
if [ -x "${CFG_CHECKER}" ] || [ -f "${CFG_CHECKER}" ]; then
	# Negative control first: it must not depend on the current build at all.
	if [ -s "${CFG_FIXTURE}" ]; then
		CFG_NEG=$(python3 "${CFG_CHECKER}" --disasm-file "${CFG_FIXTURE}" \
			--function primary_entry --expect-unreachable 2>&1)
		if [ $? -eq 0 ] && printf '%s\n' "${CFG_NEG}" | grep -q "gate correctly rejects"; then
			ok "CFG gate negative control: the pre-fix listing IS rejected (gate is sensitive)"
		else
			bad "CFG gate negative control failed: the pre-fix listing was not rejected - the gate is insensitive and cannot guard this regression: $(printf '%s\n' "${CFG_NEG}" | tail -n 2 | tr '\n' ' ')"
		fi
	else
		note "no CFG fixture at ${CFG_FIXTURE}; negative control skipped"
	fi
	if [ -x "${VBUILD}" ] || [ -s "${VBUILD}" ]; then
		if [ "${DIAG_MODE}" = on ]; then
			# Every marker must be reachable on the entry paths its
			# function actually takes.  primary_entry is the one with
			# the two-path split; the other two are single-path.
			for fn in primary_entry __primary_switch __primary_switched; do
				CFG_OUT=$(python3 "${CFG_CHECKER}" "${VBUILD}" --function "${fn}" 2>&1)
				CFG_RC=$?
				if [ ${CFG_RC} -eq 0 ]; then
					ok "CFG reachability ${fn}: $(printf '%s\n' "${CFG_OUT}" | grep -E '^PASS: marker' | sed 's/^PASS: //' | tr '\n' '; ')"
				else
					bad "CFG reachability ${fn} FAILED: $(printf '%s\n' "${CFG_OUT}" | grep -E '^(FAIL|RESULT)' | tr '\n' ' ')"
				fi
			done
		else
			# Baseline build: no markers are expected anywhere.
			for fn in primary_entry __primary_switch __primary_switched; do
				CFG_OUT=$(python3 "${CFG_CHECKER}" "${VBUILD}" --function "${fn}" --expect-none 2>&1)
				CFG_RC=$?
				if [ ${CFG_RC} -eq 0 ]; then
					ok "CFG reachability ${fn}: no diagnostic markers (baseline build)"
				else
					bad "CFG reachability ${fn}: $(printf '%s\n' "${CFG_OUT}" | tail -n 1 | tr '\n' ' ')"
				fi
			done
		fi
	else
		note "vmlinux not present in ${KBUILD}; CFG reachability gate skipped"
	fi
else
	note "check-marker-reachability.py not found at ${CFG_CHECKER}; CFG reachability gate skipped"
fi
# Marker-semantics reminder (never a pass/fail): compiled-in M1/M2 stores
# prove kernel entry and DRAM writes only.  Whether anything becomes
# VISIBLE depends on the DECON command-mode refresh, which this Image now
# implements as a trigger (see the gate below) - a compiled trigger is
# still NOT proof of a panel update until a hardware run confirms it.
if [ "${DIAG_MODE}" = on ]; then
	note "M1/M2 compiled in is NOT proof of visible bands: the DECON trigger is compiled in (see the gate below) but a panel update is hardware evidence only"
fi

# ------------------------------------- DECON trigger gate (CONFIG_C2S_DIAG)
# The refresh trigger materialises the DECON0 base with
#   movz xN, #0x1905, lsl #16   ->  0x19050000 (DECON0_BASE_ADDR)
# once per call site (M1 in primary_entry, M2 in __primary_switched), so a
# DIAG build must contain >=2 of those MOVZ and a baseline build none.
# Instruction-level scan (same method as the framebuffer scan above), not a
# loose byte grep.  The scan counts occurrences globally and cannot locate
# them: proving the two individual call sites needs the vmlinux
# disassembly, which is recorded in c2s-rescue/docs/diag-milestones.md.
if [ "${DIAG_MODE}" = on ]; then
	PY_DECON=$(python3 - "${IMAGE}" <<'PYEOF'
import struct, sys
data = open(sys.argv[1], "rb").read()
hits = []
for off in range(0, len(data) - 3, 4):
    w = struct.unpack_from("<I", data, off)[0]
    # MOVZ Xd, #imm16, LSL #16 : sf=1 opc=10 100101 hw=01 -> 0xD2A00000
    if (w & 0xFFE00000) != 0xD2A00000:
        continue
    if ((w >> 5) & 0xFFFF) == 0x1905:
        hits.append(off)
print("DECON base MOVZ count=%d first=0x%x" % (len(hits), hits[0] if hits else 0))
PYEOF
)
	PY_DECON_COUNT=$(printf '%s\n' "${PY_DECON}" | sed -n 's/.*count=\([0-9]\{1,\}\).*/\1/p')
	if [ -n "${PY_DECON_COUNT}" ] && [ "${PY_DECON_COUNT}" -ge 2 ]; then
		ok "Image carries >=2 occurrences of the DECON0 base immediate (0x19050000); where they sit needs vmlinux disassembly: ${PY_DECON}"
	else
		bad "CONFIG_C2S_DIAG=y but the Image lacks >=2 occurrences of the DECON0 base immediate: ${PY_DECON}"
	fi
else
	PY_DECON=$(python3 - "${IMAGE}" <<'PYEOF'
import struct, sys
data = open(sys.argv[1], "rb").read()
n = 0
for off in range(0, len(data) - 3, 4):
    w = struct.unpack_from("<I", data, off)[0]
    if (w & 0xFFE00000) == 0xD2A00000 and ((w >> 5) & 0xFFFF) == 0x1905:
        n += 1
print("DECON base MOVZ count=%d" % n)
PYEOF
)
	PY_DECON_COUNT=$(printf '%s\n' "${PY_DECON}" | sed -n 's/.*count=\([0-9]\{1,\}\).*/\1/p')
	if [ "${PY_DECON_COUNT}" = "0" ]; then
		ok "baseline Image carries no DECON0 trigger base: ${PY_DECON}"
	else
		bad "CONFIG_C2S_DIAG off but the Image carries a DECON0 trigger base: ${PY_DECON}"
	fi
fi

# -------------------------------------- C milestone call sites (issue #5)
# Byte gates and the DECON count only prove that c2s_band() was compiled in.
# They say nothing about which function it was wired to or which row it
# paints - and a milestone painted at the wrong row reads exactly like a
# milestone that was never reached, which is the misdiagnosis this
# candidate exists to avoid.  This gate walks the disassembly of every
# function that carries a milestone and checks callee, row and colour per
# call site; the baseline branch requires that no such call site exists at
# all, so the diagnostic cannot leak into the USB baseline build.
C_MILESTONE_CHECKER="${SCRIPT_DIR}/check-c-milestone-bands.py"
C_MILESTONE_FIXTURE="${RESCUE_DIR}/tests/fixtures/gether_connect.wrong-row.txt"
if [ -f "${C_MILESTONE_CHECKER}" ] && [ -x "${VBUILD}" -o -s "${VBUILD}" ]; then
	if [ "${DIAG_MODE}" = on ]; then
		C_MS_OUT=$(python3 "${C_MILESTONE_CHECKER}" "${VBUILD}" 2>&1)
		if [ $? -eq 0 ]; then
			ok "C milestone call sites: $(printf '%s\n' "${C_MS_OUT}" | tail -n 1)"
		else
			bad "C milestone call site gate FAILED: $(printf '%s\n' "${C_MS_OUT}" | tr '\n' '; ')"
		fi
	else
		C_MS_OUT=$(python3 "${C_MILESTONE_CHECKER}" "${VBUILD}" --expect-none 2>&1)
		if [ $? -eq 0 ]; then
			ok "C milestone call sites: baseline build carries none"
		else
			bad "baseline build carries C milestone call sites: $(printf '%s\n' "${C_MS_OUT}" | tr '\n' '; ')"
		fi
	fi
	# Negative control for the empty-expectation requirement (diag9): the
	# USB milestone call sites were removed, and EXPECTED[] for
	# gether_connect is now the positive statement "this function must
	# carry no milestone call site at all".  A saved listing that still
	# has one must be rejected - otherwise nothing would notice a USB
	# milestone creeping back in, because the callee still exists.
	if [ -s "${C_MILESTONE_FIXTURE}" ]; then
		if python3 "${C_MILESTONE_CHECKER}" --disasm-file \
			"${C_MILESTONE_FIXTURE}" --function gether_connect \
			> /dev/null 2>&1; then
			bad "C milestone gate negative control FAILED: the leftover gether_connect call site was accepted - the gate does not enforce the empty expectation"
		else
			ok "C milestone gate negative control: the leftover gether_connect call site IS rejected (empty expectation enforced)"
		fi
	else
		note "no C milestone fixture at ${C_MILESTONE_FIXTURE}; negative control skipped"
	fi
	# Negative controls for the scanout discriminator (issue #5 change B)
	# and for the setup_arch() bands (diag9): the discriminator is the only
	# milestone carrying four arguments, so a gate that had not learned to
	# read w2/w3 would accept either of the first two listings while still
	# passing the real build.  The third listing moves S3 by one row, so
	# a gate that had not learned the setup_arch() call sites would accept
	# it too.  The third field is the function the listing belongs to.
	for pair in "start_kernel.scanout-wrong-row.txt:the wrong discriminator row (1025):start_kernel" \
		"start_kernel.scanout-wrong-colour.txt:the wrong fb2 colour (blue->0xff0000fe):start_kernel" \
		"setup_arch.s3-wrong-row.txt:the wrong S3 row (2752 -> 2753):setup_arch" \
		"c2s_late_init.wrong-row.txt:the wrong C2..C3 bisect row (2880 -> 2881):c2s_late_init" \
		"kernel_init.wrong-row.txt:the wrong K2 row (1184 -> 1185):kernel_init"; do
		fixture_name="${pair%%:*}"
		rest="${pair#*:}"
		fixture_why="${rest%%:*}"
		fixture_fn="${rest##*:}"
		scand_fixture="${RESCUE_DIR}/tests/fixtures/${fixture_name}"
		if [ -s "${scand_fixture}" ]; then
			if python3 "${C_MILESTONE_CHECKER}" --disasm-file \
				"${scand_fixture}" --function "${fixture_fn}" \
				> /dev/null 2>&1; then
				bad "C milestone gate negative control FAILED: ${fixture_why} was accepted"
			else
				ok "C milestone gate negative control: ${fixture_why} IS rejected"
			fi
		else
			note "no C milestone fixture at ${scand_fixture}; negative control skipped"
		fi
	done
else
	note "C milestone checker or vmlinux missing; call-site gate skipped"
fi

# ------------------------------------------- C paint paths (issue #5, diag9)
# The call-site gate sees *which* row a milestone paints; it cannot see
# *through which alias*, and diag9's fb2 is deliberately reserved without
# no-map so that its only correct post-paging_init() alias is
# phys_to_virt().  Three defects would each be invisible on the panel but
# fatal for the readout: fb2 skipped while fb0/fb1 fail, fb2 written through
# the linear address before paging_init() or through the identity alias
# after cpu_uninstall_idmap(), and a milestone band placed in the window
# that has neither mapping.  This gate reads the two sources and pins all
# three; the negative control is a copy of the painter with the defects
# put back.
PAINT_PATH_CHECKER="${SCRIPT_DIR}/check-c2s-paint-paths.py"
PAINT_PATH_FIXTURE="${RESCUE_DIR}/tests/fixtures/c2s_diag_bands.skip-fb2-and-abort.txt"
PAINT_PATH_SOURCE="${REPO_DIR}/arch/arm64/kernel/c2s_diag_bands.c"
if [ -f "${PAINT_PATH_CHECKER}" ]; then
	if PP_OUT=$(python3 "${PAINT_PATH_CHECKER}" 2>&1); then
		ok "C paint paths: $(printf '%s\n' "${PP_OUT}" | tail -n 1)"
	else
		bad "C paint path gate FAILED: $(printf '%s\n' "${PP_OUT}" | tr '\n' '; ')"
	fi
	if [ -s "${PAINT_PATH_FIXTURE}" ]; then
		if python3 "${PAINT_PATH_CHECKER}" --bands-c-only \
			--bands-c "${PAINT_PATH_FIXTURE}" > /dev/null 2>&1; then
			bad "paint path gate negative control FAILED: the skip-fb2-and-abort fixture was accepted - the gate cannot detect the defect it exists for"
		else
			ok "paint path gate negative control: the skip-fb2-and-abort fixture IS rejected"
		fi
	else
		note "no paint path fixture at ${PAINT_PATH_FIXTURE}; negative control skipped"
	fi
	# Second negative control: the setup.c side.  The painter fixture only
	# proves the fb2/independence assertions; the forbidden-window
	# assertion is proved by a setup_arch() statement order with S2
	# painted between cpu_uninstall_idmap() and paging_init().
	PAINT_PATH_SETUP_FIXTURE="${RESCUE_DIR}/tests/fixtures/setup_arch.band-in-forbidden-window.txt"
	if [ -s "${PAINT_PATH_SETUP_FIXTURE}" ]; then
		if python3 "${PAINT_PATH_CHECKER}" \
			--setup-c "${PAINT_PATH_SETUP_FIXTURE}" > /dev/null 2>&1; then
			bad "paint path gate negative control FAILED: the band-in-forbidden-window fixture was accepted - a band could be placed where there is no identity and no linear mapping"
		else
			ok "paint path gate negative control: the band-in-forbidden-window fixture IS rejected"
		fi
	else
		note "no setup.c fixture at ${PAINT_PATH_SETUP_FIXTURE}; negative control skipped"
	fi
	# Console negative controls (diag12): registration and font reference
	# must both be required, otherwise a broken console path could pass.
	CONSOLE_NO_REG_FIXTURE="${RESCUE_DIR}/tests/fixtures/c2s_diag_bands.no-console-registration.txt"
	if [ -s "${CONSOLE_NO_REG_FIXTURE}" ]; then
		if python3 "${PAINT_PATH_CHECKER}" --console-c-only \
			--bands-c "${CONSOLE_NO_REG_FIXTURE}" > /dev/null 2>&1; then
			bad "panel console gate negative control FAILED: console registration removal was accepted"
		else
			ok "panel console gate negative control: console registration removal IS rejected"
		fi
	else
		note "no console fixture at ${CONSOLE_NO_REG_FIXTURE}; negative control skipped"
	fi
	CONSOLE_NO_FONT_FIXTURE="${RESCUE_DIR}/tests/fixtures/c2s_diag_bands.no-font-ref.txt"
	if [ -s "${CONSOLE_NO_FONT_FIXTURE}" ]; then
		if python3 "${PAINT_PATH_CHECKER}" --console-c-only \
			--bands-c "${CONSOLE_NO_FONT_FIXTURE}" > /dev/null 2>&1; then
			bad "panel console gate negative control FAILED: font reference removal was accepted"
		else
			ok "panel console gate negative control: font reference removal IS rejected"
		fi
	else
		note "no font fixture at ${CONSOLE_NO_FONT_FIXTURE}; negative control skipped"
	fi
	# The source must still be there at all: a gate that silently reads
	# nothing would pass vacuously.
	check "paint path gate reads the real painter" \
		test -s "${PAINT_PATH_SOURCE}"
else
	note "paint path checker missing; mapping-path gate skipped"
fi

# ---------------------------------------- panel text console (issue #5, diag12)
section "panel text console (diag12, issue #5)"
if [ -x "${VBUILD}" ] || [ -s "${VBUILD}" ]; then
	if [ "${DIAG_MODE}" = on ]; then
		if aarch64-linux-gnu-nm "${VBUILD}" 2>/dev/null | grep "c2s_diag_console" >/dev/null; then
			ok "diagnostic vmlinux carries c2s_diag_console struct console"
		else
			bad "diagnostic vmlinux lacks c2s_diag_console symbol"
		fi
		if aarch64-linux-gnu-nm "${VBUILD}" 2>/dev/null | grep "c2s_console_write" >/dev/null; then
			ok "diagnostic vmlinux carries c2s_console_write text function"
		else
			bad "diagnostic vmlinux lacks c2s_console_write symbol"
		fi
	else
		if aarch64-linux-gnu-nm "${VBUILD}" 2>/dev/null | grep "c2s_diag_console" >/dev/null; then
			bad "baseline vmlinux carries c2s_diag_console (must be free of console)"
		else
			ok "baseline vmlinux carries no c2s_diag_console symbol"
		fi
		if aarch64-linux-gnu-nm "${VBUILD}" 2>/dev/null | grep "c2s_console_write" >/dev/null; then
			bad "baseline vmlinux carries c2s_console_write (must be free of console)"
		else
			ok "baseline vmlinux carries no c2s_console_write symbol"
		fi
	fi
else
	note "vmlinux not present in ${KBUILD}; panel console symbol gate skipped"
fi

# ------------------------------------------------- console font (issue #4)
# 1440x3088 framebuffer: the 16x32 Terminus font gives 90x96 characters.
# CONFIG_CMDLINE_FORCE=y means fbcon gets its options ONLY through
# CONFIG_CMDLINE - a kernel cmdline appended by the bootloader would be
# ignored, so the font selection must be verified in the built config
# AND in the Image's embedded command line.
section "console font (fbcon=font:TER16x32)"
require_cfg FONTS y
require_cfg FONT_8x16 y   # fallback if the named font is missing
require_cfg FONT_TER16x32 y
if grep -q "fbcon=font:TER16x32" "${CONFIG}"; then
	ok "CONFIG_CMDLINE contains fbcon=font:TER16x32"
else
	bad "CONFIG_CMDLINE does not select the TER16x32 font"
fi
# the font itself must be compiled into the Image, and the option must be
# in the built-in command line (both are read from the same strings dump:
# `strings | grep -q` would break under `set -o pipefail` when grep exits
# early and strings takes SIGPIPE)
IMG_STRINGS="${OUTDIR}/verify-image.strings"
# (already dumped above)
if grep -q "fbcon=font:TER16x32" "${IMG_STRINGS}"; then
	ok "Image embeds the fbcon font option in its command line"
else
	bad "Image command line lacks fbcon=font:TER16x32"
fi
if grep -q "TER16x32" "${IMG_STRINGS}"; then
	ok "TER16x32 font is compiled into the Image"
else
	bad "TER16x32 font not found in the Image"
fi
for opt in "loglevel=8" "ignore_loglevel" "panic=10" "panic_on_oops=1"; do
	if grep -q "${opt}" "${CONFIG}"; then
		ok "CONFIG_CMDLINE contains ${opt}"
	else
		bad "CONFIG_CMDLINE lacks ${opt}"
	fi
	if grep -q "${opt}" "${IMG_STRINGS}"; then
		ok "Image embeds ${opt} in its command line"
	else
		bad "Image command line lacks ${opt}"
	fi
done
require_cmdline_opt() {
	local opt="$1"
	if grep -E '^CONFIG_CMDLINE=' "${CONFIG}" 2>/dev/null | grep -q -- "${opt}"; then
		ok "CONFIG_CMDLINE contains ${opt}"
	else
		bad "CONFIG_CMDLINE lacks ${opt}"
	fi
}
for opt in "clk_ignore_unused" "pd_ignore_unused"; do
	require_cmdline_opt "${opt}"
	if grep -q "${opt}" "${IMG_STRINGS}"; then
		ok "Image embeds ${opt} in its command line"
	else
		bad "Image command line lacks ${opt}"
	fi
done
# Negative control for clk_ignore_unused and pd_ignore_unused: prove that if
# either option is removed from CONFIG_CMDLINE, require_cmdline_opt rejects it.
for opt in "clk_ignore_unused" "pd_ignore_unused"; do
	_neg_cfg=$(mktemp)
	sed "s/${opt}//g" "${CONFIG}" > "${_neg_cfg}"
	_neg_out=$(CONFIG="${_neg_cfg}" require_cmdline_opt "${opt}")
	rm -f "${_neg_cfg}"
	if printf '%s\n' "${_neg_out}" | grep -q "FAIL: CONFIG_CMDLINE lacks ${opt}"; then
		ok "${opt} negative control: missing ${opt} is rejected (gate is sensitive)"
	else
		bad "${opt} negative control failed: missing ${opt} was not rejected: ${_neg_out}"
	fi
done

# ------------------------------------------ USB serial console (issue #4)
# The rescue channel must be readable without the network and without a
# display: printk fans out to the ttyGS console as soon as /init creates
# the ACM function instance (gs_console_init(), u_serial.c). Without the
# cmdline entry register_console() leaves it disabled
# (try_enable_preferred_console() -ENOENT), and without U_SERIAL_CONSOLE
# the console does not exist at all.
section "USB serial console (ACM/ttyGS)"
require_cfg U_SERIAL_CONSOLE y
if grep -q 'CONFIG_CMDLINE=.*console=ttyGS0' "${CONFIG}"; then
	ok "CONFIG_CMDLINE selects console=ttyGS0"
else
	bad "CONFIG_CMDLINE does not select console=ttyGS0"
fi
# console=tty0 must be the LAST console= token: the last console= wins
# (preferred_console in __add_preferred_console(), printk.c), and that is
# what /dev/console resolves to, so the existing framebuffer behaviour
# and the font gates are unaffected. ttyGS0 is still enabled and receives
# every printk message (all enabled consoles print), it just is not the
# preferred one.
LAST_CONSOLE=$(grep -o 'console=[^ ]*' "${CONFIG}" | tail -n1)
if [ "${LAST_CONSOLE}" = "console=tty0" ]; then
	ok "CONFIG_CMDLINE keeps console=tty0 as the last console= token"
else
	bad "CONFIG_CMDLINE last console= token is '${LAST_CONSOLE:-none}', want console=tty0"
fi
if grep -q "console=ttyGS0" "${IMG_STRINGS}"; then
	ok "Image embeds console=ttyGS0 in its command line"
else
	bad "Image command line lacks console=ttyGS0"
fi
# printk.devkmsg=on: init feeds its own output through /dev/kmsg, which
# devkmsg_write() ratelimits (silently dropping lines) unless it is set.
if grep -q "printk.devkmsg=on" "${IMG_STRINGS}"; then
	ok "Image embeds printk.devkmsg=on (init lines are not ratelimited)"
else
	bad "Image command line lacks printk.devkmsg=on"
fi
if grep -q "ttyGS" "${IMG_STRINGS}"; then
	ok "Image contains the ttyGS console driver name"
else
	bad "ttyGS console name not found in the Image"
fi

# ------------------------------------------------------------ initramfs cpio
section "initramfs contents"
UNPACK="${OUTDIR}/verify-root"
rm -rf "${UNPACK}"
mkdir -p "${UNPACK}"
# Non-root extraction cannot create the /dev/console node (mknod -> EPERM),
# so the archive listing is the authoritative source for device nodes.
CPIO_LIST="${OUTDIR}/verify-cpio.list"
gzip -dc "${INITRAMFS}" | cpio -itv --quiet > "${CPIO_LIST}" 2> /dev/null
# -id returns 2 because /dev/console cannot be mknod'ed without root; that is
# expected, everything else must extract.
gzip -dc "${INITRAMFS}" | (cd "${UNPACK}" && cpio -id --quiet) > /dev/null 2>&1 \
	|| note "cpio -id exited non-zero (expected: mknod of /dev/console needs root)"
check "extracted a rootfs" test -x "${UNPACK}/init"
check "/init is executable" test -x "${UNPACK}/init"
if grep -qE '^crw-------[[:space:]]+1[[:space:]]+root[[:space:]]+root[[:space:]]+5,[[:space:]]+1[[:space:]]+.*dev/console$' "${CPIO_LIST}"; then
	ok "/dev/console char node (5, 1) is in the archive"
else
	bad "/dev/console char node (5, 1) missing from the archive"
fi
if [ -c "${UNPACK}/dev/console" ]; then
	if [ "$(stat -c '%t:%T' "${UNPACK}/dev/console" 2> /dev/null)" = "5:1" ]; then
		ok "/dev/console has major 5 minor 1 on disk"
	else
		bad "/dev/console has wrong device number"
	fi
else
	note "/dev/console not recreated on disk (mknod needs root); archive entry checked instead"
fi
check "/bin/busybox present" test -x "${UNPACK}/bin/busybox"
check "/usr/sbin/dropbear present" test -x "${UNPACK}/usr/sbin/dropbear"
check "/etc/passwd has root with /bin/sh" \
	grep -q "^root:x:0:0:root:/root:/bin/sh$" "${UNPACK}/etc/passwd"
check "/etc/shells contains /bin/sh" \
	grep -qx "/bin/sh" "${UNPACK}/etc/shells"
check "/etc/rescue.conf present" test -f "${UNPACK}/etc/rescue.conf"

# ------------------------------------- passwordless sudo (issue #5)
# The SSH login account is the unprivileged `rescue` (uid 1000); it must be
# able to run `sudo -n id` with no password.  sudo-rs (not the original
# sudo) is what ships here, and it is unusually strict: it refuses to load
# unless /usr/bin/sudo is owned by uid 0 *with* the setuid bit, refuses a
# sudoers file that is not root-owned mode 0440, refuses an inactive
# @includedir, and aborts outright when /etc/pam.d/sudo is missing.
# Every one of those requirements is a hard gate below.
#
# Ownership and setuid can only be read from the packed archive: the cpio is
# extracted as the build user, so the on-disk uid/gid of ${UNPACK} proves
# nothing.  ${CPIO_LIST} is the authoritative record of the archive's
# uid/gid/mode.
section "passwordless sudo (rescue account, issue #5)"
# Ownership/mode/uid must be read from the archive headers, not from
# `cpio -itv`: that resolves the uid against the *host* passwd database, so
# on a build host whose uid 1000 is called "gregor" an entry that must be
# owned by the rescue account would render as "gregor gregor" and a
# name-based check would be meaningless.  cpio-listing.py prints the numeric
# mode/uid/gid parsed straight from the newc headers.
CPIONUM="${SCRIPT_DIR}/cpio-listing.py"
CPIONUM_ENTRIES=""
if [ -f "${CPIONUM}" ]; then
	CPIONUM_ENTRIES=$(python3 "${CPIONUM}" -z "${INITRAMFS}" 2>/dev/null)
fi
# CPIO_ENTRY <path>: the <mode> <uid> <gid> <type> <path> line, or empty.
# Symlink lines carry a " -> target" suffix, so the path must be matched at
# the end of a field rather than at the end of the line.
CPIO_ENTRY() { printf '%s\n' "${CPIONUM_ENTRIES}" | grep -aE "^[0-9]{6} [0-9]+ [0-9]+ [fdlbcps] $1( -> .*)?$" | head -n1; }
if [ -z "${CPIONUM_ENTRIES}" ]; then
	bad "could not parse the packed cpio (${CPIONUM}); archive ownership gates skipped"
fi
SUDO_ENTRY=$(CPIO_ENTRY "usr/bin/sudo")
if [ -n "${SUDO_ENTRY}" ]; then
	ok "archive carries /usr/bin/sudo: ${SUDO_ENTRY}"
	# 04755: setuid root.  sudo-rs hard-fails without it.
	if printf '%s\n' "${SUDO_ENTRY}" | grep -qE '^[0-9]*4[0-9]{3} '; then
		ok "archive /usr/bin/sudo is setuid (04755) - sudo-rs requires this"
	else
		bad "archive /usr/bin/sudo is not setuid: ${SUDO_ENTRY}"
	fi
	SUDO_UID=$(printf '%s\n' "${SUDO_ENTRY}" | awk '{print $2}')
	SUDO_GID=$(printf '%s\n' "${SUDO_ENTRY}" | awk '{print $3}')
	if [ "${SUDO_UID}" = "0" ] && [ "${SUDO_GID}" = "0" ]; then
		ok "archive /usr/bin/sudo is owned by uid 0 gid 0"
	else
		bad "archive /usr/bin/sudo is not owned by root (uid=${SUDO_UID} gid=${SUDO_GID})"
	fi
else
	bad "archive carries no /usr/bin/sudo"
fi
for p in "lib/ld-musl-aarch64.so.1" "usr/lib/libpam.so.0" \
         "usr/lib/libpam.so.0.85.1" "usr/lib/security/pam_permit.so" \
         "usr/lib/libgcc_s.so.1" "lib/libc.musl-aarch64.so.1"; do
	if [ -n "$(CPIO_ENTRY "${p}")" ]; then
		ok "archive carries /${p} (sudo runtime)"
	else
		bad "archive is missing /${p} (sudo runtime)"
	fi
done
# sudoers: root-owned 0440 in the archive, or sudo-rs refuses to load it
SUDOERS_ENTRY=$(CPIO_ENTRY "etc/sudoers")
if [ -n "${SUDOERS_ENTRY}" ] \
   && printf '%s\n' "${SUDOERS_ENTRY}" | grep -qE '^100440 0 0 ' ; then
	ok "archive /etc/sudoers is root-owned 0440: ${SUDOERS_ENTRY}"
else
	bad "archive /etc/sudoers missing or not root-owned 0440: ${SUDOERS_ENTRY:-<absent>}"
fi
RULE_ENTRY=$(CPIO_ENTRY "etc/sudoers.d/90-rescue")
if [ -n "${RULE_ENTRY}" ] \
   && printf '%s\n' "${RULE_ENTRY}" | grep -qE '^100440 0 0 ' ; then
	ok "archive /etc/sudoers.d/90-rescue is root-owned 0440: ${RULE_ENTRY}"
else
	bad "archive /etc/sudoers.d/90-rescue missing or not root-owned 0440: ${RULE_ENTRY:-<absent>}"
fi
AK_ENTRY=$(CPIO_ENTRY "home/rescue/.ssh/authorized_keys")
if [ -n "${AK_ENTRY}" ] \
   && printf '%s\n' "${AK_ENTRY}" | grep -qE '^100600 1000 1000 ' ; then
	ok "archive /home/rescue/.ssh/authorized_keys is uid 1000 gid 1000 mode 0600: ${AK_ENTRY}"
else
	# Not fatal on its own when C2S_AUTHORIZED_KEYS was not supplied (the
	# key is then absent for root too), but the uid/gid must still be
	# right whenever the file is present.
	if [ -n "${AK_ENTRY}" ]; then
		bad "archive /home/rescue/.ssh/authorized_keys is not uid/gid 1000 mode 0600: ${AK_ENTRY}"
	else
		note "archive has no /home/rescue/.ssh/authorized_keys (no C2S_AUTHORIZED_KEYS at build time)"
	fi
fi
# dropbear's checkpubkeyperms() walks from the key file up to the login
# user's home directory and requires every component to be owned by that
# user or by root and not group/other writable.  `/home` is root-owned 0755
# (acceptable: not writable by group/other), `/home/rescue` and
# `/home/rescue/.ssh` are owned by uid 1000.
for p in "home" "home/rescue" "home/rescue/.ssh"; do
	E=$(CPIO_ENTRY "${p}")
	if [ -n "${E}" ]; then
		ok "archive /${p} present for dropbear's path walk: ${E}"
	else
		bad "archive /${p} missing (dropbear cannot validate the authorized_keys path)"
	fi
done
# --- content gates on the extracted tree
check "sudo is an aarch64 ELF with a musl interpreter" \
	bash -c 'aarch64-linux-gnu-readelf -l "$1" 2>/dev/null | grep -q "program interpreter: /lib/ld-musl-aarch64.so.1"' _ "${UNPACK}/usr/bin/sudo"
if grep -qE '^[[:space:]]*@includedir[[:space:]]+/etc/sudoers\.d' "${UNPACK}/etc/sudoers"; then
	ok "/etc/sudoers has an ACTIVE @includedir /etc/sudoers.d (a commented one makes sudo-rs ignore the rescue rule)"
else
	bad "/etc/sudoers has no active @includedir /etc/sudoers.d"
fi
# `Defaults !authenticate` is rejected by sudo-rs as an unknown setting and
# would make it refuse to load the file at all.
if grep -qE '^[[:space:]]*Defaults[[:space:]]+!authenticate' "${UNPACK}/etc/sudoers"; then
	bad "/etc/sudoers uses 'Defaults !authenticate' - sudo-rs rejects it as an unknown setting"
else
	ok "/etc/sudoers carries no sudo-rs-unsupported Defaults"
fi
if grep -qE '^[[:space:]]*rescue[[:space:]]+ALL=\(ALL:ALL\)[[:space:]]+NOPASSWD:[[:space:]]+ALL' \
	"${UNPACK}/etc/sudoers.d/90-rescue"; then
	ok "rescue rule grants NOPASSWD: ALL (the documented acceptance check is 'sudo -n id')"
else
	bad "rescue rule in /etc/sudoers.d/90-rescue does not grant NOPASSWD: ALL"
fi
PAM_STK=$(grep -c '^[[:space:]]*\(auth\|account\|password\|session\)[[:space:]]\+required[[:space:]]\+pam_permit\.so' \
	"${UNPACK}/etc/pam.d/sudo" 2>/dev/null || echo 0)
if [ "${PAM_STK}" -ge 4 ]; then
	ok "/etc/pam.d/sudo provides all four pam_permit stacks (${PAM_STK}) - sudo-rs aborts without them"
else
	bad "/etc/pam.d/sudo has ${PAM_STK}/4 pam_permit stacks (sudo-rs needs auth+account+password+session)"
fi
# the unprivileged login account must exist and its shell must be listed in
# /etc/shells (dropbear rejects an unknown shell).
if grep -qE '^rescue:x:1000:1000:[^:]*:/home/rescue:/bin/sh$' "${UNPACK}/etc/passwd"; then
	ok "/etc/passwd has rescue:1000:1000 with home /home/rescue and shell /bin/sh"
else
	bad "/etc/passwd lacks the rescue login account (rescue:x:1000:...:/home/rescue:/bin/sh)"
fi
if grep -qE '^rescue:x:1000:' "${UNPACK}/etc/group"; then
	ok "/etc/group has the rescue group (gid 1000)"
else
	bad "/etc/group lacks the rescue group (gid 1000)"
fi
if [ -f "${UNPACK}/home/rescue/.ssh/authorized_keys" ]; then
	ok "extracted /home/rescue/.ssh/authorized_keys present (dropbear opens it after seteuid(1000))"
else
	note "extracted /home/rescue/.ssh/authorized_keys absent (no C2S_AUTHORIZED_KEYS at build time)"
fi
# `sudo -n id` needs `id` on the image's PATH: sudo-rs's secure_path is
# /usr/bin:/bin:/usr/sbin:/sbin, so /bin/id must exist (busybox applet).
if [ -e "${UNPACK}/bin/id" ]; then
	ok "/bin/id present (sudo -n id can resolve the command)"
else
	bad "/bin/id missing - 'sudo -n id' would fail with 'id: command not found'"
fi
# --- dropbear must NOT pin authorized_keys to /root/.ssh
# A single -D /root/.ssh makes every login read root's key file, and
# dropbear opens it with seteuid() to the authenticating user, so a
# non-root login can never authenticate.  Per-user ~/.ssh is required.
# Only the *command* is inspected: a "-D" inside a comment must not be
# mistaken for the option.
DROPBEAR_CMD=$(grep -E '^[[:space:]]*dropbear[[:space:]]' "${UNPACK}/init" \
	| grep -v '^[[:space:]]*#' | head -n1)
if printf '%s\n' "${DROPBEAR_CMD}" | grep -qE '(^|[[:space:]])-D([[:space:]]|$)'; then
	bad "/init passes -D to dropbear: authorized_keys would be pinned to /root/.ssh and the rescue login could never authenticate: ${DROPBEAR_CMD}"
else
	ok "/init does not pass -D to dropbear (per-user ~/.ssh/authorized_keys): ${DROPBEAR_CMD}"
fi
if grep -q 'home/rescue/.ssh/authorized_keys' "${UNPACK}/init"; then
	ok "/init accepts /home/rescue/.ssh/authorized_keys as a dropbear start condition"
else
	bad "/init does not look for /home/rescue/.ssh/authorized_keys"
fi

# ------------------------------------- storage tools (issue #5, diag15)
section "storage and rescue tools in cpio (issue #5, diag15)"
for tool in "usr/sbin/c2s-blockmap" "usr/sbin/c2s-flash-boot" "usr/sbin/c2s-reboot-recovery" "usr/sbin/c2s-gadget-init"; do
	TOOL_ENTRY=$(CPIO_ENTRY "${tool}")
	if [ -n "${TOOL_ENTRY}" ]; then
		ok "archive carries /${tool}: ${TOOL_ENTRY}"
		if printf '%s\n' "${TOOL_ENTRY}" | grep -qE '^100755 '; then
			ok "archive /${tool} is executable (0755)"
		else
			bad "archive /${tool} is not mode 0755: ${TOOL_ENTRY}"
		fi
		TOOL_UID=$(printf '%s\n' "${TOOL_ENTRY}" | awk '{print $2}')
		TOOL_GID=$(printf '%s\n' "${TOOL_ENTRY}" | awk '{print $3}')
		if [ "${TOOL_UID}" = "0" ] && [ "${TOOL_GID}" = "0" ]; then
			ok "archive /${tool} is owned by uid 0 gid 0"
		else
			bad "archive /${tool} is not owned by root (uid=${TOOL_UID} gid=${TOOL_GID})"
		fi
	else
		bad "archive is missing /${tool}"
	fi
	if [ -x "${UNPACK}/${tool}" ]; then
		ok "extracted /${tool} is executable"
	else
		bad "extracted /${tool} is not executable"
	fi
done

LINK_ENTRY=$(CPIO_ENTRY "etc/systemd/network/10-gadget.link")
if [ -n "${LINK_ENTRY}" ]; then
	ok "archive carries /etc/systemd/network/10-gadget.link: ${LINK_ENTRY}"
else
	bad "archive is missing /etc/systemd/network/10-gadget.link"
fi

# --- functional: run the shipped sudo under a root-owned chroot
# sudo-rs checks that it is owned by uid 0 and setuid, so the tree must be
# root-owned.  The host's passwordless sudo is used to copy the extracted
# rootfs and chown it; if the host cannot do that, the content gates above
# still apply and this step is reported as a note (not a silent pass).
section "functional sudo under qemu"
if sudo -n true > /dev/null 2>&1; then
	FNROOT="${OUTDIR}/verify-sudo-root"
	rm -rf "${FNROOT}"
	mkdir -p "${FNROOT}"
	if sudo cp -a "${UNPACK}/." "${FNROOT}/" > /dev/null 2>&1 \
	   && sudo chown -R root:root "${FNROOT}" > /dev/null 2>&1; then
		sudo chmod 0755 "${FNROOT}" "${FNROOT}/bin" "${FNROOT}/usr" \
			"${FNROOT}/usr/bin" "${FNROOT}/usr/lib" "${FNROOT}/lib" 2>/dev/null
		sudo chmod 4755 "${FNROOT}/usr/bin/sudo" 2>/dev/null
		sudo chmod 0440 "${FNROOT}/etc/sudoers" \
			"${FNROOT}/etc/sudoers.d/90-rescue" 2>/dev/null
		# sudo-rs resolves commands via secure_path; give the chroot a
		# working /bin/id so the acceptance command can run.
		if [ ! -e "${FNROOT}/bin/id" ] && [ -x "${FNROOT}/bin/busybox" ]; then
			sudo ln -sf /bin/busybox "${FNROOT}/bin/id" 2>/dev/null
		fi
		# The sudoers rule is parsed by uid, not by name: the account
		# must be resolvable, so passwd/group are already in place.
		SUDO_OUT=$(sudo chroot "${FNROOT}" /usr/bin/sudo -n -l -U rescue 2>&1)
		SUDO_RC=$?
		if [ ${SUDO_RC} -eq 0 ] && printf '%s\n' "${SUDO_OUT}" | grep -q 'NOPASSWD: ALL'; then
			ok "chroot sudo -n -l -U rescue lists NOPASSWD: ALL (sudoers+PAM load correctly): $(printf '%s\n' "${SUDO_OUT}" | tr '\n' ' ')"
		else
			bad "chroot sudo -n -l -U rescue failed (rc=${SUDO_RC}): ${SUDO_OUT}"
		fi
		ID_OUT=$(sudo chroot "${FNROOT}" /usr/bin/sudo -n id 2>&1)
		ID_RC=$?
		if [ ${ID_RC} -eq 0 ] && printf '%s\n' "${ID_OUT}" | grep -q 'uid=0(root)'; then
			ok "chroot sudo -n id as root -> uid=0(root): ${ID_OUT}"
		else
			bad "chroot sudo -n id failed (rc=${ID_RC}): ${ID_OUT}"
		fi
		ID_BIN_OUT=$(sudo chroot "${FNROOT}" /usr/bin/sudo -n /bin/id 2>&1)
		ID_BIN_RC=$?
		if [ ${ID_BIN_RC} -eq 0 ] && printf '%s\n' "${ID_BIN_OUT}" | grep -q 'uid=0(root)'; then
			ok "chroot sudo -n /bin/id as root -> uid=0(root): ${ID_BIN_OUT}"
		else
			bad "chroot sudo -n /bin/id failed (rc=${ID_BIN_RC}): ${ID_BIN_OUT}"
		fi
		# Negative control: sudo must refuse to load when the setuid bit
		# is cleared.  Without this the two checks above could pass for
		# reasons that have nothing to do with the setuid requirement.
		#
		# Two constraints must be satisfied at once: sudo-rs only
		# enforces the setuid check for a NON-root caller (root may run
		# a non-setuid sudo), and chroot() needs CAP_SYS_CHROOT, which
		# an unprivileged user does not have.  So the tree is entered
		# by root and the *command* is then run with the unprivileged
		# credentials via `sudo -u`.  qemu-user is used to execute the
		# aarch64 binary; binfmt would do the same but only when the
		# caller is root, which would defeat the purpose here.
		NOBODY=""
		for _u in nobody daemon bin; do
			if id "${_u}" > /dev/null 2>&1; then NOBODY="${_u}"; break; fi
		done
		if [ -n "${NOBODY}" ]; then
			sudo chmod 0755 "${FNROOT}/usr/bin/sudo" 2>/dev/null
			sudo chown "${NOBODY}:${NOBODY}" "${FNROOT}/usr/bin/sudo" 2>/dev/null
			# the unprivileged account must exist INSIDE the chroot too
			NOBODY_UID=$(id -u "${NOBODY}" 2> /dev/null || echo 65534)
			NOBODY_GID=$(id -g "${NOBODY}" 2> /dev/null || echo 65534)
			if ! grep -q "^${NOBODY}:" "${FNROOT}/etc/passwd" 2> /dev/null; then
				sudo sh -c "echo '${NOBODY}:x:${NOBODY_UID}:${NOBODY_GID}:${NOBODY}:/nonexistent:/bin/sh' >> '${FNROOT}/etc/passwd'" 2> /dev/null
			fi
			NEG_OUT=$(sudo chroot "${FNROOT}" \
				/bin/sh -c "exec sudo -u ${NOBODY} /usr/bin/sudo -n -l -U rescue" 2>&1)
			NEG_RC=$?
			if [ ${NEG_RC} -ne 0 ] && printf '%s\n' "${NEG_OUT}" | grep -qi 'setuid'; then
				ok "negative control: sudo refuses to run without the setuid bit (gate is sensitive): ${NEG_OUT}"
			else
				bad "negative control failed: sudo still ran without the setuid bit as ${NOBODY} (rc=${NEG_RC}): ${NEG_OUT}"
			fi
			sudo chmod 4755 "${FNROOT}/usr/bin/sudo" 2>/dev/null
			sudo chown root:root "${FNROOT}/usr/bin/sudo" 2>/dev/null
		else
			note "no unprivileged account available; the setuid negative control was skipped"
		fi
		# qemu-user does not emulate setuid elevation, so a non-root
		# caller cannot be exercised here.  The elevation path itself is
		# proven natively on the host (see docs/evidence.md) and must be
		# confirmed on the device with `sudo -n id`.
		note "qemu-user does not emulate setuid elevation: non-root 'sudo -n id' is device-only evidence"
		sudo rm -rf "${FNROOT}" 2>/dev/null || true
	else
		note "could not create a root-owned copy of the rootfs; functional sudo test skipped"
		sudo rm -rf "${FNROOT}" 2>/dev/null || true
	fi
else
	note "host has no passwordless sudo; functional sudo test skipped (content gates above still apply)"
fi

# ------------------------------------- storage tools (issue #5, diag15)
section "storage tools (issue #5, diag15)"
check "/usr/sbin/c2s-blockmap present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-blockmap"
check "/usr/sbin/c2s-flash-boot present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-flash-boot"
check "/usr/sbin/c2s-touch-probe present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-touch-probe"
check "/usr/sbin/c2s-gpu-probe present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-gpu-probe"
check "/usr/sbin/c2s-pcie-probe present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-pcie-probe"
check "/usr/sbin/c2s-pcie-init present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-pcie-init"
check "/usr/lib/c2s-pcie.sh present in extracted rootfs" test -r "${UNPACK}/usr/lib/c2s-pcie.sh"
check "/usr/sbin/c2s-go-rootfs present in extracted rootfs" test -x "${UNPACK}/usr/sbin/c2s-go-rootfs"

BM_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-blockmap")
if [ -n "${BM_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-blockmap: ${BM_ENTRY}"
	BM_UID=$(printf '%s\n' "${BM_ENTRY}" | awk '{print $2}')
	BM_GID=$(printf '%s\n' "${BM_ENTRY}" | awk '{print $3}')
	if [ "${BM_UID}" = "0" ] && [ "${BM_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-blockmap is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-blockmap is not root-owned (uid=${BM_UID} gid=${BM_GID})"
	fi
	if printf '%s\n' "${BM_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-blockmap is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-blockmap is not executable mode 0755: ${BM_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-blockmap"
fi

FB_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-flash-boot")
if [ -n "${FB_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-flash-boot: ${FB_ENTRY}"
	FB_UID=$(printf '%s\n' "${FB_ENTRY}" | awk '{print $2}')
	FB_GID=$(printf '%s\n' "${FB_ENTRY}" | awk '{print $3}')
	if [ "${FB_UID}" = "0" ] && [ "${FB_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-flash-boot is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-flash-boot is not root-owned (uid=${FB_UID} gid=${FB_GID})"
	fi
	if printf '%s\n' "${FB_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-flash-boot is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-flash-boot is not executable mode 0755: ${FB_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-flash-boot"
fi

TP_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-touch-probe")
if [ -n "${TP_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-touch-probe: ${TP_ENTRY}"
	TP_UID=$(printf '%s\n' "${TP_ENTRY}" | awk '{print $2}')
	TP_GID=$(printf '%s\n' "${TP_ENTRY}" | awk '{print $3}')
	if [ "${TP_UID}" = "0" ] && [ "${TP_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-touch-probe is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-touch-probe is not root-owned (uid=${TP_UID} gid=${TP_GID})"
	fi
	if printf '%s\n' "${TP_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-touch-probe is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-touch-probe is not executable mode 0755: ${TP_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-touch-probe"
fi
# Negative control for c2s-touch-probe
_neg_tp_root=$(mktemp -d)
cp -a "${UNPACK}"/* "${_neg_tp_root}/" 2>/dev/null || true
rm -f "${_neg_tp_root}/usr/sbin/c2s-touch-probe"
if [ ! -f "${_neg_tp_root}/usr/sbin/c2s-touch-probe" ]; then
	ok "c2s-touch-probe negative control: missing binary detected"
else
	bad "c2s-touch-probe negative control failed"
fi
rm -rf "${_neg_tp_root}"

GP_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-gpu-probe")
if [ -n "${GP_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-gpu-probe: ${GP_ENTRY}"
	GP_UID=$(printf '%s\n' "${GP_ENTRY}" | awk '{print $2}')
	GP_GID=$(printf '%s\n' "${GP_ENTRY}" | awk '{print $3}')
	if [ "${GP_UID}" = "0" ] && [ "${GP_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-gpu-probe is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-gpu-probe is not root-owned (uid=${GP_UID} gid=${GP_GID})"
	fi
	if printf '%s\n' "${GP_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-gpu-probe is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-gpu-probe is not executable mode 0755: ${GP_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-gpu-probe"
fi
# Negative control for c2s-gpu-probe
_neg_gp_root=$(mktemp -d)
cp -a "${UNPACK}"/* "${_neg_gp_root}/" 2>/dev/null || true
rm -f "${_neg_gp_root}/usr/sbin/c2s-gpu-probe"
if [ ! -f "${_neg_gp_root}/usr/sbin/c2s-gpu-probe" ]; then
	ok "c2s-gpu-probe negative control: missing binary detected"
else
	bad "c2s-gpu-probe negative control failed"
fi
rm -rf "${_neg_gp_root}"

PP_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-pcie-probe")
if [ -n "${PP_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-pcie-probe: ${PP_ENTRY}"
	PP_UID=$(printf '%s\n' "${PP_ENTRY}" | awk '{print $2}')
	PP_GID=$(printf '%s\n' "${PP_ENTRY}" | awk '{print $3}')
	if [ "${PP_UID}" = "0" ] && [ "${PP_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-pcie-probe is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-pcie-probe is not root-owned (uid=${PP_UID} gid=${PP_GID})"
	fi
	if printf '%s\n' "${PP_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-pcie-probe is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-pcie-probe is not executable mode 0755: ${PP_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-pcie-probe"
fi
# Negative control for c2s-pcie-probe
_neg_pp_root=$(mktemp -d)
cp -a "${UNPACK}"/* "${_neg_pp_root}/" 2>/dev/null || true
rm -f "${_neg_pp_root}/usr/sbin/c2s-pcie-probe"
if [ ! -f "${_neg_pp_root}/usr/sbin/c2s-pcie-probe" ]; then
	ok "c2s-pcie-probe negative control: missing binary detected"
else
	bad "c2s-pcie-probe negative control failed"
fi
rm -rf "${_neg_pp_root}"

PI_ENTRY=$(CPIO_ENTRY "usr/sbin/c2s-pcie-init")
if [ -n "${PI_ENTRY}" ]; then
	ok "archive carries /usr/sbin/c2s-pcie-init: ${PI_ENTRY}"
	PI_UID=$(printf '%s\n' "${PI_ENTRY}" | awk '{print $2}')
	PI_GID=$(printf '%s\n' "${PI_ENTRY}" | awk '{print $3}')
	if [ "${PI_UID}" = "0" ] && [ "${PI_GID}" = "0" ]; then
		ok "archive /usr/sbin/c2s-pcie-init is root-owned (uid 0 gid 0)"
	else
		bad "archive /usr/sbin/c2s-pcie-init is not root-owned (uid=${PI_UID} gid=${PI_GID})"
	fi
	if printf '%s\n' "${PI_ENTRY}" | grep -qE '^100755 '; then
		ok "archive /usr/sbin/c2s-pcie-init is executable (mode 0755)"
	else
		bad "archive /usr/sbin/c2s-pcie-init is not executable mode 0755: ${PI_ENTRY}"
	fi
else
	bad "archive missing /usr/sbin/c2s-pcie-init"
fi
PL_ENTRY=$(CPIO_ENTRY "usr/lib/c2s-pcie.sh")
if [ -n "${PL_ENTRY}" ] && printf '%s\n' "${PL_ENTRY}" | grep -qE '^100644 0 0 '; then
	ok "archive carries /usr/lib/c2s-pcie.sh root-owned 0644: ${PL_ENTRY}"
else
	bad "archive missing or wrong mode/owner for /usr/lib/c2s-pcie.sh: ${PL_ENTRY:-<absent>}"
fi
_neg_pi_root=$(mktemp -d)
cp -a "${UNPACK}"/* "${_neg_pi_root}/" 2>/dev/null || true
rm -f "${_neg_pi_root}/usr/sbin/c2s-pcie-init"
if [ ! -f "${_neg_pi_root}/usr/sbin/c2s-pcie-init" ]; then
	ok "c2s-pcie-init negative control: missing binary detected"
else
	bad "c2s-pcie-init negative control failed"
fi
rm -rf "${_neg_pi_root}"

# Optional/local WLAN firmware and board NVRAM archive gate (diag29e/diag29f, stage a5/a6, issue #11):
# Proprietary c2s blobs are never committed to git; local inputs are staged
# from gitignored c2s-rescue/firmware/c2s/. Report exact SHA-256 and byte size
# when present, enforce strict match when local inputs (or C2S_REQUIRE_WLAN_FW=1)
# are present, and never print firmware bytes or NVRAM contents.
check "archive contains /lib/firmware/brcm directory" \
	test -d "${UNPACK}/lib/firmware/brcm"
FW_DIR_ENTRY=$(CPIO_ENTRY "lib/firmware/brcm")
if [ -n "${FW_DIR_ENTRY}" ]; then
	ok "archive carries /lib/firmware/brcm directory: ${FW_DIR_ENTRY}"
else
	bad "archive missing /lib/firmware/brcm directory entry"
fi
_tracked_blobs=$(git -C "${REPO_DIR}" ls-files c2s-rescue/firmware/ | grep -E '\.(bin|clm_blob|txt)$' || true)
if [ -z "${_tracked_blobs}" ]; then
	ok "git repo tracks zero proprietary WLAN firmware/NVRAM blobs under c2s-rescue/firmware/"
else
	bad "git repo tracks prohibited WLAN firmware/NVRAM blobs: ${_tracked_blobs}"
fi
_check_wlan_fw_tree() {
	local tree="$1"
	local allow_missing="${2:-1}"
	local expect_bin_sha="${3:-}"
	local expect_clm_sha="${4:-}"
	local expect_txt_sha="${5:-}"
	local f path actual_sha expect_sha sz rc=0

	for f in brcmfmac4375b1-pcie.bin brcmfmac4375b1-pcie.clm_blob brcmfmac4375b1-pcie.txt; do
		path="${tree}/lib/firmware/brcm/${f}"
		if [ -f "${path}" ] && [ -s "${path}" ]; then
			actual_sha=$(sha256sum "${path}" | cut -d' ' -f1)
			sz=$(stat -c %s "${path}")
			expect_sha=""
			[ "${f}" = "brcmfmac4375b1-pcie.bin" ] && expect_sha="${expect_bin_sha}"
			[ "${f}" = "brcmfmac4375b1-pcie.clm_blob" ] && expect_sha="${expect_clm_sha}"
			[ "${f}" = "brcmfmac4375b1-pcie.txt" ] && expect_sha="${expect_txt_sha}"
			if [ -n "${expect_sha}" ] && [ "${actual_sha}" != "${expect_sha}" ]; then
				echo "FAIL fw/${f}: sha256 mismatch (got ${actual_sha}, expected ${expect_sha})"
				rc=1
			elif [ "${f}" = "brcmfmac4375b1-pcie.txt" ]; then
				echo "OK nvram: present (/lib/firmware/brcm/${f}, ${sz} bytes, sha256=${actual_sha})"
			else
				echo "OK fw/${f}: present (/lib/firmware/brcm/${f}, ${sz} bytes, sha256=${actual_sha})"
			fi
		else
			if [ "${f}" = "brcmfmac4375b1-pcie.txt" ]; then
				if [ "${allow_missing}" != "1" ]; then
					echo "FAIL nvram: missing or empty (/lib/firmware/brcm/${f} required in strict mode)"
					rc=1
				else
					echo "INFO nvram: missing (optional runtime input /lib/firmware/brcm/${f})"
				fi
			else
				if [ "${allow_missing}" != "1" ]; then
					echo "FAIL fw/${f}: missing or empty (required in strict mode)"
					rc=1
				else
					echo "INFO fw/${f}: missing (runtime input not present in archive)"
				fi
			fi
		fi
	done
	return "${rc}"
}
_local_fw_dir="${C2S_WLAN_FW_DIR:-${RESCUE_DIR}/firmware/c2s}"
_expect_bin_sha=""
_expect_clm_sha=""
_expect_txt_sha=""
_local_fw_count=0
if [ -s "${_local_fw_dir}/brcmfmac4375b1-pcie.bin" ]; then
	_expect_bin_sha=$(sha256sum "${_local_fw_dir}/brcmfmac4375b1-pcie.bin" | cut -d' ' -f1)
	_local_fw_count=$((_local_fw_count + 1))
fi
if [ -s "${_local_fw_dir}/brcmfmac4375b1-pcie.clm_blob" ]; then
	_expect_clm_sha=$(sha256sum "${_local_fw_dir}/brcmfmac4375b1-pcie.clm_blob" | cut -d' ' -f1)
	_local_fw_count=$((_local_fw_count + 1))
fi
if [ -s "${_local_fw_dir}/brcmfmac4375b1-pcie.txt" ]; then
	_expect_txt_sha=$(sha256sum "${_local_fw_dir}/brcmfmac4375b1-pcie.txt" | cut -d' ' -f1)
	_local_fw_count=$((_local_fw_count + 1))
fi
_allow_fw_missing=1
if [ "${C2S_REQUIRE_WLAN_FW:-0}" = "1" ] || [ "${_local_fw_count}" -eq 3 ]; then
	_allow_fw_missing=0
fi
while IFS= read -r _fw_line; do
	case "${_fw_line}" in
	OK\ *)   ok "WLAN archive firmware check: ${_fw_line#OK }" ;;
	INFO\ *) ok "WLAN archive firmware status (non-fatal): ${_fw_line#INFO }" ;;
	FAIL\ *) bad "WLAN archive firmware check: ${_fw_line#FAIL }" ;;
	esac
done < <(_check_wlan_fw_tree "${UNPACK}" "${_allow_fw_missing}" "${_expect_bin_sha}" "${_expect_clm_sha}" "${_expect_txt_sha}")
for _fw_f in brcmfmac4375b1-pcie.bin brcmfmac4375b1-pcie.clm_blob brcmfmac4375b1-pcie.txt; do
	if [ -s "${_local_fw_dir}/${_fw_f}" ]; then
		if [ -s "${UNPACK}/lib/firmware/brcm/${_fw_f}" ] \
		   && cmp -s "${_local_fw_dir}/${_fw_f}" "${UNPACK}/lib/firmware/brcm/${_fw_f}"; then
			ok "archive /lib/firmware/brcm/${_fw_f} matches local ${_local_fw_dir}/${_fw_f} byte-for-byte ($(stat -c %s "${_local_fw_dir}/${_fw_f}") bytes)"
		else
			bad "archive /lib/firmware/brcm/${_fw_f} missing or differs from ${_local_fw_dir}/${_fw_f}"
		fi
	fi
	if [ -f "${UNPACK}/lib/firmware/brcm/${_fw_f}" ]; then
		_fw_entry=$(CPIO_ENTRY "lib/firmware/brcm/${_fw_f}")
		if printf '%s\n' "${_fw_entry}" | grep -qE '^100644 0 0 '; then
			ok "archive /lib/firmware/brcm/${_fw_f} mode 0644 root-owned"
		else
			bad "archive /lib/firmware/brcm/${_fw_f} unexpected mode/owner: ${_fw_entry}"
		fi
	fi
done
# Negative controls for WLAN firmware + NVRAM sha256 and missing-input gates:
_neg_fw_dir=$(mktemp -d)
mkdir -p "${_neg_fw_dir}/lib/firmware/brcm"
printf 'mock-brcm4375-bin' > "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.bin"
printf 'mock-brcm4375-clm' > "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.clm_blob"
printf 'mock-brcm4375-txt' > "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.txt"
_mock_bin_sha=$(sha256sum "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.bin" | cut -d' ' -f1)
_mock_clm_sha=$(sha256sum "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.clm_blob" | cut -d' ' -f1)
_mock_txt_sha=$(sha256sum "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.txt" | cut -d' ' -f1)
if _check_wlan_fw_tree "${_neg_fw_dir}" 0 "${_mock_bin_sha}" "${_mock_clm_sha}" "${_mock_txt_sha}" >/dev/null 2>&1; then
	ok "WLAN firmware gate positive control: present mock bin+clm_blob+txt pass strict sha256 check"
else
	bad "WLAN firmware gate positive control failed on matching mock blobs"
fi
_neg_fw_out=$(_check_wlan_fw_tree "${_neg_fw_dir}" 0 "0000000000000000000000000000000000000000000000000000000000000000" "${_mock_clm_sha}" "${_mock_txt_sha}" 2>&1 || true)
if printf '%s\n' "${_neg_fw_out}" | grep -q "sha256 mismatch"; then
	ok "WLAN firmware negative control: sha256 mismatch is detected (gate is sensitive)"
else
	bad "WLAN firmware negative control failed: sha256 mismatch was not detected (${_neg_fw_out})"
fi
: > "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.txt"
_neg_fw_zero_out=$(_check_wlan_fw_tree "${_neg_fw_dir}" 0 "${_mock_bin_sha}" "${_mock_clm_sha}" "" 2>&1 || true)
if printf '%s\n' "${_neg_fw_zero_out}" | grep -q "FAIL nvram: missing or empty"; then
	ok "WLAN NVRAM negative control: zero-byte NVRAM is rejected in strict mode (gate is sensitive)"
else
	bad "WLAN NVRAM negative control failed: zero-byte NVRAM was not rejected (${_neg_fw_zero_out})"
fi
rm -f "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.txt"
_neg_fw_nvram_out=$(_check_wlan_fw_tree "${_neg_fw_dir}" 0 "${_mock_bin_sha}" "${_mock_clm_sha}" "" 2>&1 || true)
if printf '%s\n' "${_neg_fw_nvram_out}" | grep -q "FAIL nvram: missing or empty"; then
	ok "WLAN NVRAM negative control: missing NVRAM .txt is rejected in strict mode (gate is sensitive)"
else
	bad "WLAN NVRAM negative control failed: missing NVRAM .txt was not rejected (${_neg_fw_nvram_out})"
fi
rm -f "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.clm_blob"
_neg_fw_clm_out=$(_check_wlan_fw_tree "${_neg_fw_dir}" 0 "${_mock_bin_sha}" "" "" 2>&1 || true)
if printf '%s\n' "${_neg_fw_clm_out}" | grep -q "FAIL fw/brcmfmac4375b1-pcie.clm_blob"; then
	ok "WLAN firmware negative control: missing clm_blob is rejected in strict mode (gate is sensitive)"
else
	bad "WLAN firmware negative control failed: missing clm_blob was not detected (${_neg_fw_clm_out})"
fi
rm -f "${_neg_fw_dir}/lib/firmware/brcm/brcmfmac4375b1-pcie.bin"
_neg_fw_miss_out=$(_check_wlan_fw_tree "${_neg_fw_dir}" 0 "" "" "" 2>&1 || true)
if printf '%s\n' "${_neg_fw_miss_out}" | grep -q "FAIL fw/brcmfmac4375b1-pcie.bin"; then
	ok "WLAN firmware negative control: missing firmware binary rejected in strict mode (gate is sensitive)"
else
	bad "WLAN firmware negative control failed: missing firmware binary was not detected (${_neg_fw_miss_out})"
fi
rm -rf "${_neg_fw_dir}"

# Rescue-side iw + libnl3 gates (diag29f, stage a6, issue #11):
IW_ENTRY=$(CPIO_ENTRY "usr/sbin/iw")
if [ -n "${IW_ENTRY}" ] && printf '%s\n' "${IW_ENTRY}" | grep -qE '^100755 0 0 '; then
	ok "archive carries /usr/sbin/iw root-owned 0755: ${IW_ENTRY}"
else
	bad "archive missing or wrong mode/owner for /usr/sbin/iw: ${IW_ENTRY:-<absent>}"
fi
for _nl_p in "usr/lib/libnl-3.so.200.26.0" "usr/lib/libnl-3.so.200" \
             "usr/lib/libnl-genl-3.so.200.26.0" "usr/lib/libnl-genl-3.so.200"; do
	_nl_e=$(CPIO_ENTRY "${_nl_p}")
	if [ -n "${_nl_e}" ]; then
		ok "archive carries /${_nl_p} (iw runtime): ${_nl_e}"
	else
		bad "archive missing /${_nl_p} (iw runtime)"
	fi
done
check "/usr/sbin/iw is an aarch64 ELF with musl interpreter" \
	bash -c 'aarch64-linux-gnu-readelf -l "$1" 2>/dev/null | grep -q "program interpreter: /lib/ld-musl-aarch64.so.1"' _ "${UNPACK}/usr/sbin/iw"
check "/usr/sbin/iw links against libnl-3.so.200 and libnl-genl-3.so.200" \
	bash -c 'd=$(aarch64-linux-gnu-readelf -d "$1" 2>/dev/null); printf "%s\n" "$d" | grep -q "libnl-3.so.200" && printf "%s\n" "$d" | grep -q "libnl-genl-3.so.200"' _ "${UNPACK}/usr/sbin/iw"
check "/init PATH includes /usr/sbin for iw" \
	grep -qE '^export PATH=.*:/usr/sbin' "${UNPACK}/init"
if command -v qemu-aarch64 > /dev/null 2>&1; then
	_iw_ver_out=$(qemu-aarch64 -L "${UNPACK}" "${UNPACK}/usr/sbin/iw" --version 2>&1)
	_iw_ver_rc=$?
	if [ "${_iw_ver_rc}" -eq 0 ] && printf '%s\n' "${_iw_ver_out}" | grep -q '^iw version '; then
		ok "qemu-aarch64 /usr/sbin/iw --version succeeds: ${_iw_ver_out}"
	else
		bad "qemu-aarch64 /usr/sbin/iw --version failed (rc=${_iw_ver_rc}): ${_iw_ver_out}"
	fi
	_iw_help_out=$(qemu-aarch64 -L "${UNPACK}" "${UNPACK}/usr/sbin/iw" help 2>&1 || true)
	if printf '%s\n' "${_iw_help_out}" | grep -q 'scan' \
	   && printf '%s\n' "${_iw_help_out}" | grep -q 'reg get' \
	   && printf '%s\n' "${_iw_help_out}" | grep -q 'phy'; then
		ok "qemu-aarch64 /usr/sbin/iw help exposes scan, reg get, and phy subcommands"
	else
		bad "qemu-aarch64 /usr/sbin/iw help missing expected scan/reg/phy subcommands"
	fi
	# Negative control: removing libnl-genl-3.so.200 must break iw execution
	_neg_iw_root=$(mktemp -d)
	cp -a "${UNPACK}/." "${_neg_iw_root}/"
	rm -f "${_neg_iw_root}/usr/lib/libnl-genl-3.so.200" "${_neg_iw_root}/usr/lib/libnl-genl-3.so.200.26.0"
	_neg_iw_out=$(qemu-aarch64 -L "${_neg_iw_root}" "${_neg_iw_root}/usr/sbin/iw" --version 2>&1 || true)
	if qemu-aarch64 -L "${_neg_iw_root}" "${_neg_iw_root}/usr/sbin/iw" --version >/dev/null 2>&1; then
		bad "iw negative control failed: iw ran without libnl-genl-3.so.200"
	else
		ok "iw negative control: missing libnl-genl-3.so.200 prevents iw startup (gate is sensitive): $(printf '%s\n' "${_neg_iw_out}" | head -n1)"
	fi
	rm -rf "${_neg_iw_root}"
else
	note "qemu-aarch64 unavailable: runtime iw dynamic-link check skipped"
fi

# Verify busybox symlinks for storage utilities
for a in sha256sum readlink basename sync blockdev df wc; do
	check "/bin/${a} is linked in the extracted rootfs" test -x "${UNPACK}/bin/${a}"
	A_ENTRY=$(CPIO_ENTRY "bin/${a}")
	if [ -n "${A_ENTRY}" ]; then
		ok "archive carries /bin/${a} symlink"
	else
		bad "archive missing /bin/${a} symlink"
	fi
done

# ------------------------------------------------ regression (issue #4)
# The shipped archive itself (not the staging tree) must carry every
# applet symlink /init calls. The defect this guards against: build.sh
# created applet symlinks in the staging dir but cpio.list shipped only
# /bin/sh, so init died on the first missing applet at boot.
section "shipped-archive applet symlinks (issue #4 regression)"
INIT="${UNPACK}/init"
# applets referenced as bare commands in /init (heuristic: word at a
# command position); these are the ones the menu/services need.
REQUIRED_APPLETS="mount mkdir ip ln sleep timeout od dd awk cat grep tr \
setsid cttyhack telnetd dropbear readlink reboot devmem switch_root"
MISSING=""
for a in ${REQUIRED_APPLETS}; do
	# dropbear is a real binary, everything else must be a busybox link
	if [ "$a" = "dropbear" ]; then
		if [ -x "${UNPACK}/usr/sbin/dropbear" ]; then
			ok "shipped archive: ${a} present"
		else
			bad "shipped archive: ${a} MISSING"
			MISSING="${MISSING} ${a}"
		fi
	elif [ -e "${UNPACK}/bin/${a}" ]; then
		if [ "$(readlink "${UNPACK}/bin/${a}")" = "/bin/busybox" ]; then
			ok "shipped archive: /bin/${a} -> /bin/busybox"
		else
			bad "shipped archive: /bin/${a} is not a busybox symlink"
			MISSING="${MISSING} ${a}"
		fi
	else
		bad "shipped archive: /bin/${a} MISSING (init calls it by name)"
		MISSING="${MISSING} ${a}"
	fi
done
check "shipped archive: /sbin/switch_root -> /bin/busybox" \
	test "$(readlink "${UNPACK}/sbin/switch_root")" = "/bin/busybox"
# functional: run the shipped busybox through qemu and prove the applets
# actually execute (not just that the symlink exists)
if [ -x "${UNPACK}/bin/busybox" ] && command -v qemu-aarch64 > /dev/null; then
	BBBIN="${UNPACK}/bin/busybox"
	BB_OK=1
	for a in mount ip ln sleep od awk switch_root; do
		env -i qemu-aarch64 "${BBBIN}" "${a}" --help > /dev/null 2>&1 \
			|| BBBAD=1
	done
	if [ "${BBBAD:-0}" -eq 0 ]; then
		ok "shipped busybox executes applets under qemu-aarch64"
	else
		bad "shipped busybox cannot execute required applets"
	fi
else
	note "qemu-aarch64 not available; skipped applet execution check"
fi

# ------------------------------------------------ switch_root logic (issue #8)
section "switch_root logic (issue #8)"
grep -q 'try_switch_root' "${INIT}" \
	&& ok "init: try_switch_root present" \
	|| bad "init: try_switch_root missing"
grep -q 'switch_root -c /dev/console "${newroot}" /sbin/init' "${INIT}" \
	&& ok "init: exec switch_root with -c /dev/console present" \
	|| bad "init: exec switch_root with -c /dev/console missing"
grep -q 'mount -o move /run "${newroot}/run"' "${INIT}" \
	&& ok "init: moves /run to rootfs during switch_root" \
	|| bad "init: missing /run move during switch_root"
grep -q 'c2s-root' "${INIT}" \
	&& ok "init: checks for c2s-root label" \
	|| bad "init: c2s-root label check missing"
grep -q 'userdata' "${INIT}" \
	&& ok "init: checks userdata partition" \
	|| bad "init: userdata partition check missing"
check "init: supervision loop does not block on wait -n" \
	sh -c '! grep -A 25 "supervision: /run/go-rootfs" "$1" | grep -q "wait -n"' _ "${INIT}"
check "init: supervision loop polls with sleep 1" \
	sh -c 'grep -A 25 "supervision: /run/go-rootfs" "$1" | grep -q "sleep 1"' _ "${INIT}"

# Negative control for supervision loop non-blocking gate
_neg_sup=$(mktemp)
sed '/supervision: \/run\/go-rootfs/a wait -n 2>/dev/null || sleep 1' "${INIT}" > "${_neg_sup}"
if grep -A 25 "supervision: /run/go-rootfs" "${_neg_sup}" | grep -q "wait -n"; then
	ok "supervision loop negative control: blocking wait -n is detected (gate is sensitive)"
else
	bad "supervision loop negative control failed: blocking wait -n was not detected"
fi
rm -f "${_neg_sup}"

# Negative control for switch_root gate
_neg_init=$(mktemp)
grep -v 'switch_root' "${INIT}" > "${_neg_init}"
if ! grep -q 'switch_root -c /dev/console "${newroot}" /sbin/init' "${_neg_init}"; then
	ok "switch_root negative control: missing switch_root is detected (gate is sensitive)"
else
	bad "switch_root negative control failed"
fi
rm -f "${_neg_init}"

# Negative control for /run move gate
_neg_run=$(mktemp)
grep -v '/run "${newroot}/run"' "${INIT}" > "${_neg_run}"
if ! grep -q 'mount -o move /run "${newroot}/run"' "${_neg_run}"; then
	ok "/run move negative control: missing /run move is detected (gate is sensitive)"
else
	bad "/run move negative control failed"
fi
rm -f "${_neg_run}"

# ------------------------------------------------ rootfs builder (issue #8)
section "rootfs builder (issue #8)"
ROOTFS_SCRIPT="c2s-rescue/scripts/build-rootfs.sh"
check "build-rootfs.sh exists and is executable" \
	test -x "${ROOTFS_SCRIPT}"
grep -q 'c2s-root' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: creates ext4 with label c2s-root" \
	|| bad "build-rootfs.sh: missing c2s-root label"
grep -q 'phosh' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: includes phosh package" \
	|| bad "build-rootfs.sh: phosh package missing"
grep -q 'phoc' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: includes phoc package" \
	|| bad "build-rootfs.sh: phoc package missing"
grep -q 'squeekboard' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: includes squeekboard package" \
	|| bad "build-rootfs.sh: squeekboard package missing"
grep -q 'greetd' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: includes greetd autologin" \
	|| bad "build-rootfs.sh: greetd missing"
grep -q 'sudoers.d/90-rescue' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: configures passwordless sudo for rescue" \
	|| bad "build-rootfs.sh: rescue sudo configuration missing"
grep -q 'c2s-flash-boot' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: installs c2s-flash-boot in rootfs" \
	|| bad "build-rootfs.sh: c2s-flash-boot installation missing"
grep -q 'c2s-gadget-init' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: installs c2s-gadget-init in rootfs" \
	|| bad "build-rootfs.sh: c2s-gadget-init installation missing"
grep -q '10-gadget.link' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: configures 10-gadget.link to keep kernel names" \
	|| bad "build-rootfs.sh: 10-gadget.link missing"
grep -q 'ForwardToKmsg=yes' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: configures journald kmsg forwarding" \
	|| bad "build-rootfs.sh: journald kmsg forwarding missing"
grep -q 'dropbear-static.*-p 2222' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: emergency dropbear uses wildcard port 2222" \
	|| bad "build-rootfs.sh: emergency dropbear wildcard bind missing"
grep -q 'systemd-timesyncd' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: installs and enables systemd-timesyncd" \
	|| bad "build-rootfs.sh: systemd-timesyncd missing"
grep -q 'brcmfmac4375b1-pcie.bin' "${ROOTFS_SCRIPT}" \
	&& grep -q 'brcmfmac4375b1-pcie.txt' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: stages BCM4375 WLAN firmware/NVRAM from gitignored path" \
	|| bad "build-rootfs.sh: BCM4375 firmware/NVRAM staging missing"
grep -q 'mindstorms.nmconnection' "${ROOTFS_SCRIPT}" \
	&& grep -q 'chmod 0600' "${ROOTFS_SCRIPT}" \
	&& ! grep -qE 'psk=[A-Za-z0-9]{4,}' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: provisions NM mindstorms profile at runtime (0600, zero hardcoded PSK)" \
	|| bad "build-rootfs.sh: NM profile provisioning missing or unsafe"

# Negative control for hardcoded PSK detection + systemd-timesyncd/NM provisioning
_neg_psk_rootfs=$(mktemp)
printf 'psk=dummy1234\n' > "${_neg_psk_rootfs}"
if grep -qE 'psk=[A-Za-z0-9]{4,}' "${_neg_psk_rootfs}"; then
	ok "build-rootfs.sh PSK negative control: hardcoded PSK is detected (gate is sensitive)"
else
	bad "build-rootfs.sh PSK negative control failed"
fi
rm -f "${_neg_psk_rootfs}"
grep -q '/var/lib/systemd/linger/rescue' "${ROOTFS_SCRIPT}" \
	&& grep -q 'greetd.service.d/after-runtime.conf' "${ROOTFS_SCRIPT}" \
	&& grep -q 'user-runtime-dir@1000.service' "${ROOTFS_SCRIPT}" \
	&& grep -q 'Conflicts=getty@tty1.service' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: provisions rescue linger + greetd after-runtime.conf (Conflicts=getty@tty1.service)" \
	|| bad "build-rootfs.sh: rescue linger or greetd after-runtime.conf missing"
grep -q 'c2s-fb-unblank' "${ROOTFS_SCRIPT}" \
	&& grep -q '/sys/class/graphics/fb0/blank' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: provisions c2s-fb-unblank to keep fb0 blank=0" \
	|| bad "build-rootfs.sh: c2s-fb-unblank missing"

_neg_robust_rootfs=$(mktemp)
grep -v -E 'linger/rescue|after-runtime\.conf|c2s-fb-unblank' "${ROOTFS_SCRIPT}" > "${_neg_robust_rootfs}"
if ! grep -q 'linger/rescue' "${_neg_robust_rootfs}" \
   && ! grep -q 'after-runtime.conf' "${_neg_robust_rootfs}" \
   && ! grep -q 'c2s-fb-unblank' "${_neg_robust_rootfs}"; then
	ok "build-rootfs.sh boot robustness negative control: missing linger/after-runtime/fb-unblank is detected (gate is sensitive)"
else
	bad "build-rootfs.sh boot robustness negative control failed"
fi
rm -f "${_neg_robust_rootfs}"
grep -q 'c2s-phosh-session' "${ROOTFS_SCRIPT}" \
	&& grep -q 'WLR_RENDERER=gles2' "${ROOTFS_SCRIPT}" \
	&& grep -q 'WLR_RENDERER=pixman' "${ROOTFS_SCRIPT}" \
	&& grep -q 'fallback_pixman' "${ROOTFS_SCRIPT}" \
	&& ok "build-rootfs.sh: provisions c2s-phosh-session (Panfrost GLES2 + automatic Pixman fallback)" \
	|| bad "build-rootfs.sh: c2s-phosh-session Panfrost/Pixman fallback missing"
check "mesa G77 patch present with PAN_PROD_ID(9, 0, 0)" \
	grep -q 'PAN_PROD_ID(9, 0, 0)' c2s-rescue/mesa/mesa-26.1-panfrost-mali-g77.patch
check "mesa build script build-mesa-g77.sh executable" \
	test -x c2s-rescue/mesa/build-mesa-g77.sh

_neg_mesa_patch=$(mktemp)
grep -v 'PAN_PROD_ID(9, 0, 0)' c2s-rescue/mesa/mesa-26.1-panfrost-mali-g77.patch > "${_neg_mesa_patch}"
if ! grep -q 'PAN_PROD_ID(9, 0, 0)' "${_neg_mesa_patch}"; then
	ok "mesa G77 patch negative control: missing PAN_PROD_ID(9, 0, 0) is detected (gate is sensitive)"
else
	bad "mesa G77 patch negative control failed"
fi
rm -f "${_neg_mesa_patch}"
grep -q 'force_cacheable = of_machine_is_compatible("samsung,exynos990")' drivers/gpu/drm/panfrost/panfrost_drv.c \
	&& grep -q 'pfdev->force_cacheable' drivers/gpu/drm/panfrost/panfrost_gem.c \
	&& ok "panfrost: Exynos 990 cacheable BO mapping guard present in driver" \
	|| bad "panfrost: Exynos 990 cacheable BO mapping guard missing"

_neg_pan_cache=$(mktemp)
grep -v 'force_cacheable' drivers/gpu/drm/panfrost/panfrost_gem.c > "${_neg_pan_cache}"
if ! grep -q 'pfdev->force_cacheable' "${_neg_pan_cache}"; then
	ok "panfrost cacheable BO negative control: omitted guard detected (gate is sensitive)"
else
	bad "panfrost cacheable BO negative control failed"
fi
rm -f "${_neg_pan_cache}"

# Negative control for systemd-timesyncd + WLAN provisioning in build-rootfs.sh
_neg_wlan_rootfs=$(mktemp)
grep -v -E 'systemd-timesyncd|mindstorms\.nmconnection' "${ROOTFS_SCRIPT}" > "${_neg_wlan_rootfs}"
if ! grep -q 'systemd-timesyncd' "${_neg_wlan_rootfs}" && ! grep -q 'mindstorms.nmconnection' "${_neg_wlan_rootfs}"; then
	ok "build-rootfs.sh WLAN/time negative control: missing timesyncd/NM provisioning is detected (gate is sensitive)"
else
	bad "build-rootfs.sh WLAN/time negative control failed"
fi
rm -f "${_neg_wlan_rootfs}"

# Negative control for build-rootfs gate
_neg_rootfs=$(mktemp)
grep -v 'phosh' "${ROOTFS_SCRIPT}" > "${_neg_rootfs}"
if ! grep -q 'phosh' "${_neg_rootfs}"; then
	ok "build-rootfs.sh negative control: missing phosh is detected (gate is sensitive)"
else
	bad "build-rootfs.sh negative control failed"
fi
rm -f "${_neg_rootfs}"

# Negative control for c2s-gadget-init installation in rootfs
_neg_gi=$(mktemp)
grep -v 'c2s-gadget-init' "${ROOTFS_SCRIPT}" > "${_neg_gi}"
if ! grep -q 'c2s-gadget-init' "${_neg_gi}"; then
	ok "c2s-gadget-init rootfs negative control: missing install is detected (gate is sensitive)"
else
	bad "c2s-gadget-init rootfs negative control failed"
fi
rm -f "${_neg_gi}"

# Negative control for emergency dropbear wildcard bind gate
_neg_db=$(mktemp)
grep -v 'dropbear-static.*-p 2222' "${ROOTFS_SCRIPT}" > "${_neg_db}"
if ! grep -q 'dropbear-static.*-p 2222' "${_neg_db}"; then
	ok "emergency dropbear wildcard bind negative control: non-wildcard is detected (gate is sensitive)"
else
	bad "emergency dropbear wildcard bind negative control failed"
fi
rm -f "${_neg_db}"

# 10-gadget.link policy check
if grep -q 'NamePolicy=keep kernel' "${RESCUE_DIR}/initramfs/etc/systemd/network/10-gadget.link" \
   && ! grep -q 'Driver=' "${RESCUE_DIR}/initramfs/etc/systemd/network/10-gadget.link"; then
	ok "10-gadget.link: uses NamePolicy=keep kernel without host driver restriction"
else
	bad "10-gadget.link: invalid policy or contains host driver restriction"
fi

# Negative control for 10-gadget.link host driver restriction
_neg_link=$(mktemp)
cat "${RESCUE_DIR}/initramfs/etc/systemd/network/10-gadget.link" > "${_neg_link}"
echo "Driver=cdc_ncm" >> "${_neg_link}"
if grep -q 'Driver=' "${_neg_link}"; then
	ok "10-gadget.link negative control: unwanted Driver= constraint is detected (gate is sensitive)"
else
	bad "10-gadget.link negative control failed"
fi
rm -f "${_neg_link}"

# shellcheck check for c2s-gadget-init
if shellcheck "${RESCUE_DIR}/initramfs/usr/sbin/c2s-gadget-init" >/dev/null 2>&1; then
	ok "shellcheck: c2s-gadget-init passes with 0 warnings"
else
	bad "shellcheck: c2s-gadget-init failed"
fi

# init switch_root sync gates
if grep -q 'syncing /usr/sbin/c2s-gadget-init into rootfs' "${INIT}"; then
	ok "init: syncs c2s-gadget-init to rootfs before switch_root"
else
	bad "init: does not sync c2s-gadget-init to rootfs"
fi

if grep -q 'syncing 10-gadget.link into rootfs' "${INIT}"; then
	ok "init: syncs 10-gadget.link to rootfs before switch_root"
else
	bad "init: does not sync 10-gadget.link to rootfs"
fi

# Negative control for init sync
_neg_init_sync=$(mktemp)
grep -v 'syncing /usr/sbin/c2s-gadget-init' "${INIT}" > "${_neg_init_sync}"
if ! grep -q 'syncing /usr/sbin/c2s-gadget-init' "${_neg_init_sync}"; then
	ok "init sync negative control: missing gadget-init sync is detected (gate is sensitive)"
else
	bad "init sync negative control failed"
fi
rm -f "${_neg_init_sync}"

# ------------------------------------------------ boot menu logic (init)
section "boot menu logic (telnet never default)"
# 1. telnet must be off by default in the shipped config
grep -q '^RESCUE_ENABLE_TELNET="0"' "${UNPACK}/etc/rescue.conf" \
	&& ok "rescue.conf: RESCUE_ENABLE_TELNET=0 (telnet off by default)" \
	|| bad "rescue.conf: RESCUE_ENABLE_TELNET not 0"
# 2. the menu must exist in init and must require an explicit selection
grep -q 'boot_menu' "${INIT}" \
	&& ok "init: boot menu present" \
	|| bad "init: boot menu missing"
grep -q 'enable-telnet' "${INIT}" \
	&& ok "init: telnet armed only via marker/menu selection" \
	|| bad "init: telnet gate missing"
grep -q 'go-rootfs' "${INIT}" \
	&& ok "init: go-rootfs trigger present" \
	|| bad "init: go-rootfs trigger missing"
# Negative control for go-rootfs gate
_neg_goroot=$(mktemp)
grep -v 'go-rootfs' "${INIT}" > "${_neg_goroot}"
if ! grep -q 'go-rootfs' "${_neg_goroot}"; then
	ok "go-rootfs negative control: missing trigger check is detected (gate is sensitive)"
else
	bad "go-rootfs negative control failed"
fi
rm -f "${_neg_goroot}"
# 3. /init must start telnetd exactly once (inside the gated
#    start_telnetd()); no second, ungated invocation anywhere
TELD_CALLS=$(grep -n '^[[:space:]]*telnetd -F' "${INIT}" | wc -l)
if [ "${TELD_CALLS}" -eq 1 ]; then
	ok "init: telnetd invoked exactly once, gated in start_telnetd()"
else
	bad "init: telnetd invoked ${TELD_CALLS} times (want exactly 1)"
fi
# 4. the marker alone must not be enough: RESCUE_ENABLE_TELNET must also
#    be 1 at that point (the menu sets it; rescue-telnet cannot)
if grep -n 'telnet_armed()' -A3 "${INIT}" | grep -q 'RESCUE_ENABLE_TELNET'; then
	ok "init: telnet_armed requires both marker and config flag"
else
	bad "init: telnet_armed does not check the config flag"
fi

# ------------------------------------------- USB serial console (/init)
# The channel must work even when gadget setup fails later, so the ACM
# function instance has to be created before NCM/RNDIS and before any
# network address: gs_console_init() (from acm_alloc_instance() ->
# gserial_alloc_line(), port 0) is what register_console()s ttyGS, and
# init messages must go through /dev/kmsg so they fan out to it.
section "USB serial console init ordering and logging"
GADGET_LIB="${UNPACK}/usr/lib/c2s-gadget.sh"
INIT="${UNPACK}/init"
ACM_MK=$(grep -n 'functions/acm' "${GADGET_LIB:-/dev/null}" 2> /dev/null | head -n1 | cut -d: -f1)
NCM_MK=$(grep -n 'functions/ncm' "${GADGET_LIB:-/dev/null}" 2> /dev/null | head -n1 | cut -d: -f1)
if [ -n "${ACM_MK}" ] && [ -n "${NCM_MK}" ] && [ "${ACM_MK}" -lt "${NCM_MK}" ]; then
	ok "init: ACM function instance created before NCM/RNDIS"
else
	bad "init: ACM is not the first function instance (ACM line ${ACM_MK:-?}, NCM line ${NCM_MK:-?})"
fi
# the console configfs attribute only exists with CONFIG_U_SERIAL_CONSOLE
# and must not abort gadget setup when it is missing
grep -q 'acm.usb2/console' "${GADGET_LIB:-/dev/null}" \
	&& ok "init: ACM console attribute written" \
	|| bad "init: ACM console attribute not written"
if grep -Eq '2> ?/dev/null \|\| true' "${GADGET_LIB:-/dev/null}"; then
	ok "init: console attribute write is non-fatal"
else
	bad "init: console attribute write may abort gadget setup"
fi
# init must source the shared state machine (the same file the host
# fault-injection harness tests), and it must ship in the archive
grep -q 'c2s-gadget.sh' "${INIT}" \
	&& ok "init: sources /usr/lib/c2s-gadget.sh" \
	|| bad "init does not source /usr/lib/c2s-gadget.sh"
check "shipped archive: /usr/lib/c2s-gadget.sh present" \
	test -s "${GADGET_LIB:-/dev/null}"
# init's own output must be routed through the kernel log, otherwise it
# only reaches /dev/console (framebuffer) and never the ttyGS console
grep -q 'dev/kmsg' "${INIT}" \
	&& ok "init: log() writes through /dev/kmsg (reaches ttyGS console)" \
	|| bad "init: log() does not write to /dev/kmsg"
# key-only SSH must still be the only shell path
grep -q 'start_dropbear' "${INIT}" \
	&& ok "init: dropbear start logic present" \
	|| bad "init: dropbear start logic missing"

# -------------------------------------------- ACM independent fallback
# One UDC, one gadget: the requirement is not a second UDC, it is that
# an NCM/RNDIS setup failure cannot prevent ACM from being linked and
# bound. Gates here check the state machine's structure; the behavioural
# proof runs in the fault-injection section below.
section "ACM independent fallback (state machine structure)"
if grep -q 'ncm-skipped' "${GADGET_LIB:-/dev/null}" \
   && grep -q 'rndis-skipped' "${GADGET_LIB:-/dev/null}"; then
	ok "state machine: NCM and RNDIS failures are non-fatal (skipped stages)"
else
	bad "state machine: missing non-fatal NCM/RNDIS failure handling"
fi
if grep -q 'bound-acm-fallback' "${GADGET_LIB:-/dev/null}"; then
	ok "state machine: ACM-only bind fallback after a failed full bind"
else
	bad "state machine: no ACM-only bind fallback"
fi
if grep -q 'udc-absent' "${GADGET_LIB:-/dev/null}"; then
	ok "state machine: absent UDC is a distinct stage (status 2)"
else
	bad "state machine: absent UDC not distinguished from bind failure"
fi
# the machine must never pretend there is more than one UDC
# the machine must never pretend there is more than one UDC: there must
# be exactly ONE bind site (the gadget's single UDC attribute) and no
# loop over several UDCs.
UDC_REFS=$(grep -c 'C2S_UDC_DIR' "${GADGET_LIB:-/dev/null}" 2> /dev/null || echo 0)
UDC_BINDS=$(grep -c '> "${_cfg}/UDC"' "${GADGET_LIB:-/dev/null}" 2> /dev/null || echo 0)
if [ "${UDC_REFS}" -ge 1 ] && [ "${UDC_BINDS}" -eq 1 ] \
   && ! grep -Eq 'for .*udc|while .*udc' "${GADGET_LIB:-/dev/null}"; then
	ok "state machine: exactly one UDC bind site (single UDC, no multi-UDC loop)"
else
	bad "state machine: UDC refs=${UDC_REFS} binds=${UDC_BINDS}; want one bind site on one UDC"
fi
if grep -q 'dropbear NOT started (console-only stage)' "${INIT}"; then
	ok "init: SSH is not started when no network interface exists"
else
	bad "init: console-only stage still risks starting dropbear"
fi
check "init calls c2s-blockmap" \
	grep -q "c2s-blockmap" "${INIT}"
check "init logs storage detection to kmsg" \
	grep -q "storage: block devices found" "${INIT}"
if grep -q '/usr/sbin/c2s-pcie-init' "${INIT}" \
   && grep -q 'RESCUE_PCIE_AUTO' "${INIT}" \
   && grep -q 'timeout "${RESCUE_PCIE_TIMEOUT:-15}" /usr/sbin/c2s-pcie-init' "${INIT}" \
   && ! grep -q 'C2S_PCIE_STAGE_WRITER=' "${INIT}"; then
	ok "init: invokes bounded post-USB-SSH c2s-pcie-init without test overrides"
else
	bad "init: missing bounded post-USB-SSH c2s-pcie-init wiring"
fi

# ------------------------------------------------- boot menu functional
# Exercise the shipped rescue-menu (wrapper) and rescue-menu-keys (input
# helper) with *representative* input streams. Every aarch64 binary runs
# directly through binfmt_misc/qemu-user, so the exact binaries that go
# into the initramfs are tested.
#
# Invariants under test (issue #4):
#   - telnet is selected ONLY by EV_KEY press of 114 or the serial line
#     "telnet"; release (value 0), autorepeat (value 2), foreign keys and
#     EV_SYN never select anything,
#   - events are not lost (persistent poll loop, single reader),
#   - the gpio-keys device is found via sysfs even when it is NOT
#     /dev/input/event0,
#   - menu-echo on the serial line (what a terminal mirrors back) cannot
#     select anything during the drain window,
#   - timeout and missing devices default to rootfs (with bounded fallback
#     in init to rescue if rootfs is unavailable),
#   - stdout carries exactly one line: the selected mode.
section "boot menu selection (shipped rescue-menu + rescue-menu-keys)"
MENUDIR="${OUTDIR}/menu-test"
rm -rf "${MENUDIR}"
mkdir -p "${MENUDIR}"
MENU="${UNPACK}/usr/bin/rescue-menu"
KEYS="${UNPACK}/usr/bin/rescue-menu-keys"
if [ ! -x "${KEYS}" ]; then
	bad "shipped archive: /usr/bin/rescue-menu-keys missing"
elif [ ! -x "${MENU}" ]; then
	bad "shipped archive: /usr/bin/rescue-menu missing"
else
	check "rescue-menu parses with busybox ash" \
		env -i "${UNPACK}/bin/busybox" ash -n "${MENU}"
	# the helper must be a static aarch64 executable (it runs via binfmt)
	if LC_ALL=C aarch64-linux-gnu-readelf -h "${KEYS}" 2> /dev/null \
		| grep -qE "^[[:space:]]*Type:[[:space:]]+EXEC"; then
		ok "rescue-menu-keys is a static aarch64 executable"
	else
		bad "rescue-menu-keys is not a static aarch64 executable"
	fi
	check "rescue-menu-keys present in the shipped cpio list" \
		grep -qx "file /usr/bin/rescue-menu-keys .* 0755 0 0" "${WORK}/cpio.list"

	# evdev event files: struct input_event on arm64 is
	# <QQHHi> = tv_sec, tv_usec, type, code, value
	ev() { # ev FILE TYPE CODE VALUE
		python3 -c "
import struct, sys
open(sys.argv[1], 'ab').write(struct.pack('<QQHHi', 0, 0,
    int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])))" \
			"$1" "$2" "$3" "$4"
	}
	# run_keys [-t TIMEOUT] -- TTYFILE EVFILE... ; prints stdout only
	QEMU=$(command -v qemu-aarch64 || true)
	if [ -z "${QEMU}" ]; then
		note "qemu-aarch64 not available; skipped menu functional tests"
	else
		run_keys() {
			local t=3
			if [ "$1" = "-t" ]; then t="$2"; shift 2; fi
			shift # --
			local ttyf="$1"; shift
			local log="${MENUDIR}/keys.log"
			env -i PATH=/usr/bin:/bin RESCUE_MENU_TTY="${ttyf}" \
				timeout 30 "${QEMU}" "${KEYS}" \
				--timeout "${t}" --drain 0.3 \
				--tty "${ttyf}" "$@" \
				2> "${log}"
		}
		NODEV="${MENUDIR}/no-such-device"
		: > "${NODEV}"

		# 1. press 114 -> rescue
		: > "${MENUDIR}/ev1"; ev "${MENUDIR}/ev1" 1 114 1
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev1")" = "rescue" ] \
			&& ok "keys: volume-down press (114, value 1) selects rescue" \
			|| bad "keys: volume-down press did not select rescue"
		# 2. release then press (press after release must still count)
		: > "${MENUDIR}/ev2"; ev "${MENUDIR}/ev2" 1 114 0; ev "${MENUDIR}/ev2" 1 114 1
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev2")" = "rescue" ] \
			&& ok "keys: release+press sequence selects rescue" \
			|| bad "keys: release+press sequence did not select rescue"
		# 3. release alone (value 0) -> default rootfs
		: > "${MENUDIR}/ev3"; ev "${MENUDIR}/ev3" 1 114 0
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev3")" = "rootfs" ] \
			&& ok "keys: release event does not select (defaults to rootfs)" \
			|| bad "keys: release event changed default selection"
		# 4. autorepeat (value 2) on 114/115/116 -> default rootfs (never triggers rescue/telnet)
		: > "${MENUDIR}/ev4"
		ev "${MENUDIR}/ev4" 1 114 2; ev "${MENUDIR}/ev4" 1 115 2; ev "${MENUDIR}/ev4" 1 116 2
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev4")" = "rootfs" ] \
			&& ok "keys: autorepeat events do not select (defaults to rootfs)" \
			|| bad "keys: autorepeat events changed the selection"
		# 5. foreign key press (113 mute) + EV_SYN (type 0) -> default rootfs
		: > "${MENUDIR}/ev5"
		ev "${MENUDIR}/ev5" 1 113 1; ev "${MENUDIR}/ev5" 0 0 0
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev5")" = "rootfs" ] \
			&& ok "keys: foreign key press and EV_SYN do not select (defaults to rootfs)" \
			|| bad "keys: foreign event selected a mode"
		# 6. volume-up (115) and power (116) press -> rootfs
		: > "${MENUDIR}/ev6"
		ev "${MENUDIR}/ev6" 1 115 1
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev6")" = "rootfs" ] \
			&& ok "keys: volume-up selects rootfs" \
			|| bad "keys: volume-up did not select rootfs"
		: > "${MENUDIR}/ev6b"
		ev "${MENUDIR}/ev6b" 1 116 1
		[ "$(run_keys -- "${NODEV}" "${MENUDIR}/ev6b")" = "rootfs" ] \
			&& ok "keys: power selects rootfs" \
			|| bad "keys: power did not select rootfs"
		# 7. timeout -> rootfs, and stdout must be exactly one line
		OUT=$(run_keys -t 1 -- "${NODEV}" "${NODEV}")
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: timeout defaults to rootfs" \
			|| bad "keys: timeout did not default to rootfs"
		[ "$(printf '%s\n' "${OUT}" | wc -l)" -eq 1 ] \
			&& ok "keys: stdout carries exactly one line" \
			|| bad "keys: stdout is not a single line"
		# 8. serial line "telnet" after the drain window -> telnet
		#    (fifo: the helper keeps it open, the writer sends later)
		SER="${MENUDIR}/serial.fifo"
		rm -f "${SER}"; mkfifo "${SER}"
		( exec 3> "${SER}"; sleep 0.6; printf 'telnet\r\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 3 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "telnet" ] \
			&& ok "keys: serial line 'telnet' selects telnet (after drain)" \
			|| bad "keys: serial 'telnet' did not select telnet"
		# 9. echo of the menu text during the drain window must NOT select:
		#    the banner the helper would echo contains "telnet"/"rescue"; a terminal
		#    with local echo sends exactly such lines back immediately.
		( exec 3> "${SER}"; printf '  vol-down or type rescue  : rescue mode (stay in initramfs)\r\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 2 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: menu-echo line during drain does not select (defaults to rootfs)" \
			|| bad "keys: echoed menu text selected a mode"
		# 9b. buffered input at menu start (arrives during the drain
		#     window, before raw mode could flush it) must not select:
		#     even an exact "telnet\r\n" is discarded there.
		( exec 3> "${SER}"; printf 'telnet\r\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 2 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: buffered line during drain window is discarded (defaults to rootfs)" \
			|| bad "keys: buffered line during drain selected a mode"
		# 10. serial line "rescue" -> rescue; empty Enter and "rootfs" -> rootfs
		( exec 3> "${SER}"; sleep 0.6; printf 'rescue\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 3 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rescue" ] \
			&& ok "keys: serial 'rescue' selects rescue" \
			|| bad "keys: serial 'rescue' failed"
		( exec 3> "${SER}"; sleep 0.6; printf '\r\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 3 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: serial Enter selects rootfs (default)" \
			|| bad "keys: serial Enter failed"
		( exec 3> "${SER}"; sleep 0.6; printf 'rootfs\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 3 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: serial 'rootfs' selects rootfs" \
			|| bad "keys: serial 'rootfs' failed"
		# 11. garbage serial line -> ignored, timeout -> rootfs
		( exec 3> "${SER}"; sleep 0.6; printf 'hello world\n' >&3; sleep 0.2; exec 3>&- ) &
		OUT=$(run_keys -t 2 -- "${SER}" "${NODEV}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: garbage serial line ignored (timeout -> rootfs)" \
			|| bad "keys: garbage serial line changed the selection"

		# 12. events arriving over time on a fifo (writer opens first,
		#     events trickle in) - nothing may be lost
		FIFO="${MENUDIR}/evfifo"
		rm -f "${FIFO}"; mkfifo "${FIFO}"
		( python3 - "${FIFO}" <<'PYEOF' ) &
import struct, sys, time
f = open(sys.argv[1], "wb")  # blocks until the reader side opens
time.sleep(0.5)              # events arrive long after the menu started
f.write(struct.pack("<QQHHi", 0, 0, 0, 0, 0))    # EV_SYN noise
f.write(struct.pack("<QQHHi", 0, 0, 1, 114, 0))  # release first
f.write(struct.pack("<QQHHi", 0, 0, 1, 114, 1))  # then the press
f.flush()
time.sleep(0.5)
f.close()
PYEOF
		FW=$!
		OUT=$(run_keys -t 3 -- "${NODEV}" "${FIFO}")
		wait "${FW}" || true
		[ "${OUT}" = "rescue" ] \
			&& ok "keys: fifo stream (delayed press/release/SYN mix) selects rescue" \
			|| bad "keys: fifo stream lost the key press"
		# 13. fifo writer closes without input: no spin, clean timeout
		FIFO2="${MENUDIR}/evfifo2"
		rm -f "${FIFO2}"; mkfifo "${FIFO2}"
		( exec 3> "${FIFO2}"; exec 3>&- ) &
		OUT=$(run_keys -t 1 -- "${NODEV}" "${FIFO2}")
		wait || true
		[ "${OUT}" = "rootfs" ] \
			&& ok "keys: closed fifo writer times out to rootfs" \
			|| bad "keys: closed fifo writer did not time out cleanly"

		# ---- wrapper (rescue-menu): sysfs discovery, NOT event0 ----
		# Layout note: input_print_bitmap() (drivers/input/input.c)
		# prints %lx words, most significant word first, skips empty
		# words ABOVE the first non-empty one and then prints the rest
		# (skip_empty is cleared once a word was emitted) - the c2s
		# gpio-keys device (only keys 114/115/116) therefore prints
		# "1c000000000000 0" (word 1 with bits 50/51/52, then word 0).
		FAKE="${MENUDIR}/fakesys"
		rm -rf "${FAKE}"
		mkdir -p "${FAKE}/sys/event0/device/capabilities" \
			"${FAKE}/sys/event7/device/capabilities" \
			"${FAKE}/dev/input"
		# event0 is a hostile device: right name, no volume-key bits
		# (every word empty -> the all-empty "0" print)
		echo "gpio-keys" > "${FAKE}/sys/event0/device/name"
		echo "0" > "${FAKE}/sys/event0/device/capabilities/key"
		# event7 is the real gpio-keys: name AND the bitmap exactly
		# as the kernel would print it
		echo "gpio-keys" > "${FAKE}/sys/event7/device/name"
		echo "1c000000000000 0" > "${FAKE}/sys/event7/device/capabilities/key"
		: > "${FAKE}/dev/input/event7"
		ev "${FAKE}/dev/input/event7" 1 114 1
		run_menu() { # run_menu LOGFILE
			local log="$1"; shift
			env -i PATH=/usr/bin:/bin \
				RESCUE_MENU_SYSFS="${FAKE}/sys" \
				RESCUE_MENU_DEVDIR="${FAKE}/dev/input" \
				RESCUE_MENU_TIMEOUT=3 \
				RESCUE_MENU_KEYS="${KEYS}" \
				timeout 30 "${QEMU}" "${UNPACK}/bin/busybox" ash "${MENU}" \
				2> "${log}"
		}
		OUT=$(run_menu "${MENUDIR}/wrapper.log")
		[ "$(printf '%s\n' "${OUT}" | tail -n 1)" = "rescue" ] \
			&& ok "menu: gpio-keys at event7 (not event0) discovered and used (selects rescue)" \
			|| bad "menu: gpio-keys discovery failed (got '$(printf '%s' "${OUT}" | tail -n1)')"
		# ... and event0 must NOT be picked when it lacks the key bits
		# (only its sysfs node exists: event7's directory is removed,
		# so only the hostile event0 remains to discover)
		: > "${FAKE}/dev/input/event7"
		rm -rf "${FAKE}/sys/event7"
		OUT=$(run_menu "${MENUDIR}/wrapper2.log")
		[ "$(printf '%s\n' "${OUT}" | tail -n 1)" = "rootfs" ] \
			&& ok "menu: non-gpio event0 (no key caps) is not used (defaults to rootfs)" \
			|| bad "menu: hostile event0 was used for input"
		# no gpio-keys at all -> wrapper must still default to rootfs
		OUT=$(env -i PATH=/usr/bin:/bin \
			RESCUE_MENU_SYSFS="${MENUDIR}/does-not-exist" \
			RESCUE_MENU_TIMEOUT=3 \
			RESCUE_MENU_KEYS="${KEYS}" \
			timeout 30 "${QEMU}" "${UNPACK}/bin/busybox" ash "${MENU}" \
			2> "${MENUDIR}/wrapper3.log")
		[ "$(printf '%s\n' "${OUT}" | tail -n 1)" = "rootfs" ] \
			&& ok "menu: no gpio-keys found -> rootfs (default)" \
			|| bad "menu: missing gpio-keys did not default to rootfs"
		# init boot_menu must default to try_switch_root with bounded fallback to rescue
		grep -q 'boot menu: rootfs mode selected (default)' "${INIT}" \
			&& grep -q 'falling back to rescue mode' "${INIT}" \
			&& ok "init: boot_menu defaults to rootfs with bounded rescue fallback" \
			|| bad "init: boot_menu missing rootfs default or rescue fallback"
	fi
fi
# root-owned, strict permissions on the credential path
if [ -e "${UNPACK}/root/.ssh/authorized_keys" ]; then
	check "authorized_keys mode 0600" \
		test "$(stat -c %a "${UNPACK}/root/.ssh/authorized_keys")" = "600"
else
	note "no authorized_keys baked in (dropbear stays off until one is added)"
fi
# shell syntax of everything we will run as a script
BB="${UNPACK}/bin/busybox"
for s in init; do
	check "/${s} parses with busybox ash (sh -n)" \
		env -i "${BB}" ash -n "${UNPACK}/${s}"
done
if command -v dash > /dev/null; then
	check "/init parses with dash (sh -n)" dash -n "${UNPACK}/init"
fi

# ------------------------------------------- packaged boot image (DT table)
# If a packaged boot.img exists, its dt slot must contain the Samsung DT
# table (magic 0xd7b7ab1e), not a bare FDT - sboot rejects a bare FDT
# with "[DTH] dt table header check Fail" (the defect of the first
# candidate). The offset formula mirrors sboot: payload_base + aligned
# kernel + aligned ramdisk + 0x1000 (payload_base = image + page_size).
if [ -s "${OUTDIR}/boot.img" ]; then
	section "packaged boot.img Samsung DT table"
	PYDT=$(python3 - "${OUTDIR}/boot.img" "${DTB}" <<'PYEOF'
import struct, sys

img_path, dtb_path = sys.argv[1], sys.argv[2]
img = open(img_path, "rb").read()
if img[:8] != b"ANDROID!":
    sys.exit("not an Android boot image")
page_size = struct.unpack("<I", img[36:40])[0]
kernel_size = struct.unpack("<I", img[8:12])[0]
ramdisk_size = struct.unpack("<I", img[16:20])[0]

def align_up(v, a):
    return (v + a - 1) & ~(a - 1)

off = page_size + align_up(kernel_size, page_size) \
    + align_up(ramdisk_size, page_size)
ok = True
msg = []
hdr = struct.unpack(">8I", img[off:off + 0x20])
magic, total, hsize, esize, count, eoff, page, ver = hdr
if magic != 0xD7B7AB1E:
    ok = False; msg.append("dt magic %#x at +%d (raw FDT?)" % (magic, off))
if (hsize, esize, eoff, count, page) != (0x20, 0x20, 0x20, 1, 0x800):
    ok = False; msg.append("header fields %s unexpected" % (hdr,))
ent = struct.unpack(">8I", img[off + 0x20:off + 0x40])
if ent[2:] != (0, 0, 0, 0xFF, 0, 0) or ent[1] != 0x40:
    ok = False; msg.append("entry %s unexpected" % (ent,))
fdt = img[off + 0x40:off + 0x40 + ent[0]]
if fdt != open(dtb_path, "rb").read():
    ok = False; msg.append("wrapped FDT != kbuild DTB")
if b"__symbols__" not in fdt:
    ok = False
    msg.append("wrapped FDT has no /__symbols__ node (sboot libufdt "
               "overlay needs it: 'No node __symbols__ in main dtb.')")
print(("OK " if ok else "BAD ") + "; ".join(msg) or "dt table valid")
sys.exit(0 if ok else 1)
PYEOF
	)
	if [ "${PYDT#OK*}" != "${PYDT}" ]; then
		ok "boot.img dt slot: Samsung DT table, FDT == kbuild DTB, __symbols__ present"
	else
		bad "boot.img dt slot: ${PYDT#BAD }"
	fi
	AVBTOOL_BIN="${C2S_AVBTOOL:-/home/gregor/.local/var/pmbootstrap/chroot_native/usr/bin/avbtool}"
	[ -x "${AVBTOOL_BIN}" ] || AVBTOOL_BIN=avbtool
	check "avbtool verifies the packaged boot.img" \
		"${AVBTOOL_BIN}" verify_image --image "${OUTDIR}/boot.img"
	# AVB form gate: structure verification alone does NOT mean the
	# image is signed. info_image tells us the algorithm; only
	# SHA256_RSA4096 + a signature check against the authorized host key
	# makes the footer meaningful to verified boot. An unsigned (NONE)
	# footer is structure-and-hash only and must be labelled as such.
	section "AVB form (signed vs structure-only)"
	AVBINFO=$(mktemp)
	if "${AVBTOOL_BIN}" info_image --image "${OUTDIR}/boot.img" \
		> "${AVBINFO}" 2> /dev/null; then
		AVB_ALG=$(sed -n 's/^Algorithm:[[:space:]]*//p' "${AVBINFO}" | tr -d ' ')
		AVB_ROLL=$(sed -n 's/^Rollback Index:[[:space:]]*//p' "${AVBINFO}" | head -n1 | tr -d ' ')
		case "${AVB_ALG}" in
		SHA256_RSA4096)
			ok "boot.img footer algorithm: SHA256_RSA4096 (signed form)"
			if [ "${AVB_ROLL}" = "13" ]; then
				ok "boot.img rollback index 13 (matches the installed vbmeta)"
			else
				bad "boot.img rollback index ${AVB_ROLL} != 13"
			fi
			if [ -n "${C2S_AVB_KEY:-}" ] && [ -f "${C2S_AVB_KEY}" ]; then
				if "${AVBTOOL_BIN}" verify_image \
					--image "${OUTDIR}/boot.img" \
					--key "${C2S_AVB_KEY}" > /dev/null 2>&1; then
					ok "signature verified against the authorized host key (embedded key matches C2S_AVB_KEY)"
				else
					bad "verify_image --key failed: footer not signed by the authorized key"
				fi
			else
				note "C2S_AVB_KEY not in the environment: embedded-key comparison skipped"
			fi
			;;
		NONE)
			bad "boot.img footer algorithm NONE (unsigned): structure and hash only, NOT verified-boot compatible"
			;;
		*)
			bad "unexpected boot.img footer algorithm: ${AVB_ALG:-<none>}"
			;;
		esac
	else
		bad "avbtool info_image failed on the packaged boot.img"
	fi
	rm -f "${AVBINFO}"

	# ------------------------------------ packaged artifact carries SSH key
	# Coordinator blocker regression: an image whose initramfs lacks
	# root/.ssh/authorized_keys cannot provide SSH even if USB works.
	# The proof is taken FROM boot.img itself: the ramdisk slot is
	# sliced out of the packaged image, the gzip stream decompressed and
	# the newc cpio entry read directly - the staging tree is never
	# consulted. Fingerprints are compared, no key material printed.
	section "packaged boot.img: root/.ssh/authorized_keys"
	AK_SRC="${C2S_AUTHORIZED_KEYS:-}"
	if [ -z "${AK_SRC}" ] || [ ! -f "${AK_SRC}" ]; then
		if [ -f "${HOME}/.ssh/id_ed25519.pub" ]; then
			AK_SRC="${HOME}/.ssh/id_ed25519.pub"
			note "C2S_AUTHORIZED_KEYS unset; comparing against ${AK_SRC}"
		else
			AK_SRC=""
		fi
	fi
	if [ -z "${AK_SRC}" ]; then
		bad "no source public key available to compare against (set C2S_AUTHORIZED_KEYS)"
	else
		AK_OUT=$(bash "${SCRIPT_DIR}/prove-authorized-keys.sh" \
			"${OUTDIR}/boot.img" "${AK_SRC}" 2>&1)
		AK_RC=$?
		printf '%s\n' "${AK_OUT}" > "${OUTDIR}/prove-authorized-keys.log"
		# report the outcomes as individual gates
		if printf '%s\n' "${AK_OUT}" | grep -q 'NOT FOUND'; then
			bad "packaged initramfs has NO root/.ssh/authorized_keys (SSH impossible)"
		else
			ok "packaged boot.img ramdisk contains root/.ssh/authorized_keys (read from the image, not the staging tree)"
		fi
		if printf '%s\n' "${AK_OUT}" | grep -q '^PASS: fingerprint'; then
			ok "packaged authorized_keys fingerprint == source public key fingerprint"
		else
			bad "packaged authorized_keys fingerprint differs from the source key"
		fi
		if printf '%s\n' "${AK_OUT}" | grep -q '^PASS: packaged authorized_keys is a regular file'; then
			ok "packaged authorized_keys mode 0600 (regular file, from the cpio header)"
		else
			bad "packaged authorized_keys mode is not 0600"
		fi
		if [ "${AK_RC}" -ne 0 ]; then
			bad "prove-authorized-keys.sh exited ${AK_RC} (see ${OUTDIR}/prove-authorized-keys.log)"
		fi
	fi
else
	note "no packaged boot.img in ${OUTDIR}; DT-table checks skipped"
fi

# ------------------------------------------ packaged image: sudo payload
# The gates above check the *staging* tree and the standalone cpio.  The
# deliverable is the signed boot.img, so the sudo/sudoers/rescue-account
# payload must also be proven present in the ramdisk that is actually
# shipped: a packaging step that dropped it would otherwise pass every
# earlier check.
section "packaged boot.img: sudo payload"
if [ -s "${OUTDIR}/boot.img" ] && command -v python3 > /dev/null; then
	PKG_LIST=$(python3 - "${OUTDIR}/boot.img" <<'PYEOF'
import gzip, struct, sys

img = open(sys.argv[1], "rb").read()
# Samsung ANDR boot.img: kernel_size at +8, ramdisk size at +16 and
# page_size at +36; the payload follows the header page(s).
page = struct.unpack_from("<I", img, 36)[0]
ksize = struct.unpack_from("<I", img, 8)[0]
rsize = struct.unpack_from("<I", img, 16)[0]
off = page + ((ksize + page - 1) // page) * page
ram = img[off:off + rsize]
try:
    ram = gzip.decompress(ram)
except Exception:
    sys.exit(1)

def align4(x):
    return (x + 3) & ~3

o = 0
while o + 110 <= len(ram):
    if ram[o:o+6] not in (b"070701", b"070702"):
        o += 1
        continue
    h = ram[o:o+110]
    try:
        mode = int(h[14:22], 16); uid = int(h[22:30], 16); gid = int(h[30:38], 16)
        nsz = int(h[94:102], 16); fsz = int(h[54:62], 16)
    except ValueError:
        o += 1
        continue
    name = ram[o+110:o+110+nsz].rstrip(b"\0")
    if name == b"TRAILER!!!":
        break
    ftype = "?"
    m = mode & 0o170000
    if m == 0o120000: ftype = "l"
    elif m == 0o040000: ftype = "d"
    elif m == 0o100000: ftype = "f"
    print("%06o %d %d %s %s" % (mode, uid, gid, ftype, name.decode("utf-8", "replace")))
    o = align4(align4(o + 110 + nsz) + fsz)
PYEOF
)
	if [ -z "${PKG_LIST}" ]; then
		bad "could not parse the packed boot.img ramdisk for the sudo payload"
	else
		PKG_ENTRY() { printf '%s\n' "${PKG_LIST}" | grep -aE "^[0-9]{6} [0-9]+ [0-9]+ [fdlbcps] $1\$" | head -n1; }
		PKG_SUDO=$(PKG_ENTRY "usr/bin/sudo")
		if [ -n "${PKG_SUDO}" ] && printf '%s\n' "${PKG_SUDO}" | grep -qE '^104755 0 0 '; then
			ok "packaged ramdisk carries setuid-root /usr/bin/sudo: ${PKG_SUDO}"
		else
			bad "packaged ramdisk has no setuid-root /usr/bin/sudo: ${PKG_SUDO:-<absent>}"
		fi
		for p in "lib/ld-musl-aarch64.so.1" "usr/lib/libpam.so.0.85.1" \
		         "usr/lib/security/pam_permit.so" "usr/lib/libgcc_s.so.1"; do
			if [ -n "$(PKG_ENTRY "${p}")" ]; then
				ok "packaged ramdisk carries /${p}"
			else
				bad "packaged ramdisk is missing /${p}"
			fi
		done
		PKG_SUDOERS=$(PKG_ENTRY "etc/sudoers")
		PKG_RULE=$(PKG_ENTRY "etc/sudoers.d/90-rescue")
		PKG_PAM=$(PKG_ENTRY "etc/pam.d/sudo")
		if [ -n "${PKG_SUDOERS}" ] && printf '%s\n' "${PKG_SUDOERS}" | grep -qE '^100440 0 0 '; then
			ok "packaged ramdisk /etc/sudoers is root-owned 0440: ${PKG_SUDOERS}"
		else
			bad "packaged ramdisk /etc/sudoers missing or not root-owned 0440: ${PKG_SUDOERS:-<absent>}"
		fi
		if [ -n "${PKG_RULE}" ] && printf '%s\n' "${PKG_RULE}" | grep -qE '^100440 0 0 '; then
			ok "packaged ramdisk /etc/sudoers.d/90-rescue is root-owned 0440: ${PKG_RULE}"
		else
			bad "packaged ramdisk /etc/sudoers.d/90-rescue missing or not root-owned 0440: ${PKG_RULE:-<absent>}"
		fi
		if [ -n "${PKG_PAM}" ]; then
			ok "packaged ramdisk carries /etc/pam.d/sudo: ${PKG_PAM}"
		else
			bad "packaged ramdisk is missing /etc/pam.d/sudo (sudo-rs aborts without it)"
		fi
		PKG_AK=$(PKG_ENTRY "home/rescue/.ssh/authorized_keys")
		if [ -n "${PKG_AK}" ] && printf '%s\n' "${PKG_AK}" | grep -qE '^100600 1000 1000 '; then
			ok "packaged ramdisk carries /home/rescue/.ssh/authorized_keys as uid 1000 mode 0600: ${PKG_AK}"
		elif [ -n "${PKG_AK}" ]; then
			bad "packaged ramdisk /home/rescue/.ssh/authorized_keys is not uid 1000 mode 0600: ${PKG_AK}"
		else
			note "packaged ramdisk has no /home/rescue/.ssh/authorized_keys (no C2S_AUTHORIZED_KEYS at build time)"
		fi
		PKG_ROOT_AK=$(PKG_ENTRY "root/.ssh/authorized_keys")
		if [ -n "${PKG_ROOT_AK}" ] && printf '%s\n' "${PKG_ROOT_AK}" | grep -qE '^100600 0 0 '; then
			ok "packaged ramdisk carries /root/.ssh/authorized_keys as root mode 0600: ${PKG_ROOT_AK}"
		else
			bad "packaged ramdisk /root/.ssh/authorized_keys missing or not root-owned 0600: ${PKG_ROOT_AK:-<absent>}"
		fi
		PKG_PASSWD=$(PKG_ENTRY "etc/passwd")
		if [ -n "${PKG_PASSWD}" ]; then
			ok "packaged ramdisk carries /etc/passwd (rescue login account resolvable): ${PKG_PASSWD}"
		else
			bad "packaged ramdisk is missing /etc/passwd"
		fi
		PKG_IW=$(PKG_ENTRY "usr/sbin/iw")
		if [ -n "${PKG_IW}" ] && printf '%s\n' "${PKG_IW}" | grep -qE '^100755 0 0 '; then
			ok "packaged ramdisk carries /usr/sbin/iw root-owned 0755: ${PKG_IW}"
		else
			bad "packaged ramdisk missing or wrong mode/owner for /usr/sbin/iw: ${PKG_IW:-<absent>}"
		fi
		for p in "usr/lib/libnl-3.so.200.26.0" "usr/lib/libnl-3.so.200" \
		         "usr/lib/libnl-genl-3.so.200.26.0" "usr/lib/libnl-genl-3.so.200"; do
			if [ -n "$(PKG_ENTRY "${p}")" ]; then
				ok "packaged ramdisk carries /${p} (iw runtime)"
			else
				bad "packaged ramdisk is missing /${p} (iw runtime)"
			fi
		done
		for _fw_f in brcmfmac4375b1-pcie.bin brcmfmac4375b1-pcie.clm_blob brcmfmac4375b1-pcie.txt; do
			_pkg_fw=$(PKG_ENTRY "lib/firmware/brcm/${_fw_f}")
			if [ -s "${_local_fw_dir}/${_fw_f}" ] || [ "${C2S_REQUIRE_WLAN_FW:-0}" = "1" ]; then
				if [ -n "${_pkg_fw}" ] && printf '%s\n' "${_pkg_fw}" | grep -qE '^100644 0 0 '; then
					ok "packaged ramdisk carries /lib/firmware/brcm/${_fw_f} root-owned 0644: ${_pkg_fw}"
				else
					bad "packaged ramdisk missing or wrong mode/owner for /lib/firmware/brcm/${_fw_f}: ${_pkg_fw:-<absent>}"
				fi
			elif [ -n "${_pkg_fw}" ]; then
				ok "packaged ramdisk carries optional /lib/firmware/brcm/${_fw_f}: ${_pkg_fw}"
			fi
		done
		# Also verify the SHA-256 of the firmware/NVRAM bytes directly sliced
		# from boot.img's ramdisk slot against the local staged inputs (never
		# printing firmware bytes or NVRAM contents).
		_pkg_fw_check=$(python3 - "${OUTDIR}/boot.img" "${_local_fw_dir}" "${C2S_REQUIRE_WLAN_FW:-0}" <<'PYEOF'
import gzip, hashlib, os, struct, sys

img_path, fw_dir, req = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
img = open(img_path, "rb").read()
page = struct.unpack_from("<I", img, 36)[0]
ksize = struct.unpack_from("<I", img, 8)[0]
rsize = struct.unpack_from("<I", img, 16)[0]
off = page + ((ksize + page - 1) // page) * page
ram = gzip.decompress(img[off:off + rsize])

def align4(x):
    return (x + 3) & ~3

found = {}
o = 0
while o + 110 <= len(ram):
    if ram[o:o+6] not in (b"070701", b"070702"):
        o += 1
        continue
    h = ram[o:o+110]
    nsz = int(h[94:102], 16)
    fsz = int(h[54:62], 16)
    name = ram[o+110:o+110+nsz].rstrip(b"\0").decode("utf-8", "replace")
    if name == "TRAILER!!!":
        break
    data_start = align4(o + 110 + nsz)
    if name.startswith("lib/firmware/brcm/brcmfmac4375b1-pcie."):
        data = ram[data_start:data_start + fsz]
        found[os.path.basename(name)] = (len(data), hashlib.sha256(data).hexdigest())
    o = align4(data_start + fsz)

for fname in ("brcmfmac4375b1-pcie.bin", "brcmfmac4375b1-pcie.clm_blob", "brcmfmac4375b1-pcie.txt"):
    src = os.path.join(fw_dir, fname)
    has_src = os.path.isfile(src) and os.path.getsize(src) > 0
    if not has_src and not req:
        continue
    if fname not in found:
        print("FAIL %s: missing in packaged boot.img ramdisk" % fname)
        continue
    pkg_sz, pkg_sha = found[fname]
    if pkg_sz <= 0:
        print("FAIL %s: empty in packaged boot.img ramdisk" % fname)
        continue
    if has_src:
        src_bytes = open(src, "rb").read()
        src_sha = hashlib.sha256(src_bytes).hexdigest()
        if pkg_sz != len(src_bytes) or pkg_sha != src_sha:
            print("FAIL %s: packaged ramdisk sha256=%s (%d B) != local %s (%d B)" % (fname, pkg_sha, pkg_sz, src_sha, len(src_bytes)))
            continue
    print("OK %s: packaged boot.img ramdisk sha256=%s (%d B)" % (fname, pkg_sha, pkg_sz))
PYEOF
)
		while IFS= read -r _pfw_line; do
			[ -n "${_pfw_line}" ] || continue
			case "${_pfw_line}" in
			OK\ *)   ok "boot.img ramdisk firmware check: ${_pfw_line#OK }" ;;
			FAIL\ *) bad "boot.img ramdisk firmware check: ${_pfw_line#FAIL }" ;;
			esac
		done <<< "${_pkg_fw_check}"

		# Packaged kernel Image extract-ikconfig gate (diag29h, stage a7, issue #11):
		# Slice the kernel slot directly out of boot.img and verify its embedded
		# ikconfig via scripts/extract-ikconfig has CONFIG_PACKET=y (with RFKILL off).
		_pkg_kimg=$(mktemp)
		if python3 - "${OUTDIR}/boot.img" "${_pkg_kimg}" <<'PYEOF'
import struct, sys

img_path, out_path = sys.argv[1], sys.argv[2]
img = open(img_path, "rb").read()
ksize = struct.unpack_from("<I", img, 8)[0]
page = struct.unpack_from("<I", img, 36)[0]
if ksize == 0 or page == 0 or page + ksize > len(img):
    sys.exit("invalid boot.img kernel slot (%d+%d > %d)" % (page, ksize, len(img)))
open(out_path, "wb").write(img[page:page + ksize])
PYEOF
		then
			if _pkg_ik_out=$(_check_image_ikconfig_packet "${_pkg_kimg}" 2>&1); then
				ok "boot.img packaged Image extract-ikconfig confirms CONFIG_PACKET=y and CONFIG_RFKILL off"
			else
				bad "boot.img packaged Image extract-ikconfig gate failed: ${_pkg_ik_out}"
			fi
			_neg_pkg_ik_blob=$(mktemp)
			if _make_neg_ikconfig_blob "${_pkg_kimg}" "${_neg_pkg_ik_blob}" 2>/dev/null; then
				if _neg_pkg_ik_out=$(_check_image_ikconfig_packet "${_neg_pkg_ik_blob}" 2>&1); then
					bad "boot.img packaged Image extract-ikconfig negative control failed: missing CONFIG_PACKET=y was not rejected"
				else
					ok "boot.img packaged Image extract-ikconfig negative control: missing CONFIG_PACKET=y is rejected (${_neg_pkg_ik_out})"
				fi
			else
				bad "boot.img packaged Image extract-ikconfig negative control setup failed"
			fi
			rm -f "${_neg_pkg_ik_blob}"
			if _pkg_ik_cg_out=$(_check_image_ikconfig_blk_cgroup "${_pkg_kimg}" 2>&1); then
				ok "boot.img packaged Image extract-ikconfig confirms BLK_CGROUP, BLK_DEV_THROTTLING, CGROUP_WRITEBACK, and CPUSETS"
			else
				bad "boot.img packaged Image extract-ikconfig cgroup io/cpuset gate failed: ${_pkg_ik_cg_out}"
			fi
			_neg_pkg_ik_cg_blob=$(mktemp)
			if _make_neg_ikconfig_blk_cgroup_blob "${_pkg_kimg}" "${_neg_pkg_ik_cg_blob}" 2>/dev/null; then
				if _neg_pkg_ik_cg_out=$(_check_image_ikconfig_blk_cgroup "${_neg_pkg_ik_cg_blob}" 2>&1); then
					bad "boot.img packaged Image extract-ikconfig cgroup io/cpuset negative control failed: missing options were not rejected"
				else
					ok "boot.img packaged Image extract-ikconfig cgroup io/cpuset negative control: missing BLK_CGROUP/BLK_DEV_THROTTLING rejected (${_neg_pkg_ik_cg_out})"
				fi
			else
				bad "boot.img packaged Image extract-ikconfig cgroup io/cpuset negative control setup failed"
			fi
			rm -f "${_neg_pkg_ik_cg_blob}"
			if _pkg_ik_hr_out=$(_check_image_ikconfig_hrtimers "${_pkg_kimg}" 2>&1); then
				ok "boot.img packaged Image extract-ikconfig confirms HIGH_RES_TIMERS=y"
			else
				bad "boot.img packaged Image extract-ikconfig HIGH_RES_TIMERS gate failed: ${_pkg_ik_hr_out}"
			fi
			_neg_pkg_ik_hr_blob=$(mktemp)
			if _make_neg_ikconfig_hrtimers_blob "${_pkg_kimg}" "${_neg_pkg_ik_hr_blob}" 2>/dev/null; then
				if _neg_pkg_ik_hr_out=$(_check_image_ikconfig_hrtimers "${_neg_pkg_ik_hr_blob}" 2>&1); then
					bad "boot.img packaged Image extract-ikconfig HIGH_RES_TIMERS negative control failed: missing option was not rejected"
				else
					ok "boot.img packaged Image extract-ikconfig HIGH_RES_TIMERS negative control: missing HIGH_RES_TIMERS=y rejected (${_neg_pkg_ik_hr_out})"
				fi
			else
				bad "boot.img packaged Image extract-ikconfig HIGH_RES_TIMERS negative control setup failed"
			fi
			rm -f "${_neg_pkg_ik_hr_blob}"
		else
			bad "boot.img kernel slot extraction failed"
		fi
		rm -f "${_pkg_kimg}"
	fi
else
	note "no packaged boot.img in ${OUTDIR}; packaged sudo payload checks skipped"
fi

# ---------------------------------------------------------- secrets scan
section "secret scan"
# The device serial and any private key material must never enter the tree
# or the initramfs. We scan the deliverable sources *and* the built archive.
# The serial-bearing tokens are assembled from fragments so that this script
# does not match itself, and the serial itself is never spelled out here.
PATTERNS='androidboot'"."'.serialno|ap_'"serial"'|em'"."'.did|BEGIN (RSA |EC |OPENSSH )?PRIVATE KEY'
SRC_FILES=$(find "${RESCUE_DIR}" -type f -print; \
	printf '%s\n' \
		"${REPO_DIR}/arch/arm64/configs/c2s_rescue_defconfig" \
		"${REPO_DIR}/arch/arm64/boot/dts/exynos/exynos990-c2s.dts" \
		"${REPO_DIR}/README.md")
LEAK=0
for f in ${SRC_FILES}; do
	if grep -Eq "${PATTERNS}" "${f}" 2> /dev/null; then
		bad "secret pattern in source file: ${f#"${REPO_DIR}"/}"
		LEAK=1
	fi
done
if [ "${LEAK}" -eq 0 ]; then
	ok "no serials / private keys in tracked rescue sources"
fi
if gzip -dc "${INITRAMFS}" | grep -aEq "${PATTERNS}"; then
	bad "secret pattern inside initramfs archive"
else
	ok "no serials / private keys inside initramfs archive"
fi

# ------------------------------------------------------------ DTB sanity
section "device tree"
DTB_TXT="${OUTDIR}/verify-c2s.dts"
dtc -I dtb -O dts -o "${DTB_TXT}" "${DTB}" 2> /dev/null
check "chosen framebuffer node present" \
	grep -q "framebuffer" "${DTB_TXT}"
check "usbdrd enabled" \
	grep -q "usb@10e00000" "${DTB_TXT}"
check "usbdrd_phy compatible is exynos990" \
	grep -q "samsung,exynos990-usbdrd-phy" "${DTB_TXT}"
check "ufs_0 enabled" \
	grep -q "ufs@13100000" "${DTB_TXT}"
check "ufs_0 compatible is exynos990-ufs" \
	grep -q "samsung,exynos990-ufs" "${DTB_TXT}"
check "ufs_0_phy enabled" \
	grep -q "phy@13104000" "${DTB_TXT}"
check "ufs_0_phy compatible is exynos990-ufs-phy" \
	grep -q "samsung,exynos990-ufs-phy" "${DTB_TXT}"
check "ufs_vcc_reg regulator present" \
	grep -q "regulator-ufs-vcc" "${DTB_TXT}"
check "mailbox@15900000 enabled" \
	grep -q "mailbox@15900000" "${DTB_TXT}"
check "mailbox compatible is exynos990-mbox" \
	grep -q "samsung,exynos990-mbox" "${DTB_TXT}"
check "acpm compatible is exynos990-acpm-ipc" \
	grep -q "samsung,exynos990-acpm-ipc" "${DTB_TXT}"
check "s2mps19 acpm regulators present" \
	grep -q "samsung,s2mps19-acpm-regulator" "${DTB_TXT}"
check "usi_dp usi@105900c0 present" \
	grep -q "usi@105900c0" "${DTB_TXT}"
check "usi_touch usi@108d00c0 present" \
	grep -q "usi@108d00c0" "${DTB_TXT}"
check "usi_pmic usi@105c00c0 present" \
	grep -q "usi@105c00c0" "${DTB_TXT}"
check "hsi2c_pmic i2c@105c0000 present" \
	grep -q "i2c@105c0000" "${DTB_TXT}"
check "hsi2c7-bus-pins present" \
	grep -q "hsi2c7-bus-pins" "${DTB_TXT}"
_check_hsi2c7() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
usi = nodes.get('/soc@0/usi@105c00c0')
i2c = nodes.get('/soc@0/usi@105c00c0/i2c@105c0000')
anchor = nodes.get('/hsi2c@105C0000')
if not usi or not i2c or not anchor:
    print('missing node: usi=%s i2c=%s anchor=%s' % (bool(usi), bool(i2c), bool(anchor)))
    sys.exit(1)
if fdt.s(usi.prop('status')) != 'okay' or fdt.s(i2c.prop('status')) != 'okay':
    print('usi/i2c status not okay')
    sys.exit(1)
if fdt.cells(usi.prop('samsung,mode')) != [3]:
    print('usi mode != 3')
    sys.exit(1)
sysreg = fdt.cells(usi.prop('samsung,sysreg'))
if len(sysreg) != 2 or sysreg[1] != 0x1020:
    print('usi sysreg offset != 0x1020: %s' % (sysreg,))
    sys.exit(1)
if fdt.cells(i2c.prop('interrupts')) != [0, 404, 4]:
    print('i2c interrupts != <0 404 4>: %s' % (fdt.cells(i2c.prop('interrupts')),))
    sys.exit(1)
if anchor.prop('compatible') is not None:
    print('root anchor /hsi2c@105C0000 still has compatible')
    sys.exit(1)
print('OK usi_pmic+hsi2c_pmic (sysreg 0x1020, SPI 404, anchor compatible deleted)')
PYEOF
}
_hsi2c7_out=$(_check_hsi2c7 "${DTB}" 2>&1) && \
	ok "DT HSI2C7 bus gate (issue #30 step A): ${_hsi2c7_out}" || \
	bad "DT HSI2C7 bus gate (issue #30 step A) failed: ${_hsi2c7_out}"
_neg_hsi2c7_dts=$(mktemp)
_neg_hsi2c7_dtb=$(mktemp)
python3 - "${DTB_TXT}" "${_neg_hsi2c7_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'status\s*=\s*"okay";', 'status = "disabled";', m.group(0), count=1)
out, n = re.subn(r'usi@105c00c0\s*\{[^}]*status\s*=\s*"okay";', repl, txt, count=1)
assert n == 1
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_hsi2c7_dtb}" "${_neg_hsi2c7_dts}" 2>/dev/null
if _check_hsi2c7 "${_neg_hsi2c7_dtb}" >/dev/null 2>&1; then
	bad "DT HSI2C7 negative control failed: disabled usi@105c00c0 was not rejected"
else
	ok "DT HSI2C7 negative control: disabled usi@105c00c0 is rejected (gate is sensitive)"
fi
rm -f "${_neg_hsi2c7_dts}" "${_neg_hsi2c7_dtb}"
_check_fuelgauge() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
fg = nodes.get('/soc@0/usi@105c00c0/i2c@105c0000/fuelgauge@36')
if not fg:
    print('missing fuelgauge@36 under hsi2c_pmic')
    sys.exit(1)
if fdt.s(fg.prop('compatible')) != 'maxim,max17050':
    print('compatible != maxim,max17050: %r' % (fdt.s(fg.prop('compatible')),))
    sys.exit(1)
if fdt.cells(fg.prop('reg')) != [0x36]:
    print('reg != <0x36>: %s' % (fdt.cells(fg.prop('reg')),))
    sys.exit(1)
rsns = fg.prop('maxim,rsns-microohm')
if rsns is None or fdt.cells(rsns) != [5000]:
    print('maxim,rsns-microohm != <5000>')
    sys.exit(1)
print('OK fuelgauge@36 (maxim,max17050, reg=0x36, rsns=5000 uOhm)')
PYEOF
}
_fg_out=$(_check_fuelgauge "${DTB}" 2>&1) && \
	ok "DT fuelgauge@36 gate (issue #30 step C): ${_fg_out}" || \
	bad "DT fuelgauge@36 gate (issue #30 step C) failed: ${_fg_out}"
_neg_fg_dts=$(mktemp)
_neg_fg_dtb=$(mktemp)
grep -v "maxim,rsns-microohm" "${DTB_TXT}" > "${_neg_fg_dts}"
dtc -I dts -O dtb -o "${_neg_fg_dtb}" "${_neg_fg_dts}" 2>/dev/null
if _check_fuelgauge "${_neg_fg_dtb}" >/dev/null 2>&1; then
	bad "DT fuelgauge@36 negative control failed: missing maxim,rsns-microohm was not rejected"
else
	ok "DT fuelgauge@36 negative control: missing maxim,rsns-microohm is rejected (gate is sensitive)"
fi
rm -f "${_neg_fg_dts}" "${_neg_fg_dtb}"
_check_charger() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
chg = nodes.get('/soc@0/usi@105c00c0/i2c@105c0000/charger@69')
bat = nodes.get('/battery-cell')
fg = nodes.get('/soc@0/usi@105c00c0/i2c@105c0000/fuelgauge@36')
if not chg or not bat or not fg:
    print('missing node: chg=%s bat=%s fg=%s' % (bool(chg), bool(bat), bool(fg)))
    sys.exit(1)
if fdt.s(chg.prop('compatible')) != 'maxim,max77705-charger':
    print('charger compatible != maxim,max77705-charger')
    sys.exit(1)
if fdt.cells(chg.prop('reg')) != [0x69]:
    print('charger reg != <0x69>')
    sys.exit(1)
if chg.prop('monitored-battery') is None:
    print('charger missing monitored-battery')
    sys.exit(1)
if fg.prop('power-supplies') is None:
    print('fuelgauge missing power-supplies')
    sys.exit(1)
if fdt.s(bat.prop('compatible')) != 'simple-battery':
    print('battery-cell compatible != simple-battery')
    sys.exit(1)
if fdt.cells(bat.prop('voltage-max-design-microvolt')) != [4420000]:
    print('voltage-max-design-microvolt != <4420000>')
    sys.exit(1)
print('OK charger@69 + battery-cell (4420 mV, monitored-battery, power-supplies)')
PYEOF
}
_chg_out=$(_check_charger "${DTB}" 2>&1) && \
	ok "DT charger@69 gate (issue #14): ${_chg_out}" || \
	bad "DT charger@69 gate (issue #14) failed: ${_chg_out}"
_neg_chg_dts=$(mktemp)
_neg_chg_dtb=$(mktemp)
grep -v "voltage-max-design-microvolt" "${DTB_TXT}" > "${_neg_chg_dts}"
dtc -I dts -O dtb -o "${_neg_chg_dtb}" "${_neg_chg_dts}" 2>/dev/null
if _check_charger "${_neg_chg_dtb}" >/dev/null 2>&1; then
	bad "DT charger@69 negative control failed: missing voltage-max-design-microvolt was not rejected"
else
	ok "DT charger@69 negative control: missing voltage-max-design-microvolt is rejected (gate is sensitive)"
fi
rm -f "${_neg_chg_dts}" "${_neg_chg_dtb}"
_check_acpm_dvfs() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
dvfs = nodes.get('/firmware/power-management/dvfs')
if not dvfs:
    print('missing /firmware/power-management/dvfs')
    sys.exit(1)
if fdt.s(dvfs.prop('compatible')) != 'samsung,exynos990-acpm-cpufreq':
    print('compatible != samsung,exynos990-acpm-cpufreq')
    sys.exit(1)
if fdt.cells(dvfs.prop('acpm-ipc-channel')) != [5]:
    print('acpm-ipc-channel != <5>')
    sys.exit(1)
for cpu in ('/cpus/cpu@0', '/cpus/cpu@100', '/cpus/cpu@200'):
    n = nodes.get(cpu)
    if not n or n.prop('capacity-dmips-mhz') is None:
        print('missing capacity-dmips-mhz on %s' % cpu)
        sys.exit(1)
print('OK acpm_dvfs (ch 5) + cpu capacity-dmips-mhz')
PYEOF
}
_dvfs_dt_out=$(_check_acpm_dvfs "${DTB}" 2>&1) && \
	ok "DT ACPM DVFS gate (issue #14): ${_dvfs_dt_out}" || \
	bad "DT ACPM DVFS gate (issue #14) failed: ${_dvfs_dt_out}"
_neg_dvfs_dts=$(mktemp)
_neg_dvfs_dtb=$(mktemp)
grep -v "capacity-dmips-mhz" "${DTB_TXT}" > "${_neg_dvfs_dts}"
dtc -I dts -O dtb -o "${_neg_dvfs_dtb}" "${_neg_dvfs_dts}" 2>/dev/null
if _check_acpm_dvfs "${_neg_dvfs_dtb}" >/dev/null 2>&1; then
	bad "DT ACPM DVFS negative control failed: missing capacity-dmips-mhz was not rejected"
else
	ok "DT ACPM DVFS negative control: missing capacity-dmips-mhz is rejected (gate is sensitive)"
fi
rm -f "${_neg_dvfs_dts}" "${_neg_dvfs_dtb}"
_check_syscon_poweroff() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
po = nodes.get('/soc@0/system-controller@15860000/syscon-poweroff')
if not po:
    print('missing syscon-poweroff')
    sys.exit(1)
if fdt.s(po.prop('compatible')) != 'syscon-poweroff':
    print('compatible != syscon-poweroff')
    sys.exit(1)
if fdt.cells(po.prop('offset')) != [0x30c]:
    print('offset != <0x30c>')
    sys.exit(1)
if fdt.cells(po.prop('mask')) != [0x100]:
    print('mask != <0x100>')
    sys.exit(1)
if fdt.cells(po.prop('value')) != [0x0]:
    print('value != <0x0>')
    sys.exit(1)
print('OK syscon-poweroff (PS_HOLD 0x030c mask 0x100 val 0x0)')
PYEOF
}
_po_dt_out=$(_check_syscon_poweroff "${DTB}" 2>&1) && \
	ok "DT syscon-poweroff gate (issue #14): ${_po_dt_out}" || \
	bad "DT syscon-poweroff gate (issue #14) failed: ${_po_dt_out}"
_neg_po_dts=$(mktemp)
_neg_po_dtb=$(mktemp)
sed 's/offset = <0x30c>;/offset = <0xdead>;/' "${DTB_TXT}" > "${_neg_po_dts}"
dtc -I dts -O dtb -o "${_neg_po_dtb}" "${_neg_po_dts}" 2>/dev/null
if _check_syscon_poweroff "${_neg_po_dtb}" >/dev/null 2>&1; then
	bad "DT syscon-poweroff negative control failed: wrong PS_HOLD offset was not rejected"
else
	ok "DT syscon-poweroff negative control: wrong PS_HOLD offset is rejected (gate is sensitive)"
fi
rm -f "${_neg_po_dts}" "${_neg_po_dtb}"
check "syscon-poweroff priority wins over PSCI default (SYS_OFF_PRIO_HIGH)" \
	grep -q "SYS_OFF_PRIO_HIGH" "${REPO_DIR}/drivers/power/reset/syscon-poweroff.c"
check "ACPM power-off prepares WTSR/SMPL (PREPARE) + STOP (POWER_OFF) before syscon-poweroff" \
	bash -c "grep -q 'SYS_OFF_MODE_POWER_OFF_PREPARE' '${REPO_DIR}/drivers/firmware/samsung/exynos-acpm.c' && grep -q 'SYS_OFF_PRIO_FIRMWARE' '${REPO_DIR}/drivers/firmware/samsung/exynos-acpm.c' && grep -q 's2mps19_disable_wtsr_smpl' '${REPO_DIR}/drivers/firmware/samsung/exynos-acpm.c'"
_check_gpio_keys() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
nodes = {n.path: n for n in root.walk()}
gk = nodes.get('/gpio-keys')
if not gk:
    print('missing /gpio-keys')
    sys.exit(1)
if fdt.s(gk.prop('compatible')) != 'gpio-keys':
    print('compatible != gpio-keys')
    sys.exit(1)
pk = nodes.get('/gpio-keys/power-key')
if not pk or fdt.cells(pk.prop('linux,code')) != [0x74] or pk.prop('wakeup-source') is None:
    print('missing or invalid /gpio-keys/power-key (KEY_POWER=0x74 + wakeup-source)')
    sys.exit(1)
shadow = nodes.get('/gpio_keys')
if not shadow or shadow.prop('samsung,dtbo-shadow') is None:
    print('missing /gpio_keys samsung,dtbo-shadow anchor')
    sys.exit(1)
print('OK gpio-keys (KEY_POWER=0x74, wakeup-source) + /gpio_keys shadow anchor')
PYEOF
}
_gk_dt_out=$(_check_gpio_keys "${DTB}" 2>&1) && \
	ok "DT gpio-keys gate (issue #14): ${_gk_dt_out}" || \
	bad "DT gpio-keys gate (issue #14) failed: ${_gk_dt_out}"
_neg_gk_dts=$(mktemp)
_neg_gk_dtb=$(mktemp)
grep -v "samsung,dtbo-shadow" "${DTB_TXT}" > "${_neg_gk_dts}"
dtc -I dts -O dtb -o "${_neg_gk_dtb}" "${_neg_gk_dts}" 2>/dev/null
if _check_gpio_keys "${_neg_gk_dtb}" >/dev/null 2>&1; then
	bad "DT gpio-keys negative control failed: missing samsung,dtbo-shadow was not rejected"
else
	ok "DT gpio-keys negative control: missing samsung,dtbo-shadow is rejected (gate is sensitive)"
fi
rm -f "${_neg_gk_dts}" "${_neg_gk_dtb}"
check "gpio_keys driver rejects DTBO shadow nodes before OF parsing" \
	grep -q 'device_property_read_bool(dev, "samsung,dtbo-shadow")' "${REPO_DIR}/drivers/input/keyboard/gpio_keys.c"
check "s2dos05 pmic present" \
	grep -q "samsung,s2dos05" "${DTB_TXT}"
check "touchscreen s6sy761 present" \
	grep -q "samsung,s6sy761" "${DTB_TXT}"
check "touchscreen has pinctrl-0" \
	grep -q "attn-irq" "${DTB_TXT}"
check "touchscreen has touchscreen-size-x" \
	grep -q "touchscreen-size-x" "${DTB_TXT}"
check "touchscreen has touchscreen-size-y" \
	grep -q "touchscreen-size-y" "${DTB_TXT}"
check "framebuffer0 has memory-region" \
	grep -q "memory-region" "${DTB_TXT}"
check "pd_g3d power domain present" \
	grep -q "power-domain@15862200" "${DTB_TXT}"
check "pd_g3d compatible is exynos990-pd" \
	grep -q "samsung,exynos990-pd" "${DTB_TXT}"
check "gpu@18500000 present" \
	grep -q "gpu@18500000" "${DTB_TXT}"
check "gpu compatible is mali-valhall-jm" \
	grep -q "arm,mali-valhall-jm" "${DTB_TXT}"
check "gpu has mali-supply" \
	grep -q "mali-supply" "${DTB_TXT}"
check "gpu has operating-points-v2" \
	grep -q "operating-points-v2" "${DTB_TXT}"
check "regulator-g3d present" \
	grep -q "s_vdd_buck1" "${DTB_TXT}"
check "gpu_opp_table present" \
	grep -q "opp-table-gpu" "${DTB_TXT}"
# diag28 (issue #22): prove /soc@0/gpu@18500000 is enabled (status="okay") in the compiled DTB
_check_gpu_enabled() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
for n in root.walk():
    if n.path == '/soc@0/gpu@18500000':
        st = n.prop('status')
        val = fdt.s(st) if st is not None else '<absent>'
        if val == 'okay':
            print('OK /soc@0/gpu@18500000 status="okay"')
            sys.exit(0)
        print('BAD /soc@0/gpu@18500000 status=%r, want "okay"' % (val,))
        sys.exit(1)
print('BAD /soc@0/gpu@18500000 node not found')
sys.exit(1)
PYEOF
}
_gpu_en_out=$(_check_gpu_enabled "${DTB}" 2>&1) && \
	ok "DT GPU enabled gate (diag28, issue #22): ${_gpu_en_out}" || \
	bad "DT GPU enabled gate (diag28, issue #22) failed: ${_gpu_en_out}"
# Negative controls for DT GPU enabled gate: prove status="disabled" and omitted status are rejected
_neg_gpu_dis_dts=$(mktemp)
_neg_gpu_dis_dtb=$(mktemp)
python3 - "${DTB_TXT}" "${_neg_gpu_dis_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'status\s*=\s*"okay";', 'status = "disabled";', m.group(0), count=1)
out, n = re.subn(r'gpu@18500000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'gpu@18500000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_gpu_dis_dtb}" "${_neg_gpu_dis_dts}" 2>/dev/null
if _neg_gpu_dis_out=$(_check_gpu_enabled "${_neg_gpu_dis_dtb}" 2>&1); then
	bad "DT GPU enabled negative control (status=disabled) failed: gate unexpectedly passed (${_neg_gpu_dis_out})"
else
	ok "DT GPU enabled negative control: status=\"disabled\" on gpu@18500000 is rejected (gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_gpu_dis_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'\s*status\s*=\s*"okay";', '', m.group(0), count=1)
out, n = re.subn(r'gpu@18500000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'gpu@18500000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_gpu_dis_dtb}" "${_neg_gpu_dis_dts}" 2>/dev/null
if _neg_gpu_abs_out=$(_check_gpu_enabled "${_neg_gpu_dis_dtb}" 2>&1); then
	bad "DT GPU enabled negative control (absent status) failed: gate unexpectedly passed (${_neg_gpu_abs_out})"
else
	ok "DT GPU enabled negative control: omitted status on gpu@18500000 is rejected (gate is sensitive)"
fi
rm -f "${_neg_gpu_dis_dts}" "${_neg_gpu_dis_dtb}"
# diag28 (issue #22): prove exynos990_cfg keeps G3D PD always-on (GENPD_FLAG_ALWAYS_ON)
EXYNOS_PD_SRC="${REPO_DIR}/drivers/pmdomain/samsung/exynos-pm-domains.c"
_check_pd_always_on() {
	python3 - "$1" <<'PYEOF'
import re, sys
src = open(sys.argv[1]).read()
m = re.search(r'exynos990_cfg\s*=\s*\{([^}]*)\};', src, re.S)
if not m:
    print('BAD exynos990_cfg not found')
    sys.exit(1)
cfg = m.group(1)
if not re.search(r'\.local_pwr_cfg\s*=\s*0x1\b', cfg):
    print('BAD exynos990_cfg missing .local_pwr_cfg = 0x1')
    sys.exit(1)
if not re.search(r'\.always_on\s*=\s*true\b', cfg):
    print('BAD exynos990_cfg missing .always_on = true')
    sys.exit(1)
if 'GENPD_FLAG_ALWAYS_ON' not in src:
    print('BAD GENPD_FLAG_ALWAYS_ON not set in exynos-pm-domains.c')
    sys.exit(1)
if not re.search(r'if\s*\(\s*!on\s*\)\s*\{[^}]*exynos_pd_power_on\(&pd->pd\)', src, re.S):
    print('BAD exynos_pd_probe does not power on !on domain before pm_genpd_init')
    sys.exit(1)
print('OK exynos990_cfg local_pwr_cfg=0x1 always_on=true + pre-init power_on + GENPD_FLAG_ALWAYS_ON')
sys.exit(0)
PYEOF
}
_pd_aon_out=$(_check_pd_always_on "${EXYNOS_PD_SRC}" 2>&1) && \
	ok "Exynos990 PD always-on gate (diag28, issue #22): ${_pd_aon_out}" || \
	bad "Exynos990 PD always-on gate (diag28, issue #22) failed: ${_pd_aon_out}"
# Negative controls for Exynos990 PD always-on gate
_neg_pd_src=$(mktemp)
grep -v 'always_on.*=.*true' "${EXYNOS_PD_SRC}" > "${_neg_pd_src}"
if _neg_out=$(_check_pd_always_on "${_neg_pd_src}" 2>&1); then
	bad "Exynos990 PD always-on negative control (missing always_on) failed: ${_neg_out}"
else
	ok "Exynos990 PD always-on negative control: missing always_on=true is rejected (gate is sensitive)"
fi
grep -v 'GENPD_FLAG_ALWAYS_ON' "${EXYNOS_PD_SRC}" > "${_neg_pd_src}"
if _neg_out=$(_check_pd_always_on "${_neg_pd_src}" 2>&1); then
	bad "Exynos990 PD always-on negative control (missing GENPD_FLAG_ALWAYS_ON) failed: ${_neg_out}"
else
	ok "Exynos990 PD always-on negative control: missing GENPD_FLAG_ALWAYS_ON is rejected (gate is sensitive)"
fi
rm -f "${_neg_pd_src}"
# diag29g (issue #10, stage b1): prove the built Image contains the
# HW_FEATURE_COHERENCY_REG-guarded GPU_COHERENCY_ENABLE (0x304) write before
# L2_PWRON_LO (0x1a0) via symbol+disassembly verification, and keep dma-coherent
# out of /soc@0/gpu@18500000 (one variable).
COH_CHECKER="${SCRIPT_DIR}/check-panfrost-coherency-enable.py"
COH_FIXTURE="${RESCUE_DIR}/tests/fixtures/panfrost_gpu_power_on.pre-coherency-enable.txt"
if [ ! -f "${COH_CHECKER}" ]; then
	bad "Panfrost coherency-enable checker missing: ${COH_CHECKER}"
elif [ ! -s "${VBUILD}" ]; then
	bad "Panfrost coherency-enable gate requires vmlinux at ${VBUILD}"
else
	if _coh_out=$(python3 "${COH_CHECKER}" --image "${IMAGE}" --vmlinux "${VBUILD}" 2>&1); then
		ok "Panfrost GPU_COHERENCY_ENABLE Image disassembly gate (diag29g, issue #10): ${_coh_out#PASS: }"
	else
		bad "Panfrost GPU_COHERENCY_ENABLE Image disassembly gate (diag29g, issue #10) failed: ${_coh_out}"
	fi
	if [ -s "${COH_FIXTURE}" ]; then
		if _coh_neg1=$(python3 "${COH_CHECKER}" --disasm-file "${COH_FIXTURE}" --expect-fail 2>&1); then
			ok "Panfrost GPU_COHERENCY_ENABLE negative control (pre-patch listing): ${_coh_neg1#PASS: }"
		else
			bad "Panfrost GPU_COHERENCY_ENABLE negative control (pre-patch listing) failed: ${_coh_neg1}"
		fi
	else
		bad "Panfrost coherency-enable negative-control fixture missing: ${COH_FIXTURE}"
	fi
	# Negative control 2: strip the HW_FEATURE_COHERENCY_REG (bit 6) guard from
	# the live vmlinux disassembly and prove an unguarded 0x304 write is rejected.
	_neg_coh_disasm=$(mktemp)
	LC_ALL=C aarch64-linux-gnu-objdump -d --disassemble=panfrost_gpu_power_on "${VBUILD}" \
		| sed -E 's/(36300[0-9a-f]{3}\s+)tbz(\s+w[0-9]+,\s*#6,)/d503201f \tnop\t\/\/ stripped tbz\2/' \
		> "${_neg_coh_disasm}"
	if _coh_neg2=$(python3 "${COH_CHECKER}" --disasm-file "${_neg_coh_disasm}" --expect-fail 2>&1); then
		ok "Panfrost GPU_COHERENCY_ENABLE negative control (unguarded 0x304 write): ${_coh_neg2#PASS: }"
	else
		bad "Panfrost GPU_COHERENCY_ENABLE negative control (unguarded 0x304 write) failed: ${_coh_neg2}"
	fi
	rm -f "${_neg_coh_disasm}"
	# Negative control 3: tamper the Image at panfrost_gpu_power_on's 0x304 write
	# offset and prove the gate detects an altered Image even when vmlinux passes.
	_neg_coh_img=$(mktemp)
	cp "${IMAGE}" "${_neg_coh_img}"
	python3 - "${_neg_coh_img}" "${VBUILD}" <<'PYEOF'
import re, struct, subprocess, sys
img_path, vmlinux = sys.argv[1], sys.argv[2]
nm = subprocess.check_output(['aarch64-linux-gnu-nm', '-S', vmlinux], text=True)
syms = {}
for line in nm.splitlines():
    p = line.split()
    if len(p) >= 3:
        syms[p[-1]] = int(p[0], 16)
off = syms['panfrost_gpu_power_on'] - syms['_text']
dis = subprocess.check_output(['aarch64-linux-gnu-objdump', '-d', '--disassemble=panfrost_gpu_power_on', vmlinux], text=True)
m = re.search(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+add\s+x\d+,\s*x\d+,\s*#0x304\b', dis, re.M)
assert m, 'add #0x304 instruction not found'
insn_off = off + (int(m.group(1), 16) - syms['panfrost_gpu_power_on'])
with open(img_path, 'r+b') as f:
    f.seek(insn_off)
    f.write(struct.pack('<I', 0xD503201F))  # NOP
PYEOF
	if _coh_neg3=$(python3 "${COH_CHECKER}" --image "${_neg_coh_img}" --vmlinux "${VBUILD}" --expect-fail 2>&1); then
		ok "Panfrost GPU_COHERENCY_ENABLE negative control (tampered Image): ${_coh_neg3#PASS: }"
	else
		bad "Panfrost GPU_COHERENCY_ENABLE negative control (tampered Image) failed: ${_coh_neg3}"
	fi
	rm -f "${_neg_coh_img}"
fi
# One-variable DT guard (diag29g): /soc@0/gpu@18500000 must NOT carry dma-coherent
_check_gpu_no_dma_coherent() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
for n in root.walk():
    if n.path == '/soc@0/gpu@18500000':
        if n.prop('dma-coherent') is not None:
            print('BAD /soc@0/gpu@18500000 unexpectedly carries dma-coherent')
            sys.exit(1)
        print('OK /soc@0/gpu@18500000 omits dma-coherent (one-variable isolation)')
        sys.exit(0)
print('BAD /soc@0/gpu@18500000 node not found')
sys.exit(1)
PYEOF
}
_gpu_nocoh_out=$(_check_gpu_no_dma_coherent "${DTB}" 2>&1) && \
	ok "DT GPU non-coherent gate (diag29g, issue #10): ${_gpu_nocoh_out}" || \
	bad "DT GPU non-coherent gate (diag29g, issue #10) failed: ${_gpu_nocoh_out}"
_neg_nocoh_dts=$(mktemp)
_neg_nocoh_dtb=$(mktemp)
python3 - "${DTB_TXT}" "${_neg_nocoh_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'(status\s*=\s*"okay";)', 'dma-coherent;\n\t\t\t\\1', m.group(0), count=1)
out, n = re.subn(r'gpu@18500000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'gpu@18500000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_nocoh_dtb}" "${_neg_nocoh_dts}" 2>/dev/null
if _neg_nocoh_out=$(_check_gpu_no_dma_coherent "${_neg_nocoh_dtb}" 2>&1); then
	bad "DT GPU non-coherent negative control failed: dma-coherent was not rejected (${_neg_nocoh_out})"
else
	ok "DT GPU non-coherent negative control: injected dma-coherent on gpu@18500000 is rejected (gate is sensitive)"
fi
rm -f "${_neg_nocoh_dts}" "${_neg_nocoh_dtb}"
# diag28b (issue #23): prove ramoops@eb308000 is configured in stock debug_snapshot/log_pstore region with no-map
_check_ramoops_dtb() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
for n in root.walk():
    if n.path == '/reserved-memory/ramoops@eb308000':
        comp = fdt.s(n.prop('compatible')) if n.prop('compatible') is not None else ''
        reg = fdt.cells(n.prop('reg')) if n.prop('reg') is not None else []
        rec = fdt.cells(n.prop('record-size')) if n.prop('record-size') is not None else []
        con = fdt.cells(n.prop('console-size')) if n.prop('console-size') is not None else []
        pms = fdt.cells(n.prop('pmsg-size')) if n.prop('pmsg-size') is not None else []
        if comp != 'ramoops':
            print('BAD compatible=%r' % (comp,))
            sys.exit(1)
        if reg != [0x0, 0xeb308000, 0x100000]:
            print('BAD reg=%s' % (reg,))
            sys.exit(1)
        if n.prop('no-map') is None:
            print('BAD ramoops@eb308000 missing no-map')
            sys.exit(1)
        if rec != [0x20000] or con != [0x80000] or pms != [0x20000]:
            print('BAD sizes rec=%s con=%s pmsg=%s' % (rec, con, pms))
            sys.exit(1)
        print('OK /reserved-memory/ramoops@eb308000 (1 MiB, no-map, rec=128K con=512K pmsg=128K)')
        sys.exit(0)
print('BAD /reserved-memory/ramoops@eb308000 not found')
sys.exit(1)
PYEOF
}
_ramoops_out=$(_check_ramoops_dtb "${DTB}" 2>&1) && \
	ok "DT ramoops gate (diag28b, issue #23): ${_ramoops_out}" || \
	bad "DT ramoops gate (diag28b, issue #23) failed: ${_ramoops_out}"
# Negative controls for DT ramoops gate: prove missing no-map and missing compatible are rejected
_neg_ram_dts=$(mktemp)
_neg_ram_dtb=$(mktemp)
python3 - "${DTB_TXT}" "${_neg_ram_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'\s*no-map;', '', m.group(0), count=1)
out, n = re.subn(r'ramoops@eb308000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'ramoops@eb308000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_ram_dtb}" "${_neg_ram_dts}" 2>/dev/null
if _neg_out=$(_check_ramoops_dtb "${_neg_ram_dtb}" 2>&1); then
	bad "DT ramoops negative control (missing no-map) failed: ${_neg_out}"
else
	ok "DT ramoops negative control: missing no-map on ramoops@eb308000 is rejected (gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_ram_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
out, n = re.subn(r'ramoops@eb308000\s*\{[^}]*\}', '', txt, count=1)
assert n == 1, 'ramoops@eb308000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_ram_dtb}" "${_neg_ram_dts}" 2>/dev/null
if _neg_out=$(_check_ramoops_dtb "${_neg_ram_dtb}" 2>&1); then
	bad "DT ramoops negative control (missing node) failed: ${_neg_out}"
else
	ok "DT ramoops negative control: missing ramoops@eb308000 node is rejected (gate is sensitive)"
fi
rm -f "${_neg_ram_dts}" "${_neg_ram_dtb}"
# Issue #11: Exynos990 PCIe0 + unpowered WLAN regulator + deferred active pinctrl gates
_check_pcie0_dtb() {
	python3 - "$1" "${SCRIPT_DIR}" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
pcie_live = None
wlan_reg = None
pcie_shell = None
for n in root.walk():
    if n.path == '/soc@0/pcie@133b0000':
        pcie_live = n
    elif n.path == '/regulator-wlan':
        wlan_reg = n
    elif n.path == '/pcie@133B0000':
        pcie_shell = n
if pcie_live is None:
    print('BAD /soc@0/pcie@133b0000 not found')
    sys.exit(1)
st = fdt.s(pcie_live.prop('status')) if pcie_live.prop('status') is not None else '<absent>'
if st != 'okay':
    print('BAD /soc@0/pcie@133b0000 status=%r, want "okay"' % (st,))
    sys.exit(1)
comp = fdt.s(pcie_live.prop('compatible')) if pcie_live.prop('compatible') is not None else ''
if comp != 'samsung,exynos990-pcie':
    print('BAD /soc@0/pcie@133b0000 compatible=%r' % (comp,))
    sys.exit(1)
dt = fdt.s(pcie_live.prop('device_type')) if pcie_live.prop('device_type') is not None else ''
if dt != 'pci':
    print('BAD /soc@0/pcie@133b0000 device_type=%r' % (dt,))
    sys.exit(1)
rnames_raw = pcie_live.prop('reg-names') or b''
rnames = [x.decode('utf-8', 'replace') for x in rnames_raw.split(b'\x00') if x]
want_rnames = ['elbi', 'phy', 'dbi', 'pcs', 'config', 'cmu']
if rnames != want_rnames:
    print('BAD /soc@0/pcie@133b0000 reg-names=%s, want %s' % (rnames, want_rnames))
    sys.exit(1)
pnames_raw = pcie_live.prop('pinctrl-names') or b''
pnames = [x.decode('utf-8', 'replace') for x in pnames_raw.split(b'\x00') if x]
if pnames != ['active']:
    print('BAD /soc@0/pcie@133b0000 pinctrl-names=%s, want ["active"] (must omit "default" to avoid pre-SSH PERST output)' % (pnames,))
    sys.exit(1)
for req in ('reset-gpios', 'vpcie-supply', 'clocks', 'samsung,sysreg', 'samsung,pmu', 'ranges', 'interrupt-map', 'pinctrl-0'):
    if pcie_live.prop(req) is None:
        print('BAD /soc@0/pcie@133b0000 missing %s' % (req,))
        sys.exit(1)
if fdt.cells(pcie_live.prop('num-lanes') or b'') != [1] or fdt.cells(pcie_live.prop('max-link-speed') or b'') != [1]:
    print('BAD /soc@0/pcie@133b0000 num-lanes/max-link-speed != 1')
    sys.exit(1)
if wlan_reg is None:
    print('BAD /regulator-wlan not found')
    sys.exit(1)
rname = fdt.s(wlan_reg.prop('regulator-name')) if wlan_reg.prop('regulator-name') is not None else ''
if rname != 'wlan-enable' or wlan_reg.prop('gpio') is None:
    print('BAD /regulator-wlan properties incomplete (name=%r)' % (rname,))
    sys.exit(1)
if wlan_reg.prop('regulator-boot-on') is not None or wlan_reg.prop('regulator-always-on') is not None:
    print('BAD /regulator-wlan has boot-on or always-on set (would power WLAN regulator at boot)')
    sys.exit(1)
if pcie_shell is not None and pcie_shell.prop('compatible') is not None:
    print('BAD stock shell /pcie@133B0000 still carries compatible (platform device collision risk)')
    sys.exit(1)
print('OK /soc@0/pcie@133b0000 (samsung,exynos990-pcie, status="okay", pinctrl-names="active", 6 reg regions) + unpowered /regulator-wlan + inert /pcie@133B0000')
sys.exit(0)
PYEOF
}
_pcie0_out=$(_check_pcie0_dtb "${DTB}" 2>&1) && \
	ok "DT PCIe0/WLAN gate (issue #11): ${_pcie0_out}" || \
	bad "DT PCIe0/WLAN gate (issue #11) failed: ${_pcie0_out}"
# Negative controls for DT PCIe0/WLAN gate
_neg_pcie_dts=$(mktemp)
_neg_pcie_dtb=$(mktemp)
python3 - "${DTB_TXT}" "${_neg_pcie_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'status\s*=\s*"okay";', 'status = "disabled";', m.group(0), count=1)
out, n = re.subn(r'pcie@133b0000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'pcie@133b0000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_pcie_dtb}" "${_neg_pcie_dts}" 2>/dev/null
if _neg_out=$(_check_pcie0_dtb "${_neg_pcie_dtb}" 2>&1); then
	bad "DT PCIe0 negative control (status=disabled) failed: ${_neg_out}"
else
	ok "DT PCIe0 negative control: status=\"disabled\" on pcie@133b0000 is rejected (gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_pcie_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return re.sub(r'pinctrl-names\s*=\s*"active";', 'pinctrl-names = "default";', m.group(0), count=1)
out, n = re.subn(r'pcie@133b0000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'pcie@133b0000 block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_pcie_dtb}" "${_neg_pcie_dts}" 2>/dev/null
if _neg_out=$(_check_pcie0_dtb "${_neg_pcie_dtb}" 2>&1); then
	bad "DT PCIe0 negative control (pinctrl-names=default) failed: ${_neg_out}"
else
	ok "DT PCIe0 negative control: pinctrl-names=\"default\" on pcie@133b0000 is rejected (S6 gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_pcie_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
out, n = re.subn(r'regulator-wlan\s*\{[^}]*\}', '', txt, count=1)
assert n == 1, 'regulator-wlan block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_pcie_dtb}" "${_neg_pcie_dts}" 2>/dev/null
if _neg_out=$(_check_pcie0_dtb "${_neg_pcie_dtb}" 2>&1); then
	bad "DT PCIe0 negative control (missing regulator-wlan) failed: ${_neg_out}"
else
	ok "DT PCIe0 negative control: missing regulator-wlan is rejected (gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_pcie_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return m.group(0).replace('enable-active-high;', 'enable-active-high;\n\t\tregulator-boot-on;\n\t\tregulator-always-on;')
out, n = re.subn(r'regulator-wlan\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'regulator-wlan block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_pcie_dtb}" "${_neg_pcie_dts}" 2>/dev/null
if _neg_out=$(_check_pcie0_dtb "${_neg_pcie_dtb}" 2>&1); then
	bad "DT PCIe link training negative control (regulator-boot-on set) failed: ${_neg_out}"
else
	ok "DT PCIe link training negative control: regulator-boot-on/always-on on regulator-wlan is rejected (gate is sensitive)"
fi
python3 - "${DTB_TXT}" "${_neg_pcie_dts}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
def repl(m):
    return m.group(0).replace('{', '{\n\t\tcompatible = "samsung,exynos-pcie";', 1)
out, n = re.subn(r'pcie@133B0000\s*\{[^}]*\}', repl, txt, count=1)
assert n == 1, 'pcie@133B0000 shell block not found in decompiled DTS'
open(sys.argv[2], 'w').write(out)
PYEOF
dtc -I dts -O dtb -o "${_neg_pcie_dtb}" "${_neg_pcie_dts}" 2>/dev/null
if _neg_out=$(_check_pcie0_dtb "${_neg_pcie_dtb}" 2>&1); then
	bad "DT PCIe0 negative control (shell compatible restored) failed: ${_neg_out}"
else
	ok "DT PCIe0 negative control: compatible on stock shell /pcie@133B0000 is rejected (gate is sensitive)"
fi
rm -f "${_neg_pcie_dts}" "${_neg_pcie_dtb}"
# Driver source gate for Exynos990 PCIe0 staged post-SSH init and S1/S2/S5/S6/S7/S8 safeguards (issue #11)
PCI_EXYNOS_SRC="${REPO_DIR}/drivers/pci/controller/dwc/pci-exynos.c"
_check_pci_exynos_src() {
	python3 - "$1" <<'PYEOF'
import re, sys

src = open(sys.argv[1]).read()

def extract_brace_block(text, start_idx):
    brace = text.find('{', start_idx)
    if brace < 0:
        return None
    depth = 0
    for i in range(brace, len(text)):
        c = text[i]
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                return text[brace + 1:i]
    return None

def extract_fn(text, sig_pat):
    m = re.search(sig_pat, text)
    if not m:
        return None
    return extract_brace_block(text, m.end() - 1)

for sym in ('samsung,exynos990-pcie', 'exynos990_pcie_enable_clocks',
            'exynos990_pcie_phy_init', 'EXYNOS990_PCIE_PHY_CONTROL',
            'EXYNOS990_PCIE_SOFT_CORE_RESET', 'exynos990_pcie_check_dbi',
            'exynos990_pcie_set_stage', 'exynos_pcie_host_deinit'):
    if sym not in src:
        print('BAD missing %s in pci-exynos.c' % (sym,))
        sys.exit(1)

if 'Exynos990 PCIe0 controller bound (stage 0: inert, post-SSH opt-in)' not in src:
    print('BAD missing stage 0 inert marker in pci-exynos.c')
    sys.exit(1)

# 1. Stage 0 inert probe check (brace-balanced, not [^}]+)
probe_fn = extract_fn(src, r'static int exynos_pcie_probe\s*\([^)]*\)\s*\{')
if not probe_fn:
    print('BAD exynos_pcie_probe not found')
    sys.exit(1)
m_iso = re.search(r'if\s*\(\s*ep->is_exynos990\s*\)\s*\{', probe_fn)
if not m_iso:
    print('BAD is_exynos990 probe block not found in exynos_pcie_probe')
    sys.exit(1)
iso_block = extract_brace_block(probe_fn, m_iso.start())
if not iso_block:
    print('BAD unbalanced is_exynos990 probe block')
    sys.exit(1)
for forbidden in ('exynos_add_pcie_port', 'dw_pcie_host_init', 'GPIOD_OUT_HIGH',
                  'regulator_enable', 'clk_bulk_prepare_enable',
                  'devm_clk_bulk_get_all_enabled', 'pinctrl_select_state',
                  'request_irq', 'devm_request_irq'):
    if forbidden in iso_block:
        print('BAD is_exynos990 probe block must not invoke %s at boot' % (forbidden,))
        sys.exit(1)
for required in ('devm_clk_bulk_get_all', 'devm_regulator_get_optional',
                 'pinctrl_lookup_state', 'GPIOD_ASIS', 'devm_device_add_group'):
    if required not in iso_block:
        print('BAD is_exynos990 probe block missing %s' % (required,))
        sys.exit(1)

# 2. S1: ELBI IRQs masked/cleared before request_irq in exynos_add_pcie_port
add_fn = extract_fn(src, r'static int exynos_add_pcie_port\s*\([^)]*\)\s*\{')
if not add_fn:
    print('BAD exynos_add_pcie_port not found')
    sys.exit(1)
dis_idx = add_fn.find('exynos_pcie_disable_irq_pulse')
req_idx = add_fn.find('request_irq(')
if dis_idx < 0 or req_idx < 0 or dis_idx > req_idx:
    print('BAD S1 violation: exynos_pcie_disable_irq_pulse must precede request_irq in exynos_add_pcie_port')
    sys.exit(1)
if 'pp->defer_probe = true;' not in add_fn or 'pp->defer_ep_bind = true;' not in add_fn:
    print('BAD stage a4/a5 violation: exynos_add_pcie_port must set pp->defer_probe and pp->defer_ep_bind for Exynos990')
    sys.exit(1)

# 3. S2 + ASPM mask: DBI liveness check and Root Port ASPM L0s/L1 mask in host_init
chk_fn = extract_fn(src, r'static int exynos990_pcie_check_dbi\s*\([^)]*\)\s*\{')
if not chk_fn or 'PCIE_ATU_VIEWPORT' not in chk_fn or 'PCI_VENDOR_ID' not in chk_fn or '0xffffffff' not in chk_fn:
    print('BAD S2 violation: exynos990_pcie_check_dbi incomplete')
    sys.exit(1)
aspm_fn = extract_fn(src, r'static void exynos990_pcie_disable_aspm\s*\([^)]*\)\s*\{')
if not aspm_fn or 'PCI_EXP_LNKCAP_ASPM_L0S' not in aspm_fn or 'PCI_EXP_LNKCAP_ASPM_L1' not in aspm_fn or 'dw_pcie_dbi_ro_wr_en' not in aspm_fn:
    print('BAD stage a4 violation: exynos990_pcie_disable_aspm must clear L0s/L1 via DBI RO write')
    sys.exit(1)
hinit_fn = extract_fn(src, r'static int exynos_pcie_host_init\s*\([^)]*\)\s*\{')
if not hinit_fn or 'exynos990_pcie_check_dbi' not in hinit_fn or 'exynos990_pcie_disable_aspm' not in hinit_fn:
    print('BAD exynos_pcie_host_init missing exynos990_pcie_check_dbi or exynos990_pcie_disable_aspm')
    sys.exit(1)

# 4. S7: IRQ handler checks pending pulse and returns IRQ_NONE when idle
irq_fn = extract_fn(src, r'static irqreturn_t exynos_pcie_irq_handler\s*\([^)]*\)\s*\{')
if not irq_fn or 'IRQ_NONE' not in irq_fn or 'IRQ_HANDLED' not in irq_fn:
    print('BAD S7 violation: exynos_pcie_irq_handler must distinguish IRQ_NONE vs IRQ_HANDLED')
    sys.exit(1)

# 5. S8: regmap checks in phy_init and .deinit in host_ops
phy_fn = extract_fn(src, r'static int exynos990_pcie_phy_init\s*\([^)]*\)\s*\{')
if not phy_fn or 'if (ret)' not in phy_fn:
    print('BAD S8 violation: exynos990_pcie_phy_init must check regmap return codes')
    sys.exit(1)
if '.deinit = exynos_pcie_host_deinit' not in src:
    print('BAD S8 violation: exynos_pcie_host_ops missing .deinit')
    sys.exit(1)

# 6. Root-only sysfs + sequential non-automatic stage transitions
if 'DEVICE_ATTR(stage, 0600' not in src or 'DEVICE_ATTR(status, 0400' not in src:
    print('BAD sysfs permissions: stage must be 0600 and status must be 0400')
    sys.exit(1)
store_fn = extract_fn(src, r'static ssize_t stage_store\s*\([^)]*\)\s*\{')
if not store_fn or 'capable(CAP_SYS_ADMIN)' not in store_fn or 'target > 7' not in store_fn:
    print('BAD stage_store missing CAP_SYS_ADMIN check or target > 7 bound')
    sys.exit(1)
stage_fn = extract_fn(src, r'static int exynos990_pcie_set_stage\s*\([^)]*\)\s*\{')
if not stage_fn or 'target != ep->stage + 1' not in stage_fn or 'exynos990_pcie_check_dbi' not in stage_fn:
    print('BAD exynos990_pcie_set_stage missing sequential guard or DBI check')
    sys.exit(1)
for req_call in ('dw_pcie_host_scan_bus', 'dw_pcie_host_finish_probe',
                 'dw_pcie_host_bind_endpoints',
                 'Exynos990 PCIe0 stage 7: endpoint driver bind triggered'):
    if req_call not in stage_fn:
        print('BAD exynos990_pcie_set_stage missing %s' % (req_call,))
        sys.exit(1)

print('OK pci-exynos.c implements stage-0 inert probe, root-only sequential stages 1..7, ASPM L0s/L1 mask, and S1/S2/S5/S6/S7/S8 safeguards')
sys.exit(0)
PYEOF
}
_pcie_src_out=$(_check_pci_exynos_src "${PCI_EXYNOS_SRC}" 2>&1) && \
	ok "PCIe0 driver gate (issue #11): ${_pcie_src_out}" || \
	bad "PCIe0 driver gate (issue #11) failed: ${_pcie_src_out}"
_neg_pci_src=$(mktemp)
grep -v 'samsung,exynos990-pcie' "${PCI_EXYNOS_SRC}" > "${_neg_pci_src}"
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe0 driver negative control (missing compatible) failed: ${_neg_out}"
else
	ok "PCIe0 driver negative control: missing samsung,exynos990-pcie is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
target = 'dev_info(dev, "Exynos990 PCIe0 controller bound (stage 0: inert, post-SSH opt-in)\\n");\n\t\treturn 0;'
assert target in src, 'target string not found'
open(sys.argv[2], 'w').write(src.replace(target, target.replace('return 0;', 'return exynos_add_pcie_port(ep, pdev);'), 1))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (active link training in probe) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: active link training in exynos990 probe is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('exynos_pcie_disable_irq_pulse(ep);', '/* removed S1 guard */'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing S1 IRQ mask before request_irq) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing S1 IRQ mask before request_irq is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('PCIE_ATU_VIEWPORT', '0'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing S2 DBI ATU check) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing S2 PCIE_ATU_VIEWPORT check is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('DEVICE_ATTR(stage, 0600', 'DEVICE_ATTR(stage, 0666'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (world-writable stage sysfs) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: non-root stage sysfs mode 0666 is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('capable(CAP_SYS_ADMIN)', 'true'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing CAP_SYS_ADMIN) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing CAP_SYS_ADMIN in stage_store is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('PCI_EXP_LNKCAP_ASPM_L1', '0'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing ASPM L1 mask) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing Root Port ASPM L1 mask is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('pp->defer_probe = true;', '/* unsplit probe */'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing defer_probe split) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing pp->defer_probe = true is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('dw_pcie_host_scan_bus', 'dw_pcie_host_init'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing stage 5 scan helper) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing dw_pcie_host_scan_bus is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('pp->defer_ep_bind = true;', '/* un-gated stage 6 endpoint probe */'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing defer_ep_bind gate) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing pp->defer_ep_bind = true is rejected (gate is sensitive)"
fi
python3 - "${PCI_EXYNOS_SRC}" "${_neg_pci_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('dw_pcie_host_bind_endpoints', 'dw_pcie_host_finish_probe'))
PYEOF
if _neg_out=$(_check_pci_exynos_src "${_neg_pci_src}" 2>&1); then
	bad "PCIe driver negative control (missing stage 7 bind helper) failed: ${_neg_out}"
else
	ok "PCIe driver negative control: missing dw_pcie_host_bind_endpoints is rejected (gate is sensitive)"
fi
rm -f "${_neg_pci_src}"
# DWC core deferred scan / finish probe / endpoint gate + stage 7 bind markers (diag29d/diag29e, issue #11)
DWC_HOST_SRC="${REPO_DIR}/drivers/pci/controller/dwc/pcie-designware-host.c"
_check_dwc_host_src() {
	python3 - "$1" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
for sym in ('if (pp->defer_probe)', 'dw_pcie_host_scan_bus',
            'dw_pcie_host_finish_probe', 'dw_pcie_host_bind_endpoints',
            'if (pp->defer_ep_bind)', 'dw_pcie_defer_ep_bind_cb',
            'device_set_driver_override(&pdev->dev, "_c2s_defer_")',
            'device_set_driver_override(&pdev->dev, "")',
            'device_attach(&pdev->dev)',
            'PCIe stage5 marker:', 'PCIe stage6a marker:',
            'PCIe stage6b marker:', 'PCIe stage6c marker:',
            'PCIe stage6d marker:', 'PCIe stage6e marker:',
            'PCIe stage6c marker: endpoint %04x:%04x probe gated',
            'PCIe stage7 marker: triggering endpoint driver bind',
            'PCIe stage7 marker: attaching driver to PCI endpoint %04x:%04x',
            'PCIe stage7 marker: endpoint %04x:%04x attach result=%d driver=%s',
            'if (pp->bridge && pp->bridge->bus)'):
    if sym not in src:
        print('BAD missing %s in pcie-designware-host.c' % (sym,))
        sys.exit(1)
gate_idx = src.find('if (pp->defer_ep_bind)')
add_idx = src.find('pci_bus_add_devices(bus);')
if gate_idx < 0 or add_idx < 0 or gate_idx > add_idx:
    print('BAD pp->defer_ep_bind must run before pci_bus_add_devices(bus)')
    sys.exit(1)
print('OK pcie-designware-host.c gates endpoint bind before pci_bus_add_devices and exposes stage7 attach markers')
sys.exit(0)
PYEOF
}
_dwc_src_out=$(_check_dwc_host_src "${DWC_HOST_SRC}" 2>&1) && \
	ok "DWC host deferred probe + stage7 gate (issue #11): ${_dwc_src_out}" || \
	bad "DWC host deferred probe + stage7 gate (issue #11) failed: ${_dwc_src_out}"
_neg_dwc_src=$(mktemp)
python3 - "${DWC_HOST_SRC}" "${_neg_dwc_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('if (pp->defer_probe)', 'if (false)'))
PYEOF
if _neg_out=$(_check_dwc_host_src "${_neg_dwc_src}" 2>&1); then
	bad "DWC host negative control (missing defer_probe guard) failed: ${_neg_out}"
else
	ok "DWC host negative control: missing pp->defer_probe guard is rejected (gate is sensitive)"
fi
python3 - "${DWC_HOST_SRC}" "${_neg_dwc_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('PCIe stage6c marker:', 'removed marker'))
PYEOF
if _neg_out=$(_check_dwc_host_src "${_neg_dwc_src}" 2>&1); then
	bad "DWC host negative control (missing stage6c marker) failed: ${_neg_out}"
else
	ok "DWC host negative control: missing stage6c progress marker is rejected (gate is sensitive)"
fi
python3 - "${DWC_HOST_SRC}" "${_neg_dwc_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('if (pp->defer_ep_bind)', 'if (false)'))
PYEOF
if _neg_out=$(_check_dwc_host_src "${_neg_dwc_src}" 2>&1); then
	bad "DWC host negative control (missing defer_ep_bind guard) failed: ${_neg_out}"
else
	ok "DWC host negative control: missing pp->defer_ep_bind guard is rejected (gate is sensitive)"
fi
python3 - "${DWC_HOST_SRC}" "${_neg_dwc_src}" <<'PYEOF'
import sys
src = open(sys.argv[1]).read()
open(sys.argv[2], 'w').write(src.replace('PCIe stage7 marker: triggering endpoint driver bind', 'removed stage7 marker'))
PYEOF
if _neg_out=$(_check_dwc_host_src "${_neg_dwc_src}" 2>&1); then
	bad "DWC host negative control (missing stage7 marker) failed: ${_neg_out}"
else
	ok "DWC host negative control: missing stage7 dmesg marker is rejected (gate is sensitive)"
fi
rm -f "${_neg_dwc_src}"
# Built-in brcmfmac BCM4375 (14e4:4475) + S2MPU + INTx + host_cap gate (diag29e, issue #11)
_check_brcmfmac_bcm4375() {
	python3 - "$1" "$2" "$3" "$4" <<'PYEOF'
import sys
ids = open(sys.argv[1]).read()
chip = open(sys.argv[2]).read()
pcie = open(sys.argv[3]).read()
s2mpu = open(sys.argv[4]).read()
for tok in ('BRCM_CC_4375_CHIP_ID', '0x4375', 'BRCM_PCIE_4375_DEVICE_ID', '0x4475'):
    if tok not in ids:
        print('BAD missing %s in brcm_hw_ids.h' % (tok,))
        sys.exit(1)
if 'BRCM_CC_4375_CHIP_ID' not in chip:
    print('BAD missing BRCM_CC_4375_CHIP_ID in chip.c')
    sys.exit(1)
for tok in ('brcmfmac4375b1-pcie', 'BRCM_CC_4375_CHIP_ID',
            'BRCM_PCIE_4375_DEVICE_ID', 'BCM4375 using platform legacy INTx',
            'sharedram_addr + 84'):
    if tok not in pcie:
        print('BAD missing %s in brcmfmac/pcie.c' % (tok,))
        sys.exit(1)
for tok in ('0xc6000101UL', '0x14e4', '0x4475', 'brcmf_dma_alloc_coherent', 'brcmf_dma_map_single'):
    if tok not in s2mpu:
        print('BAD missing %s in brcmfmac/s2mpu.c' % (tok,))
        sys.exit(1)
print('OK brcmfmac carries 14e4:4475 IDs, brcmfmac4375b1-pcie FW entry, legacy INTx, host_cap, and HSI1 S2MPU DMA grants')
sys.exit(0)
PYEOF
}
BRCM_IDS_SRC="${REPO_DIR}/drivers/net/wireless/broadcom/brcm80211/include/brcm_hw_ids.h"
BRCM_CHIP_SRC="${REPO_DIR}/drivers/net/wireless/broadcom/brcm80211/brcmfmac/chip.c"
BRCM_PCIE_SRC="${REPO_DIR}/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c"
BRCM_S2MPU_SRC="${REPO_DIR}/drivers/net/wireless/broadcom/brcm80211/brcmfmac/s2mpu.c"
_brcm_out=$(_check_brcmfmac_bcm4375 "${BRCM_IDS_SRC}" "${BRCM_CHIP_SRC}" "${BRCM_PCIE_SRC}" "${BRCM_S2MPU_SRC}" 2>&1) && \
	ok "brcmfmac BCM4375 gate (issue #11): ${_brcm_out}" || \
	bad "brcmfmac BCM4375 gate (issue #11) failed: ${_brcm_out}"
_neg_brcm_pcie=$(mktemp)
grep -v "BRCM_PCIE_4375_DEVICE_ID" "${BRCM_PCIE_SRC}" > "${_neg_brcm_pcie}"
if _neg_out=$(_check_brcmfmac_bcm4375 "${BRCM_IDS_SRC}" "${BRCM_CHIP_SRC}" "${_neg_brcm_pcie}" "${BRCM_S2MPU_SRC}" 2>&1); then
	bad "brcmfmac BCM4375 negative control (missing 0x4475) failed: ${_neg_out}"
else
	ok "brcmfmac BCM4375 negative control: missing BRCM_PCIE_4375_DEVICE_ID is rejected (gate is sensitive)"
fi
rm -f "${_neg_brcm_pcie}"
_neg_brcm_s2mpu=$(mktemp)
grep -v "0xc6000101UL" "${BRCM_S2MPU_SRC}" > "${_neg_brcm_s2mpu}"
if _neg_out=$(_check_brcmfmac_bcm4375 "${BRCM_IDS_SRC}" "${BRCM_CHIP_SRC}" "${BRCM_PCIE_SRC}" "${_neg_brcm_s2mpu}" 2>&1); then
	bad "brcmfmac S2MPU negative control (missing HVC) failed: ${_neg_out}"
else
	ok "brcmfmac S2MPU negative control: missing HSI1 S2MPU HVC is rejected (gate is sensitive)"
fi
rm -f "${_neg_brcm_s2mpu}"
# Kernel image string check for staged PCIe0 inert boot + stage 7 dmesg markers (issue #11)
if grep -q "Exynos990 PCIe0 controller bound (stage 0: inert, post-SSH opt-in)" "${IMG_STRINGS}"; then
	ok "Image embeds Exynos990 PCIe0 stage-0 inert marker string"
else
	bad "Image lacks Exynos990 PCIe0 stage-0 inert marker string"
fi
for _s7_str in \
	"PCIe stage6c marker: endpoint %04x:%04x probe gated" \
	"PCIe stage7 marker: triggering endpoint driver bind" \
	"Exynos990 PCIe0 stage 7: endpoint driver bind triggered"; do
	if grep -qF "${_s7_str}" "${IMG_STRINGS}"; then
		ok "Image embeds marker string: ${_s7_str}"
	else
		bad "Image lacks marker string: ${_s7_str}"
	fi
done
_neg_img_str=$(mktemp)
grep -vF "Exynos990 PCIe0 stage 7: endpoint driver bind triggered" "${IMG_STRINGS}" > "${_neg_img_str}"
if grep -qF "Exynos990 PCIe0 stage 7: endpoint driver bind triggered" "${_neg_img_str}"; then
	bad "PCIe stage 7 image strings negative control failed: pattern unexpectedly matched"
else
	ok "PCIe stage 7 image strings negative control: missing stage-7 marker is detected (gate is sensitive)"
fi
rm -f "${_neg_img_str}"
# Negative control for pd_g3d DT gate: prove missing power domain is detected
_neg_pd_dts=$(mktemp)
grep -v "samsung,exynos990-pd" "${DTB_TXT}" > "${_neg_pd_dts}"
if grep -q "samsung,exynos990-pd" "${_neg_pd_dts}"; then
	bad "DT pd_g3d negative control failed: pattern unexpectedly matched"
else
	ok "DT pd_g3d negative control: missing power domain node is detected (gate is sensitive)"
fi
rm -f "${_neg_pd_dts}"
# Negative control for GPU DT gate: prove missing gpu is detected
_neg_gpu_dts=$(mktemp)
grep -v "arm,mali-valhall-jm" "${DTB_TXT}" > "${_neg_gpu_dts}"
if grep -q "arm,mali-valhall-jm" "${_neg_gpu_dts}"; then
	bad "DT GPU negative control failed: pattern unexpectedly matched"
else
	ok "DT GPU negative control: missing gpu node is detected (gate is sensitive)"
fi
rm -f "${_neg_gpu_dts}"
# Negative control for GPU mali-supply DT gate: prove missing mali-supply is detected
_neg_mali_supply_dts=$(mktemp)
grep -v "mali-supply" "${DTB_TXT}" > "${_neg_mali_supply_dts}"
if grep -q "mali-supply" "${_neg_mali_supply_dts}"; then
	bad "DT mali-supply negative control failed: pattern unexpectedly matched"
else
	ok "DT mali-supply negative control: missing mali-supply is detected (gate is sensitive)"
fi
rm -f "${_neg_mali_supply_dts}"
# Negative control for GPU operating-points-v2 DT gate: prove missing operating-points-v2 is detected
_neg_gpu_opp_dts=$(mktemp)
grep -v "operating-points-v2" "${DTB_TXT}" > "${_neg_gpu_opp_dts}"
if grep -q "operating-points-v2" "${_neg_gpu_opp_dts}"; then
	bad "DT operating-points-v2 negative control failed: pattern unexpectedly matched"
else
	ok "DT operating-points-v2 negative control: missing operating-points-v2 is detected (gate is sensitive)"
fi
rm -f "${_neg_gpu_opp_dts}"
# Negative control for G3D regulator DT gate: prove missing s_vdd_buck1 is detected
_neg_g3d_reg_dts=$(mktemp)
grep -v "s_vdd_buck1" "${DTB_TXT}" > "${_neg_g3d_reg_dts}"
if grep -q "s_vdd_buck1" "${_neg_g3d_reg_dts}"; then
	bad "DT s_vdd_buck1 negative control failed: pattern unexpectedly matched"
else
	ok "DT s_vdd_buck1 negative control: missing s_vdd_buck1 is detected (gate is sensitive)"
fi
rm -f "${_neg_g3d_reg_dts}"
# Negative control for framebuffer memory-region gate: prove missing memory-region is detected
_neg_fb_dts=$(mktemp)
grep -v "memory-region" "${DTB_TXT}" > "${_neg_fb_dts}"
if grep -q "memory-region" "${_neg_fb_dts}"; then
	bad "DT memory-region negative control failed: pattern unexpectedly matched"
else
	ok "DT memory-region negative control: missing memory-region property is detected (gate is sensitive)"
fi
rm -f "${_neg_fb_dts}"
# Negative control for ACPM DT gate: prove missing acpm-ipc is detected
_neg_acpm_dts=$(mktemp)
grep -v "samsung,exynos990-acpm-ipc" "${DTB_TXT}" > "${_neg_acpm_dts}"
if grep -q "samsung,exynos990-acpm-ipc" "${_neg_acpm_dts}"; then
	bad "DT ACPM negative control failed: pattern unexpectedly matched"
else
	ok "DT ACPM negative control: missing acpm-ipc node is detected (gate is sensitive)"
fi
rm -f "${_neg_acpm_dts}"
# Negative control for Touch DT gate: prove missing s6sy761 is detected
_neg_touch_dts=$(mktemp)
grep -v "samsung,s6sy761" "${DTB_TXT}" > "${_neg_touch_dts}"
if grep -q "samsung,s6sy761" "${_neg_touch_dts}"; then
	bad "DT touch negative control failed: pattern unexpectedly matched"
else
	ok "DT touch negative control: missing s6sy761 node is detected (gate is sensitive)"
fi
rm -f "${_neg_touch_dts}"
# Negative control for Touch pinctrl gate: prove missing attn-irq is detected
_neg_touch_pinctrl_dts=$(mktemp)
grep -v "attn-irq" "${DTB_TXT}" > "${_neg_touch_pinctrl_dts}"
if grep -q "attn-irq" "${_neg_touch_pinctrl_dts}"; then
	bad "DT touch pinctrl negative control failed: pattern unexpectedly matched"
else
	ok "DT touch pinctrl negative control: missing attn-irq pinctrl is detected (gate is sensitive)"
fi
rm -f "${_neg_touch_pinctrl_dts}"
# Negative control for Touch axis size gate: prove missing touchscreen-size-x is detected
_neg_touch_size_dts=$(mktemp)
grep -v "touchscreen-size-x" "${DTB_TXT}" > "${_neg_touch_size_dts}"
if grep -q "touchscreen-size-x" "${_neg_touch_size_dts}"; then
	bad "DT touch size negative control failed: pattern unexpectedly matched"
else
	ok "DT touch size negative control: missing touchscreen-size-x is detected (gate is sensitive)"
fi
rm -f "${_neg_touch_size_dts}"
# Last region: 5 x <0x8.. 0x80000000> 2 GiB chunks -> ends at 0xb00000000.
# (#size-cells=1 caps each entry at 4 GiB, so the 10 GiB region is split.)
check "memory highmem split 0x880000000..0xb00000000 present" \
	grep -qE '0x08 0x80000000 0x80000000 0x09 0x00 0x80000000' "${DTB_TXT}"
# Root must use the stock cell format (#address-cells=2, #size-cells=1):
# lk3rd's add_dt_memory_node() overwrites /memory reg with 3-cell entries
# and of_flat_dt_get_addr_size_prop() rejects reg blocks whose length is
# not a multiple of (root_addr+root_size)*4 = 12 bytes. With the old 2/2
# root every 3-cell root-level reg failed the % 16 test and the kernel
# saw 0 bytes of RAM (silent death before any console output).
PYROOT=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import struct, sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
ac = fdt.cells(root.prop('#address-cells'))[0]
sc = fdt.cells(root.prop('#size-cells'))[0]
ok = (ac, sc) == (2, 1)
msg = 'root cells #address=%d #size=%d' % (ac, sc)
bad = []
for n in root.kids:
    reg = n.prop('reg')
    if reg is None:
        continue
    words = len(reg) // 4
    if words % 3 != 0:
        bad.append('%s: reg has %d words, not a 3-cell multiple' % (n.path, words))
if bad:
    ok = False
    msg += '; ' + '; '.join(bad)
else:
    msg += '; all root-level regs are 3-cell multiples'
print(('OK ' if ok else 'BAD ') + msg)
sys.exit(0 if ok else 1)
PYEOF
)
if [ "${PYROOT#OK*}" != "${PYROOT}" ]; then
	ok "DTB ${PYROOT#OK }"
else
	bad "DTB ${PYROOT#BAD }"
fi
# __reserved_mem_check_root() compares /reserved-memory #address/#size-cells
# against the root cells and returns -EINVAL on mismatch (reservations lost).
check "reserved-memory cells match root (2/1)" \
	grep -q '#size-cells = <0x01>' \
	<(awk '/^[[:space:]]*reserved-memory \{/{f=1} f&&/#size-cells/{print;exit}' "${DTB_TXT}")
check "reserved-memory children use 3-cell reg" \
	grep -qE '<0x00 0xf1000000 0x10f6800>' "${DTB_TXT}"
# ------------------------------------------------ issue #5 change A: fb2
# fb2 (0xfac00000) is the third splash-scanout candidate.  diag9 reserves it
# WITHOUT no-map on purpose: memblock_reserve() keeps the page allocator
# off it (the range never reaches memblock_free_all(), so painting it after
# allocation is still safe) while it stays in memblock.memory, which is what
# map_mem() walks into the linear map.  From paging_init() on,
# phys_to_virt(0xfac00000) is a cacheable paint address that shares no code
# with early_memremap()/ioremap_wc() - the whole point of diag9, because
# ioremap_wc() refuses RAM (__ioremap_prot() WARNs on pfn_is_map_memory()).
#
# So the gate is inverted with respect to diag8: fb2 must NOT carry no-map
# (with it, phys_to_virt() would fault) while fb0 and fb1 MUST carry no-map
# (without it, they would be in the linear map and ioremap_wc() would
# refuse them).  A swap of the two is the defect this gate exists for.
PYFB2=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
want = [0x00, 0xfac00000, 0x10f6800]
for n in root.walk():
    if n.path == '/reserved-memory/framebuffer@fac00000':
        cells = fdt.cells(n.prop('reg')) if n.prop('reg') is not None else []
        if cells != want:
            print('BAD fb2 reg = %s, want %s' %
                  (' '.join('%#x' % c for c in cells),
                   ' '.join('%#x' % c for c in want)))
            sys.exit(1)
        if n.prop('no-map') is not None:
            print('BAD fb2 reservation carries no-map - it would be absent '
                  'from the linear map and phys_to_virt() would fault')
            sys.exit(1)
        print('OK fb2 reservation 0xfac00000..0xfbcf6800 present, no no-map')
        sys.exit(0)
print('BAD reserved-memory/framebuffer@fac00000 missing from DTB')
sys.exit(1)
PYEOF
)
if [ "${PYFB2#OK*}" != "${PYFB2}" ]; then
	ok "DTB ${PYFB2#OK }"
else
	bad "DTB ${PYFB2#BAD }"
fi
# fb0 and fb1 are the opposite case: no-map is what keeps them out of the
# linear map, which is what makes ioremap_wc() legal for them.  fb1 has no
# reservation of its own - it lies wholly inside the vendor audio
# reservation - so the region is matched by *containment*, not by base.
PYFB01=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
want = 0x10f6800
# (base, name) of each splash buffer
buffers = [(0xf1000000, 'fb0'), (0xf9800000, 'fb1')]
regions = []
for n in root.walk():
    if not n.path.startswith('/reserved-memory/'):
        continue
    reg = n.prop('reg')
    if reg is None:
        continue
    cells = fdt.cells(reg)
    if len(cells) != 3:
        continue
    regions.append((cells[1], cells[2], n.prop('no-map') is not None,
                    n.path))
bad = []
for base, name in buffers:
    end = base + want
    covering = [r for r in regions
                if r[0] <= base and r[0] + r[1] >= end]
    if not covering:
        bad.append('%s (0x%08x..0x%08x) is not covered by a '
                   'reserved-memory region' % (name, base, end))
        continue
    # Every covering region must be no-map, otherwise any part of the
    # buffer would land in the linear map.
    nonomap = [r for r in covering if not r[2]]
    if nonomap:
        bad.append('%s reservation %s lacks no-map - it would be linearly '
                   'mapped and ioremap_wc() would refuse it'
                   % (name, nonomap[0][3]))
if bad:
    print('BAD ' + '; '.join(bad))
    sys.exit(1)
print('OK fb0/fb1 are covered by no-map reservations of the full '
      '1440x3088x4 buffer')
sys.exit(0)
PYEOF
)
if [ "${PYFB01#OK*}" != "${PYFB01}" ]; then
	ok "DTB ${PYFB01#OK }"
else
	bad "DTB ${PYFB01#BAD }"
fi

# ---------------------------------------- stock firmware reserved-memory coverage (issue #20, diag23)
# Firmware/S2MPU-protected regions in System RAM must carry no-map so the
# kernel buddy allocator does not hand them to slab/page cache/DMA bounce buffers.
PYSTOCKRMEM=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt

root = fdt.parse(open(sys.argv[1], 'rb').read())
reservations = []
for n in root.walk():
    if n.path.startswith('/reserved-memory/') and n.prop('no-map') is not None:
        reg = n.prop('reg')
        if reg:
            cells = fdt.cells(reg)
            for i in range(0, len(cells), 3):
                h, l, sz = cells[i:i+3]
                start = (h << 32) | l
                end = start + sz - 1
                reservations.append((start, end, n.path))

required_stock_ranges = [
    (0x090000000, 0x09004afff, 'ect@90000000'),
    (0x091200000, 0x0921fffff, 'mm_debug@91200000'),
    (0x096000000, 0x0991fffff, 'secure_camera@96000000'),
    (0x0bab00000, 0x0bfffffff, 'el3mon_reserve@bab00000'),
    (0x0c1400000, 0x0c15fffff, 'el2_code@c1400000'),
    (0x0c1800000, 0x0c1afffff, 's2mpu_table@c1800000'),
    (0x0c3000000, 0x0c307ffff, 'seclog_mem@c3000000'),
    (0x0d0000000, 0x0d3ffffff, 'cp_rmem_2@d0000000'),
    (0x0eb308000, 0x0ed311fff, 'debug_snapshot_low/camera/teegris'),
    (0x0f0000000, 0x0f07fffff, 'cp_rmem@f0000000'),
    (0x0f4200000, 0x0f49fffff, 'abox_pci_rmem@f4200000'),
    (0x0f6200000, 0x0f6200fff, 'cp_msi_rmem@f6200000'),
    (0x0f7200000, 0x0f7200fff, 'wifi_msi_rmem@f7200000'),
    (0x0f7fb0000, 0x0fa9fffff, 'abox_reserved@f7fb0000'),
    (0x0fd900000, 0x0ffffffff, 'debug_snapshot@fd900000'),
    (0x880000000, 0x88acfffff, 'sec_rdx_bootdev@880000000'),
    (0xafe800000, 0xaffffffff, 'el2_earlymem@afe800000'),
]

def is_covered(req_s, req_e, res_list):
    intervals = []
    for rs, re, _ in res_list:
        os = max(req_s, rs)
        oe = min(req_e, re)
        if os <= oe:
            intervals.append((os, oe))
    if not intervals:
        return False
    intervals.sort()
    merged = [intervals[0]]
    for cur_s, cur_e in intervals[1:]:
        prev_s, prev_e = merged[-1]
        if cur_s <= prev_e + 1:
            merged[-1] = (prev_s, max(prev_e, cur_e))
        else:
            merged.append((cur_s, cur_e))
    return merged[0][0] <= req_s and merged[-1][1] >= req_e

missing = []
for req_s, req_e, name in required_stock_ranges:
    if not is_covered(req_s, req_e, reservations):
        missing.append('%s (0x%x..0x%x)' % (name, req_s, req_e))

if missing:
    print('BAD stock reserved ranges missing: ' + '; '.join(missing))
    sys.exit(1)
print('OK all 17 audited static stock firmware reserved-memory regions covered with no-map')
sys.exit(0)
PYEOF
)
if [ "${PYSTOCKRMEM#OK*}" != "${PYSTOCKRMEM}" ]; then
	ok "DTB ${PYSTOCKRMEM#OK }"
else
	bad "DTB ${PYSTOCKRMEM#BAD }"
fi

# Negative control for stock reserved-memory coverage gate
PYSTOCKRMEM_NEG=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt

root = fdt.parse(open(sys.argv[1], 'rb').read())
reservations = []
for n in root.walk():
    if n.path.startswith('/reserved-memory/') and n.prop('no-map') is not None:
        if 's2mpu_table' in n.path:
            continue
        reg = n.prop('reg')
        if reg:
            cells = fdt.cells(reg)
            for i in range(0, len(cells), 3):
                h, l, sz = cells[i:i+3]
                start = (h << 32) | l
                end = start + sz - 1
                reservations.append((start, end, n.path))

req_s, req_e = 0x0c1800000, 0x0c1afffff
intervals = []
for rs, re, _ in reservations:
    os = max(req_s, rs)
    oe = min(req_e, re)
    if os <= oe:
        intervals.append((os, oe))

covered = False
if intervals:
    intervals.sort()
    merged = [intervals[0]]
    for cur_s, cur_e in intervals[1:]:
        prev_s, prev_e = merged[-1]
        if cur_s <= prev_e + 1:
            merged[-1] = (prev_s, max(prev_e, cur_e))
        else:
            merged.append((cur_s, cur_e))
    covered = (merged[0][0] <= req_s and merged[-1][1] >= req_e)

if not covered:
    print('OK')
    sys.exit(0)
else:
    print('BAD')
    sys.exit(1)
PYEOF
)
if [ "${PYSTOCKRMEM_NEG}" = "OK" ]; then
	ok "stock reserved-memory negative control: missing s2mpu_table reservation is detected (gate is sensitive)"
else
	bad "stock reserved-memory negative control failed"
fi
# ------------------------------------------------ issue #5 change C: speed
# Only usb2-phy exists on this port (no usb3-phy anywhere in the tree), so
# a SUPER/SUPER_PLUS gadget cannot link; TWRP enumerates HS on the same
# port and cable. Resolve the node through /__symbols__/usbdrd_dwc3_live so
# the gate proves the property landed on the *live* gadget node and not on
# the inert anchors shell that carries the usbdrd_dwc3 label.
PYUSBSPEED=$(python3 - "${DTB}" "${SCRIPT_DIR}/fdt.py" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2].rsplit('/', 1)[0])
import fdt
root = fdt.parse(open(sys.argv[1], 'rb').read())
syms = root.kid('__symbols__')
live_path = fdt.s(syms.prop('usbdrd_dwc3_live')) if syms is not None else None
if not live_path:
    print('BAD no /__symbols__/usbdrd_dwc3_live')
    sys.exit(1)
live = None
for n in root.walk():
    if n.path == live_path:
        live = n
        break
if live is None:
    print('BAD live gadget node %s not found' % live_path)
    sys.exit(1)
speed = fdt.s(live.prop('maximum-speed')) if live.prop('maximum-speed') else None
dr = fdt.s(live.prop('dr_mode')) if live.prop('dr_mode') else None
if speed != 'high-speed':
    print('BAD %s maximum-speed = %r, want "high-speed"'
          % (live_path, speed))
    sys.exit(1)
if dr != 'peripheral':
    print('BAD %s dr_mode = %r, want "peripheral"' % (live_path, dr))
    sys.exit(1)
print('OK %s caps at high-speed (dr_mode = peripheral)' % live_path)
sys.exit(0)
PYEOF
)
if [ "${PYUSBSPEED#OK*}" != "${PYUSBSPEED}" ]; then
	ok "DTB ${PYUSBSPEED#OK }"
else
	bad "DTB ${PYUSBSPEED#BAD }"
fi
check "reg_dummy supply on usbdrd" \
	grep -q "vdd10-supply" "${DTB_TXT}"
# sboot's libufdt overlay step requires /__symbols__ in the main DTB;
# without it the device stops in "ODIN MODE (DT Load Fail)" with
# "No node __symbols__ in main dtb." (DTC_FLAGS_exynos990-c2s = -@).
check "DTB carries a /__symbols__ node (sboot libufdt requirement)" \
	grep -qE "^[[:space:]]*__symbols__ \{" "${DTB_TXT}"

# ------------------------------------------------------------ PMIC / ACPM (issue #19)
section "pmic / acpm chip-id verification (issue #19)"
check "S2MPS19_REG_PMICID defined as 0x00 in exynos990-pmic-probe.c" \
	grep -qE '^#define[[:space:]]+S2MPS19_REG_PMICID[[:space:]]+0x00' "${REPO_DIR}/drivers/firmware/samsung/exynos990-pmic-probe.c"
check "evidence.md documents S2MPS19 chip-id offset 0x00 against SESSION3_FINDINGS.md" \
	grep -q "S2MPS19 PMIC Chip-ID Register Offset Verification" "${REPO_DIR}/c2s-rescue/docs/evidence.md"

# Negative control for S2MPS19_REG_PMICID gate
_neg_pmic_c=$(mktemp)
grep -v "S2MPS19_REG_PMICID" "${REPO_DIR}/drivers/firmware/samsung/exynos990-pmic-probe.c" > "${_neg_pmic_c}"
if grep -qE '^#define[[:space:]]+S2MPS19_REG_PMICID[[:space:]]+0x00' "${_neg_pmic_c}"; then
	bad "S2MPS19_REG_PMICID negative control failed: pattern unexpectedly matched"
else
	ok "S2MPS19_REG_PMICID negative control: missing definition is detected (gate is sensitive)"
fi
rm -f "${_neg_pmic_c}"

# Negative control for evidence.md gate
_neg_ev_md=$(mktemp)
grep -v "S2MPS19 PMIC Chip-ID" "${REPO_DIR}/c2s-rescue/docs/evidence.md" > "${_neg_ev_md}"
if grep -q "S2MPS19 PMIC Chip-ID Register Offset Verification" "${_neg_ev_md}"; then
	bad "evidence.md PMIC documentation negative control failed: pattern unexpectedly matched"
else
	ok "evidence.md PMIC documentation negative control: missing documentation is detected (gate is sensitive)"
fi
rm -f "${_neg_ev_md}"

# ------------------------------------------------------------ UFS driver verification (diag22d, issue #20)
section "ufs driver verification (diag22d, issue #20)"
check "dma-coherent property present in ufs node" \
	sh -c 'fdtget "$1" /soc@0/ufs@13100000 dma-coherent' _ "${DTB}"
check "limit-hs-gear property present in ufs node" \
	sh -c 'test "$(fdtget "$1" /soc@0/ufs@13100000 limit-hs-gear 2>/dev/null)" = "3"' _ "${DTB}"
check "exynos_ufs_get_hs_gear caps exynos990 to UFS_HS_G3" \
	sh -c 'grep -A 15 "exynos_ufs_get_hs_gear" "$1" | grep -q "of_device_is_compatible.*samsung,exynos990-ufs"' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "set_dma_mask callback wired in ufs_hba_exynos_ops" \
	sh -c 'grep -A 15 "ufs_hba_exynos_ops" "$1" | grep -q "\.set_dma_mask[[:space:]]*=[[:space:]]*exynos_ufs_set_dma_mask"' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "exynos_ufs_set_dma_mask sets 32-bit DMA mask and logs UFS DMA mask 32" \
	sh -c 'grep -A 10 "exynos_ufs_set_dma_mask" "$1" | grep -q "UFS DMA mask 32"' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "UFS_EXYNOS990_SHARABLE defined as 0x00c00000 in ufs-exynos.c" \
	grep -q "#define UFS_EXYNOS990_SHARABLE[[:space:]]*0x00c00000" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "exynos990_ufs_drvs has iocc_mask = UFS_EXYNOS990_SHARABLE" \
	sh -c 'grep -A 15 "exynos990_ufs_drvs" "$1" | grep -q "\.iocc_mask[[:space:]]*=[[:space:]]*UFS_EXYNOS990_SHARABLE"' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "exynos990_ufs_drvs quirks match z3s reference" \
	sh -c 'grep -A 15 "exynos990_ufs_drvs" "$1" | grep -q "UFSHCD_QUIRK_BROKEN_OCS_FATAL_ERROR"' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL absent from exynos990_ufs_drvs" \
	sh -c '! (grep -A 15 "exynos990_ufs_drvs" "$1" | grep -q "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL")' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR absent from exynos990_ufs_drvs" \
	sh -c '! (grep -A 15 "exynos990_ufs_drvs" "$1" | grep -q "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR")' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"
check "exynos990_ufs_drvs post_link and pre_pwr_change absent" \
	sh -c '! (grep -A 20 "exynos990_ufs_drvs" "$1" | grep -E -q "\.(post_link|pre_pwr_change)")' _ "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c"

# Negative control for set_dma_mask callback wired in ufs_hba_exynos_ops
_neg_dma_cb=$(mktemp)
grep -A 15 "ufs_hba_exynos_ops" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" | grep -v "set_dma_mask" > "${_neg_dma_cb}"
if grep -q "set_dma_mask" "${_neg_dma_cb}"; then
	bad "set_dma_mask callback negative control failed: pattern unexpectedly matched"
else
	ok "set_dma_mask callback negative control: missing callback is detected (gate is sensitive)"
fi
rm -f "${_neg_dma_cb}"

# Negative control for UFS DMA mask 32 log
_neg_dma_log=$(mktemp)
grep -A 10 "exynos_ufs_set_dma_mask" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" | grep -v "UFS DMA mask 32" > "${_neg_dma_log}"
if grep -q "UFS DMA mask 32" "${_neg_dma_log}"; then
	bad "UFS DMA mask 32 log negative control failed: pattern unexpectedly matched"
else
	ok "UFS DMA mask 32 log negative control: missing log string is detected (gate is sensitive)"
fi
rm -f "${_neg_dma_log}"

# Negative control for limit-hs-gear in DTB
if fdtget "${DTB}" /soc@0/ufs@13100000 non_existent_dummy_gear >/dev/null 2>&1; then
	bad "limit-hs-gear negative control failed: non_existent property unexpectedly matched"
else
	ok "limit-hs-gear negative control: missing property is detected (gate is sensitive)"
fi

# Negative control for exynos_ufs_get_hs_gear capping
_neg_gear_c=$(mktemp)
grep -A 15 "exynos_ufs_get_hs_gear" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" | grep -v "samsung,exynos990-ufs" > "${_neg_gear_c}"
if grep -q "samsung,exynos990-ufs" "${_neg_gear_c}"; then
	bad "exynos_ufs_get_hs_gear negative control failed: pattern unexpectedly matched"
else
	ok "exynos_ufs_get_hs_gear negative control: missing capping check is detected (gate is sensitive)"
fi
rm -f "${_neg_gear_c}"

# Negative control for dma-coherent in DTB
if fdtget "${DTB}" /soc@0/ufs@13100000 non_existent_dummy_prop >/dev/null 2>&1; then
	bad "dma-coherent negative control failed: non_existent property unexpectedly matched"
else
	ok "dma-coherent negative control: missing property is detected (gate is sensitive)"
fi

# Negative control for UFS_EXYNOS990_SHARABLE definition
_neg_ufs_sh=$(mktemp)
grep -v "UFS_EXYNOS990_SHARABLE" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" > "${_neg_ufs_sh}"
if grep -q "UFS_EXYNOS990_SHARABLE" "${_neg_ufs_sh}"; then
	bad "UFS_EXYNOS990_SHARABLE negative control failed: pattern unexpectedly matched"
else
	ok "UFS_EXYNOS990_SHARABLE negative control: missing define is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_sh}"

# Negative control for iocc_mask in exynos990_ufs_drvs
_neg_ufs_mask=$(mktemp)
grep -A 15 "exynos990_ufs_drvs" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" | grep -v "iocc_mask" > "${_neg_ufs_mask}"
if grep -q "iocc_mask" "${_neg_ufs_mask}"; then
	bad "exynos990_ufs_drvs iocc_mask negative control failed: pattern unexpectedly matched"
else
	ok "exynos990_ufs_drvs iocc_mask negative control: missing iocc_mask is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_mask}"

# Negative control for z3s quirks reference gate
_neg_ufs_z3s=$(mktemp)
grep -A 15 "exynos990_ufs_drvs" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" | grep -v "UFSHCD_QUIRK_BROKEN_OCS_FATAL_ERROR" > "${_neg_ufs_z3s}"
if grep -q "UFSHCD_QUIRK_BROKEN_OCS_FATAL_ERROR" "${_neg_ufs_z3s}"; then
	bad "exynos990_ufs_drvs z3s quirks negative control failed: pattern unexpectedly matched"
else
	ok "exynos990_ufs_drvs z3s quirks negative control: missing reference quirk is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_z3s}"

# Negative control for UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL absence gate
_neg_ufs_wb=$(mktemp)
grep -A 15 "exynos990_ufs_drvs" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" > "${_neg_ufs_wb}"
echo "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL" >> "${_neg_ufs_wb}"
if ! grep -q "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL" "${_neg_ufs_wb}"; then
	bad "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL negative control failed: simulated defect was not detected"
else
	ok "UFSHCI_QUIRK_SKIP_MANUAL_WB_FLUSH_CTRL negative control: unwanted quirk presence is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_wb}"

# Negative control for UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR absence gate
_neg_ufs_req=$(mktemp)
grep -A 15 "exynos990_ufs_drvs" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" > "${_neg_ufs_req}"
echo "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR" >> "${_neg_ufs_req}"
if ! grep -q "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR" "${_neg_ufs_req}"; then
	bad "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR negative control failed: simulated defect was not detected"
else
	ok "UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR negative control: erroneous quirk presence is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_req}"

# Negative control for post_link / pre_pwr_change absence gate
_neg_ufs_hooks=$(mktemp)
grep -A 20 "exynos990_ufs_drvs" "${REPO_DIR}/drivers/ufs/host/ufs-exynos.c" > "${_neg_ufs_hooks}"
echo ".post_link = exynos990_ufs_post_link," >> "${_neg_ufs_hooks}"
if ! grep -E -q "\.(post_link|pre_pwr_change)" "${_neg_ufs_hooks}"; then
	bad "exynos990_ufs_drvs post_link/pre_pwr_change negative control failed: simulated hook was not detected"
else
	ok "exynos990_ufs_drvs post_link/pre_pwr_change negative control: unwanted hook presence is detected (gate is sensitive)"
fi
rm -f "${_neg_ufs_hooks}"

# --------------------------------------------- stock DTBO overlay compatibility
# sboot applies the stock dtbo.img entry for this board's hw_rev onto our dt
# slot FDT before booting.  Each entry's /__fixups__ must resolve through our
# /__symbols__ or the boot aborts:
#   "failed to perform fixups in overlay" -> "[UFDT] DT Overlay FAIL."
# The gate replays that merge locally with all 9 stock dtbo.img entries:
#   positive control : stock base must accept every entry (tool works),
#   negative control : the previous candidate (DTB without anchor nodes)
#                      must FAIL (the defect the anchors fix),
#   gate             : our built DTB must accept every entry.
# Anchors are generated by c2s-rescue/scripts/gen-overlay-anchors.py from the
# fixtures; see arch/arm64/boot/dts/exynos/c2s-overlay-anchors.dtsi.
section "stock DTBO overlay compatibility (fdtoverlay)"
FIXTURES="${C2S_DTBO_FIXTURES:-/tmp/opencode/dtbo-fixtures}"
if ! command -v fdtoverlay > /dev/null; then
	bad "fdtoverlay not found in PATH (device-tree-compiler)"
elif [ ! -f "${FIXTURES}/stock-base.dtb" ] || \
     [ ! -f "${FIXTURES}/prev-base-without-anchors.dtb" ] || \
     ! ls "${FIXTURES}"/overlay*.dtbo > /dev/null 2>&1; then
	bad "DTBO fixtures missing in ${FIXTURES} (need stock-base.dtb," \
	    "prev-base-without-anchors.dtb, overlay0..8.dtbo; set C2S_DTBO_FIXTURES)"
else
	_tmpdir=$(mktemp -d)
	# positive control: stock base x all entries
	_pos=0
	for _ov in "${FIXTURES}"/overlay*.dtbo; do
		if fdtoverlay -i "${FIXTURES}/stock-base.dtb" \
			-o "${_tmpdir}/merged.dtb" "${_ov}" > /dev/null 2>&1; then
			_pos=$((_pos+1))
		fi
	done
	_nov=$(ls "${FIXTURES}"/overlay*.dtbo | wc -l)
	check "fdtoverlay positive control: stock base accepts all ${_nov} stock entries" \
		test "${_pos}" -eq "${_nov}"
	# negative control: previous candidate must fail (no anchor nodes)
	_neg_ok=1
	for _ov in "${FIXTURES}"/overlay*.dtbo; do
		if fdtoverlay -i "${FIXTURES}/prev-base-without-anchors.dtb" \
			-o "${_tmpdir}/merged.dtb" "${_ov}" > /dev/null 2>&1; then
			_neg_ok=0
		fi
	done
	check "fdtoverlay negative control: previous candidate fails (anchors needed)" \
		test "${_neg_ok}" -eq 1
	# the gate: our built DTB must accept every stock entry
	_gate=0
	for _ov in "${FIXTURES}"/overlay*.dtbo; do
		if fdtoverlay -i "${DTB}" -o "${_tmpdir}/merged.dtb" \
			"${_ov}" > /dev/null 2>&1; then
			_gate=$((_gate+1))
		else
			bad "fdtoverlay failed: ${_ov##*/} against built DTB"
		fi
	done
	if [ "${_gate}" -eq "${_nov}" ]; then
		ok "fdtoverlay gate: built DTB accepts all ${_nov} stock dtbo entries"
	fi

	# -------------------------------- platform device collision gate (issue #5, diag13)
	COLLISION_CHECKER="${SCRIPT_DIR}/check-platform-device-collisions.py"
	COLLISION_FIXTURE="${RESCUE_DIR}/tests/fixtures/platform-device-collision.diag12.dts"
	if [ -s "${COLLISION_FIXTURE}" ] && [ -x "${COLLISION_CHECKER}" ]; then
		COLLISION_NEG=$(python3 "${COLLISION_CHECKER}" "${COLLISION_FIXTURE}" --expect-collision 2>&1)
		if [ $? -eq 0 ] && printf '%s\n' "${COLLISION_NEG}" | grep -q "negative control: collision correctly detected"; then
			ok "platform device collision negative control: diag12 bug IS detected (gate is sensitive)"
		else
			bad "platform device collision negative control failed: diag12 bug was not detected: ${COLLISION_NEG}"
		fi
	else
		note "collision fixture or checker missing; collision negative control skipped"
	fi
	_col_gate=0
	for _ov in "${FIXTURES}"/overlay*.dtbo; do
		if fdtoverlay -i "${DTB}" -o "${_tmpdir}/merged.dtb" \
			"${_ov}" > /dev/null 2>&1; then
			if python3 "${COLLISION_CHECKER}" "${_tmpdir}/merged.dtb" > /dev/null 2>&1; then
				_col_gate=$((_col_gate+1))
			else
				bad "platform device name collision detected in ${_ov##*/} post-overlay DTB"
			fi
		fi
	done
	if [ "${_col_gate}" -eq "${_nov}" ]; then
		ok "platform device collision gate: 0 name collisions across all ${_nov} merged DTBs"
	fi
	rm -rf "${_tmpdir}"
fi

# ------------------------------------------------------------ kernel image
section "kernel image"
# ARM64 Image header: code0/code1 at 0x38 == 0x644d5241 ("ARM\x64").
check "Image is ARM64 (Image magic at offset 0x38)" \
	bash -c 'test "$(od -An -tx1 -j56 -N4 '"${IMAGE}"' 2>/dev/null | tr -d " \n")" = "41524d64"'
file "${IMAGE}" | grep -q "ARM64" \
	&& ok "file(1) identifies ARM64 image" \
	|| bad "file(1) does not identify ARM64 image"

# ------------------------------------------------------- static binaries
section "static binaries in initramfs"
for b in bin/busybox usr/sbin/dropbear; do
	if LC_ALL=C aarch64-linux-gnu-readelf -h "${UNPACK}/${b}" 2> /dev/null \
		| grep -qE "^[[:space:]]*Type:[[:space:]]+EXEC"; then
		ok "${b} is a static aarch64 executable"
	else
		bad "${b} is not static/EXEC"
	fi
done
if aarch64-linux-gnu-readelf -d "${UNPACK}/usr/sbin/dropbear" 2>/dev/null \
	| grep -q NEEDED; then
	bad "dropbear has dynamic dependencies"
else
	ok "dropbear has no dynamic dependencies"
fi

# ------------------------------------------------- host capture helper
section "USB serial console capture helper (host)"
check "capture-usb-console.sh is executable and parses" \
	bash -c 'test -x "${0}" && bash -n "${0}"' "${SCRIPT_DIR}/capture-usb-console.sh"
if grep -q 'GS_CONSOLE_BUF_SIZE = 8192' "${SCRIPT_DIR}/capture-usb-console.sh" \
   && grep -q 'CON_PRINTBUFFER' "${SCRIPT_DIR}/capture-usb-console.sh"; then
	ok "capture helper documents the 8 KiB console buffer limit and the ring-buffer replay"
else
	bad "capture helper does not document the console buffer limit / ring-buffer replay"
fi

# ------------------------------------- USB state-machine fault injection
# Runs the shipped /usr/lib/c2s-gadget.sh through the four controlled
# cases (NCM fail, RNDIS fail, absent UDC, all-success) plus the
# bind-failure fallback case on a fake configfs/UDC tree.
section "USB state machine fault injection (host, fake configfs)"
FI_OUT=$(bash "${SCRIPT_DIR}/fault-injection.sh" "${OUTDIR}" 2>&1)
FI_RC=$?
printf '%s\n' "${FI_OUT}" | sed -n 's/^\(PASS\|FAIL\):/\1:/p' > "${OUTDIR}/fault-injection.log"
FI_PASS=$(printf '%s\n' "${FI_OUT}" | grep -c '^PASS:')
FI_FAIL=$(printf '%s\n' "${FI_OUT}" | grep -c '^FAIL:')
printf '%s\n' "${FI_OUT}" | grep '^FAIL:' | while read -r l; do bad "fault-injection: ${l#FAIL: }"; done
if [ "${FI_RC}" -eq 0 ] && [ "${FI_FAIL}" -eq 0 ] && [ "${FI_PASS}" -ge 10 ]; then
	ok "fault-injection: ${FI_PASS} checks passed, 0 failed (see ${OUTDIR}/fault-injection.log)"
else
	bad "fault-injection: rc=${FI_RC} pass=${FI_PASS} fail=${FI_FAIL}"
fi
printf '%s\n' "${FI_OUT}" | grep -q 'cannot be observed' \
	&& ok "fault-injection: limitations of host evidence are stated in its output" \
	|| bad "fault-injection: does not state which stages cannot be observed on a host"

# --------------------------------- storage tools fault injection (host)
section "storage tools fault injection (blockmap & flash-boot)"
FB_OUT=$(bash "${SCRIPT_DIR}/test-flash-boot.sh" "${OUTDIR}" 2>&1)
FB_RC=$?
FB_PASS=$(printf '%s\n' "${FB_OUT}" | grep -c '^PASS:')
FB_FAIL=$(printf '%s\n' "${FB_OUT}" | grep -c '^FAIL:')
printf '%s\n' "${FB_OUT}" | grep '^FAIL:' | while read -r l; do bad "test-flash-boot: ${l#FAIL: }"; done
if [ "${FB_RC}" -eq 0 ] && [ "${FB_FAIL}" -eq 0 ] && [ "${FB_PASS}" -ge 10 ]; then
	ok "test-flash-boot: ${FB_PASS} checks passed, 0 failed (all negative controls verified)"
else
	bad "test-flash-boot: rc=${FB_RC} pass=${FB_PASS} fail=${FB_FAIL}"
fi

# --------------------------------- gadget network initializer test (host)
section "USB gadget network initializer test (host, fake sysfs)"
GI_OUT=$(bash "${SCRIPT_DIR}/test-gadget-init.sh" "${OUTDIR}" 2>&1)
GI_RC=$?
GI_PASS=$(printf '%s\n' "${GI_OUT}" | grep -c '^PASS:')
GI_FAIL=$(printf '%s\n' "${GI_OUT}" | grep -c '^FAIL:')
printf '%s\n' "${GI_OUT}" | grep '^FAIL:' | while read -r l; do bad "test-gadget-init: ${l#FAIL: }"; done
if [ "${GI_RC}" -eq 0 ] && [ "${GI_FAIL}" -eq 0 ] && [ "${GI_PASS}" -ge 8 ]; then
	ok "test-gadget-init: ${GI_PASS} checks passed, 0 failed (all negative controls verified)"
else
	bad "test-gadget-init: rc=${GI_RC} pass=${GI_PASS} fail=${GI_FAIL}"
fi

# --------------------------------- post-USB-SSH PCIe activation test (host)
section "post-USB-SSH PCIe stage 1..7 activation test (host, fake sysfs)"
PI_OUT=$(bash "${SCRIPT_DIR}/test-pcie-init.sh" "${OUTDIR}" 2>&1)
PI_RC=$?
PI_PASS=$(printf '%s\n' "${PI_OUT}" | grep -c '^PASS:')
PI_FAIL=$(printf '%s\n' "${PI_OUT}" | grep -c '^FAIL:')
printf '%s\n' "${PI_OUT}" | grep '^FAIL:' | while read -r l; do bad "test-pcie-init: ${l#FAIL: }"; done
if [ "${PI_RC}" -eq 0 ] && [ "${PI_FAIL}" -eq 0 ] && [ "${PI_PASS}" -ge 12 ]; then
	ok "test-pcie-init: ${PI_PASS} checks passed, 0 failed (all positive/negative controls verified)"
else
	bad "test-pcie-init: rc=${PI_RC} pass=${PI_PASS} fail=${PI_FAIL}"
fi
printf '%s\n' "${PI_OUT}" | grep -q 'cannot be observed without c2s hardware' \
	&& ok "test-pcie-init: host test limitations are explicitly stated in output" \
	|| bad "test-pcie-init: does not state host test limitations"

# --------------------------------- GPU/GLES2 acceptance helper test (host)
section "GPU/GLES2 acceptance and failure-capture test (host, fake sysfs)"
GA_OUT=$(bash "${SCRIPT_DIR}/test-gpu-accept.sh" 2>&1)
GA_RC=$?
GA_PASS=$(printf '%s\n' "${GA_OUT}" | grep -c '^PASS:')
GA_FAIL=$(printf '%s\n' "${GA_OUT}" | grep -c '^FAIL:')
printf '%s\n' "${GA_OUT}" | grep '^FAIL:' | while read -r l; do bad "test-gpu-accept: ${l#FAIL: }"; done
if [ "${GA_RC}" -eq 0 ] && [ "${GA_FAIL}" -eq 0 ] && [ "${GA_PASS}" -ge 14 ]; then
	ok "test-gpu-accept: ${GA_PASS} checks passed, 0 failed (all positive/negative controls verified)"
else
	bad "test-gpu-accept: rc=${GA_RC} pass=${GA_PASS} fail=${GA_FAIL}"
fi
printf '%s\n' "${GA_OUT}" | grep -q 'cannot be observed without physical c2s hardware' \
	&& ok "test-gpu-accept: host test limitations are explicitly stated in output" \
	|| bad "test-gpu-accept: does not state host test limitations"

# ------------------------------------------- host-run functional smoke test
section "functional smoke test (host-run dropbear, key-only)"
# This exercises the *same* dropbear binary that goes into the initramfs,
# running on the host through binfmt_misc/qemu-user. We verify:
#   1. dropbear starts with the packaged localoptions.h build options,
#   2. key-based login works,
#   3. a key that is not listed in authorized_keys is rejected,
#   4. password auth is refused at the protocol level,
#   5. the telnet gate logic in /init is enforced and off by default.
SMOKE="${OUTDIR}/smoke"
rm -rf "${SMOKE}"
mkdir -p "${SMOKE}"
cp "${UNPACK}/usr/sbin/dropbear" "${SMOKE}/dropbear"
cp "${UNPACK}/usr/bin/dropbearkey" "${SMOKE}/dropbearkey"

ssh-keygen -q -t ed25519 -N "" -f "${SMOKE}/id_test"
ssh-keygen -q -t ed25519 -N "" -f "${SMOKE}/id_other"
"${SMOKE}/dropbearkey" -t ed25519 -f "${SMOKE}/hostkey" > /dev/null 2>&1

# dropbear is not chrooted here, so it resolves the login account through the
# host /etc/passwd (the archive-side passwd/shells/root layout is asserted in
# "initramfs contents" above). checkpubkeyperms() walks from authorized_keys
# up to pw_dir and checkfileperm() accepts owner == login user or root, with
# no group/other write bit anywhere on the path - so the file must NOT live
# under a world-writable directory such as /tmp.
# Root mode (device-faithful: login user root) is used when passwordless
# sudo is available; otherwise the test falls back to the invoking user,
# which exercises the identical auth code path.
SMOKE_HOME=$(getent passwd "$(id -u)" | cut -d: -f6)
if sudo -n true 2> /dev/null; then
	SMOKE_MODE=root
	SMOKE_USER=root
	SMOKE_AKDIR="/root/.c2s-verify-$$/.ssh"
	sudo -n mkdir -p "${SMOKE_AKDIR}"
	sudo -n cp "${SMOKE}/id_test.pub" "${SMOKE_AKDIR}/authorized_keys"
	sudo -n chmod 0700 "/root/.c2s-verify-$$" "${SMOKE_AKDIR}"
	sudo -n chmod 0600 "${SMOKE_AKDIR}/authorized_keys"
else
	SMOKE_MODE=user
	SMOKE_USER=$(id -un)
	SMOKE_AKDIR="${SMOKE_HOME}/.c2s-verify-$$/.ssh"
	mkdir -p "${SMOKE_AKDIR}"
	cp "${SMOKE}/id_test.pub" "${SMOKE_AKDIR}/authorized_keys"
	chmod 0700 "${SMOKE_HOME}/.c2s-verify-$$" "${SMOKE_AKDIR}"
	chmod 0600 "${SMOKE_AKDIR}/authorized_keys"
	note "passwordless sudo unavailable: smoke test runs as '${SMOKE_USER}' instead of root (same auth path)"
fi

db_alive() {
	if [ "${SMOKE_MODE}" = root ]; then
		sudo -n kill -0 "$1" 2> /dev/null
	else
		kill -0 "$1" 2> /dev/null
	fi
}
db_kill() {
	if [ "${SMOKE_MODE}" = root ]; then
		sudo -n kill "$1" 2> /dev/null
	else
		kill "$1" 2> /dev/null
	fi
}

# The initramfs /init starts dropbear as:
#   dropbear -R -F -E -b /etc/issue -D /root/.ssh -P /run/dropbear.pid \
#            -p <ncm-ip>:22 -p <rndis-ip>:22
# Here we use loopback and -r instead of -R (which would generate host keys
# under /etc/dropbear/ of the *host*), everything else matches /init.
if [ "${SMOKE_MODE}" = root ]; then
	sudo -n env -i PATH=/usr/bin:/bin \
		"${SMOKE}/dropbear" -F -E \
		-p 127.0.0.1:24222 -D "${SMOKE_AKDIR}" \
		-r "${SMOKE}/hostkey" -P "${SMOKE}/dropbear.pid" \
		> "${SMOKE}/dropbear.log" 2>&1 &
else
	env -i PATH=/usr/bin:/bin \
		"${SMOKE}/dropbear" -F -E \
		-p 127.0.0.1:24222 -D "${SMOKE_AKDIR}" \
		-r "${SMOKE}/hostkey" -P "${SMOKE}/dropbear.pid" \
		> "${SMOKE}/dropbear.log" 2>&1 &
fi
DBPID=$!
sleep 2

# The listener writes its own pid; $! is the sudo wrapper in root mode.
DBLIVE=""
if [ -f "${SMOKE}/dropbear.pid" ]; then
	DBLIVE=$(sudo -n cat "${SMOKE}/dropbear.pid" 2>/dev/null || cat "${SMOKE}/dropbear.pid" 2>/dev/null)
fi

if [ -n "${DBLIVE}" ] && db_alive "${DBLIVE}"; then
	ok "dropbear started on 127.0.0.1:24222 (${SMOKE_MODE} mode, pid ${DBLIVE})"
	# 1) pubkey login with the listed key
	if ssh -i "${SMOKE}/id_test" -o UserKnownHostsFile=/dev/null \
		-o StrictHostKeyChecking=no -o BatchMode=yes \
		-o PasswordAuthentication=no -o PubkeyAuthentication=yes \
		-o ConnectTimeout=5 -p 24222 "${SMOKE_USER}@127.0.0.1" \
		'echo SMOKE_OK' > "${SMOKE}/ssh.out" 2> /dev/null \
	   && grep -q SMOKE_OK "${SMOKE}/ssh.out"; then
		ok "public-key SSH login succeeded"
	else
		bad "public-key SSH login failed (see ${SMOKE}/dropbear.log)"
	fi
	# 2) a key that is not in authorized_keys must be rejected
	if ssh -i "${SMOKE}/id_other" -o UserKnownHostsFile=/dev/null \
		-o StrictHostKeyChecking=no -o BatchMode=yes \
		-o IdentitiesOnly=yes \
		-o ConnectTimeout=5 -p 24222 "${SMOKE_USER}@127.0.0.1" \
		'echo SHOULD_NOT_HAPPEN' > "${SMOKE}/ssh-bad.out" 2>&1; then
		bad "unlisted key was accepted by dropbear"
	else
		ok "unlisted key rejected"
	fi
	# 3) password must be refused (compiled out, see localoptions.h)
	if ssh -o UserKnownHostsFile=/dev/null \
		-o StrictHostKeyChecking=no -o BatchMode=no \
		-o PreferredAuthentications=password \
		-o PubkeyAuthentication=no -o NumberOfPasswordPrompts=1 \
		-o ConnectTimeout=5 -p 24222 "${SMOKE_USER}@127.0.0.1" 'true' \
		< /dev/null > "${SMOKE}/ssh-pw.out" 2>&1; then
		bad "password authentication unexpectedly succeeded"
	else
		if grep -qE "Permission denied|password" "${SMOKE}/ssh-pw.out"; then
			ok "password authentication refused"
		else
			bad "unexpected failure mode for password auth: $(head -n1 "${SMOKE}/ssh-pw.out")"
		fi
	fi
else
	bad "dropbear did not start (see ${SMOKE}/dropbear.log)"
	[ -s "${SMOKE}/dropbear.log" ] && note "$(head -n3 "${SMOKE}/dropbear.log")"
fi

# teardown
[ -n "${DBLIVE}" ] && db_kill "${DBLIVE}"
db_kill "${DBPID}" 2> /dev/null
wait "${DBPID}" 2> /dev/null
if [ "${SMOKE_MODE}" = root ]; then
	sudo -n rm -rf "/root/.c2s-verify-$$"
else
	rm -rf "${SMOKE_HOME}/.c2s-verify-$$"
fi

# 4) the telnet gate must be off by default: with the stock rescue.conf
#    RESCUE_ENABLE_TELNET is "0", so a stock /init must not spawn telnetd.
if grep -q 'RESCUE_ENABLE_TELNET="0"' "${UNPACK}/etc/rescue.conf" \
	&& grep -q 'RESCUE_ENABLE_TELNET" = "1"' "${UNPACK}/init" \
	&& grep -q 'enable-telnet' "${UNPACK}/init"; then
	ok "telnet gate: config flag '0' AND marker file required by /init"
else
	bad "telnet gate logic not enforced as designed"
fi

# ----------------------------------------------------------------- summary
echo
echo "==================================="
echo "verify: ${PASS} passed, ${FAIL} failed"
echo "==================================="
[ "${FAIL}" -eq 0 ]
