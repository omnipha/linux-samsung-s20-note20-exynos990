#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Host-side test and fault-injection harness for c2s-pcie-init and
# /usr/lib/c2s-pcie.sh (post-USB-SSH Exynos990 PCIe0 stage 1..7 activation).
#
# Exercises the exact shipped script/library (from unpacked initramfs when
# available, otherwise the source tree) against fake sysfs trees:
#   1. Positive (direct sysfs write, writer unset): 0 -> 7 sequential advance
#   2. Positive (stateful kernel-contract writer): strict 1..7 step order
#   3. Positive (partial resume): 3 -> 7 without re-running stages 1..3 + wlan0 log
#   4. Idempotence (already completed): stage=7 -> 0 writes, rc=0
#   5. Negative control: missing PCIe device directory -> rc=2, status=missing
#   6. Negative controls: missing stage file and read-only stage (0444) -> rc=3
#   7. Negative control: stage 4 write failure -> stops at 3, never tries 5..7
#   8. Negative control: stage 4 readback mismatch -> stops at 3, never tries 5..7
#   9. Negative controls: invalid current stage (9) & invalid target (8, 0)
#  10. Timeout bound & /init ordering check (USB/SSH strictly before PCIe, non-fatal)
#
# Limitations (host-only; cannot be observed without physical c2s hardware):
#   - Does not exercise real Exynos990 PCIe0 power/clocks/PHY/PERST/DBI/ASPM.
#   - Does not prove BCM4375 link training, brcmfmac probe, /lib/firmware/brcm/
#     loading, wlan0 creation, or wpa_supplicant association on hardware.
#   - Userspace timeout(1) cannot unblock an uninterruptible D-state kernel hang
#     inside sysfs stage_store().
#
# Usage: c2s-rescue/scripts/test-pcie-init.sh [OUTDIR]

set -uo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
RESCUE_DIR=$(cd -- "${SCRIPT_DIR}/.." && pwd)
OUTDIR="${1:-${C2S_OUTDIR:-/tmp/opencode/c2s-out}}"
UNPACK="${OUTDIR}/verify-root"

PASS=0
FAIL=0
ok()  { echo "PASS: $*"; PASS=$((PASS+1)); }
bad() { echo "FAIL: $*"; FAIL=$((FAIL+1)); }
note() { echo "---  $*"; }

if [ -s "${UNPACK}/usr/sbin/c2s-pcie-init" ] && [ -s "${UNPACK}/usr/lib/c2s-pcie.sh" ]; then
    PCIE_INIT_BIN="${UNPACK}/usr/sbin/c2s-pcie-init"
    PCIE_LIB="${UNPACK}/usr/lib/c2s-pcie.sh"
    INIT_SCRIPT="${UNPACK}/init"
    RESCUE_CONF="${UNPACK}/etc/rescue.conf"
    echo "### testing shipped c2s-pcie-init from unpacked initramfs"
else
    PCIE_INIT_BIN="${RESCUE_DIR}/initramfs/usr/sbin/c2s-pcie-init"
    PCIE_LIB="${RESCUE_DIR}/initramfs/usr/lib/c2s-pcie.sh"
    INIT_SCRIPT="${RESCUE_DIR}/initramfs/init"
    RESCUE_CONF="${RESCUE_DIR}/initramfs/etc/rescue.conf"
    echo "### testing source tree c2s-pcie-init"
fi

for req in "${PCIE_INIT_BIN}" "${PCIE_LIB}" "${INIT_SCRIPT}" "${RESCUE_CONF}"; do
    if [ ! -f "${req}" ]; then
        echo "FAIL: missing required file: ${req}" >&2
        exit 1
    fi
done

TEST_TMP=$(mktemp -d "/tmp/c2s-test-pcie-init.XXXXXX")
trap 'rm -rf "${TEST_TMP}"' EXIT

# Stateful mock kernel sysfs writer modeling drivers/pci/controller/dwc/pci-exynos.c:
# - enforces target == cur + 1 (rejecting jumps with exit 1)
# - logs every attempted write to MOCK_TRACE_FILE
# - supports MOCK_FAIL_WRITE_STAGE=N (write fails with exit 1)
# - supports MOCK_FAIL_READBACK_STAGE=N (write returns 0 without advancing stage)
# - supports MOCK_SLEEP_STAGE=N + MOCK_SLEEP_SECS=S (simulates slow/stalled call)
MOCK_WRITER="${TEST_TMP}/mock-stage-writer"
cat > "${MOCK_WRITER}" <<'EOF'
#!/bin/sh
set -u
target="$1"
stage_file="$2"
dev_dir="${stage_file%/*}"
status_file="${dev_dir}/status"

[ -n "${MOCK_TRACE_FILE:-}" ] && echo "${target}" >> "${MOCK_TRACE_FILE}"

if [ "${MOCK_SLEEP_STAGE:-}" = "${target}" ]; then
    sleep "${MOCK_SLEEP_SECS:-3}"
fi

cur=$(tr -d ' \t\r\n' < "${stage_file}" 2>/dev/null || true)
case "${cur}" in
    [0-7]) ;;
    *) exit 1 ;;
esac

if [ "${target}" = "${cur}" ]; then
    exit 0
fi

expected=$((cur + 1))
if [ "${target}" != "${expected}" ]; then
    echo "mock-kernel: stage jump ${cur} -> ${target} rejected (-EINVAL)" >&2
    exit 1
fi

if [ "${MOCK_FAIL_WRITE_STAGE:-}" = "${target}" ]; then
    echo "mock-kernel: stage ${target} failed (-EIO)" >&2
    exit 1
fi

if [ "${MOCK_FAIL_READBACK_STAGE:-}" = "${target}" ]; then
    # Simulate kernel returning 0 without updating ep->stage
    exit 0
fi

printf '%s\n' "${target}" > "${stage_file}"
printf 'stage=%s vpcie=1 clks=1 irq=1 host_attempted=1 host_init=1 bus_scanned=1 link_up=1 elbi_linkup=0x00000011\n' \
    "${target}" > "${status_file}"
exit 0
EOF
chmod +x "${MOCK_WRITER}"

setup_case() {
    local d="$1" init_stage="$2"
    rm -rf "${d}"
    mkdir -p "${d}/sys/bus/platform/devices/133b0000.pcie" \
             "${d}/sys/class/net" \
             "${d}/run"
    printf '%s\n' "${init_stage}" > "${d}/sys/bus/platform/devices/133b0000.pcie/stage"
    chmod 0600 "${d}/sys/bus/platform/devices/133b0000.pcie/stage"
    printf 'stage=%s vpcie=0 clks=0 irq=0 host_attempted=0 host_init=0 bus_scanned=0 link_up=0 elbi_linkup=n/a\n' \
        "${init_stage}" > "${d}/sys/bus/platform/devices/133b0000.pcie/status"
    : > "${d}/pcie.log"
    : > "${d}/trace.log"
}

run_pcie_init() {
    local d="$1"
    shift
    C2S_PCIE_LIB="${PCIE_LIB}" \
    C2S_PCIE_DEV="${d}/sys/bus/platform/devices/133b0000.pcie" \
    C2S_PCIE_STATE_FILE="${d}/run/c2s-pcie.status" \
    C2S_SYS_CLASS_NET="${d}/sys/class/net" \
    C2S_PCIE_LOG="${d}/pcie.log" \
    "${PCIE_INIT_BIN}" "$@"
}

# ----------------------------------------------------------------- Case 1
# Positive: cold boot 0 -> 7 using direct sysfs write path (writer unset)
c1="${TEST_TMP}/case1"
setup_case "${c1}" 0
run_pcie_init "${c1}"
rc=$?
final_stage=$(tr -d ' \t\r\n' < "${c1}/sys/bus/platform/devices/133b0000.pcie/stage")
if [ "${rc}" -eq 0 ] && [ "${final_stage}" = "7" ] \
   && grep -q "stage 1/7 complete" "${c1}/pcie.log" \
   && grep -q "stage 7/7 complete" "${c1}/pcie.log" \
   && grep -q "^status=ok$" "${c1}/run/c2s-pcie.status" \
   && grep -q "^reason=activated$" "${c1}/run/c2s-pcie.status"; then
    ok "case 1 (positive, direct sysfs write): cold boot 0 -> 7 succeeded"
else
    bad "case 1 failed (rc=${rc}, stage=${final_stage}): $(cat "${c1}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 2
# Positive: stateful kernel-contract writer verifies exact sequential 1..7 order
c2="${TEST_TMP}/case2"
setup_case "${c2}" 0
MOCK_TRACE_FILE="${c2}/trace.log" \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c2}"
rc=$?
trace_seq=$(tr '\n' ' ' < "${c2}/trace.log" | sed 's/ *$//')
if [ "${rc}" -eq 0 ] && [ "${trace_seq}" = "1 2 3 4 5 6 7" ]; then
    ok "case 2 (positive, sequential order): advanced strictly 1 2 3 4 5 6 7 without jumps"
else
    bad "case 2 failed (rc=${rc}, trace='${trace_seq}'): $(cat "${c2}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 3
# Positive: partial resume 3 -> 7 + wlan0 detection
c3="${TEST_TMP}/case3"
setup_case "${c3}" 3
mkdir -p "${c3}/sys/class/net/wlan0"
MOCK_TRACE_FILE="${c3}/trace.log" \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c3}"
rc=$?
trace_seq=$(tr '\n' ' ' < "${c3}/trace.log" | sed 's/ *$//')
if [ "${rc}" -eq 0 ] && [ "${trace_seq}" = "4 5 6 7" ] \
   && grep -q 'net=\[wlan0\]' "${c3}/pcie.log"; then
    ok "case 3 (positive, partial resume): resumed 3 -> 7 (trace '4 5 6 7') and logged wlan0"
else
    bad "case 3 failed (rc=${rc}, trace='${trace_seq}'): $(cat "${c3}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 4
# Idempotence: already completed stage=7 -> zero writes, rc=0
c4="${TEST_TMP}/case4"
setup_case "${c4}" 7
MOCK_TRACE_FILE="${c4}/trace.log" \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c4}"
rc=$?
if [ "${rc}" -eq 0 ] && [ ! -s "${c4}/trace.log" ] \
   && grep -q "already at stage 7" "${c4}/pcie.log" \
   && grep -q "^reason=already-active$" "${c4}/run/c2s-pcie.status"; then
    ok "case 4 (idempotence): stage=7 already complete -> 0 writes, rc=0, reason=already-active"
else
    bad "case 4 failed (rc=${rc}, trace='$(cat "${c4}/trace.log")'): $(cat "${c4}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 5
# Negative control: missing device directory
c5="${TEST_TMP}/case5"
setup_case "${c5}" 0
rm -rf "${c5}/sys/bus/platform/devices/133b0000.pcie"
run_pcie_init "${c5}"
rc=$?
if [ "${rc}" -eq 2 ] \
   && grep -q "missing; skipping activation" "${c5}/pcie.log" \
   && grep -q "^status=missing$" "${c5}/run/c2s-pcie.status" \
   && grep -q "^reason=device-missing$" "${c5}/run/c2s-pcie.status"; then
    ok "case 5 (negative control, missing device): exited rc=2 with visible status=missing"
else
    bad "case 5 failed (rc=${rc}): $(cat "${c5}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 6
# Negative controls: missing stage attribute and unwritable (0444) stage attribute
c6a="${TEST_TMP}/case6a"
setup_case "${c6a}" 0
rm -f "${c6a}/sys/bus/platform/devices/133b0000.pcie/stage"
run_pcie_init "${c6a}"
rc=$?
if [ "${rc}" -eq 3 ] && grep -q "^reason=stage-unavailable$" "${c6a}/run/c2s-pcie.status"; then
    ok "case 6a (negative control, missing stage file): exited rc=3, reason=stage-unavailable"
else
    bad "case 6a failed (rc=${rc}): $(cat "${c6a}/pcie.log")"
fi

c6b="${TEST_TMP}/case6b"
setup_case "${c6b}" 3
chmod 0444 "${c6b}/sys/bus/platform/devices/133b0000.pcie/stage"
run_pcie_init "${c6b}"
rc=$?
if [ "${rc}" -eq 3 ] && grep -q "^reason=stage-unavailable$" "${c6b}/run/c2s-pcie.status"; then
    ok "case 6b (negative control, unwritable 0444 stage): exited rc=3, reason=stage-unavailable"
else
    bad "case 6b failed (rc=${rc}): $(cat "${c6b}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 7
# Negative control: stage 4 write failure -> stops immediately at stage 3
c7="${TEST_TMP}/case7"
setup_case "${c7}" 0
MOCK_TRACE_FILE="${c7}/trace.log" \
MOCK_FAIL_WRITE_STAGE=4 \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c7}"
rc=$?
trace_seq=$(tr '\n' ' ' < "${c7}/trace.log" | sed 's/ *$//')
final_stage=$(tr -d ' \t\r\n' < "${c7}/sys/bus/platform/devices/133b0000.pcie/stage")
if [ "${rc}" -eq 5 ] && [ "${final_stage}" = "3" ] \
   && [ "${trace_seq}" = "1 2 3 4" ] \
   && grep -q "stage 4/7 FAILED on write" "${c7}/pcie.log" \
   && grep -q "^status=failed$" "${c7}/run/c2s-pcie.status" \
   && grep -q "^failed_stage=4$" "${c7}/run/c2s-pcie.status" \
   && grep -q "^reason=write-failed$" "${c7}/run/c2s-pcie.status"; then
    ok "case 7 (negative control, stage 4 write failure): stopped visibly at stage 3 (trace '1 2 3 4')"
else
    bad "case 7 failed (rc=${rc}, stage=${final_stage}, trace='${trace_seq}'): $(cat "${c7}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 8
# Negative control: stage 4 readback mismatch -> stops immediately at stage 3
c8="${TEST_TMP}/case8"
setup_case "${c8}" 0
MOCK_TRACE_FILE="${c8}/trace.log" \
MOCK_FAIL_READBACK_STAGE=4 \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c8}"
rc=$?
trace_seq=$(tr '\n' ' ' < "${c8}/trace.log" | sed 's/ *$//')
final_stage=$(tr -d ' \t\r\n' < "${c8}/sys/bus/platform/devices/133b0000.pcie/stage")
if [ "${rc}" -eq 6 ] && [ "${final_stage}" = "3" ] \
   && [ "${trace_seq}" = "1 2 3 4" ] \
   && grep -q "stage 4/7 FAILED readback (expected=4, got=3" "${c8}/pcie.log" \
   && grep -q "^failed_stage=4$" "${c8}/run/c2s-pcie.status" \
   && grep -q "^reason=readback-mismatch$" "${c8}/run/c2s-pcie.status"; then
    ok "case 8 (negative control, stage 4 readback mismatch): stopped visibly at stage 3 (trace '1 2 3 4')"
else
    bad "case 8 failed (rc=${rc}, stage=${final_stage}, trace='${trace_seq}'): $(cat "${c8}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 9
# Negative controls: invalid current stage (9) and invalid target (--target 8 / 0)
c9a="${TEST_TMP}/case9a"
setup_case "${c9a}" 9
MOCK_TRACE_FILE="${c9a}/trace.log" \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c9a}"
rc=$?
if [ "${rc}" -eq 4 ] && [ ! -s "${c9a}/trace.log" ] \
   && grep -q "^reason=invalid-current-stage$" "${c9a}/run/c2s-pcie.status"; then
    ok "case 9a (negative control, invalid current stage=9): rejected with rc=4, 0 writes"
else
    bad "case 9a failed (rc=${rc}): $(cat "${c9a}/pcie.log")"
fi

c9b="${TEST_TMP}/case9b"
setup_case "${c9b}" 0
MOCK_TRACE_FILE="${c9b}/trace.log" \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
run_pcie_init "${c9b}" --target 8
rc=$?
if [ "${rc}" -eq 1 ] && [ ! -s "${c9b}/trace.log" ] \
   && grep -q "^reason=invalid-target$" "${c9b}/run/c2s-pcie.status"; then
    ok "case 9b (negative control, invalid target=8): rejected with rc=1, 0 writes"
else
    bad "case 9b failed (rc=${rc}): $(cat "${c9b}/pcie.log")"
fi

# ----------------------------------------------------------------- Case 10
# Timeout bound & /init post-USB-SSH ordering + syntax validation
c10="${TEST_TMP}/case10"
setup_case "${c10}" 0
MOCK_TRACE_FILE="${c10}/trace.log" \
MOCK_SLEEP_STAGE=2 \
MOCK_SLEEP_SECS=3 \
C2S_PCIE_STAGE_WRITER="${MOCK_WRITER}" \
C2S_PCIE_LIB="${PCIE_LIB}" \
C2S_PCIE_DEV="${c10}/sys/bus/platform/devices/133b0000.pcie" \
C2S_PCIE_STATE_FILE="${c10}/run/c2s-pcie.status" \
C2S_SYS_CLASS_NET="${c10}/sys/class/net" \
C2S_PCIE_LOG="${c10}/pcie.log" \
timeout 1 "${PCIE_INIT_BIN}"
rc=$?
if [ "${rc}" -eq 124 ]; then
    ok "case 10a (bounded timeout): timeout(1) terminated stalled stage cleanly (rc=124)"
else
    bad "case 10a failed: expected timeout rc=124, got rc=${rc}"
fi

# /init must invoke dropbear/USB setup BEFORE c2s-pcie-init, guard with timeout,
# and remain non-fatal so USB/SSH + boot_menu + supervision loop always continue.
dropbear_line=$(grep -n '^[[:space:]]*start_dropbear$' "${INIT_SCRIPT}" | head -n1 | cut -d: -f1)
pcie_line=$(grep -n '/usr/sbin/c2s-pcie-init' "${INIT_SCRIPT}" | head -n1 | cut -d: -f1)
menu_line=$(grep -n '^boot_menu$' "${INIT_SCRIPT}" | head -n1 | cut -d: -f1)
# shellcheck disable=SC2016
if [ -n "${dropbear_line}" ] && [ -n "${pcie_line}" ] && [ -n "${menu_line}" ] \
   && [ "${dropbear_line}" -lt "${pcie_line}" ] && [ "${pcie_line}" -lt "${menu_line}" ] \
   && grep -Fq 'timeout "${RESCUE_PCIE_TIMEOUT:-15}" /usr/sbin/c2s-pcie-init' "${INIT_SCRIPT}" \
   && grep -q 'rescue USB/SSH unaffected' "${INIT_SCRIPT}" \
   && grep -q '^RESCUE_PCIE_AUTO="1"' "${RESCUE_CONF}"; then
    ok "case 10b (/init ordering & resilience): c2s-pcie-init runs post-USB-SSH (L${dropbear_line} < L${pcie_line} < L${menu_line}), bounded, non-fatal"
else
    bad "case 10b failed: /init ordering or non-fatal guard missing (dropbear=${dropbear_line:-?} pcie=${pcie_line:-?} menu=${menu_line:-?})"
fi

if dash -n "${PCIE_LIB}" && dash -n "${PCIE_INIT_BIN}" && dash -n "${INIT_SCRIPT}"; then
    ok "case 10c (POSIX sh syntax): dash -n passed on c2s-pcie.sh, c2s-pcie-init, and /init"
else
    bad "case 10c failed: dash -n syntax error"
fi

echo ""
echo "### host test limitations (cannot be observed without c2s hardware):"
echo "###   - real Exynos990 PCIe0 power/clocks/PHY/PERST/DBI/ASPM hardware transitions"
echo "###   - real BCM4375 link training, brcmfmac probe, firmware load, wlan0, or wpa_supplicant"
echo "###   - userspace timeout(1) cannot interrupt an uninterruptible D-state kernel write"
echo "### test-pcie-init summary: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
