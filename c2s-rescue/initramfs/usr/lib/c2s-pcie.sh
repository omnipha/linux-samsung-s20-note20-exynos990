# Exynos990 PCIe0 post-USB-SSH stage activation library (sourced, POSIX sh).
#
# Advances /sys/bus/platform/devices/133b0000.pcie/stage sequentially from
# its current stage (0..7) through C2S_PCIE_TARGET (default 7), verifying
# each stage via sysfs readback and stopping visibly on the first error.
#
# Kernel contract (drivers/pci/controller/dwc/pci-exynos.c):
#   - stage 0: inert controller probe (default at boot)
#   - stage 1: vpcie (wlan_power) enabled
#   - stage 2: active pinctrl, PERST asserted, HSI1 CMU clocks ungated
#   - stage 3: PHY init, DWC soft core reset, DBI liveness check
#   - stage 4: RC host init, Root Port ASPM L0s/L1 mask, link up (scan deferred)
#   - stage 5: PCIe bus scan
#   - stage 6: resource assignment & pci_bus_add_devices (endpoint bind gated)
#   - stage 7: endpoint driver bind (brcmfmac)
#
# Path parameters (defaults are the device paths; overridable for host tests):
#   C2S_PCIE_DEV          sysfs device path (default /sys/bus/platform/devices/133b0000.pcie)
#   C2S_PCIE_TARGET       target stage 1..7 (default 7)
#   C2S_PCIE_STATE_FILE   machine-readable outcome file (default /run/c2s-pcie.status)
#   C2S_SYS_CLASS_NET     net class dir (default /sys/class/net)
#   C2S_PCIE_LOG          append log lines here instead of /dev/kmsg + console
#   C2S_PCIE_STAGE_WRITER optional writer helper for host tests; unset uses
#                         direct sysfs write `printf '%s\n' "$next" > "$stage_file"`

C2S_PCIE_DEV="${C2S_PCIE_DEV:-/sys/bus/platform/devices/133b0000.pcie}"
C2S_PCIE_TARGET="${C2S_PCIE_TARGET:-7}"
C2S_PCIE_STATE_FILE="${C2S_PCIE_STATE_FILE:-/run/c2s-pcie.status}"
C2S_SYS_CLASS_NET="${C2S_SYS_CLASS_NET:-/sys/class/net}"
C2S_PCIE_LOG="${C2S_PCIE_LOG:-}"
C2S_PCIE_STAGE_WRITER="${C2S_PCIE_STAGE_WRITER:-}"

c2s_pcie_log() {
	if [ -n "${C2S_PCIE_LOG}" ]; then
		printf 'c2s-rescue: %s\n' "$*" >> "${C2S_PCIE_LOG}"
		return 0
	fi
	if [ -w "${KMSG:-/dev/kmsg}" ]; then
		printf 'c2s-rescue: %s\n' "$*" > "${KMSG:-/dev/kmsg}" 2>/dev/null || true
	fi
	if [ -w /dev/console ]; then
		printf 'c2s-rescue: %s\n' "$*" > /dev/console 2>/dev/null || true
	fi
	printf 'c2s-rescue: %s\n' "$*"
}

c2s_pcie_write_state() {
	_st_status="$1"
	_st_stage="$2"
	_st_target="$3"
	_st_failed="$4"
	_st_reason="$5"
	[ -n "${C2S_PCIE_STATE_FILE}" ] || return 0
	_st_dir="${C2S_PCIE_STATE_FILE%/*}"
	if [ -n "${_st_dir}" ] && [ "${_st_dir}" != "${C2S_PCIE_STATE_FILE}" ]; then
		mkdir -p "${_st_dir}" 2>/dev/null || return 0
	fi
	{
		printf 'status=%s\n' "${_st_status}"
		printf 'stage=%s\n' "${_st_stage}"
		printf 'target=%s\n' "${_st_target}"
		[ -n "${_st_failed}" ] && printf 'failed_stage=%s\n' "${_st_failed}"
		printf 'reason=%s\n' "${_st_reason}"
	} > "${C2S_PCIE_STATE_FILE}" 2>/dev/null || true
}

c2s_pcie_read_status_attr() {
	_sf="$1"
	[ -r "${_sf}" ] || return 0
	tr '\r\n' '  ' < "${_sf}" 2>/dev/null | sed 's/[[:space:]]*$//'
}

c2s_pcie_write_stage_attr() {
	_next="$1"
	_stage_file="$2"
	if [ -n "${C2S_PCIE_STAGE_WRITER}" ]; then
		"${C2S_PCIE_STAGE_WRITER}" "${_next}" "${_stage_file}"
		return $?
	fi
	printf '%s\n' "${_next}" > "${_stage_file}"
}

c2s_pcie_list_wlans() {
	_wlans=""
	[ -d "${C2S_SYS_CLASS_NET}" ] || return 0
	for _nd in "${C2S_SYS_CLASS_NET}"/wlan*; do
		[ -e "${_nd}" ] || continue
		_wname="${_nd##*/}"
		_wlans="${_wlans:+${_wlans} }${_wname}"
	done
	printf '%s' "${_wlans}"
}

c2s_pcie_activate() {
	_dev="${C2S_PCIE_DEV}"
	_target="${C2S_PCIE_TARGET}"
	_stage_file="${_dev}/stage"
	_status_file="${_dev}/status"

	case "${_target}" in
	[1-7]) ;;
	*)
		c2s_pcie_log "pcie: invalid target stage '${_target}' (expected 1..7); stopping"
		c2s_pcie_write_state "error" "unknown" "${_target}" "" "invalid-target"
		return 1
		;;
	esac

	if [ ! -d "${_dev}" ]; then
		c2s_pcie_log "pcie: device ${_dev} missing; skipping activation"
		c2s_pcie_write_state "missing" "absent" "${_target}" "" "device-missing"
		return 2
	fi

	if [ ! -e "${_stage_file}" ] || [ ! -r "${_stage_file}" ] || [ ! -w "${_stage_file}" ]; then
		c2s_pcie_log "pcie: ${_stage_file} unavailable or not read/write; stopping"
		c2s_pcie_write_state "unavailable" "unknown" "${_target}" "" "stage-unavailable"
		return 3
	fi

	_cur=$(tr -d ' \t\r\n' < "${_stage_file}" 2>/dev/null || true)
	case "${_cur}" in
	[0-7]) ;;
	*)
		c2s_pcie_log "pcie: invalid current stage '${_cur:-<empty>}' in ${_stage_file}; stopping"
		c2s_pcie_write_state "error" "invalid" "${_target}" "" "invalid-current-stage"
		return 4
		;;
	esac

	if [ "${_cur}" -eq "${_target}" ]; then
		_st=$(c2s_pcie_read_status_attr "${_status_file}")
		_wlans=$(c2s_pcie_list_wlans)
		c2s_pcie_log "pcie: already at stage ${_cur} (target=${_target}${_st:+, ${_st}}${_wlans:+, net=[${_wlans}]}); nothing to do"
		c2s_pcie_write_state "ok" "${_cur}" "${_target}" "" "already-active"
		return 0
	fi

	if [ "${_cur}" -gt "${_target}" ]; then
		_st=$(c2s_pcie_read_status_attr "${_status_file}")
		c2s_pcie_log "pcie: stage ${_cur} already exceeds target ${_target}${_st:+ (${_st})}; leaving unchanged"
		c2s_pcie_write_state "ok" "${_cur}" "${_target}" "" "already-past-target"
		return 0
	fi

	_next=$((_cur + 1))
	_steps=0
	while [ "${_next}" -le "${_target}" ] && [ "${_steps}" -lt 7 ]; do
		_steps=$((_steps + 1))
		if ! c2s_pcie_write_stage_attr "${_next}" "${_stage_file}" 2>/dev/null; then
			_after=$(tr -d ' \t\r\n' < "${_stage_file}" 2>/dev/null || true)
			_st=$(c2s_pcie_read_status_attr "${_status_file}")
			c2s_pcie_log "pcie: stage ${_next}/${_target} FAILED on write (last_stage=${_after:-${_cur}}${_st:+, ${_st}}); stopping"
			c2s_pcie_write_state "failed" "${_after:-${_cur}}" "${_target}" "${_next}" "write-failed"
			return 5
		fi

		_after=$(tr -d ' \t\r\n' < "${_stage_file}" 2>/dev/null || true)
		if [ "${_after}" != "${_next}" ]; then
			_st=$(c2s_pcie_read_status_attr "${_status_file}")
			c2s_pcie_log "pcie: stage ${_next}/${_target} FAILED readback (expected=${_next}, got=${_after:-<empty>}${_st:+, ${_st}}); stopping"
			c2s_pcie_write_state "failed" "${_after:-${_cur}}" "${_target}" "${_next}" "readback-mismatch"
			return 6
		fi

		c2s_pcie_log "pcie: stage ${_next}/${_target} complete"
		_cur="${_after}"
		_next=$((_next + 1))
	done

	_st=$(c2s_pcie_read_status_attr "${_status_file}")
	_wlans=$(c2s_pcie_list_wlans)
	c2s_pcie_log "pcie: activation complete (stage=${_cur}/${_target}${_st:+, ${_st}}${_wlans:+, net=[${_wlans}]})"
	c2s_pcie_write_state "ok" "${_cur}" "${_target}" "" "activated"
	return 0
}
