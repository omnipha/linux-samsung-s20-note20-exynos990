#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Build a bootable arm64 Debian (trixie) rootfs with Phosh for Samsung Galaxy
# Note20 Ultra 5G (c2s).
#
# Creates an ext4 filesystem image with label 'c2s-root' (<= 8 GB) containing:
#   - systemd, udev, openssh-server, sudo, ca-certificates, git, xz-utils
#   - Phosh, phoc, squeekboard, gnome-session, librsvg2-common, wlr-randr, fonts
#   - Chromium (Wayland + kernel userns/seccomp sandbox) and Node.js v24.23.0
#   - Mesa (Panfrost / KMSRO, EGL/GLES), libinput, c2s-touch-rotate (s6sy761)
#   - NetworkManager, wpasupplicant, iw, firmware-brcm80211
#   - User 'rescue' (uid 1000) autologin via greetd, NO lock screen, NO PIN
#   - Passwordless sudo for 'rescue' (0440 in /etc/sudoers.d/90-rescue)
#   - Stable host SSH keys, key-only SSH login with operator key
#   - Persistent USB gadget network (NCM 192.168.42.1, RNDIS 192.168.62.1)
#   - c2s-flash-boot available at /usr/sbin/c2s-flash-boot
#
# Output:
#   ${OUTDIR}/c2s-root.img (ext4, label c2s-root, default size 6 GiB;
#   expand on-device after flashing userdata with: resize2fs /dev/block/by-name/userdata)

set -euo pipefail
export PATH="/usr/sbin:/sbin:/usr/bin:/bin:${PATH}"

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
RESCUE_DIR=$(cd -- "${SCRIPT_DIR}/.." && pwd)
REPO_DIR=$(cd -- "${RESCUE_DIR}/.." && pwd)

OUTDIR="${C2S_ROOTFS_OUTDIR:-/home/gregor/phone-second-life-data/mb008/build}"
IMAGE_SIZE_G="${C2S_ROOTFS_SIZE_G:-6}"
IMAGE_NAME="${C2S_ROOTFS_IMAGE_NAME:-c2s-root.img}"
SUITE="${C2S_DEBIAN_SUITE:-trixie}"
MIRROR="${C2S_DEBIAN_MIRROR:-http://deb.debian.org/debian}"

AUTHKEYS="${C2S_AUTHORIZED_KEYS:-${HOME}/.ssh/id_ed25519.pub}"
if [ ! -f "${AUTHKEYS}" ]; then
    echo "ERROR: operator public key not found at ${AUTHKEYS}" >&2
    exit 1
fi

mkdir -p "${OUTDIR}"
IMAGE="${OUTDIR}/${IMAGE_NAME}"
LOG="${OUTDIR}/build-rootfs.log"
: > "${LOG}"

step() {
    echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) :: $*" | tee -a "${LOG}"
}

step "Checking host dependencies"
for cmd in mmdebstrap qemu-aarch64 truncate mkfs.ext4; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "ERROR: missing required command: $cmd" >&2
        exit 1
    fi
done

if [ "${REUSE_BOOTSTRAP:-0}" = "1" ] && [ -f "${IMAGE}" ]; then
    step "Reusing existing bootstrap image at ${IMAGE}"
else
    step "Creating empty ${IMAGE_SIZE_G}G ext4 image at ${IMAGE}"
    rm -f "${IMAGE}"
    truncate -s "${IMAGE_SIZE_G}G" "${IMAGE}"
    mkfs.ext4 -F -L "c2s-root" -b 4096 -m 1 "${IMAGE}" >> "${LOG}" 2>&1
fi

MNT=$(mktemp -d /tmp/c2s-rootfs-mnt.XXXXXX)
cleanup() {
    step "Cleaning up temporary mount"
    set +e
    if mountpoint -q "${MNT}"; then
        sudo -n umount -R "${MNT}" >> "${LOG}" 2>&1 || true
    fi
    rm -rf "${MNT}"
}
trap cleanup EXIT

step "Mounting image on ${MNT}"
sudo -n mount -o loop "${IMAGE}" "${MNT}"

if [ "${REUSE_BOOTSTRAP:-0}" = "1" ] && [ -f "${MNT}/etc/debian_version" ]; then
    step "Debian base already present (suite $(cat "${MNT}/etc/debian_version" 2>/dev/null || true)), skipping mmdebstrap"
else
    step "Bootstrapping Debian ${SUITE} (arm64) with mmdebstrap"
    PACKAGES=(
        # Base system
        systemd systemd-sysv udev dbus-broker
        sudo openssh-server ca-certificates curl git xz-utils nano less procps psmisc iproute2 e2fsprogs python3 libglib2.0-bin
        # Display, Phosh & Browser
        phosh phoc squeekboard phosh-mobile-tweaks gnome-session-bin gnome-settings-daemon greetd librsvg2-common wlr-randr chromium
        # Mesa & GPU & Input
        libgl1-mesa-dri libegl-mesa0 libgles2 mesa-utils mesa-utils-bin libinput-bin libinput-tools grim
        # Networking & Wi-Fi & Bluetooth & Time
        network-manager wpasupplicant iw wireless-regdb firmware-brcm80211 bluez rfkill systemd-timesyncd
        # Fonts
        fonts-dejavu-core fonts-dejavu-mono fonts-lato fonts-liberation fonts-noto-color-emoji
    )
    PKG_LIST=$(IFS=,; echo "${PACKAGES[*]}")

    sudo -n mmdebstrap \
        --mode=sudo \
        --architectures=arm64 \
        --variant=minbase \
        --components="main,non-free-firmware" \
        --include="${PKG_LIST}" \
        "${SUITE}" "${MNT}" "${MIRROR}" >> "${LOG}" 2>&1
fi

step "Customizing rootfs (users, sudo, ssh, greetd, phosh, gadget)"

# 1. Hostname & hosts
echo "c2s" | sudo -n tee "${MNT}/etc/hostname" > /dev/null
sudo -n tee "${MNT}/etc/hosts" > /dev/null <<'EOF'
127.0.0.1   localhost c2s
::1         localhost ip6-localhost ip6-loopback
EOF

# 2. fstab (passno 0 disables systemd-fsck-root on already-mounted rootfs)
sudo -n tee "${MNT}/etc/fstab" > /dev/null <<'EOF'
LABEL=c2s-root  /  ext4  errors=remount-ro,noatime  0  0
EOF

# 3. Environment & Panfrost settings
# Panfrost GLES2 is selected at login by /usr/local/bin/c2s-phosh-session with
# automatic fallback to Pixman/software rendering if faults or probe failures occur.
# greetd passes only the PAM environment to the session, so /etc/environment reaches phoc.
sudo -n tee "${MNT}/etc/environment" > /dev/null <<'EOF'
PAN_MESA_DEBUG=noafbc
EOF

# 4. User rescue (uid 1000)
if ! sudo -n chroot "${MNT}" id -u rescue >/dev/null 2>&1; then
    sudo -n chroot "${MNT}" useradd -m -u 1000 -s /bin/bash \
        -G sudo,video,input,render,audio,plugdev,dialout,netdev rescue >> "${LOG}" 2>&1
fi
sudo -n chroot "${MNT}" passwd -d rescue >> "${LOG}" 2>&1 || true

# 5. Sudoers for rescue
sudo -n tee "${MNT}/etc/sudoers.d/90-rescue" > /dev/null <<'EOF'
rescue ALL=(ALL:ALL) NOPASSWD: ALL
EOF
sudo -n chmod 0440 "${MNT}/etc/sudoers.d/90-rescue"
sudo -n chown 0:0 "${MNT}/etc/sudoers.d/90-rescue"

# 6. SSH authorized_keys (both rescue and root)
sudo -n mkdir -p "${MNT}/home/rescue/.ssh" "${MNT}/root/.ssh"
sudo -n cp "${AUTHKEYS}" "${MNT}/home/rescue/.ssh/authorized_keys"
sudo -n cp "${AUTHKEYS}" "${MNT}/root/.ssh/authorized_keys"
sudo -n chmod 0700 "${MNT}/home/rescue/.ssh" "${MNT}/root/.ssh"
sudo -n chmod 0600 "${MNT}/home/rescue/.ssh/authorized_keys" "${MNT}/root/.ssh/authorized_keys"
sudo -n chown -R 1000:1000 "${MNT}/home/rescue/.ssh"
sudo -n chown -R 0:0 "${MNT}/root/.ssh"

# 7. Stable SSH host keys (generate if missing, never prompt for overwrite)
if [ ! -f "${MNT}/etc/ssh/ssh_host_ed25519_key" ]; then
    sudo -n ssh-keygen -t ed25519 -N "" -f "${MNT}/etc/ssh/ssh_host_ed25519_key" >> "${LOG}" 2>&1
fi
if [ ! -f "${MNT}/etc/ssh/ssh_host_rsa_key" ]; then
    sudo -n ssh-keygen -t rsa -b 3072 -N "" -f "${MNT}/etc/ssh/ssh_host_rsa_key" >> "${LOG}" 2>&1
fi
sudo -n chmod 0600 "${MNT}"/etc/ssh/ssh_host_*_key
sudo -n chmod 0644 "${MNT}"/etc/ssh/ssh_host_*_key.pub

# 8. Key-only SSH daemon configuration
sudo -n mkdir -p "${MNT}/etc/ssh/sshd_config.d"
sudo -n tee "${MNT}/etc/ssh/sshd_config.d/c2s-rescue.conf" > /dev/null <<'EOF'
PermitRootLogin prohibit-password
PasswordAuthentication no
KbdInteractiveAuthentication no
PubkeyAuthentication yes
EOF

# 9. Greetd autologin directly into Phosh via c2s-phosh-session (Panfrost + Pixman fallback)
sudo -n mkdir -p "${MNT}/usr/local/bin" "${MNT}/usr/local/share/c2s-mesa"
sudo -n cp "${RESCUE_DIR}/mesa/mesa-26.1-panfrost-mali-g77.patch" "${MNT}/usr/local/share/c2s-mesa/mesa-26.1-panfrost-mali-g77.patch"
sudo -n cp "${RESCUE_DIR}/mesa/build-mesa-g77.sh" "${MNT}/usr/local/share/c2s-mesa/build-mesa-g77.sh"
sudo -n chmod 0755 "${MNT}/usr/local/share/c2s-mesa/build-mesa-g77.sh"

sudo -n tee "${MNT}/usr/local/bin/c2s-phosh-session" > /dev/null <<'EOF'
#!/bin/sh
# c2s Phosh session launcher: selects Panfrost GLES2 when healthy, with
# automatic fallback to Pixman/software rendering on GPU faults or probe failure.
set -u

PIXMAN_ENV="env -u WLR_RENDER_DRM_DEVICE -u LD_LIBRARY_PATH -u LIBGL_DRIVERS_PATH -u GBM_BACKENDS_PATH -u __EGL_VENDOR_LIBRARY_FILENAMES WLR_RENDERER=pixman LIBGL_ALWAYS_SOFTWARE=1 GSK_RENDERER=cairo"
FAULT_RE="GPU_SHAREABILITY_FAULT|AS_ACTIVE bit stuck|power transition timeout|gpu soft reset timed out|gpu sched timeout|JOB_CONFIG_FAULT|DATA_INVALID_FAULT|Unhandled Page fault"
FORCE_FLAG="/run/c2s-gpu-force-pixman"

fallback_pixman() {
    echo "c2s-phosh-session: using Pixman fallback ($1)" >&2
    logger -t c2s-phosh-session "using Pixman fallback: $1" 2>/dev/null || true
    exec ${PIXMAN_ENV} phosh-session
}

[ -e /etc/c2s-gpu-force-pixman ] && fallback_pixman "persistent /etc/c2s-gpu-force-pixman"
[ -e "${FORCE_FLAG}" ] && fallback_pixman "session fault marker ${FORCE_FLAG}"

if dmesg 2>/dev/null | grep -qE "${FAULT_RE}"; then
    fallback_pixman "kernel dmesg contains GPU fault"
fi

if [ ! -e /dev/dri/renderD128 ]; then
    fallback_pixman "missing /dev/dri/renderD128"
fi

if [ -d /opt/mesa-g77/lib/aarch64-linux-gnu ]; then
    export LD_LIBRARY_PATH="/opt/mesa-g77/lib/aarch64-linux-gnu${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
    export LIBGL_DRIVERS_PATH="/opt/mesa-g77/lib/aarch64-linux-gnu/dri"
    export GBM_BACKENDS_PATH="/opt/mesa-g77/lib/aarch64-linux-gnu/gbm"
    [ -f /opt/mesa-g77/share/glvnd/egl_vendor.d/50_mesa.json ] && \
        export __EGL_VENDOR_LIBRARY_FILENAMES="/opt/mesa-g77/share/glvnd/egl_vendor.d/50_mesa.json"
fi

PROBE_REND=$(timeout 6 env -u LIBGL_ALWAYS_SOFTWARE -u WLR_RENDERER -u GSK_RENDERER \
    PAN_MESA_DEBUG=noafbc python3 - <<'PYEOF' 2>/dev/null || true
import ctypes, os
gbm = ctypes.CDLL("libgbm.so.1")
egl = ctypes.CDLL("libEGL.so.1")
gles = ctypes.CDLL("libGLESv2.so.2")
gbm.gbm_create_device.argtypes = [ctypes.c_int]
gbm.gbm_create_device.restype = ctypes.c_void_p
gbm.gbm_device_destroy.argtypes = [ctypes.c_void_p]
egl.eglGetDisplay.argtypes = [ctypes.c_void_p]
egl.eglGetDisplay.restype = ctypes.c_void_p
egl.eglInitialize.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
egl.eglBindAPI.argtypes = [ctypes.c_uint]
egl.eglChooseConfig.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p), ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
egl.eglCreateContext.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
egl.eglCreateContext.restype = ctypes.c_void_p
egl.eglMakeCurrent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
egl.eglTerminate.argtypes = [ctypes.c_void_p]
gles.glGetString.argtypes = [ctypes.c_uint]
gles.glGetString.restype = ctypes.c_char_p
fd = os.open("/dev/dri/renderD128", os.O_RDWR)
gdev = gbm.gbm_create_device(fd)
dpy = egl.eglGetDisplay(gdev)
maj, minv = ctypes.c_int(), ctypes.c_int()
egl.eglInitialize(dpy, ctypes.byref(maj), ctypes.byref(minv))
egl.eglBindAPI(0x30A0)
cfg = ctypes.c_void_p()
nc = ctypes.c_int()
attrs = (ctypes.c_int * 3)(0x3040, 4, 0x3038)
egl.eglChooseConfig(dpy, attrs, ctypes.byref(cfg), 1, ctypes.byref(nc))
cattrs = (ctypes.c_int * 3)(0x3098, 2, 0x3038)
ctx = egl.eglCreateContext(dpy, cfg, None, cattrs)
egl.eglMakeCurrent(dpy, None, None, ctx)
r = gles.glGetString(0x1F01)
print((r or b"").decode("utf-8", "replace"))
egl.eglMakeCurrent(dpy, None, None, None)
egl.eglTerminate(dpy)
gbm.gbm_device_destroy(gdev)
os.close(fd)
PYEOF
)

case "${PROBE_REND}" in
    *Panfrost*|*panfrost*|*Mali*|*mali*)
        ;;
    *)
        fallback_pixman "Panfrost probe failed or returned non-GPU renderer: ${PROBE_REND:-empty}"
        ;;
esac

export PAN_MESA_DEBUG=noafbc
export WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128
export WLR_RENDERER=gles2
unset LIBGL_ALWAYS_SOFTWARE GSK_RENDERER
logger -t c2s-phosh-session "starting phosh-session on Panfrost (${PROBE_REND})" 2>/dev/null || true

phosh-session
RC=$?
if [ "${RC}" -ne 0 ] || dmesg 2>/dev/null | grep -qE "${FAULT_RE}"; then
    : > "${FORCE_FLAG}" 2>/dev/null || true
    logger -t c2s-phosh-session "phosh-session exited rc=${RC}; armed ${FORCE_FLAG} for Pixman fallback" 2>/dev/null || true
fi
exit "${RC}"
EOF
sudo -n chmod 0755 "${MNT}/usr/local/bin/c2s-phosh-session"

if [ -n "${C2S_MESA_G77_DIR:-}" ] && [ -d "${C2S_MESA_G77_DIR}" ]; then
    sudo -n mkdir -p "${MNT}/opt/mesa-g77"
    sudo -n cp -a "${C2S_MESA_G77_DIR}/." "${MNT}/opt/mesa-g77/"
fi

# 9b. Chromium Wayland configuration (uses kernel userns + seccomp-bpf sandbox, issue #51)
sudo -n mkdir -p "${MNT}/etc/chromium.d"
sudo -n tee "${MNT}/etc/chromium.d/c2s-wayland" > /dev/null <<'EOF'
export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --ozone-platform=wayland --force-device-scale-factor=2"
EOF
sudo -n chmod 0644 "${MNT}/etc/chromium.d/c2s-wayland"

# 9c. Node.js runtime in /usr/local (set C2S_NODE_TARBALL or C2S_INSTALL_NODE=1; C2S_INSTALL_NODE=0 skips)
NODE_VERSION="${C2S_NODE_VERSION:-v24.23.0}"
NODE_TARBALL_NAME="node-${NODE_VERSION}-linux-arm64.tar.xz"
if [ -n "${C2S_NODE_TARBALL:-}" ] && [ -f "${C2S_NODE_TARBALL}" ]; then
    step "Installing Node.js ${NODE_VERSION} from ${C2S_NODE_TARBALL} into /usr/local"
    sudo -n tar -xJf "${C2S_NODE_TARBALL}" -C "${MNT}/usr/local" --strip-components=1 --no-same-owner >> "${LOG}" 2>&1
elif [ "${C2S_INSTALL_NODE:-1}" = "1" ]; then
    step "Downloading and installing Node.js ${NODE_VERSION} (linux-arm64) into /usr/local"
    NODE_TMP=$(mktemp -d /tmp/c2s-node.XXXXXX)
    NODE_URL_BASE="https://nodejs.org/dist/${NODE_VERSION}"
    if curl -fsSL "${NODE_URL_BASE}/SHASUMS256.txt" -o "${NODE_TMP}/SHASUMS256.txt" \
       && curl -fsSL "${NODE_URL_BASE}/${NODE_TARBALL_NAME}" -o "${NODE_TMP}/${NODE_TARBALL_NAME}" \
       && (cd "${NODE_TMP}" && grep " ${NODE_TARBALL_NAME}\$" SHASUMS256.txt | sha256sum -c -) >> "${LOG}" 2>&1; then
        sudo -n tar -xJf "${NODE_TMP}/${NODE_TARBALL_NAME}" -C "${MNT}/usr/local" --strip-components=1 --no-same-owner >> "${LOG}" 2>&1
    else
        echo "ERROR: failed to download or verify ${NODE_TARBALL_NAME}" >&2
        rm -rf "${NODE_TMP}"
        exit 1
    fi
    rm -rf "${NODE_TMP}"
else
    echo "NOTE: Node.js ${NODE_VERSION} skipped (C2S_INSTALL_NODE=${C2S_INSTALL_NODE:-0})" >> "${LOG}"
fi

sudo -n mkdir -p "${MNT}/etc/greetd"
sudo -n tee "${MNT}/etc/greetd/config.toml" > /dev/null <<'EOF'
[terminal]
vt = 1

[default_session]
command = "/usr/local/bin/c2s-phosh-session"
user = "rescue"

[initial_session]
command = "/usr/local/bin/c2s-phosh-session"
user = "rescue"
EOF

# Ensure /run/user/1000 exists before greetd starts phoc (prevents phoc segfault)
sudo -n mkdir -p "${MNT}/var/lib/systemd/linger"
sudo -n touch "${MNT}/var/lib/systemd/linger/rescue"
sudo -n chmod 0644 "${MNT}/var/lib/systemd/linger/rescue"
sudo -n chown 0:0 "${MNT}/var/lib/systemd/linger/rescue"

sudo -n mkdir -p "${MNT}/etc/systemd/system/greetd.service.d"
sudo -n tee "${MNT}/etc/systemd/system/greetd.service.d/after-runtime.conf" > /dev/null <<'EOF'
[Unit]
After=user-runtime-dir@1000.service
Wants=user-runtime-dir@1000.service
Conflicts=getty@tty1.service
EOF
sudo -n chroot "${MNT}" systemctl disable getty@tty1.service >> "${LOG}" 2>&1 || true
sudo -n rm -f "${MNT}/etc/systemd/system/getty.target.wants/getty@tty1.service"

# 10. Disable lock screen, idle sleep, and PIN in GNOME/Phosh
sudo -n mkdir -p "${MNT}/etc/dconf/profile" "${MNT}/etc/dconf/db/local.d"
sudo -n chmod 0755 "${MNT}/etc/dconf" "${MNT}/etc/dconf/profile" "${MNT}/etc/dconf/db" "${MNT}/etc/dconf/db/local.d"
sudo -n tee "${MNT}/etc/dconf/profile/user" > /dev/null <<'EOF'
user-db:user
system-db:local
EOF

sudo -n tee "${MNT}/etc/dconf/db/local.d/00-no-lock" > /dev/null <<'EOF'
[org/gnome/desktop/screensaver]
lock-enabled=false
idle-activation-enabled=false

[org/gnome/desktop/session]
idle-delay=uint32 0

[org/gnome/desktop/lockdown]
disable-lock-screen=true
EOF
sudo -n chmod 0644 "${MNT}/etc/dconf/profile/user" "${MNT}/etc/dconf/db/local.d/00-no-lock"

sudo -n chroot "${MNT}" dconf update >> "${LOG}" 2>&1 || true

# 11. Disable systemd suspend/sleep (prevent USB loss lockup)
sudo -n mkdir -p "${MNT}/etc/systemd/sleep.conf.d"
sudo -n tee "${MNT}/etc/systemd/sleep.conf.d/10-c2s-no-suspend.conf" > /dev/null <<'EOF'
[Sleep]
AllowSuspend=no
AllowHibernation=no
AllowSuspendThenHibernate=no
AllowHybridSleep=no
EOF

sudo -n chroot "${MNT}" systemctl mask sleep.target suspend.target hibernate.target hybrid-sleep.target >> "${LOG}" 2>&1 || true

# 11b. Display, touch, power key and unlocked Phosh (measured on mb008, issues #9/#17)
# DECON frame trigger is masked after boot; unmask it before greetd (Samsung logo freeze otherwise)
sudo -n mkdir -p "${MNT}/usr/local/sbin"
sudo -n tee "${MNT}/usr/local/sbin/c2s-decon-unmask" > /dev/null <<'EOF'
#!/usr/bin/python3
import mmap, os, struct
fd = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
c = mmap.mmap(fd, 0x1000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=0x19050000)
v = struct.unpack_from("<I", c, 0x70)[0]
struct.pack_into("<I", c, 0x70, (v & ~0x10) | 1)
print("decon trigger %08x -> %08x" % (v, struct.unpack_from("<I", c, 0x70)[0]))
EOF
sudo -n chmod 0755 "${MNT}/usr/local/sbin/c2s-decon-unmask"
sudo -n tee "${MNT}/etc/systemd/system/c2s-decon-unmask.service" > /dev/null <<'EOF'
[Unit]
Description=Unmask Exynos DECON TE trigger
DefaultDependencies=no
Before=greetd.service
After=sysinit.target
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/c2s-decon-unmask
RemainAfterExit=yes
[Install]
WantedBy=sysinit.target
EOF
sudo -n mkdir -p "${MNT}/etc/systemd/system/sysinit.target.wants"
sudo -n ln -sf /etc/systemd/system/c2s-decon-unmask.service "${MNT}/etc/systemd/system/sysinit.target.wants/c2s-decon-unmask.service"

# Keep fb0 unblanked (blank=0) after greetd/phoc acquires DRM/KMS on tty1
sudo -n tee "${MNT}/usr/local/sbin/c2s-fb-unblank" > /dev/null <<'EOF'
#!/bin/sh
FB_BLANK="/sys/class/graphics/fb0/blank"
[ -w "${FB_BLANK}" ] || exit 0
echo 0 > "${FB_BLANK}" 2>/dev/null || true
i=0
while [ "${i}" -lt 15 ]; do
    if pgrep -x phoc >/dev/null 2>&1; then
        sleep 1
        echo 0 > "${FB_BLANK}" 2>/dev/null || true
        exit 0
    fi
    sleep 1
    i=$((i + 1))
done
echo 0 > "${FB_BLANK}" 2>/dev/null || true
EOF
sudo -n chmod 0755 "${MNT}/usr/local/sbin/c2s-fb-unblank"
sudo -n tee "${MNT}/etc/systemd/system/c2s-fb-unblank.service" > /dev/null <<'EOF'
[Unit]
Description=Keep fb0 unblanked after greetd/phoc startup
After=greetd.service
Wants=greetd.service
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/c2s-fb-unblank
RemainAfterExit=yes
[Install]
WantedBy=graphical.target
EOF
sudo -n mkdir -p "${MNT}/etc/systemd/system/graphical.target.wants"
sudo -n ln -sf /etc/systemd/system/c2s-fb-unblank.service "${MNT}/etc/systemd/system/graphical.target.wants/c2s-fb-unblank.service"

# 1440x3088 panel: scale 3 (confirmed readable by owner)
sudo -n mkdir -p "${MNT}/etc/phosh"
sudo -n tee "${MNT}/etc/phosh/phoc.ini" > /dev/null <<'EOF'
[output:Unknown-1]
scale = 3
mode = 1440x3088
EOF

# Power key must not shut the phone down
sudo -n mkdir -p "${MNT}/etc/systemd/logind.conf.d"
sudo -n tee "${MNT}/etc/systemd/logind.conf.d/10-c2s-ignore-power.conf" > /dev/null <<'EOF'
[Login]
HandlePowerKey=ignore
HandlePowerKeyLongPress=ignore
HandleSuspendKey=ignore
IdleAction=ignore
EOF

# Touch s6sy761: keep awake, map raw 4096x4096 coordinates to the 1440x3088 axes,
# and update the calibration matrix dynamically via c2s-touch-rotate user service.
sudo -n tee "${MNT}/etc/udev/rules.d/90-s6sy761-nopm.rules" > /dev/null <<'EOF'
ACTION=="add", SUBSYSTEM=="i2c", DRIVER=="s6sy761", ATTR{power/control}="on"
EOF
sudo -n tee "${MNT}/etc/udev/rules.d/91-s6sy761-calib.rules" > /dev/null <<'EOF'
# s6sy761: Matrix passend zur Ausgabedrehung, geschrieben von c2s-touch-rotate
ACTION=="add|change", KERNEL=="event*", ATTRS{name}=="s6sy761", ENV{LIBINPUT_CALIBRATION_MATRIX}="0.3514 0 0 0 0.7539 0"
EOF
sudo -n tee "${MNT}/usr/local/bin/c2s-touch-rotate" > /dev/null <<'EOF'
#!/usr/bin/env python3
# Passt die Touch-Kalibriermatrix des s6sy761 an die Phosh-Ausgabedrehung an (Wayland-Transform 0..3).
import json, subprocess, time
M = {0: "0.3514 0 0 0 0.7539 0", 1: "0 -0.7539 1 0.3514 0 0",
     2: "-0.3514 0 1 0 -0.7539 1", 3: "0 0.7539 0 -0.3514 0 1"}
RULE = ('# s6sy761: Matrix passend zur Ausgabedrehung, geschrieben von c2s-touch-rotate\n'
        'ACTION=="add|change", KERNEL=="event*", ATTRS{name}=="s6sy761", ENV{LIBINPUT_CALIBRATION_MATRIX}="%s"\n')
def transform():
    try:
        o = subprocess.run(["busctl", "--user", "--json=short", "call", "org.gnome.Mutter.DisplayConfig",
                            "/org/gnome/Mutter/DisplayConfig", "org.gnome.Mutter.DisplayConfig",
                            "GetCurrentState"], capture_output=True, text=True, timeout=5).stdout
        return json.loads(o)["data"][2][0][3] & 3
    except Exception:
        return None
def apply(t):
    subprocess.run(["sudo", "-n", "tee", "/etc/udev/rules.d/91-s6sy761-calib.rules"],
                   input=RULE % M[t], text=True, stdout=subprocess.DEVNULL)
    subprocess.run(["sudo", "-n", "udevadm", "control", "--reload"])
    subprocess.run(["sudo", "-n", "sh", "-c",
        "cd /sys/bus/i2c/drivers/s6sy761 && echo 1-0048 > unbind; sleep 1; echo 1-0048 > bind"])
last = None
while True:
    t = transform()
    if t is not None and t != last:
        apply(t); last = t
    time.sleep(2)
EOF
sudo -n chmod 0755 "${MNT}/usr/local/bin/c2s-touch-rotate"
sudo -n mkdir -p "${MNT}/etc/systemd/user/default.target.wants"
sudo -n tee "${MNT}/etc/systemd/user/c2s-touch-rotate.service" > /dev/null <<'EOF'
[Unit]
Description=Touch-Kalibriermatrix an Bildschirmdrehung anpassen
After=graphical-session.target
[Service]
ExecStart=/usr/local/bin/c2s-touch-rotate
Restart=always
RestartSec=3
[Install]
WantedBy=default.target
EOF
sudo -n chmod 0644 "${MNT}/etc/systemd/user/c2s-touch-rotate.service"
sudo -n ln -sf /etc/systemd/user/c2s-touch-rotate.service "${MNT}/etc/systemd/user/default.target.wants/c2s-touch-rotate.service"

# No lock screen, no PIN, no idle blanking (Debian phosh schema is sm.puri.phosh.lockscreen)
sudo -n tee "${MNT}/usr/share/glib-2.0/schemas/99_c2s_no_lockscreen.gschema.override" > /dev/null <<'EOF'
[org.gnome.desktop.lockdown]
disable-lock-screen=true

[org.gnome.desktop.screensaver]
lock-enabled=false

[sm.puri.phosh.lockscreen]
require-unlock=false

[org.gnome.settings-daemon.plugins.power]
power-button-action='nothing'
sleep-inactive-ac-type='nothing'
sleep-inactive-battery-type='nothing'
EOF
sudo -n sed -i 's/^idle-delay=.*/idle-delay=0/' "${MNT}/usr/share/glib-2.0/schemas/00_mobi.Phosh.gschema.override"
sudo -n chroot "${MNT}" glib-compile-schemas --strict /usr/share/glib-2.0/schemas >> "${LOG}" 2>&1 || true
# gnome-session starts Phosh from the .desktop file; a systemd drop-in does not apply
sudo -n cp -n "${MNT}/usr/share/applications/mobi.phosh.Shell.desktop" "${MNT}/usr/share/applications/mobi.phosh.Shell.desktop.orig"
sudo -n sed -i 's|^Exec=/usr/libexec/phosh$|Exec=/usr/libexec/phosh --unlocked|' "${MNT}/usr/share/applications/mobi.phosh.Shell.desktop"

# 12. USB Gadget network initializer script & service
sudo -n mkdir -p "${MNT}/usr/lib" "${MNT}/usr/sbin"
sudo -n cp "${RESCUE_DIR}/initramfs/usr/lib/c2s-gadget.sh" "${MNT}/usr/lib/c2s-gadget.sh"
sudo -n chmod 0644 "${MNT}/usr/lib/c2s-gadget.sh"

# Copy c2s-flash-boot so boot can still be reflashed from the running rootfs
sudo -n cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-flash-boot" "${MNT}/usr/sbin/c2s-flash-boot"
sudo -n chmod 0755 "${MNT}/usr/sbin/c2s-flash-boot"

sudo -n cp "${RESCUE_DIR}/initramfs/usr/sbin/c2s-gadget-init" "${MNT}/usr/sbin/c2s-gadget-init"
sudo -n chmod 0755 "${MNT}/usr/sbin/c2s-gadget-init"

# Systemd link rule: keep kernel names for USB gadget network interfaces
sudo -n mkdir -p "${MNT}/etc/systemd/network"
sudo -n cp "${RESCUE_DIR}/initramfs/etc/systemd/network/10-gadget.link" "${MNT}/etc/systemd/network/10-gadget.link"
sudo -n chmod 0644 "${MNT}/etc/systemd/network/10-gadget.link"

sudo -n tee "${MNT}/etc/systemd/system/c2s-gadget.service" > /dev/null <<'EOF'
[Unit]
Description=C2S USB Gadget Network Initializer
DefaultDependencies=no
After=local-fs.target
Before=network-pre.target ssh.service
Wants=network-pre.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/sbin/c2s-gadget-init

[Install]
WantedBy=sysinit.target
EOF

# NetworkManager: keep gadget and usb interfaces unmanaged
sudo -n mkdir -p "${MNT}/etc/NetworkManager/conf.d"
sudo -n tee "${MNT}/etc/NetworkManager/conf.d/10-unmanaged-usb.conf" > /dev/null <<'EOF'
[keyfile]
unmanaged-devices=interface-name:ncm*;interface-name:rndis*;interface-name:usb*;interface-name:enx*
EOF

# Raise MAX77705 input/charge current limits to 2 A on boot (AICL caps to source)
sudo -n mkdir -p "${MNT}/usr/local/bin"
sudo -n tee "${MNT}/usr/local/bin/c2s-charge-setup" > /dev/null <<'EOF'
#!/bin/sh
CH=/sys/class/power_supply/max77705-charger
[ -d "$CH" ] || exit 0
echo 2000000 > "$CH/input_current_limit" 2>/dev/null || true
echo 2000000 > "$CH/constant_charge_current" 2>/dev/null || true
EOF
sudo -n chmod 0755 "${MNT}/usr/local/bin/c2s-charge-setup"
sudo -n tee "${MNT}/etc/systemd/system/c2s-charge.service" > /dev/null <<'EOF'
[Unit]
Description=c2s: raise MAX77705 charge + input current limits
After=multi-user.target

[Service]
Type=oneshot
ExecStart=/usr/local/bin/c2s-charge-setup
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
sudo -n ln -sf /etc/systemd/system/c2s-charge.service "${MNT}/etc/systemd/system/multi-user.target.wants/c2s-charge.service"

# BCM4375 WLAN firmware & NVRAM (gitignored local inputs, never committed)
WLAN_FW_DIR="${C2S_WLAN_FW_DIR:-${RESCUE_DIR}/firmware/c2s}"
WLAN_FW_MISSING=0
sudo -n mkdir -p "${MNT}/lib/firmware/brcm"
for fw_name in brcmfmac4375b1-pcie.bin brcmfmac4375b1-pcie.clm_blob brcmfmac4375b1-pcie.txt; do
    fw_src="${WLAN_FW_DIR}/${fw_name}"
    if [ -s "${fw_src}" ]; then
        sudo -n cp "${fw_src}" "${MNT}/lib/firmware/brcm/${fw_name}"
        sudo -n chmod 0644 "${MNT}/lib/firmware/brcm/${fw_name}"
        sudo -n chown 0:0 "${MNT}/lib/firmware/brcm/${fw_name}"
    else
        WLAN_FW_MISSING=1
        echo "NOTE: rootfs WLAN firmware input missing at ${fw_src}" >> "${LOG}"
    fi
done
if [ "${C2S_REQUIRE_WLAN_FW:-0}" = "1" ] && [ "${WLAN_FW_MISSING}" -ne 0 ]; then
    echo "ERROR: C2S_REQUIRE_WLAN_FW=1 and required WLAN firmware input(s) missing in ${WLAN_FW_DIR}" >&2
    exit 1
fi

for fw_name in BCM4362A2.hcd BCM4375B1.hcd; do
    fw_src="${WLAN_FW_DIR}/${fw_name}"
    if [ -s "${fw_src}" ]; then
        sudo -n cp "${fw_src}" "${MNT}/lib/firmware/brcm/${fw_name}"
        sudo -n chmod 0644 "${MNT}/lib/firmware/brcm/${fw_name}"
        sudo -n chown 0:0 "${MNT}/lib/firmware/brcm/${fw_name}"
    fi
done

# Upstream Linux kernel embeds sforshee/wens certs, not Debian's regdb key;
# select the upstream regulatory.db alternative and reload after rootfs mount.
if [ -e "${MNT}/lib/firmware/regulatory.db-upstream" ]; then
    sudo -n chroot "${MNT}" update-alternatives --set regulatory.db /lib/firmware/regulatory.db-upstream >> "${LOG}" 2>&1 || true
fi
sudo -n tee "${MNT}/etc/systemd/system/c2s-regdb.service" > /dev/null <<'EOF'
[Unit]
Description=c2s: reload cfg80211 regulatory.db from rootfs
After=local-fs.target
Before=NetworkManager.service wpa_supplicant.service

[Service]
Type=oneshot
ExecStart=/usr/sbin/iw reg reload
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
sudo -n mkdir -p "${MNT}/etc/systemd/system/multi-user.target.wants"
sudo -n ln -sf /etc/systemd/system/c2s-regdb.service "${MNT}/etc/systemd/system/multi-user.target.wants/c2s-regdb.service"

# NetworkManager autoconnect WLAN profile (provisioned strictly at runtime; never committed)
NM_CONN_DST="${MNT}/etc/NetworkManager/system-connections/mindstorms.nmconnection"
NM_HOST_PROFILE="${C2S_NM_HOST_PROFILE:-netplan-wlan0-MINDSTORMS}"
sudo -n mkdir -p "${MNT}/etc/NetworkManager/system-connections"
sudo -n chmod 0755 "${MNT}/etc/NetworkManager/system-connections"
NM_PROVISIONED=0
if [ -n "${C2S_NM_CONNECTION_FILE:-}" ] && [ -r "${C2S_NM_CONNECTION_FILE}" ]; then
    sudo -n cp "${C2S_NM_CONNECTION_FILE}" "${NM_CONN_DST}"
    sudo -n chmod 0600 "${NM_CONN_DST}"
    sudo -n chown 0:0 "${NM_CONN_DST}"
    NM_PROVISIONED=1
elif command -v nmcli >/dev/null 2>&1 && nmcli -t -f NAME connection show 2>/dev/null | grep -Fxq "${NM_HOST_PROFILE}"; then
    _nm_ssid=$(nmcli -s -g 802-11-wireless.ssid connection show "${NM_HOST_PROFILE}" 2>/dev/null || true)
    _nm_psk=$(sudo -n nmcli -s -g 802-11-wireless-security.psk connection show "${NM_HOST_PROFILE}" 2>/dev/null || true)
    if [ -n "${_nm_ssid}" ] && [ -n "${_nm_psk}" ]; then
        printf '[connection]\nid=mindstorms\ntype=wifi\ninterface-name=wlp1s0\nautoconnect=true\n\n[wifi]\nmode=infrastructure\nssid=%s\n\n[wifi-security]\nkey-mgmt=wpa-psk\npsk=%s\n\n[ipv4]\nmethod=auto\ndhcp-hostname=mb008\n\n[ipv6]\nmethod=auto\n' \
            "${_nm_ssid}" "${_nm_psk}" | sudo -n tee "${NM_CONN_DST}" > /dev/null
        sudo -n chmod 0600 "${NM_CONN_DST}"
        sudo -n chown 0:0 "${NM_CONN_DST}"
        NM_PROVISIONED=1
    fi
    unset _nm_ssid _nm_psk
fi
if [ "${NM_PROVISIONED}" -eq 1 ]; then
    echo "NM WLAN autoconnect profile installed (mode 0600, interface-name=wlp1s0)" >> "${LOG}"
elif [ "${C2S_REQUIRE_NM_PROFILE:-0}" = "1" ]; then
    echo "ERROR: C2S_REQUIRE_NM_PROFILE=1 and no runtime NM profile available" >&2
    exit 1
else
    echo "NOTE: no runtime NM WLAN profile provided; skipping mindstorms.nmconnection" >> "${LOG}"
fi

# Ensure /run/sshd is created with proper permissions before sshd starts
sudo -n mkdir -p "${MNT}/etc/systemd/system/ssh.service.d"
sudo -n tee "${MNT}/etc/systemd/system/ssh.service.d/10-runtime-dir.conf" > /dev/null <<'EOF'
[Service]
ExecStartPre=/bin/mkdir -p -m 0755 /run/sshd
EOF

# Forward journal logs to kmsg so they stream over USB ACM console (/dev/ttyGS0)
sudo -n mkdir -p "${MNT}/etc/systemd/journald.conf.d"
sudo -n tee "${MNT}/etc/systemd/journald.conf.d/10-kmsg-forward.conf" > /dev/null <<'EOF'
[Journal]
ForwardToKmsg=yes
ForwardToConsole=yes
TTYPath=/dev/console
EOF

# Install dropbear fallback binary and service on port 2222 (wildcard bind)
DROPBEAR_SRC="${DROPBEAR_SRC:-/tmp/opencode/c2s-diag20-out/work/dropbear-src/dropbear}"
[ -f "${DROPBEAR_SRC}" ] || DROPBEAR_SRC=$(find /tmp/opencode -name dropbear -type f -perm /111 2>/dev/null | head -n 1)
if [ -n "${DROPBEAR_SRC}" ] && [ -f "${DROPBEAR_SRC}" ]; then
    sudo -n cp "${DROPBEAR_SRC}" "${MNT}/usr/sbin/dropbear-static"
    sudo -n chmod 0755 "${MNT}/usr/sbin/dropbear-static"
    sudo -n tee "${MNT}/etc/systemd/system/dropbear-emergency.service" > /dev/null <<'EOF'
[Unit]
Description=Emergency Dropbear SSH Server
After=c2s-gadget.service network.target
Before=ssh.service

[Service]
Type=forking
ExecStart=/usr/sbin/dropbear-static -R -E -b /etc/issue -p 2222
Restart=always

[Install]
WantedBy=multi-user.target sysinit.target
EOF
fi

# Enable services in chroot
sudo -n chroot "${MNT}" systemctl enable ssh.service ssh.socket greetd.service c2s-gadget.service systemd-timesyncd.service >> "${LOG}" 2>&1 || true
sudo -n mkdir -p "${MNT}/etc/systemd/system/graphical.target.wants" "${MNT}/etc/systemd/system/getty.target.wants" "${MNT}/etc/systemd/system/multi-user.target.wants" "${MNT}/etc/systemd/system/sysinit.target.wants"
sudo -n ln -sf /usr/lib/systemd/system/systemd-timesyncd.service "${MNT}/etc/systemd/system/sysinit.target.wants/systemd-timesyncd.service"
sudo -n ln -sf /usr/lib/systemd/system/greetd.service "${MNT}/etc/systemd/system/display-manager.service"
sudo -n ln -sf /usr/lib/systemd/system/greetd.service "${MNT}/etc/systemd/system/graphical.target.wants/display-manager.service"
sudo -n ln -sf /usr/lib/systemd/system/greetd.service "${MNT}/etc/systemd/system/graphical.target.wants/greetd.service"
sudo -n ln -sf /usr/lib/systemd/system/serial-getty@.service "${MNT}/etc/systemd/system/getty.target.wants/serial-getty@ttyGS0.service"
if [ -f "${MNT}/etc/systemd/system/dropbear-emergency.service" ]; then
    sudo -n ln -sf /etc/systemd/system/dropbear-emergency.service "${MNT}/etc/systemd/system/multi-user.target.wants/dropbear-emergency.service"
    sudo -n ln -sf /etc/systemd/system/dropbear-emergency.service "${MNT}/etc/systemd/system/sysinit.target.wants/dropbear-emergency.service"
fi

step "Syncing and unmounting image"
sync
sudo -n umount -R "${MNT}"

step "Checking filesystem"
e2fsck -f -y "${IMAGE}" >> "${LOG}" 2>&1 || true

step "Verifying image metadata"
ACTUAL_LABEL=$(e2label "${IMAGE}")
ACTUAL_SIZE=$(stat -c %s "${IMAGE}")
ACTUAL_SHA256=$(sha256sum "${IMAGE}" | awk '{print $1}')

echo "Image built successfully:"
echo "  Path:   ${IMAGE}"
echo "  Label:  ${ACTUAL_LABEL}"
echo "  Size:   ${ACTUAL_SIZE} bytes"
echo "  SHA256: ${ACTUAL_SHA256}"

echo "${ACTUAL_SHA256}  ${IMAGE_NAME}" > "${IMAGE}.sha256"
step "Done"
