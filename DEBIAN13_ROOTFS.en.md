# Building and Deploying a Debian 13 (`trixie` `armhf`) Rootfs on FriendlyARM Mini210s

*Version française : [DEBIAN13_ROOTFS.md](./DEBIAN13_ROOTFS.md)*

This step-by-step guide explains how to build, package as **UBIFS**, flash, and finalize a full **Debian GNU/Linux 13 (`trixie` `armhf`)** system on the **~3.9 GiB** BCH40 MLC NAND of the FriendlyARM Mini210s (using [Barebox 2023.03.0](https://github.com/MarchaisF/barebox-mini210s) and [Linux 7.3.11](https://github.com/MarchaisF/linux-mini210s)).

---

## 1. Host Prerequisites (Debian / Ubuntu / WSL2)

```bash
sudo apt update
sudo apt install debootstrap mtd-utils gcc-arm-linux-gnueabihf make curl
```

Create a working directory:
```bash
mkdir -p ~/mini210s-debian13
cd ~/mini210s-debian13
```

---

## 2. Automated Build (Recommended)

This repository provides three scripts under [`scripts/mini210s/`](./scripts/mini210s/) to build the complete UBIFS image in a single command and run second-stage setup automatically on **first boot only** (with no manual `init=` kernel argument):

- [`scripts/mini210s/mini210s-first-stage.sh`](./scripts/mini210s/mini210s-first-stage.sh): runs `debootstrap --foreign`, builds and installs kernel modules, extracts `firmware-libertas`, configures `hostname`, `fstab`, APT sources, and `eth0` DHCP, installs the target helper scripts, arms the one-shot `/usr/sbin/init` → `mini210s-firstboot.sh` hook, and generates `debian13-mini210s-trixie.ubifs`.
- [`scripts/mini210s/mini210s-firstboot.sh`](./scripts/mini210s/mini210s-firstboot.sh): runs automatically as PID 1 on **first boot only**, disarms its `/usr/sbin/init` hook, executes `debootstrap --second-stage`, configures locales (`fr_FR.UTF-8`), users, and services, then hands over to `systemd`.
- [`scripts/mini210s/mini210s-install-dev.sh`](./scripts/mini210s/mini210s-install-dev.sh): installs the C/C++ development toolchain (`gcc`, `g++`, `make`, `git`, `mtd-utils`, Wi-Fi tools, `SDL2`) on the Mini210s.

From the root of the `linux-mini210s` repository:
```bash
sudo ./scripts/mini210s/mini210s-first-stage.sh --work-dir ~/mini210s-debian13
```
*(Optional: `--mini210s-test /path/to/mini210s-test` to embed the hardware test tool, `--help` for all options.)*

Once `~/mini210s-debian13/debian13-mini210s-trixie.ubifs` is built, jump straight to [Step 5 (Flashing in Barebox)](#6-step-5--flash-the-image-and-configure-autoboot-in-barebox) — no manual `init=/usr/local/sbin/mini210s-firstboot.sh` boot argument is needed.

---

## 3. Manual Step-by-Step Reference

### 3.1. Step 1 — Bootstrap Debian 13 `armhf` (`debootstrap --foreign`)

Using `--foreign` downloads and unpacks all `armhf` packages on an x86_64 host **without requiring QEMU**; final package configuration (`--second-stage`) runs natively on the Mini210s Cortex-A8 on first boot.

```bash
sudo debootstrap \
  --arch=armhf \
  --foreign \
  --components=main,non-free-firmware \
  --include=systemd,systemd-sysv,systemd-resolved,systemd-timesyncd,dbus,apt,sudo,openssh-server,locales,tzdata,iproute2,dhcpcd-base,wpasupplicant,wireless-regdb,firmware-samsung,nano,vim-tiny,mtd-utils,ca-certificates,wget,curl,kmod,procps \
  trixie \
  ./rootfs \
  https://deb.debian.org/debian
```

---

## 3. Step 2 — Install Linux 7.3.11 Kernel Modules & Marvell Wi-Fi Firmware

### 3.1. Build and install kernel modules (from your `linux-mini210s` tree)

```bash
cd /path/to/linux-mini210s
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) modules
sudo make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- \
  INSTALL_MOD_PATH=~/mini210s-debian13/rootfs/usr \
  INSTALL_MOD_STRIP=1 \
  modules_install

# IMPORTANT: remove host build/ and source/ symlinks so mkfs.ubifs does not
# pack gigabytes of kernel build artifacts into the rootfs image!
sudo rm -f ~/mini210s-debian13/rootfs/usr/lib/modules/7.3.11/build \
           ~/mini210s-debian13/rootfs/usr/lib/modules/7.3.11/source
```

### 3.2. Add `firmware-libertas` (Marvell `WM-G-MR-9` SDIO Wi-Fi)

```bash
cd ~/mini210s-debian13
curl -fSL -o firmware-libertas.deb \
  "$(curl -fsSL https://deb.debian.org/debian/dists/trixie/non-free-firmware/binary-all/Packages.gz \
     | gzip -dc | awk '/^Package: firmware-libertas$/{f=1} f && /^Filename:/{print "https://deb.debian.org/debian/"$2; exit}')"
sudo dpkg-deb -x firmware-libertas.deb ./rootfs
```

---

## 4. Step 3 — Configure the System and First-Boot Script

### 4.1. Hostname, `fstab`, APT sources, and DHCP on `eth0`

```bash
cd ~/mini210s-debian13

echo "mini210s" | sudo tee ./rootfs/etc/hostname

sudo tee ./rootfs/etc/hosts <<'EOF'
127.0.0.1	localhost
127.0.1.1	mini210s
EOF

sudo tee ./rootfs/etc/fstab <<'EOF'
ubi0:rootfs	/	ubifs	defaults,noatime	0	0
tmpfs		/tmp	tmpfs	defaults,nosuid,nodev	0	0
EOF

sudo tee ./rootfs/etc/apt/sources.list <<'EOF'
deb http://deb.debian.org/debian trixie main contrib non-free non-free-firmware
deb http://deb.debian.org/debian trixie-updates main contrib non-free non-free-firmware
deb http://deb.debian.org/debian-security trixie-security main contrib non-free non-free-firmware
EOF

sudo mkdir -p ./rootfs/etc/systemd/network
sudo tee ./rootfs/etc/systemd/network/10-eth0.network <<'EOF'
[Match]
Name=eth0

[Network]
DHCP=yes
EOF
```

### 4.2. First-boot script (`/usr/local/sbin/mini210s-firstboot.sh`)

Runs `debootstrap --second-stage` natively on the Mini210s, generates locales (`fr_FR.UTF-8` & `en_US.UTF-8`), sets timezone, creates sudo user `mini210s`, enables SSH / `ttySAC0` / `systemd-networkd`, and execs `systemd`:

```bash
sudo mkdir -p ./rootfs/usr/local/sbin
sudo tee ./rootfs/usr/local/sbin/mini210s-firstboot.sh <<'EOF'
#!/bin/sh
set -e
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
mount -o remount,rw / 2>/dev/null || true

if [ -x /debootstrap/debootstrap ]; then
    /debootstrap/debootstrap --second-stage
fi

sed -i 's/^# *fr_FR.UTF-8/fr_FR.UTF-8/' /etc/locale.gen
sed -i 's/^# *en_US.UTF-8/en_US.UTF-8/' /etc/locale.gen
locale-gen
update-locale LANG=fr_FR.UTF-8
ln -sf /usr/share/zoneinfo/Europe/Paris /etc/localtime

echo "root:mini210s" | chpasswd
if ! id mini210s >/dev/null 2>&1; then
    useradd -m -s /bin/bash -G sudo,video,audio,input,dialout,netdev mini210s
fi
echo "mini210s:mini210s" | chpasswd

systemctl enable systemd-networkd.service 2>/dev/null || true
systemctl enable systemd-resolved.service 2>/dev/null || true
systemctl enable ssh.service 2>/dev/null || true
systemctl enable serial-getty@ttySAC0.service 2>/dev/null || true
depmod -a 7.3.11 2>/dev/null || true
sync
exec /sbin/init
EOF
sudo chmod 0755 ./rootfs/usr/local/sbin/mini210s-firstboot.sh
```

### 4.3. Helper script to install development tools & SDL2

```bash
sudo tee ./rootfs/usr/local/sbin/mini210s-install-dev.sh <<'EOF'
#!/bin/sh
set -e
apt-get update
apt-get install -y \
    build-essential gcc g++ make git vim nano htop \
    mtd-utils i2c-tools alsa-utils evtest fbset \
    wpasupplicant iw wireless-tools \
    libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev
EOF
sudo chmod 0755 ./rootfs/usr/local/sbin/mini210s-install-dev.sh
```

---

## 5. Step 4 — Build the UBIFS Image (`debian13-mini210s-trixie.ubifs`)

`mkfs.ubifs` parameters must match the Mini210s BCH40 MLC NAND geometry:
- `-m 8192`: page size (8 KiB)
- `-e 1032192`: LEB size (1 MiB PEB − 2 UBI header pages = 1 008 KiB)
- `-c 3990`: maximum LEB count (~3.9 GiB on the 4 080 MiB `rootfs` partition)
- `-x lzo`: fast LZO compression

```bash
sudo mkfs.ubifs \
  -r ./rootfs \
  -m 8192 \
  -e 1032192 \
  -c 3990 \
  -x lzo \
  -o debian13-mini210s-trixie.ubifs
```

The resulting image is ~160–170 MiB. Copy `debian13-mini210s-trixie.ubifs` to the root of a FAT32 SD card.

---

## 6. Step 5 — Flash the Image and Save Autoboot in Barebox

Insert the SD card and open the `barebox:/` serial console (115200 8N1):

```sh
# 1. Mount the SD card (auto-detected, FAT LFN enabled)
mkdir /sd
mount /dev/disk0.0 /sd

# 2. Attach UBI and create a full-size (~3.9 GiB) 'rootfs' volume
ubiattach /dev/nand0.rootfs
ubirmvol /dev/nand0.rootfs.ubi rootfs       # if an older volume exists
ubimkvol /dev/nand0.rootfs.ubi rootfs 0

# 3. Flash the UBIFS image (~10-15 min with software BCH40)
ubiupdatevol /dev/nand0.rootfs.ubi.rootfs /sd/debian13-mini210s-trixie.ubifs

# 4. Configure and persist automatic NAND boot in /dev/env0
echo -o /env/bin/boot "#!/bin/sh"
echo -a /env/bin/boot "nand -a /dev/nand0.dtb"
echo -a /env/bin/boot "global.bootm.boot_atag=0"
echo -a /env/bin/boot 'bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw"'
echo -a /env/bin/boot "bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb"
saveenv
```

---

## 7. Step 6 — One-Time First Boot (`--second-stage`) and Finishing Up

1. Run `reset` in Barebox and press any key **once** to stop autoboot.
2. Boot with `init=/usr/local/sbin/mini210s-firstboot.sh`:
   ```sh
   nand -a /dev/nand0.dtb
   global.bootm.boot_atag=0
   bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw init=/usr/local/sbin/mini210s-firstboot.sh"
   bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb
   ```
3. After a few minutes (`debootstrap --second-stage` + `locale-gen`), `systemd` starts and shows **`mini210s login:`**.
4. Log in with **`mini210s` / `mini210s`** (or `root` / `mini210s`), change passwords (`passwd`), then with Ethernet connected run:
   ```bash
   sudo /usr/local/sbin/mini210s-install-dev.sh
   ```

Every subsequent power-on boots straight into Debian 13 automatically!

---

## 8. Bonus: Updating Kernel or DTB Directly from Debian (No SD Card)

```bash
# From your PC:
scp zImage-mini210s-7.3.11 s5pv210-mini210s-7.3.11.dtb mini210s@<IP>:/tmp/

# On the Mini210s:
sudo flash_erase /dev/mtd3 0 0 && sudo nandwrite -p /dev/mtd3 /tmp/s5pv210-mini210s-7.3.11.dtb
sudo flash_erase /dev/mtd2 0 0 && sudo nandwrite -p /dev/mtd2 /tmp/zImage-mini210s-7.3.11
sudo reboot
```
*(Never write `/dev/mtd0` with `nandwrite`: PEB 0 uses the Samsung iROM format and must always be updated via `barebox_update -t s5pv210-nand` inside Barebox.)*

---

## 9. HDMI Output & Dual-Display Setup (S700 LCD + HDMI)

On Linux 7.3.11 (`exynos-drm`), the Mini210s exposes two independent display pipelines: the **S700 LCD** (`DPI-1`, `800×480`) and **HDMI** (`HDMI-A-1`, up to `1920×1080@60 Hz`).

### Default Framebuffer (`/dev/fb0`) Behavior
When both the S700 LCD and an HDMI monitor are connected, DRM framebuffer emulation (`drm_fbdev_dma`) creates a single **cloned** `/dev/fb0` sized to the **lowest common resolution (`800×480`)**:
- The S700 LCD displays `/dev/fb0` (bootlog, `fbcon` console, `fbdev` dashboards) full screen at `800×480`.
- The HDMI monitor receives a native `1920×1080@60 Hz` signal with `/dev/fb0` rendered in the **top-left `800×480` quadrant** and black outside. This is expected behavior.

### Forcing Full-Screen HDMI or Custom Resolutions via `bootargs`
Connectors and resolutions can be controlled directly in Barebox `bootargs` (`/env/bin/boot`) using the kernel `video=` parameter:

| `video=` parameter in `bootargs` | Effect |
| --- | --- |
| `video=DPI-1:d` | Disables the S700 LCD so `/dev/fb0` (bootlog & console) switches to **full-screen `1920×1080`** on HDMI (or the monitor's preferred EDID mode) |
| `video=DPI-1:d video=HDMI-A-1:1280x720@60` | HDMI-only full-screen **720p60** |
| `video=DPI-1:d video=HDMI-A-1:1920x1080@50` | HDMI-only full-screen **1080p50** |
| `video=DPI-1:d video=HDMI-A-1:720x576@50` | HDMI-only **576p50** (PAL) |
| `video=DPI-1:d video=HDMI-A-1:720x480@60` | HDMI-only **480p60** (NTSC) |
| `video=HDMI-A-1:d` | Disables HDMI output (S700 LCD only) |

### Independent Dual-Display Mode (DRM/KMS)
Beyond `/dev/fb0`, any **DRM/KMS** application (`modetest`, `SDL2` with `SDL_VIDEODRIVER=kmsdrm`, `Weston`, `Xorg`, or a custom DRM app) drives the **LCD CRTC (`800×480`)** and the **HDMI CRTC (`1920×1080`)** independently. You can display **two completely different outputs simultaneously** — for example, a touch dashboard on the S700 LCD alongside a Full HD `1920×1080` display on HDMI.

Quick full-screen `1920×1080@60 Hz` test on HDMI:
```bash
# List available connectors and CRTCs
modetest -M exynos -c

# Display full-screen 1080p60 color bars on HDMI-A-1 (adjust IDs if needed)
sudo modetest -M exynos -s 77@75:1920x1080
```

---

## 10. Hardware Multimedia Accelerators (`s5p-mfc`, `s5p-g2d`, `s5p-jpeg`, `exynos-rotator`)

All four S5PV210 hardware DMA accelerators are enabled and auto-loaded by `udev` at boot:
- **`exynos-rotator`** (built-in): hardware 90°/180°/270° rotation and flip via DRM.
- **`s5p-g2d`** (`=m`, `/dev/video4`): V4L2 M2M 2D graphics accelerator (blitting, fills, alpha-blending, scaling).
- **`s5p-jpeg`** (`=m`, `/dev/video5` encoder, `/dev/video6` decoder): hardware JPEG codec.
- **`s5p-mfc`** (`=m`, MFC v5 H.264/MPEG-4/VC-1 up to 1080p30): requires `/lib/firmware/s5p-mfc.fw` from the Debian `firmware-samsung` package (`sudo apt install firmware-samsung`, `non-free-firmware` component) plus two dedicated `reserved-memory` regions in `s5pv210-mini210s.dts`.

### MFC Reserved Memory (`reserved-memory`) — Sizing & Diagnostics
To keep plenty of RAM free on the 512 MiB Mini210s, `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` conservatively reserves **24 MiB** (`no-map`):
- `mfc_left` (Port A): **`16 MiB`** (`0x1000000`)
- `mfc_right` (Port B): **`8 MiB`** (`0x800000`)

This is enough for single-stream 720p/1080p decoding. For heavy 1080p H.264 streams (high DPB / many reference frames) or concurrent encode+decode, **how to detect if more memory is needed**:
- Check `dmesg | grep s5p-mfc`: messages such as `dma_alloc_coherent ... failed`, `Not enough memory`, or `-ENOMEM` when starting playback indicate that `mfc_left` needs to be enlarged.
- To increase it: raise `size = <0x1000000>;` in `region-mfc-left` inside `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` (up to `0x2400000` = **36 MiB**, matching upstream `exynos-mfc-reserved-memory.dtsi`), rebuild `samsung/s5pv210-mini210s.dtb`, and flash it to `/dev/mtd3`.
- **To reclaim the 24 MiB of RAM** (if you do not use hardware MFC video decoding/encoding): disabling the driver in `menuconfig` is **not** enough, because the `no-map` reservation happens early at boot from the Device Tree. Add `status = "disabled";` to `region-mfc-left`, `region-mfc-right`, and `&mfc` in `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` (or remove/comment those blocks), then rebuild and reflash only the DTB to `/dev/mtd3` (no kernel rebuild required).


