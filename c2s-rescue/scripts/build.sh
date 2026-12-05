#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Build the c2s rescue kernel image, the c2s device tree and the matching
# initramfs.
#
# Everything that is not part of the kernel tree itself (busybox, dropbear,
# the staged root filesystem, the generated cpio) is created outside of the
# repository, so the checkout stays free of binaries and of foreign code.
#
# Usage:
#   c2s-rescue/scripts/build.sh [--outdir DIR] [--jobs N] [--defconfig NAME]
#
# Environment:
#   C2S_DEFCONFIG   kernel defconfig to build (default: c2s_rescue_defconfig).
#                   Set to c2s_rescue_diag_defconfig to compile the issue #4
#                   diagnostic markers (CONFIG_C2S_DIAG=y, first-instruction
#                   M1/M2 framebuffer bands in arch/arm64/kernel/head.S).
#                   The name must exist in arch/arm64/configs/.
#   C2S_OUTDIR      output directory (default: /tmp/opencode/c2s-out)
#   C2S_AUTHORIZED_KEYS  operator SSH public key baked into the initramfs
#
# Exit code 0 means: Image, DTB and initramfs were built and recorded.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
RESCUE_DIR=$(cd -- "${SCRIPT_DIR}/.." && pwd)
REPO_DIR=$(cd -- "${RESCUE_DIR}/.." && pwd)

OUTDIR="${C2S_OUTDIR:-/tmp/opencode/c2s-out}"
DEFCONFIG="${C2S_DEFCONFIG:-c2s_rescue_defconfig}"
JOBS="$(nproc 2>/dev/null || echo 4)"

# External, redistributable binary dependencies. They are *not* part of this
# repository; the expected SHA-256 sums are verified before use.
DROPBEAR_TARBALL="${C2S_DROPBEAR_TARBALL:-/home/gregor/sm7635-build/dropbear-2026.94.tar.bz2}"
DROPBEAR_SHA256="e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81"
BUSYBOX_DEB="${C2S_BUSYBOX_DEB:-/home/gregor/sm7635-build/busybox-static_1.37.0-7ubuntu1_arm64.deb}"
BUSYBOX_SHA256="fcf50794faf920455895d7ef103d1c54b9ebf7f18d2e52982dbf3903b7769592"

# Passwordless sudo for the SSH login user (issue #5).  sudo-rs is the
# sudo implementation shipped in the postmarketOS aarch64 package set; it is
# dynamically linked against musl + libpam + libgcc_s, so those runtime
# libraries are staged alongside it.  The aarch64 .apk files are tar
# archives (gzip) and are extracted directly.
APK_CACHE="${C2S_APK_CACHE:-/home/gregor/.local/var/pmbootstrap/cache_apk_aarch64}"
SUDO_APK="${C2S_SUDO_APK:-${APK_CACHE}/sudo-rs-0.2.15-r0.bcafb1b7.apk}"
MUSL_APK="${C2S_MUSL_APK:-${APK_CACHE}/musl-1.2.6-r5.d19d0925.apk}"
PAM_APK="${C2S_PAM_APK:-${APK_CACHE}/linux-pam-1.7.1-r4.bc52af14.apk}"
LIBGCC_APK="${C2S_LIBGCC_APK:-${APK_CACHE}/libgcc-15.2.0-r9.5b41dc3c.apk}"
# Expected SHA-256 of each .apk, so a swapped-in package cannot silently
# change what the image ships.  Override only together with the matching
# C2S_*_APK path.
SUDO_APK_SHA256="${C2S_SUDO_APK_SHA256:-2d8dcc3726c5401b6ec28b8632aa038810452c48df9966d067c0fc27e9ff2698}"
MUSL_APK_SHA256="${C2S_MUSL_APK_SHA256:-d59b8eecf8bd212162171bd816861c19319a5616e33380ae68fa9fcb7d2f4d1b}"
PAM_APK_SHA256="${C2S_PAM_APK_SHA256:-ca2f422ac08d0b06496900b93e24d83294fa8ae523abafca7cac24b90e1234b8}"
LIBGCC_APK_SHA256="${C2S_LIBGCC_APK_SHA256:-23653103b2adf85dab73e4e35047f64b8671cd654e2d0291f44bec549084afd1}"

# Rescue-side iw + libnl3 runtime (issue #11, stage a6): needed for repeating
# `iw dev wlan0 scan passive`, `iw reg get`, and `iw phy` from the rescue shell
# without altering kernel behavior.
IW_APK_CACHE="${C2S_IW_APK_CACHE:-/home/gregor/.local/var/iw-pkgs}"
IW_APK="${C2S_IW_APK:-${IW_APK_CACHE}/iw-6.17-r0.apk}"
LIBNL3_APK="${C2S_LIBNL3_APK:-${IW_APK_CACHE}/libnl3-3.12.0-r0.apk}"
IW_APK_SHA256="${C2S_IW_APK_SHA256:-28b12964ec10553bb853cc93fea0b6add20b29fb11573ee4e44e1392837241ce}"
LIBNL3_APK_SHA256="${C2S_LIBNL3_APK_SHA256:-462da328a92f1f5bd9089b8055e542afba3d91015a820191e36ad3a1fb2011a9}"

# Offline ext4 rootfs check/repair before switch_root (issue #52).
E2FSPROGS_APK="${C2S_E2FSPROGS_APK:-${APK_CACHE}/e2fsprogs-1.47.4-r0.abc9f07a.apk}"
E2FSPROGS_LIBS_APK="${C2S_E2FSPROGS_LIBS_APK:-${APK_CACHE}/e2fsprogs-libs-1.47.4-r0.130947ad.apk}"
LIBCOM_ERR_APK="${C2S_LIBCOM_ERR_APK:-${APK_CACHE}/libcom_err-1.47.4-r0.7c16c932.apk}"
LIBBLKID_APK="${C2S_LIBBLKID_APK:-${APK_CACHE}/libblkid-2.42.4-r3.4400483b.apk}"
LIBUUID_APK="${C2S_LIBUUID_APK:-${APK_CACHE}/libuuid-2.42.4-r3.4e790bba.apk}"
LIBECONF_APK="${C2S_LIBECONF_APK:-${APK_CACHE}/libeconf-0.8.4-r0.aa5471ad.apk}"
E2FSPROGS_APK_SHA256="${C2S_E2FSPROGS_APK_SHA256:-7071d075262b1fdd3996e86c7955f219e00ce55e0774e54a62566c2bd11c493f}"
E2FSPROGS_LIBS_APK_SHA256="${C2S_E2FSPROGS_LIBS_APK_SHA256:-476555b7a8178a8acf7cd94e0b3d10deb12ac236b9e78e04fc1648f0a29e3ea5}"
LIBCOM_ERR_APK_SHA256="${C2S_LIBCOM_ERR_APK_SHA256:-b8d23585a851bfc732cfb39638b5d92c88a309ba1eb52243796c69c18a978b10}"
LIBBLKID_APK_SHA256="${C2S_LIBBLKID_APK_SHA256:-0a01844c07c3ae1ba0388a83316466ef2b41c6ccd46efff19bbcfdfbcaac78a5}"
LIBUUID_APK_SHA256="${C2S_LIBUUID_APK_SHA256:-61844afc7b573f6b21cb6c644ba485ea1597c9969219b5ad8c8e9f5f0dc2590b}"
LIBECONF_APK_SHA256="${C2S_LIBECONF_APK_SHA256:-dd863710179743e49a6f2d446576aec31dbc5ab61f88da254e054f530b99cdb1}"

while [ $# -gt 0 ]; do
	case "$1" in
	--outdir) OUTDIR="$2"; shift 2 ;;
	--jobs)   JOBS="$2";   shift 2 ;;
	--defconfig) DEFCONFIG="$2"; shift 2 ;;
	-h|--help)
		sed -n '2,28p' "$0"; exit 0 ;;
	*) echo "unknown argument: $1" >&2; exit 2 ;;
	esac
done

if [ ! -f "${REPO_DIR}/arch/arm64/configs/${DEFCONFIG}" ]; then
	echo "ERROR: no such defconfig: ${REPO_DIR}/arch/arm64/configs/${DEFCONFIG}" >&2
	exit 2
fi

LOG="${OUTDIR}/build.log"
mkdir -p "${OUTDIR}"
: > "${LOG}"

# Every step records its command, its exit code and (where useful) the size
# and SHA-256 of the result, so the build can be reproduced and audited.
step() {
	echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) :: $*" | tee -a "${LOG}"
}

run() {
	local desc="$1"; shift
	echo "+ $*" | tee -a "${LOG}"
	set +e
	"$@" >> "${LOG}" 2>&1
	local rc=$?
	set -e
	echo "--- exit ${rc}: ${desc}" | tee -a "${LOG}"
	if [ "${rc}" -ne 0 ]; then
		echo "FAILED: ${desc} (see ${LOG})" >&2
		exit "${rc}"
	fi
	return 0
}

sha256_of() {
	sha256sum "$1" | cut -d' ' -f1
}

# ---------------------------------------------------------------- toolchain
step "environment"
{
	echo "date:        $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "repo:        ${REPO_DIR}"
	echo "git rev:     $(git -C "${REPO_DIR}" rev-parse HEAD)"
	echo "git describe: $(git -C "${REPO_DIR}" describe --always --dirty 2>/dev/null || echo unknown)"
	echo "host:        $(uname -srm)"
	echo "gcc:         $(aarch64-linux-gnu-gcc --version | head -n1)"
	echo "make:        $(make --version | head -n1)"
	echo "gzip:        $(gzip --version | head -n1)"
	echo "cpio:        $(cpio --version | head -n1)"
	echo "dtc:         $(dtc --version)"
	echo "out dir:     ${OUTDIR}"
	echo "defconfig:   ${DEFCONFIG}"
	echo "jobs:        ${JOBS}"
} | tee -a "${LOG}"

# ------------------------------------------------------------- dependencies
step "verifying external dependencies"
for f in "${DROPBEAR_TARBALL}" "${BUSYBOX_DEB}" \
         "${SUDO_APK}" "${MUSL_APK}" "${PAM_APK}" "${LIBGCC_APK}" \
         "${IW_APK}" "${LIBNL3_APK}" \
         "${E2FSPROGS_APK}" "${E2FSPROGS_LIBS_APK}" "${LIBCOM_ERR_APK}" \
         "${LIBBLKID_APK}" "${LIBUUID_APK}" "${LIBECONF_APK}"; do
	if [ ! -f "$f" ]; then
		echo "missing external dependency: $f" >&2
		exit 1
	fi
done
echo "${DROPBEAR_SHA256}  ${DROPBEAR_TARBALL}" | sha256sum -c - | tee -a "${LOG}"
echo "${BUSYBOX_SHA256}  ${BUSYBOX_DEB}" | sha256sum -c - | tee -a "${LOG}"
echo "${SUDO_APK_SHA256}  ${SUDO_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${MUSL_APK_SHA256}  ${MUSL_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${PAM_APK_SHA256}  ${PAM_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBGCC_APK_SHA256}  ${LIBGCC_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${IW_APK_SHA256}  ${IW_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBNL3_APK_SHA256}  ${LIBNL3_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${E2FSPROGS_APK_SHA256}  ${E2FSPROGS_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${E2FSPROGS_LIBS_APK_SHA256}  ${E2FSPROGS_LIBS_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBCOM_ERR_APK_SHA256}  ${LIBCOM_ERR_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBBLKID_APK_SHA256}  ${LIBBLKID_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBUUID_APK_SHA256}  ${LIBUUID_APK}" | sha256sum -c - | tee -a "${LOG}"
echo "${LIBECONF_APK_SHA256}  ${LIBECONF_APK}" | sha256sum -c - | tee -a "${LOG}"

WORK="${OUTDIR}/work"
rm -rf "${WORK}"
mkdir -p "${WORK}"

# ------------------------------------------------------------------ busybox
step "extracting busybox (arm64, static)"
run "busybox dpkg-deb -x" dpkg-deb -x "${BUSYBOX_DEB}" "${WORK}/busybox"
BUSYBOX_SRC="${WORK}/busybox/usr/bin/busybox"
if [ ! -x "${BUSYBOX_SRC}" ]; then
	echo "busybox not found at ${BUSYBOX_SRC}" >&2
	exit 1
fi
echo "busybox sha256: $(sha256_of "${BUSYBOX_SRC}")" | tee -a "${LOG}"
file "${BUSYBOX_SRC}" | tee -a "${LOG}"

# --------------------------------------------------------- sudo + runtime libs
# Passwordless sudo for the `rescue` SSH login user (issue #5).  sudo-rs is
# dynamically linked, so the image also carries musl (loader + libc), libpam,
# libgcc_s and the pam_permit module that /etc/pam.d/sudo references.
step "extracting sudo-rs and its runtime libraries"
APKROOT="${WORK}/apkroot"
mkdir -p "${APKROOT}"
for apk in "${SUDO_APK}" "${MUSL_APK}" "${PAM_APK}" "${LIBGCC_APK}" \
           "${IW_APK}" "${LIBNL3_APK}" \
           "${E2FSPROGS_APK}" "${E2FSPROGS_LIBS_APK}" "${LIBCOM_ERR_APK}" \
           "${LIBBLKID_APK}" "${LIBUUID_APK}" "${LIBECONF_APK}"; do
	run "extract ${apk##*/}" tar -xzf "${apk}" -C "${APKROOT}"
done
# Payload files are copied out individually below; the staged tree keeps the
# Alpine layout (/lib, /usr/lib, /usr/bin) so the dynamic linker and PAM's
# compiled-in module directory (/usr/lib/security) resolve as they do on the
# package's own distribution.
SUDO_BIN="${APKROOT}/usr/bin/sudo"
MUSL_LOADER="${APKROOT}/lib/ld-musl-aarch64.so.1"
MUSL_LIBC="${APKROOT}/lib/libc.musl-aarch64.so.1"
PAM_LIB="${APKROOT}/usr/lib/libpam.so.0.85.1"
PAM_PERMIT="${APKROOT}/usr/lib/security/pam_permit.so"
LIBGCC_S="${APKROOT}/usr/lib/libgcc_s.so.1"
IW_BIN="${APKROOT}/usr/sbin/iw"
LIBNL3_LIB="${APKROOT}/usr/lib/libnl-3.so.200.26.0"
LIBNL_GENL3_LIB="${APKROOT}/usr/lib/libnl-genl-3.so.200.26.0"
E2FSCK_BIN="${APKROOT}/sbin/e2fsck"
LIBEXT2FS_LIB="${APKROOT}/usr/lib/libext2fs.so.2.4"
LIBE2P_LIB="${APKROOT}/usr/lib/libe2p.so.2.3"
LIBCOM_ERR_LIB="${APKROOT}/usr/lib/libcom_err.so.2.1"
LIBBLKID_LIB="${APKROOT}/usr/lib/libblkid.so.1.1.0"
LIBUUID_LIB="${APKROOT}/usr/lib/libuuid.so.1.3.0"
LIBECONF_LIB="${APKROOT}/usr/lib/libeconf.so.0.8.4"
for f in "${SUDO_BIN}" "${MUSL_LOADER}" "${MUSL_LIBC}" "${PAM_LIB}" \
         "${PAM_PERMIT}" "${LIBGCC_S}" "${IW_BIN}" "${LIBNL3_LIB}" \
         "${LIBNL_GENL3_LIB}" "${E2FSCK_BIN}" "${LIBEXT2FS_LIB}" \
         "${LIBE2P_LIB}" "${LIBCOM_ERR_LIB}" "${LIBBLKID_LIB}" \
         "${LIBUUID_LIB}" "${LIBECONF_LIB}"; do
	if [ ! -e "$f" ]; then
		echo "apk payload missing: $f" >&2
		exit 1
	fi
	echo "payload sha256: $(sha256_of "$f")  ${f#${APKROOT}}" | tee -a "${LOG}"
done

# ---------------------------------------------------------------- dropbear
step "building dropbear (aarch64, static, pubkey-only)"
mkdir -p "${WORK}/dropbear-src"
run "dropbear untar" tar -xf "${DROPBEAR_TARBALL}" -C "${WORK}/dropbear-src" --strip-components=1
cp "${RESCUE_DIR}/dropbear/localoptions.h" "${WORK}/dropbear-src/localoptions.h"
(
	cd "${WORK}/dropbear-src"
	./configure \
		--host=aarch64-linux-gnu \
		--prefix=/usr \
		--enable-static \
		--disable-zlib \
		--disable-utmp
	make PROGRAMS="dropbear dropbearkey"
) >> "${LOG}" 2>&1 || { echo "FAILED: dropbear build" >&2; exit 1; }
DROPBEAR_BIN="${WORK}/dropbear-src/dropbear"
DROPBEARKEY_BIN="${WORK}/dropbear-src/dropbearkey"
echo "dropbear sha256:    $(sha256_of "${DROPBEAR_BIN}")" | tee -a "${LOG}"
echo "dropbearkey sha256: $(sha256_of "${DROPBEARKEY_BIN}")" | tee -a "${LOG}"
file "${DROPBEAR_BIN}" | tee -a "${LOG}"

# ----------------------------------------------------- rescue-menu-keys
# The boot menu input front end is a small static aarch64 C program: it
# keeps every gpio-keys evdev device and the USB ACM serial line open in
# one persistent poll loop (the shell variant re-opened the device for
# every read, which loses queued evdev events - the keys looked dead),
# handles raw tty/no-echo and the press/release/repeat semantics.
step "building rescue-menu-keys (aarch64, static)"
KEYS_SRC="${RESCUE_DIR}/src/rescue-menu-keys.c"
if [ ! -f "${KEYS_SRC}" ]; then
	echo "missing source: ${KEYS_SRC}" >&2
	exit 1
fi
run "rescue-menu-keys compile" aarch64-linux-gnu-gcc \
	-O2 -Wall -Wextra -static -s \
	-o "${WORK}/rescue-menu-keys" "${KEYS_SRC}"
echo "rescue-menu-keys sha256: $(sha256_of "${WORK}/rescue-menu-keys")" | tee -a "${LOG}"
file "${WORK}/rescue-menu-keys" | tee -a "${LOG}"

# ------------------------------------------------------------- root staging
ROOT="${WORK}/root"
mkdir -p "${ROOT}/bin" "${ROOT}/sbin" "${ROOT}/usr/bin" "${ROOT}/usr/sbin" \
         "${ROOT}/etc" "${ROOT}/root/.ssh" "${ROOT}/dev" "${ROOT}/proc" \
         "${ROOT}/sys" "${ROOT}/tmp" "${ROOT}/run" "${ROOT}/sys/kernel/config"

# busybox: the binary plus the applet symlinks we actually use
cp "${BUSYBOX_SRC}" "${ROOT}/bin/busybox"
chmod 0755 "${ROOT}/bin/busybox"
APPLETS="sh ash mount umount mkdir rmdir mknod ln ls cat cp mv rm dmesg sleep \
hostname ip ifconfig route grep sed awk vi less more head tail cut tr sort \
kill killall pidof ps top setsid cttyhack telnet telnetd udhcpc udhcpd nc \
netstat sysctl login passwd printf test chmod chown stat dd tar gzip gunzip \
uname env date echo expr find xargs tee touch which timeout od \
id whoami groups sha256sum readlink basename sync blockdev df wc reboot devmem \
switch_root findfs"
for a in ${APPLETS}; do
	ln -sf /bin/busybox "${ROOT}/bin/${a}"
done
ln -sf /bin/busybox "${ROOT}/sbin/init"
ln -sf /bin/busybox "${ROOT}/sbin/switch_root"

# dropbear
cp "${DROPBEAR_BIN}" "${ROOT}/usr/sbin/dropbear"
cp "${DROPBEARKEY_BIN}" "${ROOT}/usr/bin/dropbearkey"
chmod 0755 "${ROOT}/usr/sbin/dropbear" "${ROOT}/usr/bin/dropbearkey"

# configuration and account files
cp "${RESCUE_DIR}/initramfs/init" "${ROOT}/init"
chmod 0755 "${ROOT}/init"
cp "${RESCUE_DIR}/initramfs/etc/passwd" "${ROOT}/etc/passwd"
cp "${RESCUE_DIR}/initramfs/etc/group" "${ROOT}/etc/group"
cp "${RESCUE_DIR}/initramfs/etc/shells" "${ROOT}/etc/shells"
cp "${RESCUE_DIR}/initramfs/etc/issue" "${ROOT}/etc/issue"
cp "${RESCUE_DIR}/initramfs/etc/rescue.conf" "${ROOT}/etc/rescue.conf"
cp "${RESCUE_DIR}/initramfs/etc/e2fsck.conf" "${ROOT}/etc/e2fsck.conf"
mkdir -p "${ROOT}/usr/bin"
mkdir -p "${ROOT}/usr/lib"
cp "${RESCUE_DIR}/initramfs/usr/lib/c2s-gadget.sh" "${ROOT}/usr/lib/c2s-gadget.sh"
chmod 0644 "${ROOT}/usr/lib/c2s-gadget.sh"
cp "${RESCUE_DIR}/initramfs/usr/lib/c2s-pcie.sh" "${ROOT}/usr/lib/c2s-pcie.sh"
chmod 0644 "${ROOT}/usr/lib/c2s-pcie.sh"
cp "${RESCUE_DIR}/initramfs/usr/bin/rescue-telnet" "${ROOT}/usr/bin/rescue-telnet"
chmod 0755 "${ROOT}/usr/bin/rescue-telnet"
cp "${RESCUE_DIR}/initramfs/usr/bin/rescue-menu" "${ROOT}/usr/bin/rescue-menu"
chmod 0755 "${ROOT}/usr/bin/rescue-menu"
cp "${WORK}/rescue-menu-keys" "${ROOT}/usr/bin/rescue-menu-keys"
chmod 0755 "${ROOT}/usr/bin/rescue-menu-keys"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-blockmap" "${ROOT}/usr/sbin/c2s-blockmap"
chmod 0755 "${ROOT}/usr/sbin/c2s-blockmap"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-flash-boot" "${ROOT}/usr/sbin/c2s-flash-boot"
chmod 0755 "${ROOT}/usr/sbin/c2s-flash-boot"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-reboot-recovery" "${ROOT}/usr/sbin/c2s-reboot-recovery"
chmod 0755 "${ROOT}/usr/sbin/c2s-reboot-recovery"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-touch-probe" "${ROOT}/usr/sbin/c2s-touch-probe"
chmod 0755 "${ROOT}/usr/sbin/c2s-touch-probe"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-gpu-probe" "${ROOT}/usr/sbin/c2s-gpu-probe"
chmod 0755 "${ROOT}/usr/sbin/c2s-gpu-probe"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-pcie-probe" "${ROOT}/usr/sbin/c2s-pcie-probe"
chmod 0755 "${ROOT}/usr/sbin/c2s-pcie-probe"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-pcie-init" "${ROOT}/usr/sbin/c2s-pcie-init"
chmod 0755 "${ROOT}/usr/sbin/c2s-pcie-init"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-go-rootfs" "${ROOT}/usr/sbin/c2s-go-rootfs"
chmod 0755 "${ROOT}/usr/sbin/c2s-go-rootfs"
cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-gadget-init" "${ROOT}/usr/sbin/c2s-gadget-init"
chmod 0755 "${ROOT}/usr/sbin/c2s-gadget-init"
mkdir -p "${ROOT}/etc/systemd/network"
cp "${RESCUE_DIR}/initramfs/etc/systemd/network/10-gadget.link" "${ROOT}/etc/systemd/network/10-gadget.link"
chmod 0644 "${ROOT}/etc/systemd/network/10-gadget.link"
chmod 0644 "${ROOT}/etc/rescue.conf" "${ROOT}/etc/e2fsck.conf" "${ROOT}/etc/issue" "${ROOT}/etc/shells"

# sudo-rs and its runtime libraries (passwordless sudo for the SSH login
# user).  sudo itself must be setuid root for sudo-rs to even load it: it
# refuses to run when the binary is not owned by uid 0 with the setuid bit.
mkdir -p "${ROOT}/usr/lib/security" "${ROOT}/usr/sbin" "${ROOT}/lib"
cp "${SUDO_BIN}" "${ROOT}/usr/bin/sudo"
chmod 4755 "${ROOT}/usr/bin/sudo"
cp "${MUSL_LOADER}" "${ROOT}/lib/ld-musl-aarch64.so.1"
chmod 0755 "${ROOT}/lib/ld-musl-aarch64.so.1"
# sudo's DT_NEEDED is "libc.musl-aarch64.so.1"; Alpine ships it as a
# symlink to the loader, which is the same file on musl.
ln -sf /lib/ld-musl-aarch64.so.1 "${ROOT}/lib/libc.musl-aarch64.so.1"
ln -sf /lib/ld-musl-aarch64.so.1 "${ROOT}/usr/lib/libc.musl-aarch64.so.1"
cp "${PAM_LIB}" "${ROOT}/usr/lib/libpam.so.0.85.1"
chmod 0755 "${ROOT}/usr/lib/libpam.so.0.85.1"
ln -sf libpam.so.0.85.1 "${ROOT}/usr/lib/libpam.so.0"
cp "${PAM_PERMIT}" "${ROOT}/usr/lib/security/pam_permit.so"
chmod 0755 "${ROOT}/usr/lib/security/pam_permit.so"
cp "${LIBGCC_S}" "${ROOT}/usr/lib/libgcc_s.so.1"
chmod 0755 "${ROOT}/usr/lib/libgcc_s.so.1"

# Rescue iw + libnl3 runtime (issue #11, stage a6).
cp "${IW_BIN}" "${ROOT}/usr/sbin/iw"
chmod 0755 "${ROOT}/usr/sbin/iw"
cp "${LIBNL3_LIB}" "${ROOT}/usr/lib/libnl-3.so.200.26.0"
chmod 0755 "${ROOT}/usr/lib/libnl-3.so.200.26.0"
ln -sf libnl-3.so.200.26.0 "${ROOT}/usr/lib/libnl-3.so.200"
cp "${LIBNL_GENL3_LIB}" "${ROOT}/usr/lib/libnl-genl-3.so.200.26.0"
chmod 0755 "${ROOT}/usr/lib/libnl-genl-3.so.200.26.0"
ln -sf libnl-genl-3.so.200.26.0 "${ROOT}/usr/lib/libnl-genl-3.so.200"

# Offline e2fsck + runtime libs (issue #52).
cp "${E2FSCK_BIN}" "${ROOT}/sbin/e2fsck"
chmod 0755 "${ROOT}/sbin/e2fsck"
ln -sf e2fsck "${ROOT}/sbin/fsck.ext4"
cp "${LIBEXT2FS_LIB}" "${ROOT}/usr/lib/libext2fs.so.2.4"
chmod 0755 "${ROOT}/usr/lib/libext2fs.so.2.4"
ln -sf libext2fs.so.2.4 "${ROOT}/usr/lib/libext2fs.so.2"
cp "${LIBE2P_LIB}" "${ROOT}/usr/lib/libe2p.so.2.3"
chmod 0755 "${ROOT}/usr/lib/libe2p.so.2.3"
ln -sf libe2p.so.2.3 "${ROOT}/usr/lib/libe2p.so.2"
cp "${LIBCOM_ERR_LIB}" "${ROOT}/usr/lib/libcom_err.so.2.1"
chmod 0755 "${ROOT}/usr/lib/libcom_err.so.2.1"
ln -sf libcom_err.so.2.1 "${ROOT}/usr/lib/libcom_err.so.2"
cp "${LIBBLKID_LIB}" "${ROOT}/usr/lib/libblkid.so.1.1.0"
chmod 0755 "${ROOT}/usr/lib/libblkid.so.1.1.0"
ln -sf libblkid.so.1.1.0 "${ROOT}/usr/lib/libblkid.so.1"
cp "${LIBUUID_LIB}" "${ROOT}/usr/lib/libuuid.so.1.3.0"
chmod 0755 "${ROOT}/usr/lib/libuuid.so.1.3.0"
ln -sf libuuid.so.1.3.0 "${ROOT}/usr/lib/libuuid.so.1"
cp "${LIBECONF_LIB}" "${ROOT}/usr/lib/libeconf.so.0.8.4"
chmod 0755 "${ROOT}/usr/lib/libeconf.so.0.8.4"
ln -sf libeconf.so.0.8.4 "${ROOT}/usr/lib/libeconf.so.0"

# sudoers + PAM configuration.  Both must be root-owned and (for the
# sudoers files) mode 0440 or sudo-rs refuses to load them; the modes are
# also carried in the cpio list below so the packed archive is correct even
# if the staging tree is not.
cp "${RESCUE_DIR}/initramfs/etc/sudoers" "${ROOT}/etc/sudoers"
mkdir -p "${ROOT}/etc/sudoers.d"
cp "${RESCUE_DIR}/initramfs/etc/sudoers.d/90-rescue" "${ROOT}/etc/sudoers.d/90-rescue"
chmod 0440 "${ROOT}/etc/sudoers" "${ROOT}/etc/sudoers.d/90-rescue"
mkdir -p "${ROOT}/etc/pam.d"
cp "${RESCUE_DIR}/initramfs/etc/pam.d/sudo" "${ROOT}/etc/pam.d/sudo"
chmod 0644 "${ROOT}/etc/pam.d/sudo"

# Optional WLAN firmware and board NVRAM (issue #11, stage a5/a6 / diag29e-f).
# Stock c2s blobs are never committed or copied from other phones; when supplied
# locally in C2S_WLAN_FW_DIR (default: c2s-rescue/firmware/c2s), stage them
# under /lib/firmware/brcm. Absent runtime files remain non-fatal on host build
# unless C2S_REQUIRE_WLAN_FW=1. Never print firmware bytes or NVRAM contents.
WLAN_FW_DIR="${C2S_WLAN_FW_DIR:-${RESCUE_DIR}/firmware/c2s}"
WLAN_FW_FILES=(
	"brcmfmac4375b1-pcie.bin"
	"brcmfmac4375b1-pcie.clm_blob"
	"brcmfmac4375b1-pcie.txt"
)
mkdir -p "${ROOT}/lib/firmware/brcm"
WLAN_FW_STAGED=()
WLAN_FW_MISSING=0
for fw_name in "${WLAN_FW_FILES[@]}"; do
	fw_src="${WLAN_FW_DIR}/${fw_name}"
	if [ -s "${fw_src}" ]; then
		cp "${fw_src}" "${ROOT}/lib/firmware/brcm/${fw_name}"
		chmod 0644 "${ROOT}/lib/firmware/brcm/${fw_name}"
		WLAN_FW_STAGED+=("${fw_name}")
		echo "wlan firmware staged: /lib/firmware/brcm/${fw_name} src=${fw_src} size=$(stat -c %s "${fw_src}") sha256=$(sha256_of "${ROOT}/lib/firmware/brcm/${fw_name}")" | tee -a "${LOG}"
	elif [ "${fw_name}" = "brcmfmac4375b1-pcie.txt" ]; then
		WLAN_FW_MISSING=1
		echo "nvram: missing (runtime input not present at ${fw_src})" | tee -a "${LOG}"
	else
		WLAN_FW_MISSING=1
		echo "wlan firmware: ${fw_name} missing (runtime input not present at ${fw_src})" | tee -a "${LOG}"
	fi
done
if [ "${C2S_REQUIRE_WLAN_FW:-0}" = "1" ] && [ "${WLAN_FW_MISSING}" -ne 0 ]; then
	echo "ERROR: C2S_REQUIRE_WLAN_FW=1 and required WLAN firmware input(s) missing in ${WLAN_FW_DIR}" >&2
	exit 1
fi

# Optional Bluetooth patchram firmware (issue #31).
# Extracted locally from stock c2s vendor.img; never committed to git.
BT_FW_FILES=(
	"BCM4362A2.hcd"
	"BCM4375B1.hcd"
)
BT_FW_STAGED=()
for fw_name in "${BT_FW_FILES[@]}"; do
	fw_src="${WLAN_FW_DIR}/${fw_name}"
	if [ -s "${fw_src}" ]; then
		cp "${fw_src}" "${ROOT}/lib/firmware/brcm/${fw_name}"
		chmod 0644 "${ROOT}/lib/firmware/brcm/${fw_name}"
		BT_FW_STAGED+=("${fw_name}")
		echo "bt firmware staged: /lib/firmware/brcm/${fw_name} src=${fw_src} size=$(stat -c %s "${fw_src}") sha256=$(sha256_of "${ROOT}/lib/firmware/brcm/${fw_name}")" | tee -a "${LOG}"
	fi
done

# The unprivileged SSH login account.  dropbear opens
# ~/.ssh/authorized_keys with seteuid() to the authenticating user, so the
# rescue account needs its OWN key file - a root-owned 0600 file would be
# unreadable for a uid 1000 login.  The cpio list below therefore carries
# uid/gid 1000 for this tree.
mkdir -p "${ROOT}/home/rescue/.ssh"
chmod 0700 "${ROOT}/home/rescue" "${ROOT}/home/rescue/.ssh"

# SSH host keys are generated on the device at first boot (-R); the operator's
# public key is the only credential. The public key is *not* part of this
# repository: the operator installs it into the staged rootfs at build time
# via C2S_AUTHORIZED_KEYS, or copies it in afterwards.
AUTHKEYS="${C2S_AUTHORIZED_KEYS:-}"
if [ -n "${AUTHKEYS}" ] && [ -f "${AUTHKEYS}" ]; then
	cp "${AUTHKEYS}" "${ROOT}/root/.ssh/authorized_keys"
	chmod 0600 "${ROOT}/root/.ssh/authorized_keys"
	# Same key for the unprivileged login account.
	cp "${AUTHKEYS}" "${ROOT}/home/rescue/.ssh/authorized_keys"
	chmod 0600 "${ROOT}/home/rescue/.ssh/authorized_keys"
	echo "authorized_keys installed from ${AUTHKEYS} (root + rescue)" | tee -a "${LOG}"
else
	echo "NOTE: no C2S_AUTHORIZED_KEYS given; the initramfs ships without" | tee -a "${LOG}"
	echo "      an authorized_keys file, so dropbear will not start until" | tee -a "${LOG}"
	echo "      the operator adds one. See c2s-rescue/docs/boot-and-open-points.md" | tee -a "${LOG}"
fi
chmod 0700 "${ROOT}/root" "${ROOT}/root/.ssh"

# ------------------------------------------------------------- cpio list
step "generating initramfs cpio list"
LIST="${WORK}/cpio.list"
{
	echo "# c2s rescue initramfs (generated by c2s-rescue/scripts/build.sh)"
	echo "dir /bin 0755 0 0"
	echo "dir /sbin 0755 0 0"
	echo "dir /usr 0755 0 0"
	echo "dir /usr/bin 0755 0 0"
	echo "dir /usr/lib 0755 0 0"
	echo "dir /usr/lib/security 0755 0 0"
	echo "dir /usr/sbin 0755 0 0"
	echo "dir /lib 0755 0 0"
	echo "dir /lib/firmware 0755 0 0"
	echo "dir /lib/firmware/brcm 0755 0 0"
	for fw_name in "${WLAN_FW_STAGED[@]+"${WLAN_FW_STAGED[@]}"}"; do
		echo "file /lib/firmware/brcm/${fw_name} ${ROOT}/lib/firmware/brcm/${fw_name} 0644 0 0"
	done
	for fw_name in "${BT_FW_STAGED[@]+"${BT_FW_STAGED[@]}"}"; do
		echo "file /lib/firmware/brcm/${fw_name} ${ROOT}/lib/firmware/brcm/${fw_name} 0644 0 0"
	done
	echo "dir /etc 0755 0 0"
	echo "dir /etc/sudoers.d 0755 0 0"
	echo "dir /etc/pam.d 0755 0 0"
	echo "dir /etc/systemd 0755 0 0"
	echo "dir /etc/systemd/network 0755 0 0"
	echo "dir /root 0700 0 0"
	echo "dir /root/.ssh 0700 0 0"
	# The rescue login account (uid/gid 1000).  gen_init_cpio carries the
	# uid/gid from this list verbatim, so the key file below really is
	# owned by uid 1000 and dropbear can read it after seteuid(1000).
	echo "dir /home 0755 0 0"
	echo "dir /home/rescue 0700 1000 1000"
	echo "dir /home/rescue/.ssh 0700 1000 1000"
	echo "dir /dev 0755 0 0"
	echo "dir /proc 0755 0 0"
	echo "dir /sys 0755 0 0"
	echo "dir /tmp 1777 0 0"
	echo "dir /run 0755 0 0"
	echo "file /init ${ROOT}/init 0755 0 0"
	echo "file /bin/busybox ${ROOT}/bin/busybox 0755 0 0"
	echo "file /usr/sbin/dropbear ${ROOT}/usr/sbin/dropbear 0755 0 0"
	echo "file /usr/bin/dropbearkey ${ROOT}/usr/bin/dropbearkey 0755 0 0"
	echo "file /etc/passwd ${ROOT}/etc/passwd 0600 0 0"
	echo "file /etc/group ${ROOT}/etc/group 0600 0 0"
	echo "file /etc/shells ${ROOT}/etc/shells 0644 0 0"
	echo "file /etc/issue ${ROOT}/etc/issue 0644 0 0"
	echo "file /etc/rescue.conf ${ROOT}/etc/rescue.conf 0644 0 0"
	echo "file /etc/e2fsck.conf ${ROOT}/etc/e2fsck.conf 0644 0 0"
	echo "file /usr/bin/rescue-telnet ${ROOT}/usr/bin/rescue-telnet 0755 0 0"
	echo "file /usr/bin/rescue-menu ${ROOT}/usr/bin/rescue-menu 0755 0 0"
	echo "file /usr/bin/rescue-menu-keys ${ROOT}/usr/bin/rescue-menu-keys 0755 0 0"
	echo "file /usr/sbin/c2s-blockmap ${ROOT}/usr/sbin/c2s-blockmap 0755 0 0"
	echo "file /usr/sbin/c2s-flash-boot ${ROOT}/usr/sbin/c2s-flash-boot 0755 0 0"
	echo "file /usr/sbin/c2s-reboot-recovery ${ROOT}/usr/sbin/c2s-reboot-recovery 0755 0 0"
	echo "file /usr/sbin/c2s-touch-probe ${ROOT}/usr/sbin/c2s-touch-probe 0755 0 0"
	echo "file /usr/sbin/c2s-gpu-probe ${ROOT}/usr/sbin/c2s-gpu-probe 0755 0 0"
	echo "file /usr/sbin/c2s-pcie-probe ${ROOT}/usr/sbin/c2s-pcie-probe 0755 0 0"
	echo "file /usr/sbin/c2s-pcie-init ${ROOT}/usr/sbin/c2s-pcie-init 0755 0 0"
	echo "file /usr/sbin/c2s-go-rootfs ${ROOT}/usr/sbin/c2s-go-rootfs 0755 0 0"
	echo "file /usr/sbin/c2s-gadget-init ${ROOT}/usr/sbin/c2s-gadget-init 0755 0 0"
	echo "file /usr/lib/c2s-gadget.sh ${ROOT}/usr/lib/c2s-gadget.sh 0644 0 0"
	echo "file /usr/lib/c2s-pcie.sh ${ROOT}/usr/lib/c2s-pcie.sh 0644 0 0"
	echo "file /etc/systemd/network/10-gadget.link ${ROOT}/etc/systemd/network/10-gadget.link 0644 0 0"
	# sudo-rs + runtime.  04755 on /usr/bin/sudo: sudo-rs refuses to load
	# a sudo binary that is not owned by uid 0 *with* the setuid bit.
	echo "file /usr/bin/sudo ${ROOT}/usr/bin/sudo 04755 0 0"
	echo "file /lib/ld-musl-aarch64.so.1 ${ROOT}/lib/ld-musl-aarch64.so.1 0755 0 0"
	echo "slink /lib/libc.musl-aarch64.so.1 /lib/ld-musl-aarch64.so.1 0755 0 0"
	echo "slink /usr/lib/libc.musl-aarch64.so.1 /lib/ld-musl-aarch64.so.1 0755 0 0"
	echo "file /usr/lib/libpam.so.0.85.1 ${ROOT}/usr/lib/libpam.so.0.85.1 0755 0 0"
	echo "slink /usr/lib/libpam.so.0 libpam.so.0.85.1 0755 0 0"
	echo "file /usr/lib/security/pam_permit.so ${ROOT}/usr/lib/security/pam_permit.so 0755 0 0"
	echo "file /usr/lib/libgcc_s.so.1 ${ROOT}/usr/lib/libgcc_s.so.1 0755 0 0"
	# Rescue iw + libnl3 runtime (issue #11, stage a6).
	echo "file /usr/sbin/iw ${ROOT}/usr/sbin/iw 0755 0 0"
	echo "file /usr/lib/libnl-3.so.200.26.0 ${ROOT}/usr/lib/libnl-3.so.200.26.0 0755 0 0"
	echo "slink /usr/lib/libnl-3.so.200 libnl-3.so.200.26.0 0755 0 0"
	echo "file /usr/lib/libnl-genl-3.so.200.26.0 ${ROOT}/usr/lib/libnl-genl-3.so.200.26.0 0755 0 0"
	echo "slink /usr/lib/libnl-genl-3.so.200 libnl-genl-3.so.200.26.0 0755 0 0"
	# Offline e2fsck + runtime libs (issue #52).
	echo "file /sbin/e2fsck ${ROOT}/sbin/e2fsck 0755 0 0"
	echo "slink /sbin/fsck.ext4 e2fsck 0755 0 0"
	echo "file /usr/lib/libext2fs.so.2.4 ${ROOT}/usr/lib/libext2fs.so.2.4 0755 0 0"
	echo "slink /usr/lib/libext2fs.so.2 libext2fs.so.2.4 0755 0 0"
	echo "file /usr/lib/libe2p.so.2.3 ${ROOT}/usr/lib/libe2p.so.2.3 0755 0 0"
	echo "slink /usr/lib/libe2p.so.2 libe2p.so.2.3 0755 0 0"
	echo "file /usr/lib/libcom_err.so.2.1 ${ROOT}/usr/lib/libcom_err.so.2.1 0755 0 0"
	echo "slink /usr/lib/libcom_err.so.2 libcom_err.so.2.1 0755 0 0"
	echo "file /usr/lib/libblkid.so.1.1.0 ${ROOT}/usr/lib/libblkid.so.1.1.0 0755 0 0"
	echo "slink /usr/lib/libblkid.so.1 libblkid.so.1.1.0 0755 0 0"
	echo "file /usr/lib/libuuid.so.1.3.0 ${ROOT}/usr/lib/libuuid.so.1.3.0 0755 0 0"
	echo "slink /usr/lib/libuuid.so.1 libuuid.so.1.3.0 0755 0 0"
	echo "file /usr/lib/libeconf.so.0.8.4 ${ROOT}/usr/lib/libeconf.so.0.8.4 0755 0 0"
	echo "slink /usr/lib/libeconf.so.0 libeconf.so.0.8.4 0755 0 0"
	# sudoers files: root-owned and 0440, or sudo-rs refuses to load them.
	echo "file /etc/sudoers ${ROOT}/etc/sudoers 0440 0 0"
	echo "file /etc/sudoers.d/90-rescue ${ROOT}/etc/sudoers.d/90-rescue 0440 0 0"
	echo "file /etc/pam.d/sudo ${ROOT}/etc/pam.d/sudo 0644 0 0"
	# Every applet /init calls must be resolvable by name: emit one symlink
	# per staged applet (regression for the issue #4 defect where only
	# /bin/sh made it into the archive while /init calls mount, ip, ln ...).
	for a in ${APPLETS}; do
		echo "slink /bin/${a} /bin/busybox 0755 0 0"
	done
	echo "slink /sbin/init /init 0755 0 0"
	echo "slink /sbin/switch_root /bin/busybox 0755 0 0"
	# The kernel opens /dev/console before it executes /init
	# (console_on_rootfs(), init/main.c), so the node must exist in the cpio.
	echo "nod /dev/console 0600 0 0 c 5 1"
	if [ -f "${ROOT}/root/.ssh/authorized_keys" ]; then
		echo "file /root/.ssh/authorized_keys ${ROOT}/root/.ssh/authorized_keys 0600 0 0"
	fi
	if [ -f "${ROOT}/home/rescue/.ssh/authorized_keys" ]; then
		echo "file /home/rescue/.ssh/authorized_keys ${ROOT}/home/rescue/.ssh/authorized_keys 0600 1000 1000"
	fi
} > "${LIST}"

# gen_init_cpio must be reachable as usr/gen_init_cpio relative to the
# current directory (usr/gen_initramfs.sh), so build a scratch tree that
# contains the kbuild helper.
SCRATCH="${WORK}/scratch"
mkdir -p "${SCRATCH}/usr"
cp "${REPO_DIR}/usr/gen_initramfs.sh" "${SCRATCH}/usr/"
cp "${REPO_DIR}/usr/gen_init_cpio.c" "${SCRATCH}/usr/"
(
	cd "${SCRATCH}/usr"
	cc -O2 -o gen_init_cpio gen_init_cpio.c
)

# Pin every cpio entry to the commit timestamp so repeated builds of the
# same revision produce byte-identical archives (-d feeds gen_init_cpio -t,
# which also replaces per-file mtimes).
# Reproducibility: the archive mtimes and the kernel build timestamp are
# pinned to the timestamp of the commit that introduced the c2s board support
# (13e4b531bcc1), NOT to HEAD: otherwise every follow-up commit would change
# the Image and the sha256 sums recorded in c2s-rescue/docs would go stale.
# Override with SOURCE_DATE_EPOCH if ever needed.
C2S_EPOCH_COMMIT=13e4b531bcc17f85f3de3b75da1cc16569a0f2a4
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "${REPO_DIR}" log -1 --format=%ct "${C2S_EPOCH_COMMIT}" 2>/dev/null || echo 1794605179)}"
echo "SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH}" | tee -a "${LOG}"
run "generate initramfs" env -C "${SCRATCH}" \
	"${REPO_DIR}/usr/gen_initramfs.sh" -o "${WORK}/initramfs.cpio" \
	-d "@${SOURCE_DATE_EPOCH}" -u squash -g squash "${LIST}"
gzip -9 -n -c "${WORK}/initramfs.cpio" > "${WORK}/initramfs.cpio.gz"
echo "initramfs.cpio.gz sha256: $(sha256_of "${WORK}/initramfs.cpio.gz")" | tee -a "${LOG}"
ls -l "${WORK}/initramfs.cpio.gz" | tee -a "${LOG}"

# ------------------------------------------------------------- kernel build
step "configuring the kernel"
KBUILD="${OUTDIR}/kbuild"
mkdir -p "${KBUILD}"
run "make ${DEFCONFIG}" make -C "${REPO_DIR}" O="${KBUILD}" \
	ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- "${DEFCONFIG}"

# Inject the initramfs source. The file name contains ".cpio." exactly once,
# so usr/Makefile uses it verbatim and skips a second compression pass
# (usr/Makefile:39-43).
# Copy the archive into the kbuild tree and reference it *relative*: the
# whole .config is embedded into the Image (CONFIG_IKCONFIG), so an absolute
# out-dir path in INITRAMFS_SOURCE would leak the build path into the binary
# and make two machines' Images differ (usr/Makefile:26-42 resolves the
# single ".cpio." file verbatim).
cp "${WORK}/initramfs.cpio.gz" "${KBUILD}/initramfs.cpio.gz"
run "scripts/config --set-str INITRAMFS_SOURCE" \
	"${REPO_DIR}/scripts/config" --file "${KBUILD}/.config" \
	--set-str INITRAMFS_SOURCE "initramfs.cpio.gz"
run "make olddefconfig" make -C "${REPO_DIR}" O="${KBUILD}" \
	ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig

grep -E "^CONFIG_INITRAMFS_SOURCE" "${KBUILD}/.config" | tee -a "${LOG}"
INITRAMFS_CFG=$(grep -E '^CONFIG_INITRAMFS_SOURCE=' "${KBUILD}/.config" | cut -d'"' -f2)
if [ "$(readlink -f "${KBUILD}/${INITRAMFS_CFG}")" \
	!= "$(readlink -f "${KBUILD}/initramfs.cpio.gz")" ]; then
	echo "ERROR: CONFIG_INITRAMFS_SOURCE does not resolve to the staged archive" >&2
	exit 1
fi

# Reproducibility: pin the build counter and the build timestamp so that two
# builds of the same tree produce a byte-identical Image. Without this the
# kernel embeds "#N SMP PREEMPT <date>" (init/Makefile:32-38, which honours
# KBUILD_BUILD_VERSION / KBUILD_BUILD_TIMESTAMP).
export KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP="${SOURCE_DATE_EPOCH}"
export KBUILD_BUILD_USER="c2s-rescue"
export KBUILD_BUILD_HOST="c2s-rescue"
# Pin the release string: setlocalversion would otherwise append the git
# describe output (commit hash + -dirty), which changes the Image on every
# new commit and makes the documented hashes meaningless. LOCALVERSION is
# deliberately set (to any value) so the scm_version suffix is omitted
# entirely (scripts/setlocalversion:200-211).
export LOCALVERSION=""
echo "KBUILD_BUILD_TIMESTAMP=${KBUILD_BUILD_TIMESTAMP}" | tee -a "${LOG}"

step "building Image and DTB"
run "make Image" make -C "${REPO_DIR}" O="${KBUILD}" \
	ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"${JOBS}" Image
# The per-DTB target name is not addressable with O= builds (the path is
# doubled by Makefile:1592), so build the dtbs umbrella target and select
# the c2s DTB afterwards.
run "make dtbs" make -C "${REPO_DIR}" O="${KBUILD}" \
	ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"${JOBS}" dtbs

IMAGE="${KBUILD}/arch/arm64/boot/Image"
DTB="${KBUILD}/arch/arm64/boot/dts/exynos/exynos990-c2s.dtb"

step "build results"
{
	echo "Image:      ${IMAGE}"
	echo "  size:     $(stat -c %s "${IMAGE}") bytes"
	echo "  sha256:   $(sha256_of "${IMAGE}")"
	echo "DTB:        ${DTB}"
	echo "  size:     $(stat -c %s "${DTB}") bytes"
	echo "  sha256:   $(sha256_of "${DTB}")"
	echo "initramfs:  ${WORK}/initramfs.cpio.gz"
	echo "  size:     $(stat -c %s "${WORK}/initramfs.cpio.gz") bytes"
	echo "  sha256:   $(sha256_of "${WORK}/initramfs.cpio.gz")"
	echo "  cpio:     $(sha256_of "${WORK}/initramfs.cpio")"
	for fw_name in "${WLAN_FW_FILES[@]}"; do
		fw_dst="${ROOT}/lib/firmware/brcm/${fw_name}"
		fw_src="${WLAN_FW_DIR}/${fw_name}"
		if [ -s "${fw_dst}" ]; then
			echo "  fw/${fw_name}: $(sha256_of "${fw_dst}") ($(stat -c %s "${fw_dst}") bytes, src=${fw_src})"
		elif [ "${fw_name}" = "brcmfmac4375b1-pcie.txt" ]; then
			echo "  nvram: missing (${fw_name})"
		else
			echo "  fw/${fw_name}: missing"
		fi
	done
	echo "  iw:       $(sha256_of "${ROOT}/usr/sbin/iw") ($(stat -c %s "${ROOT}/usr/sbin/iw") bytes)"
	echo "log:        ${LOG}"
} | tee "${OUTDIR}/build-record.txt" | tee -a "${LOG}"

step "done"
