# Linux 7.3.11 — FriendlyARM Mini210s (S5PV210) Guide

*Version française : [README.mini210s.md](./README.mini210s.md)*

This repository is based on upstream **Linux 7.3.11** (`git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git`, tag `v7.3.11`) and adds full support for the **FriendlyARM Mini210s** board (Samsung S5PV210, Cortex-A8 1 GHz, 512 MiB DDR2, 4 GiB BCH40 MLC NAND, DM9000A Ethernet, SD/MMC0, SDIO Wi-Fi, S700 LCD + 1-wire backlight, Goodix GT801 touchscreen, WM8960 audio, 4 LEDs, GPIO buttons, PWM0 buzzer, ADC potentiometer, 24c08 EEPROM).

> **Recommended bootloader**: [MarchaisF/barebox-mini210s](https://github.com/MarchaisF/barebox-mini210s) (matching BCH40/1 KiB + BCH16-tags NAND format, 512 MiB DDR2, `CONFIG_OFTREE=y`, `DISPLAY_CONTROL = 0x2`).

---

## 1. Mini210s-Specific Additions (13 files)

- `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts`: complete Mini210s Device Tree (512 MiB RAM, 24 MHz crystals, 5 NAND partitions, DM9000A, SDHCI0..2, UART0..3, 4 LEDs `GPJ2_0..3`, `gpio-keys`, PWM0 buzzer `GPD0_0`, FIMD S700 800×480, 1-wire backlight `GPH1_2`, Goodix GT80x `i2c2 @ 0x55`, WM8960 `i2c0 @ 0x1a` + `i2s0`, `24c08` EEPROM `i2c0 @ 0x50`, ADC `AIN0`, RTC).
- `arch/arm/configs/mini210s_defconfig`: ready-to-use default configuration (includes all options required by **Debian 13 `trixie` `armhf` / `systemd`**).
- `drivers/mtd/nand/raw/s5pv210_nand.c`: **BCH40 / 1 KiB + BCH16-tags** raw MLC NAND driver compatible with Barebox beta (`samsung,allow-mlc-ubi` for mounting UBIFS on the 4 080 MiB `rootfs` partition).
- `drivers/input/touchscreen/goodix_gt80x.c`: **Goodix GT80x (GT801)** capacitive touchscreen driver on `i2c2 @ 0x55` (IRQ `GPH1_6`, `input_mt`).
- `drivers/video/backlight/friendlyarm_1wire_bl.c`: 9600 bps **FriendlyARM 1-wire** GPIO backlight driver on `GPH1_2` (`0..127`).
- `drivers/clk/samsung/clk-s5pv210.c`: marks `CLK_NANDXL` and `CLK_SROMC` as `CLK_IS_CRITICAL` so `clk_disable_unused` does not gate off NAND or DM9000A.

---

## 2. Building

### Toolchain

Unlike Barebox (which requires soft-float), the Linux kernel and **Debian 13 `armhf`** userspace are built with a **hard-float (`arm-linux-gnueabihf-`)** toolchain (or Bootlin `armv7-eabihf`).

On Debian / Ubuntu / WSL:
```bash
sudo apt install gcc-arm-linux-gnueabihf make bc bison flex libssl-dev
```

### Configuration and Build

```bash
git clone --depth=1 https://github.com/MarchaisF/linux-mini210s.git
cd linux-mini210s

# Load the Mini210s default configuration
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- mini210s_defconfig

# (Optional) Customize
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- menuconfig

# Build the kernel (zImage) and Device Tree (s5pv210-mini210s.dtb)
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) zImage samsung/s5pv210-mini210s.dtb

# (Optional) Build kernel modules (Wi-Fi, multimedia accelerators, etc.)
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) modules
```

Generated artifacts:
- `arch/arm/boot/zImage` (~6.0 MiB)
- `arch/arm/boot/dts/samsung/s5pv210-mini210s.dtb` (~27 KiB)

---

## 3. Deploying and Booting via Barebox

### Flash to NAND (from an SD card mounted on `/sd`)

```sh
# 1. Device Tree -> /dev/nand0.dtb.bb
nand -a /dev/nand0.dtb
erase /dev/nand0.dtb.bb
cp /sd/s5pv210-mini210s.dtb /dev/nand0.dtb.bb

# 2. Kernel -> /dev/nand0.kernel.bb (automatically skips bad blocks)
erase /dev/nand0.kernel.bb
cp /sd/zImage /dev/nand0.kernel.bb
```

### Boot from NAND onto a UBIFS Rootfs (`ubi0:rootfs`)

```sh
nand -a /dev/nand0.dtb
global.bootm.boot_atag=0
bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw"
bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb
```

---

## 4. Building a UBIFS Rootfs Image (`rootfs.ubifs`)

Package a minimal BusyBox rootfs or a full **Debian 13 `trixie` `armhf`** rootfs (via `debootstrap`) using the exact BCH40 NAND geometry:

```bash
# -m 8192     : page size (8 KiB)
# -e 1032192  : LEB size (1 008 KiB = 1 MiB PEB - 2 UBI header pages)
# -c 3990     : max LEB count (match your UBI volume size, e.g. 512 or 3990)
mkfs.ubifs -r ./my-rootfs -m 8192 -e 1032192 -c 512 -x lzo -o rootfs.ubifs
```

Flash from Barebox:
```sh
ubiattach /dev/nand0.rootfs
ubiupdatevol /dev/nand0.rootfs.ubi.rootfs /sd/rootfs.ubifs
```

---

## 5. Hardware Interfaces under Linux

| Peripheral | Linux Path / Interface |
|---|---|
| Serial console | `/dev/ttySAC0` (115200 8N1) |
| S700 LCD (800×480) | `/dev/fb0` (`exynosdrmfb`, DRM/KMS) |
| 1-wire backlight | `/sys/class/backlight/friendlyarm-1wire/brightness` (`0..127`) |
| Goodix GT801 touchscreen | `/dev/input/event*` (`Goodix GT80x Touchscreen`) |
| Buttons (board/screen) | `/dev/input/event*` (`gpio-keys`) |
| PWM0 buzzer (`GPD0_0`) | `/dev/input/event*` (`pwm-beeper`, `EV_SND` / `SND_TONE`) |
| 4 LEDs (`GPJ2_0..3`) | `/sys/class/leds/mini210s:led{1..4}/brightness` |
| Potentiometer (`AIN0`) | `/sys/bus/iio/devices/iio:device0/in_voltage0_raw` (`0..4095`) |
| `24c08` EEPROM | `/sys/bus/i2c/devices/0-0050/eeprom` (1 024 bytes) |
| WM8960 audio (SPK/HP + Mic) | ALSA card 0 `Mini210s-WM8960` (`/dev/snd/pcmC0D0p`, `pcmC0D0c`) |
| DM9000A Ethernet | `eth0` |
| SD/MMC0 & SDIO Wi-Fi | `/dev/mmcblk0` (`mmc0`), SDIO card on `mmc2` |
| RTC & Watchdog | `/dev/rtc0`, `/dev/watchdog` |
