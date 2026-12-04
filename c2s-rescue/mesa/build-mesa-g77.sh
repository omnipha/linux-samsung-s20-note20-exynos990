#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Reproducibly build and install Mesa 26.1.6 with the Mali-G77 (PAN_PROD_ID(9, 0, 0))
# model table entry into /opt/mesa-g77 on aarch64 Debian 13 (c2s).
#
# Leaves the distribution's Mesa packages untouched (restoring any binary
# workaround from /root/libgallium.orig.so if present is handled separately).
#
# Usage:
#   sudo bash build-mesa-g77.sh [--prefix /opt/mesa-g77] [--workdir /tmp/mesa-g77-build]

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
PATCH_FILE="${C2S_MESA_PATCH:-${SCRIPT_DIR}/mesa-26.1-panfrost-mali-g77.patch}"
MESA_VER="${C2S_MESA_VER:-26.1.6}"
MESA_URL="${C2S_MESA_URL:-https://archive.mesa3d.org/mesa-${MESA_VER}.tar.xz}"
MESA_SHA256="${C2S_MESA_SHA256:-5296b88a0f1e012e2cb9ada150a2bbadf728ca81e5a4fb2ab43c83a4d2158606}"
PREFIX="${C2S_MESA_PREFIX:-/opt/mesa-g77}"
WORKDIR="${C2S_MESA_WORKDIR:-/tmp/mesa-g77-build}"
JOBS="${C2S_MESA_JOBS:-$(nproc 2>/dev/null || echo 4)}"

while [ $# -gt 0 ]; do
	case "$1" in
	--prefix)  PREFIX="$2"; shift 2 ;;
	--workdir) WORKDIR="$2"; shift 2 ;;
	--jobs)    JOBS="$2"; shift 2 ;;
	*) echo "unknown argument: $1" >&2; exit 2 ;;
	esac
done

if [ ! -f "${PATCH_FILE}" ]; then
	echo "ERROR: patch not found: ${PATCH_FILE}" >&2
	exit 1
fi

echo "=== Installing Mesa build dependencies ==="
DEBIAN_FRONTEND=noninteractive apt-get install -y \
	build-essential pkg-config meson ninja-build \
	python3-mako python3-yaml python3-packaging \
	libdrm-dev libwayland-dev wayland-protocols libglvnd-dev \
	llvm-dev libclang-dev libclang-cpp-dev libclc-19-dev \
	libllvmspirvlib-19-dev spirv-tools \
	flex bison zlib1g-dev libzstd-dev libexpat1-dev libelf-dev \
	libwayland-egl-backend-dev curl xz-utils patch

mkdir -p "${WORKDIR}"
TARBALL="${WORKDIR}/mesa-${MESA_VER}.tar.xz"
if [ ! -s "${TARBALL}" ]; then
	echo "=== Downloading ${MESA_URL} ==="
	curl -fsSL -o "${TARBALL}" "${MESA_URL}"
fi
if [ -n "${MESA_SHA256}" ]; then
	echo "${MESA_SHA256}  ${TARBALL}" | sha256sum -c -
fi
echo "mesa tarball sha256: $(sha256sum "${TARBALL}" | awk '{print $1}')"

SRC="${WORKDIR}/mesa-${MESA_VER}"
rm -rf "${SRC}"
tar -xf "${TARBALL}" -C "${WORKDIR}"

echo "=== Applying ${PATCH_FILE} ==="
patch -d "${SRC}" -p1 --fuzz=0 < "${PATCH_FILE}"

BUILD="${WORKDIR}/build"
rm -rf "${BUILD}"
echo "=== Configuring Mesa ${MESA_VER} -> ${PREFIX} ==="
meson setup "${BUILD}" "${SRC}" \
	--prefix="${PREFIX}" \
	-Dbuildtype=release \
	-Dgallium-drivers=panfrost \
	-Dvulkan-drivers= \
	-Dplatforms=wayland \
	-Degl=enabled \
	-Dgbm=enabled \
	-Dglx=disabled \
	-Dopengl=true \
	-Dgles2=enabled \
	-Dglvnd=enabled \
	-Dllvm=enabled \
	-Dshared-llvm=enabled \
	-Dvideo-codecs=

echo "=== Building & installing Mesa ${MESA_VER} (-j${JOBS}) ==="
ninja -C "${BUILD}" -j"${JOBS}"
ninja -C "${BUILD}" install

echo "=== Installed artifacts ==="
ls -la "${PREFIX}/lib/aarch64-linux-gnu/" "${PREFIX}/lib/aarch64-linux-gnu/dri/" "${PREFIX}/share/glvnd/egl_vendor.d/" 2>&1 || true
echo "MESA_G77_BUILD_OK prefix=${PREFIX}"
