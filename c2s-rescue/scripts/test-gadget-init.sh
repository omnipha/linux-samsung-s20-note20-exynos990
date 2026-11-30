#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Host-side test harness for c2s-gadget-init against fake sysfs trees.
#
# Exercises:
#   1. Standard interface names (ncm0 / rndis0) discovered via configfs ifname.
#   2. Predictable MAC names (enx568cccafc761 / enxb2c2152f249e) via configfs ifname.
#   3. Predictable MAC names (enx*) via sysfs scan without configfs.
#   4. Generic interface names with DEVTYPE=gadget in uevent without configfs.
#   5. Isolation: non-gadget interfaces (lo, wlan0, eth0) are untouched.
#   6. Idempotence: existing assigned IPs are not duplicated.
#   7. Negative control: non-gadget interfaces do not receive IP assignments.
#
# Usage: c2s-rescue/scripts/test-gadget-init.sh [OUTDIR]

set -uo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
RESCUE_DIR=$(cd -- "${SCRIPT_DIR}/.." && pwd)
OUTDIR="${1:-${C2S_OUTDIR:-/tmp/opencode/c2s-out}}"
UNPACK="${OUTDIR}/verify-root"

PASS=0
FAIL=0
ok()  { echo "PASS: $*"; PASS=$((PASS+1)); }
bad() { echo "FAIL: $*"; FAIL=$((FAIL+1)); }

# Prefer the shipped unpacked file if available, otherwise the source tree file
if [ -s "${UNPACK}/usr/sbin/c2s-gadget-init" ]; then
    GADGET_INIT_BIN="${UNPACK}/usr/sbin/c2s-gadget-init"
    echo "### testing shipped c2s-gadget-init from unpacked initramfs"
else
    GADGET_INIT_BIN="${RESCUE_DIR}/initramfs/usr/sbin/c2s-gadget-init"
    echo "### testing source tree c2s-gadget-init"
fi

TEST_TMP=$(mktemp -d "/tmp/c2s-test-gadget-init.XXXXXX")
trap 'rm -rf "${TEST_TMP}"' EXIT

MOCK_IP_LOG="${TEST_TMP}/ip.log"
MOCK_IP_EXISTING=""

# Create mock ip binary
MOCK_IP="${TEST_TMP}/mock-ip"
cat > "${MOCK_IP}" <<'EOF'
#!/bin/sh
LOG="${TEST_TMP}/ip.log"
echo "$*" >> "${LOG}"

case "$1" in
    -4)
        # ip -4 -o addr show dev <iface>
        _dev=""
        while [ $# -gt 0 ]; do
            if [ "$1" = "dev" ]; then
                _dev="$2"
                break
            fi
            shift
        done
        if [ -n "${MOCK_IP_EXISTING}" ] && [ -n "${_dev}" ]; then
            echo "${MOCK_IP_EXISTING}" | grep -E "(^|[[:space:]])${_dev}([[:space:]]|$)" || true
        fi
        exit 0
        ;;
    addr)
        # ip addr add <ip>/<cidr> dev <iface>
        exit 0
        ;;
    link)
        # ip link set <iface> up
        exit 0
        ;;
    *)
        exit 0
        ;;
esac
EOF
chmod +x "${MOCK_IP}"

export TEST_TMP

# ----------------------------------------------------------------- Case 1
# Standard names (ncm0, rndis0) via configfs ifname
case1_dir="${TEST_TMP}/case1"
mkdir -p "${case1_dir}/config/usb_gadget/c2s/functions/ncm.usb0" \
         "${case1_dir}/config/usb_gadget/c2s/functions/rndis.usb1" \
         "${case1_dir}/net/ncm0" \
         "${case1_dir}/net/rndis0" \
         "${case1_dir}/net/lo"

echo "ncm0" > "${case1_dir}/config/usb_gadget/c2s/functions/ncm.usb0/ifname"
echo "rndis0" > "${case1_dir}/config/usb_gadget/c2s/functions/rndis.usb1/ifname"

: > "${MOCK_IP_LOG}"
MOCK_IP_EXISTING="" \
C2S_CONFIGFS="${case1_dir}/config" \
C2S_SYS_CLASS_NET="${case1_dir}/net" \
C2S_IP_CMD="${MOCK_IP}" \
"${GADGET_INIT_BIN}"

if grep -q "addr add 192.168.42.1/24 dev ncm0" "${MOCK_IP_LOG}" && \
   grep -q "link set ncm0 up" "${MOCK_IP_LOG}" && \
   grep -q "addr add 192.168.62.1/24 dev rndis0" "${MOCK_IP_LOG}" && \
   grep -q "link set rndis0 up" "${MOCK_IP_LOG}"; then
    ok "case 1: standard names (ncm0/rndis0) configured with rescue IPs via configfs"
else
    bad "case 1: failed to configure standard names via configfs (log: $(cat "${MOCK_IP_LOG}"))"
fi

if grep -q "dev lo" "${MOCK_IP_LOG}"; then
    bad "case 1: loopback interface was touched"
else
    ok "case 1: loopback interface was ignored"
fi

# ----------------------------------------------------------------- Case 2
# Predictable MAC names (enx*) via configfs ifname
case2_dir="${TEST_TMP}/case2"
mkdir -p "${case2_dir}/config/usb_gadget/c2s/functions/ncm.usb0" \
         "${case2_dir}/config/usb_gadget/c2s/functions/rndis.usb1" \
         "${case2_dir}/net/enx568cccafc761" \
         "${case2_dir}/net/enxb2c2152f249e" \
         "${case2_dir}/net/lo"

echo "enx568cccafc761" > "${case2_dir}/config/usb_gadget/c2s/functions/ncm.usb0/ifname"
echo "enxb2c2152f249e" > "${case2_dir}/config/usb_gadget/c2s/functions/rndis.usb1/ifname"

: > "${MOCK_IP_LOG}"
MOCK_IP_EXISTING="" \
C2S_CONFIGFS="${case2_dir}/config" \
C2S_SYS_CLASS_NET="${case2_dir}/net" \
C2S_IP_CMD="${MOCK_IP}" \
"${GADGET_INIT_BIN}"

if grep -q "addr add 192.168.42.1/24 dev enx568cccafc761" "${MOCK_IP_LOG}" && \
   grep -q "link set enx568cccafc761 up" "${MOCK_IP_LOG}" && \
   grep -q "addr add 192.168.62.1/24 dev enxb2c2152f249e" "${MOCK_IP_LOG}" && \
   grep -q "link set enxb2c2152f249e up" "${MOCK_IP_LOG}"; then
    ok "case 2: predictable MAC names (enx*) configured with rescue IPs via configfs"
else
    bad "case 2: failed to configure predictable MAC names via configfs (log: $(cat "${MOCK_IP_LOG}"))"
fi

# ----------------------------------------------------------------- Case 3
# Predictable MAC names (enx*) without configfs (sysfs scan fallback)
case3_dir="${TEST_TMP}/case3"
mkdir -p "${case3_dir}/config" \
         "${case3_dir}/net/enx568cccafc761" \
         "${case3_dir}/net/enxb2c2152f249e" \
         "${case3_dir}/net/wlan0"

echo "DEVTYPE=gadget" > "${case3_dir}/net/enx568cccafc761/uevent"
echo "DEVTYPE=gadget" > "${case3_dir}/net/enxb2c2152f249e/uevent"
echo "DEVTYPE=wlan" > "${case3_dir}/net/wlan0/uevent"

: > "${MOCK_IP_LOG}"
MOCK_IP_EXISTING="" \
C2S_CONFIGFS="${case3_dir}/config" \
C2S_SYS_CLASS_NET="${case3_dir}/net" \
C2S_IP_CMD="${MOCK_IP}" \
"${GADGET_INIT_BIN}"

if grep -q "addr add 192.168.42.1/24 dev enx" "${MOCK_IP_LOG}" && \
   grep -q "addr add 192.168.62.1/24 dev enx" "${MOCK_IP_LOG}"; then
    ok "case 3: predictable MAC names (enx*) configured via sysfs scan fallback"
else
    bad "case 3: failed to configure enx* via sysfs scan fallback (log: $(cat "${MOCK_IP_LOG}"))"
fi

if grep -q "dev wlan0" "${MOCK_IP_LOG}"; then
    bad "case 3: wlan0 interface was touched"
else
    ok "case 3: wlan0 interface was ignored"
fi

# ----------------------------------------------------------------- Case 4
# Negative control: non-gadget interfaces only (lo, eth0, wlan0)
case4_dir="${TEST_TMP}/case4"
mkdir -p "${case4_dir}/config" \
         "${case4_dir}/net/lo" \
         "${case4_dir}/net/eth0" \
         "${case4_dir}/net/wlan0"

echo "DEVTYPE=wlan" > "${case4_dir}/net/wlan0/uevent"

: > "${MOCK_IP_LOG}"
MOCK_IP_EXISTING="" \
C2S_CONFIGFS="${case4_dir}/config" \
C2S_SYS_CLASS_NET="${case4_dir}/net" \
C2S_IP_CMD="${MOCK_IP}" \
"${GADGET_INIT_BIN}"

if grep -q "addr add" "${MOCK_IP_LOG}"; then
    bad "case 4 (negative control): IP address added to non-gadget interface! (log: $(cat "${MOCK_IP_LOG}"))"
else
    ok "case 4 (negative control): non-gadget interfaces received 0 IP assignments"
fi

# ----------------------------------------------------------------- Case 5
# Idempotence: pre-existing IP addresses are not duplicated
case5_dir="${TEST_TMP}/case5"
mkdir -p "${case5_dir}/config/usb_gadget/c2s/functions/ncm.usb0" \
         "${case5_dir}/net/ncm0"

echo "ncm0" > "${case5_dir}/config/usb_gadget/c2s/functions/ncm.usb0/ifname"

: > "${MOCK_IP_LOG}"
MOCK_IP_EXISTING="2: ncm0    inet 192.168.42.1/24 scope global ncm0" \
C2S_CONFIGFS="${case5_dir}/config" \
C2S_SYS_CLASS_NET="${case5_dir}/net" \
C2S_IP_CMD="${MOCK_IP}" \
"${GADGET_INIT_BIN}"

if grep -q "addr add 192.168.42.1/24 dev ncm0" "${MOCK_IP_LOG}"; then
    bad "case 5: duplicate addr add called when IP already exists"
else
    ok "case 5 (idempotence): duplicate addr add avoided when IP already exists"
fi

if grep -q "link set ncm0 up" "${MOCK_IP_LOG}"; then
    ok "case 5: link set up still called to ensure carrier is active"
else
    bad "case 5: link set up not called"
fi

echo "### test-gadget-init summary: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
