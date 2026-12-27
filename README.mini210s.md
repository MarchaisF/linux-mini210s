# Linux 7.3.11 — Guide FriendlyARM Mini210s (S5PV210)

*English version: [README.mini210s.en.md](./README.mini210s.en.md)*

Ce dépôt est basé sur le noyau **Linux 7.3.11** officiel (`git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git`, tag `v7.3.11`) et ajoute le support complet de la carte **FriendlyARM Mini210s** (Samsung S5PV210, Cortex-A8 1 GHz, 512 Mio DDR2, NAND MLC 4 Gio BCH40, Ethernet DM9000A, SD/MMC0, Wi-Fi SDIO, écran S700 + rétroéclairage 1-wire, tactile Goodix GT801, audio WM8960, 4 LEDs, boutons, buzzer PWM0, potentiomètre ADC, EEPROM 24c08).

> **Bootloader recommandé** : [MarchaisF/barebox-mini210s](https://github.com/MarchaisF/barebox-mini210s) (format NAND BCH40/1 Kio + BCH16-tags compatible, 512 Mio DDR2, `CONFIG_OFTREE=y`, `DISPLAY_CONTROL = 0x2`).

---

## 1. Ajouts spécifiques Mini210s (13 fichiers)

- `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` : Device Tree complet de la Mini210s (512 Mio RAM, quartz 24 MHz, 5 partitions NAND, DM9000A, SDHCI0..2, UART0..3, 4 LEDs `GPJ2_0..3`, `gpio-keys`, buzzer PWM0 `GPD0_0`, FIMD S700 800×480, rétroéclairage 1-wire `GPH1_2`, Goodix GT80x `i2c2 @ 0x55`, WM8960 `i2c0 @ 0x1a` + `i2s0`, EEPROM `24c08` `i2c0 @ 0x50`, ADC `AIN0`, RTC).
- `arch/arm/configs/mini210s_defconfig` : configuration par défaut prête à l'emploi (inclut aussi les options requises par **Debian 13 `trixie` `armhf` / `systemd`**).
- `drivers/mtd/nand/raw/s5pv210_nand.c` : pilote NAND MLC **BCH40 / 1 Kio + BCH16-tags** compatible Barebox bêta (`samsung,allow-mlc-ubi` pour monter UBIFS sur la partition `rootfs` de 4 080 Mio).
- `drivers/input/touchscreen/goodix_gt80x.c` : pilote tactile capacitif **Goodix GT80x (GT801)** sur `i2c2 @ 0x55` (IRQ `GPH1_6`, `input_mt`).
- `drivers/video/backlight/friendlyarm_1wire_bl.c` : pilote de rétroéclairage **1-wire FriendlyARM** à 9600 bauds sur `GPH1_2` (`0..127`).
- `drivers/clk/samsung/clk-s5pv210.c` : `CLK_NANDXL` et `CLK_SROMC` marquées `CLK_IS_CRITICAL` afin que `clk_disable_unused` ne coupe pas la NAND ni le DM9000A.

---

## 2. Compilation

### Toolchain

Contrairement à Barebox (qui impose du soft-float), le noyau Linux et le userspace **Debian 13 `armhf`** se compilent avec une toolchain **hard-float (`arm-linux-gnueabihf-`)** (ou Bootlin `armv7-eabihf`).

Sous Debian / Ubuntu / WSL :
```bash
sudo apt install gcc-arm-linux-gnueabihf make bc bison flex libssl-dev
```

### Configuration et compilation

```bash
git clone --depth=1 https://github.com/MarchaisF/linux-mini210s.git
cd linux-mini210s

# Charger la configuration Mini210s
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- mini210s_defconfig

# (Optionnel) Personnaliser
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- menuconfig

# Compiler le noyau (zImage) et le Device Tree (s5pv210-mini210s.dtb)
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) zImage samsung/s5pv210-mini210s.dtb

# (Optionnel) Compiler les modules noyau (Wi-Fi, accélérateurs multimédia, etc.)
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) modules
```

Fichiers produits :
- `arch/arm/boot/zImage` (~6,0 Mio)
- `arch/arm/boot/dts/samsung/s5pv210-mini210s.dtb` (~27 Kio)

---

## 3. Déploiement et démarrage via Barebox

### Flash en NAND (depuis une carte SD montée sur `/sd`)

```sh
# 1. Device Tree -> /dev/nand0.dtb.bb
nand -a /dev/nand0.dtb
erase /dev/nand0.dtb.bb
cp /sd/s5pv210-mini210s.dtb /dev/nand0.dtb.bb

# 2. Noyau -> /dev/nand0.kernel.bb (saute automatiquement les bad blocks)
erase /dev/nand0.kernel.bb
cp /sd/zImage /dev/nand0.kernel.bb
```

### Démarrage depuis la NAND sur un rootfs UBIFS (`ubi0:rootfs`)

```sh
nand -a /dev/nand0.dtb
global.bootm.boot_atag=0
bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw"
bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb
```

---

## 4. Construire une image rootfs UBIFS (`rootfs.ubifs`)

Pour empaqueter un rootfs minimal (BusyBox) ou complet (**Debian 13 `trixie` `armhf`** via `debootstrap`) avec la géométrie exacte de la NAND BCH40 :

```bash
# -m 8192     : taille de page (8 Kio)
# -e 1032192  : taille d'un LEB (1 008 Kio = 1 Mio PEB - 2 pages d'en-tête UBI)
# -c 3990     : nombre max de LEB (ajuster selon la taille du volume UBI, ex. 512 ou 3990)
mkfs.ubifs -r ./mon-rootfs -m 8192 -e 1032192 -c 512 -x lzo -o rootfs.ubifs
```

Flash dans Barebox :
```sh
ubiattach /dev/nand0.rootfs
ubiupdatevol /dev/nand0.rootfs.ubi.rootfs /sd/rootfs.ubifs
```

---

## 5. Accès aux périphériques sous Linux

| Périphérique | Chemin / Interface Linux |
|---|---|
| Console série | `/dev/ttySAC0` (115200 8N1) |
| Écran S700 (800×480) | `/dev/fb0` (`exynosdrmfb`, DRM/KMS) |
| Rétroéclairage 1-wire | `/sys/class/backlight/friendlyarm-1wire/brightness` (`0..127`) |
| Tactile Goodix GT801 | `/dev/input/event*` (`Goodix GT80x Touchscreen`) |
| Boutons (carte/écran) | `/dev/input/event*` (`gpio-keys`) |
| Buzzer PWM0 (`GPD0_0`) | `/dev/input/event*` (`pwm-beeper`, `EV_SND` / `SND_TONE`) |
| 4 LEDs (`GPJ2_0..3`) | `/sys/class/leds/mini210s:led{1..4}/brightness` |
| Potentiomètre (`AIN0`) | `/sys/bus/iio/devices/iio:device0/in_voltage0_raw` (`0..4095`) |
| EEPROM `24c08` | `/sys/bus/i2c/devices/0-0050/eeprom` (1 024 octets) |
| Audio WM8960 (HP + Micro) | Carte ALSA 0 `Mini210s-WM8960` (`/dev/snd/pcmC0D0p`, `pcmC0D0c`) |
| Ethernet DM9000A | `eth0` |
| SD/MMC0 & Wi-Fi SDIO | `/dev/mmcblk0` (`mmc0`), carte SDIO sur `mmc2` |
| RTC & Watchdog | `/dev/rtc0`, `/dev/watchdog` |
