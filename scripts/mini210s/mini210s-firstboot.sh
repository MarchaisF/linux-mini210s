#!/bin/sh
# FriendlyARM Mini210s - Debian 13 (trixie armhf) One-Shot First-Boot Setup
#
# Installed at /usr/local/sbin/mini210s-firstboot.sh and temporarily hooked at
# /usr/sbin/init by mini210s-first-stage.sh so it runs automatically as PID 1
# on the very first boot ONLY, then restores systemd as /sbin/init and never
# runs again.
set -e

export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
STAMP=/var/lib/mini210s-firstboot.done
SELF=/usr/local/sbin/mini210s-firstboot.sh

mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
mount -o remount,rw / 2>/dev/null || true

# Disarm the one-shot /usr/sbin/init hook immediately so subsequent boots
# always start systemd directly (and dpkg can install systemd-sysv cleanly).
if [ -L /usr/sbin/init ] && [ "$(readlink /usr/sbin/init)" = "$SELF" ]; then
    if [ -e /usr/sbin/init.real ] || [ -L /usr/sbin/init.real ]; then
        mv -f /usr/sbin/init.real /usr/sbin/init
    else
        rm -f /usr/sbin/init
    fi
fi

# Safety guard: never re-run once completed.
if [ -f "$STAMP" ]; then
    if [ "$$" -eq 1 ]; then
        if [ -x /sbin/init ]; then
            exec /sbin/init
        fi
        exec /lib/systemd/systemd
    fi
    echo "mini210s-firstboot.sh already completed ($STAMP exists)."
    exit 0
fi

echo "========================================================"
echo " FriendlyARM Mini210s - Debian 13 (trixie armhf) Setup  "
echo "========================================================"

if [ -x /debootstrap/debootstrap ]; then
    echo "[1/5] Running debootstrap --second-stage (~3-5 min)..."
    /debootstrap/debootstrap --second-stage
else
    echo "[1/5] /debootstrap/debootstrap not present, skipping second-stage."
fi

echo "[2/5] Configuring locales (fr_FR.UTF-8, en_US.UTF-8) & timezone (Europe/Paris)..."
if [ -f /etc/locale.gen ]; then
    sed -i 's/^# *fr_FR.UTF-8/fr_FR.UTF-8/' /etc/locale.gen
    sed -i 's/^# *en_US.UTF-8/en_US.UTF-8/' /etc/locale.gen
    locale-gen
    update-locale LANG=fr_FR.UTF-8
fi
if [ -f /usr/share/zoneinfo/Europe/Paris ]; then
    ln -sf /usr/share/zoneinfo/Europe/Paris /etc/localtime
fi

echo "[3/5] Creating user 'mini210s' (sudo) and setting default passwords..."
echo "root:mini210s" | chpasswd
if ! id mini210s >/dev/null 2>&1; then
    useradd -m -s /bin/bash -G sudo,video,audio,input,dialout,netdev mini210s
fi
echo "mini210s:mini210s" | chpasswd

echo "[4/5] Enabling serial console (ttySAC0), systemd-networkd, and SSH..."
systemctl enable systemd-networkd.service 2>/dev/null || true
systemctl enable systemd-resolved.service 2>/dev/null || true
systemctl enable systemd-timesyncd.service 2>/dev/null || true
ln -sf /run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
systemctl enable ssh.service 2>/dev/null || true
systemctl enable serial-getty@ttySAC0.service 2>/dev/null || true
depmod -a "$(uname -r)" 2>/dev/null || depmod -a 2>/dev/null || true

mkdir -p /var/lib
date > "$STAMP"
sync

echo "[5/5] First-boot setup complete! Handing over to systemd..."
echo "  Login: mini210s / mini210s (sudo) or root / mini210s"
echo "  Tip:   connect Ethernet and run: sudo /usr/local/sbin/mini210s-install-dev.sh"

if [ "$$" -eq 1 ]; then
    if [ -x /sbin/init ]; then
        exec /sbin/init
    fi
    exec /lib/systemd/systemd
fi
