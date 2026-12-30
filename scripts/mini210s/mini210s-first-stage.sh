#!/usr/bin/env bash
# FriendlyARM Mini210s - Automated Debian 13 (trixie armhf) Stage-1 Rootfs & UBIFS Builder
#
# Runs on a Linux build host (Debian / Ubuntu / WSL2) as root (via sudo):
#   1. Runs debootstrap --arch=armhf --foreign (no QEMU required)
#   2. Builds and installs Linux kernel modules from the linux-mini210s tree
#   3. Downloads and extracts firmware-libertas (Marvell SDIO Wi-Fi)
#   4. Configures hostname, /etc/hosts, /etc/fstab, APT sources, and DHCP on eth0
#   5. Installs mini210s-firstboot.sh & mini210s-install-dev.sh and arms the
#      one-shot first-boot hook at /usr/sbin/init (runs automatically on first
#      boot ONLY, then restores systemd — no manual init= bootarg required)
#   6. Generates the ready-to-flash UBIFS image for the Mini210s 4 GiB MLC NAND
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KERNEL_DIR="${KERNEL_DIR:-$(cd "${SCRIPT_DIR}/../.." && pwd)}"
WORK_DIR="${WORK_DIR:-${PWD}/mini210s-debian13}"
CROSS_COMPILE="${CROSS_COMPILE:-arm-linux-gnueabihf-}"
DEBIAN_SUITE="${DEBIAN_SUITE:-trixie}"
DEBIAN_MIRROR="${DEBIAN_MIRROR:-https://deb.debian.org/debian}"
HOSTNAME_VAL="${HOSTNAME_VAL:-mini210s}"
JOBS="${JOBS:-$(nproc)}"
OUTPUT_IMG="${OUTPUT_IMG:-}"
MINI210S_TEST_BIN="${MINI210S_TEST_BIN:-}"
SKIP_DEBOOTSTRAP="${SKIP_DEBOOTSTRAP:-0}"
SKIP_MODULES="${SKIP_MODULES:-0}"
NO_UBIFS="${NO_UBIFS:-0}"

# Mini210s Samsung 4 GiB MLC NAND BCH40 UBIFS geometry
UBIFS_MIN_IO=8192
UBIFS_LEB_SIZE=1032192
UBIFS_MAX_LEB_CNT=3990
UBIFS_COMPRESS=lzo

usage() {
    cat <<EOF
Usage: sudo $0 [options]

Automated Debian 13 (${DEBIAN_SUITE} armhf) stage-1 rootfs and UBIFS image builder
for the FriendlyARM Mini210s.

Options:
  --work-dir DIR         Working directory (default: ./mini210s-debian13)
  --kernel-dir DIR       Path to linux-mini210s tree (default: ${KERNEL_DIR})
  --cross-compile PFX    Cross-compiler prefix (default: ${CROSS_COMPILE})
  --suite SUITE          Debian suite (default: ${DEBIAN_SUITE})
  --mirror URL           Debian mirror URL (default: ${DEBIAN_MIRROR})
  --output FILE          Output UBIFS image path (default: <work-dir>/debian13-mini210s-<suite>.ubifs)
  --mini210s-test FILE   Optional path to armhf mini210s-test binary to embed in /usr/local/bin/
  --skip-debootstrap     Reuse existing <work-dir>/rootfs instead of running debootstrap
  --skip-modules         Skip building and installing kernel modules
  --no-ubifs             Prepare rootfs directory only, do not run mkfs.ubifs
  -h, --help             Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --work-dir)       WORK_DIR="$2"; shift 2 ;;
        --kernel-dir)     KERNEL_DIR="$2"; shift 2 ;;
        --cross-compile)  CROSS_COMPILE="$2"; shift 2 ;;
        --suite)          DEBIAN_SUITE="$2"; shift 2 ;;
        --mirror)         DEBIAN_MIRROR="$2"; shift 2 ;;
        --output)         OUTPUT_IMG="$2"; shift 2 ;;
        --mini210s-test)  MINI210S_TEST_BIN="$2"; shift 2 ;;
        --skip-debootstrap) SKIP_DEBOOTSTRAP=1; shift ;;
        --skip-modules)   SKIP_MODULES=1; shift ;;
        --no-ubifs)       NO_UBIFS=1; shift ;;
        -h|--help)        usage; exit 0 ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [ "${EUID}" -ne 0 ]; then
    echo "Error: this script must be run as root (use sudo)." >&2
    exit 1
fi

ROOTFS="${WORK_DIR}/rootfs"
if [ -z "${OUTPUT_IMG}" ]; then
    OUTPUT_IMG="${WORK_DIR}/debian13-mini210s-${DEBIAN_SUITE}.ubifs"
fi

require_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "Error: required command '$1' not found in PATH." >&2
        echo "Install prerequisites on Debian/Ubuntu with:" >&2
        echo "  sudo apt update && sudo apt install debootstrap mtd-utils gcc-arm-linux-gnueabihf make curl" >&2
        exit 1
    fi
}

echo "=================================================================="
echo " FriendlyARM Mini210s - Debian ${DEBIAN_SUITE} (armhf) Stage-1 Builder"
echo "=================================================================="
echo "  KERNEL_DIR    : ${KERNEL_DIR}"
echo "  WORK_DIR      : ${WORK_DIR}"
echo "  CROSS_COMPILE : ${CROSS_COMPILE}"
echo "  DEBIAN_MIRROR : ${DEBIAN_MIRROR}"
echo "  OUTPUT_IMG    : ${OUTPUT_IMG}"
echo "=================================================================="

require_cmd curl
require_cmd gzip
require_cmd awk
require_cmd dpkg-deb
[ "${SKIP_DEBOOTSTRAP}" = "1" ] || require_cmd debootstrap
if [ "${SKIP_MODULES}" != "1" ]; then
    require_cmd make
    require_cmd "${CROSS_COMPILE}gcc"
fi
[ "${NO_UBIFS}" = "1" ] || require_cmd mkfs.ubifs

for helper in mini210s-firstboot.sh mini210s-install-dev.sh; do
    if [ ! -f "${SCRIPT_DIR}/${helper}" ]; then
        echo "Error: helper script '${SCRIPT_DIR}/${helper}' not found." >&2
        exit 1
    fi
done

mkdir -p "${WORK_DIR}"

# ------------------------------------------------------------------------------
# 1. debootstrap --foreign (armhf)
# ------------------------------------------------------------------------------
if [ "${SKIP_DEBOOTSTRAP}" != "1" ]; then
    if [ -d "${ROOTFS}" ]; then
        echo "[1/6] Removing previous rootfs directory ${ROOTFS}..."
        rm -rf "${ROOTFS}"
    fi
    echo "[1/6] Running debootstrap --arch=armhf --foreign (${DEBIAN_SUITE})..."
    debootstrap \
        --arch=armhf \
        --foreign \
        --components=main,non-free-firmware \
        --include=systemd,systemd-sysv,systemd-resolved,systemd-timesyncd,dbus,apt,sudo,openssh-server,locales,tzdata,iproute2,dhcpcd-base,wpasupplicant,wireless-regdb,firmware-samsung,nano,vim-tiny,mtd-utils,ca-certificates,wget,curl,kmod,procps \
        "${DEBIAN_SUITE}" \
        "${ROOTFS}" \
        "${DEBIAN_MIRROR}"
else
    echo "[1/6] Skipping debootstrap (--skip-debootstrap), reusing ${ROOTFS}."
    if [ ! -d "${ROOTFS}/etc" ]; then
        echo "Error: ${ROOTFS} does not look like a valid rootfs." >&2
        exit 1
    fi
fi

# ------------------------------------------------------------------------------
# 2. Build and install Linux kernel modules
# ------------------------------------------------------------------------------
if [ "${SKIP_MODULES}" != "1" ]; then
    echo "[2/6] Building and installing Linux kernel modules from ${KERNEL_DIR}..."
    if [ ! -f "${KERNEL_DIR}/Makefile" ]; then
        echo "Error: ${KERNEL_DIR} does not appear to be a Linux kernel tree." >&2
        exit 1
    fi
    if [ ! -f "${KERNEL_DIR}/.config" ]; then
        echo "      No .config found, configuring mini210s_defconfig..."
        make -C "${KERNEL_DIR}" ARCH=arm CROSS_COMPILE="${CROSS_COMPILE}" mini210s_defconfig
    fi
    make -C "${KERNEL_DIR}" ARCH=arm CROSS_COMPILE="${CROSS_COMPILE}" -j"${JOBS}" modules
    make -C "${KERNEL_DIR}" ARCH=arm CROSS_COMPILE="${CROSS_COMPILE}" \
        INSTALL_MOD_PATH="${ROOTFS}/usr" \
        INSTALL_MOD_STRIP=1 \
        modules_install

    # Remove host build/source symlinks so mkfs.ubifs never packs host build trees
    rm -f "${ROOTFS}"/usr/lib/modules/*/build "${ROOTFS}"/usr/lib/modules/*/source
else
    echo "[2/6] Skipping kernel modules (--skip-modules)."
fi

# ------------------------------------------------------------------------------
# 3. Download and extract firmware-libertas (Marvell WM-G-MR-9 SDIO Wi-Fi)
# ------------------------------------------------------------------------------
echo "[3/6] Downloading and installing firmware-libertas from non-free-firmware..."
LIBERTAS_RELPATH="$(
    curl -fsSL "${DEBIAN_MIRROR}/dists/${DEBIAN_SUITE}/non-free-firmware/binary-all/Packages.gz" \
        | gzip -dc \
        | awk '/^Package: firmware-libertas$/{f=1} f && /^Filename:/{print $2; exit}'
)"
if [ -z "${LIBERTAS_RELPATH}" ]; then
    echo "Error: could not locate firmware-libertas in ${DEBIAN_MIRROR} (${DEBIAN_SUITE})." >&2
    exit 1
fi
LIBERTAS_DEB="${WORK_DIR}/firmware-libertas.deb"
curl -fSL -o "${LIBERTAS_DEB}" "${DEBIAN_MIRROR}/${LIBERTAS_RELPATH}"
dpkg-deb -x "${LIBERTAS_DEB}" "${ROOTFS}"

# ------------------------------------------------------------------------------
# 4. Configure hostname, /etc/hosts, /etc/fstab, APT sources, DHCP on eth0
# ------------------------------------------------------------------------------
echo "[4/6] Configuring hostname, fstab, APT repositories, and eth0 DHCP..."

echo "${HOSTNAME_VAL}" > "${ROOTFS}/etc/hostname"

cat > "${ROOTFS}/etc/hosts" <<EOF
127.0.0.1	localhost
127.0.1.1	${HOSTNAME_VAL}
EOF

cat > "${ROOTFS}/etc/fstab" <<'EOF'
ubi0:rootfs	/	ubifs	defaults,noatime	0	0
tmpfs		/tmp	tmpfs	defaults,nosuid,nodev	0	0
EOF

cat > "${ROOTFS}/etc/apt/sources.list" <<EOF
deb http://deb.debian.org/debian ${DEBIAN_SUITE} main contrib non-free non-free-firmware
deb http://deb.debian.org/debian ${DEBIAN_SUITE}-updates main contrib non-free non-free-firmware
deb http://deb.debian.org/debian-security ${DEBIAN_SUITE}-security main contrib non-free non-free-firmware
EOF

mkdir -p "${ROOTFS}/etc/systemd/network"
cat > "${ROOTFS}/etc/systemd/network/10-eth0.network" <<'EOF'
[Match]
Name=eth0

[Network]
DHCP=yes
EOF

# ------------------------------------------------------------------------------
# 5. Install first-boot & dev helper scripts + arm one-shot first-boot hook
# ------------------------------------------------------------------------------
echo "[5/6] Installing mini210s-firstboot.sh, mini210s-install-dev.sh, and first-boot hook..."

mkdir -p "${ROOTFS}/usr/local/sbin" "${ROOTFS}/usr/sbin"
install -m 0755 "${SCRIPT_DIR}/mini210s-firstboot.sh" "${ROOTFS}/usr/local/sbin/mini210s-firstboot.sh"
install -m 0755 "${SCRIPT_DIR}/mini210s-install-dev.sh" "${ROOTFS}/usr/local/sbin/mini210s-install-dev.sh"

if [ -n "${MINI210S_TEST_BIN}" ]; then
    if [ ! -f "${MINI210S_TEST_BIN}" ]; then
        echo "Error: --mini210s-test file '${MINI210S_TEST_BIN}' not found." >&2
        exit 1
    fi
    mkdir -p "${ROOTFS}/usr/local/bin"
    install -m 0755 "${MINI210S_TEST_BIN}" "${ROOTFS}/usr/local/bin/mini210s-test"
    echo "      Embedded mini210s-test into /usr/local/bin/mini210s-test."
fi

# Arm one-shot automatic execution of mini210s-firstboot.sh on first boot ONLY.
# In debootstrap --foreign, /usr/sbin/init does not exist yet (systemd-sysv is
# unpacked during --second-stage). If a pre-existing /usr/sbin/init exists and
# is not our hook, preserve it as /usr/sbin/init.real so firstboot restores it.
if [ -e "${ROOTFS}/usr/sbin/init" ] || [ -L "${ROOTFS}/usr/sbin/init" ]; then
    if [ "$(readlink "${ROOTFS}/usr/sbin/init" 2>/dev/null || true)" != "/usr/local/sbin/mini210s-firstboot.sh" ]; then
        mv -f "${ROOTFS}/usr/sbin/init" "${ROOTFS}/usr/sbin/init.real"
    fi
fi
ln -sf /usr/local/sbin/mini210s-firstboot.sh "${ROOTFS}/usr/sbin/init"

# ------------------------------------------------------------------------------
# 6. Build UBIFS image
# ------------------------------------------------------------------------------
if [ "${NO_UBIFS}" != "1" ]; then
    echo "[6/6] Generating UBIFS image ${OUTPUT_IMG}..."
    mkdir -p "$(dirname "${OUTPUT_IMG}")"
    mkfs.ubifs \
        -r "${ROOTFS}" \
        -m "${UBIFS_MIN_IO}" \
        -e "${UBIFS_LEB_SIZE}" \
        -c "${UBIFS_MAX_LEB_CNT}" \
        -x "${UBIFS_COMPRESS}" \
        -o "${OUTPUT_IMG}"

    echo ""
    echo "=================================================================="
    echo " Build complete!"
    echo "=================================================================="
    ls -lh "${OUTPUT_IMG}"
    sha256sum "${OUTPUT_IMG}"
    echo ""
    echo "Next steps:"
    echo "  1. Copy $(basename "${OUTPUT_IMG}") to a FAT32 SD card."
    echo "  2. In Barebox:"
    echo "       mkdir /sd && mount /dev/disk0.0 /sd"
    echo "       ubiattach /dev/nand0.rootfs"
    echo "       ubirmvol /dev/nand0.rootfs.ubi rootfs   # if an old volume exists"
    echo "       ubimkvol /dev/nand0.rootfs.ubi rootfs 0"
    echo "       ubiupdatevol /dev/nand0.rootfs.ubi.rootfs /sd/$(basename "${OUTPUT_IMG}")"
    echo "       reset"
    echo "  3. On first boot, mini210s-firstboot.sh runs automatically (~3-5 min),"
    echo "     restores systemd as /sbin/init, and boots straight to 'mini210s login:'."
    echo "=================================================================="
else
    echo "[6/6] Skipping mkfs.ubifs (--no-ubifs). Rootfs ready at: ${ROOTFS}"
fi
