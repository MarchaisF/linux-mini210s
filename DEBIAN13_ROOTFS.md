# Créer et déployer un rootfs Debian 13 (`trixie` `armhf`) sur FriendlyARM Mini210s

*English version: [DEBIAN13_ROOTFS.en.md](./DEBIAN13_ROOTFS.en.md)*

Ce guide explique étape par étape comment construire, empaqueter en **UBIFS**, flasher et finaliser un système **Debian GNU/Linux 13 (`trixie` `armhf`)** complet sur les **~3,9 Gio** de la NAND MLC BCH40 de la FriendlyARM Mini210s (avec [Barebox 2023.03.0](https://github.com/MarchaisF/barebox-mini210s) et [Linux 7.3.11](https://github.com/MarchaisF/linux-mini210s)).

---

## 1. Prérequis sur la machine Linux hôte (Debian / Ubuntu / WSL2)

```bash
sudo apt update
sudo apt install debootstrap mtd-utils gcc-arm-linux-gnueabihf make curl
```

Créer un dossier de travail :
```bash
mkdir -p ~/mini210s-debian13
cd ~/mini210s-debian13
```

---

## 2. Méthode automatisée (recommandée)

Ce dépôt inclut dans [`scripts/mini210s/`](./scripts/mini210s/) trois scripts permettant de générer l'image UBIFS complète en une seule commande et d'exécuter automatiquement le second stage au **premier démarrage uniquement** (sans modifier `bootargs`) :

- [`scripts/mini210s/mini210s-first-stage.sh`](./scripts/mini210s/mini210s-first-stage.sh) : exécute `debootstrap --foreign`, compile et installe les modules noyau, ajoute `firmware-libertas`, configure `hostname`, `fstab`, `apt` et DHCP sur `eth0`, installe les scripts cible, arme le hook one-shot `/usr/sbin/init` → `mini210s-firstboot.sh` et génère `debian13-mini210s-trixie.ubifs`.
- [`scripts/mini210s/mini210s-firstboot.sh`](./scripts/mini210s/mini210s-firstboot.sh) : lancé automatiquement en PID 1 au **premier démarrage uniquement**, désarme son hook `/usr/sbin/init`, exécute `debootstrap --second-stage`, configure les locales (`fr_FR.UTF-8`), les utilisateurs et services puis passe la main à `systemd`.
- [`scripts/mini210s/mini210s-install-dev.sh`](./scripts/mini210s/mini210s-install-dev.sh) : installe la chaîne de développement (`gcc`, `g++`, `make`, `git`, `mtd-utils`, Wi-Fi, `SDL2`) sur la Mini210s.

Depuis la racine du dépôt `linux-mini210s` :
```bash
sudo ./scripts/mini210s/mini210s-first-stage.sh --work-dir ~/mini210s-debian13
```
*(Optionnel : `--mini210s-test /chemin/vers/mini210s-test` pour embarquer l'outil de test matériel, `--help` pour toutes les options.)*

Une fois `~/mini210s-debian13/debian13-mini210s-trixie.ubifs` généré, passer directement à l'[Étape 5 (flash dans Barebox)](#6-étape-5--flasher-limage-et-configurer-le-boot-automatique-dans-barebox) — il n'est plus nécessaire de passer `init=/usr/local/sbin/mini210s-firstboot.sh` au noyau.

---

## 3. Méthode manuelle détaillée

### 3.1. Étape 1 — Bootstrap Debian 13 `armhf` (`debootstrap --foreign`)

L'option `--foreign` télécharge et extrait les paquets `armhf` sur l'hôte x86_64 **sans avoir besoin de QEMU** ; la configuration finale (`--second-stage`) s'exécutera nativement sur le Cortex-A8 de la Mini210s au premier démarrage.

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

## 3. Étape 2 — Installer les modules noyau Linux 7.3.11 et le firmware Wi-Fi Marvell

### 3.1. Compiler et installer les modules noyau (depuis l'arbre `linux-mini210s`)

```bash
cd /chemin/vers/linux-mini210s
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j$(nproc) modules
sudo make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- \
  INSTALL_MOD_PATH=~/mini210s-debian13/rootfs/usr \
  INSTALL_MOD_STRIP=1 \
  modules_install

# IMPORTANT : supprimer les liens symboliques build/ et source/ qui pointent vers l'hôte
# (sinon mkfs.ubifs risquerait d'embarquer des Go d'arbre de compilation !)
sudo rm -f ~/mini210s-debian13/rootfs/usr/lib/modules/7.3.11/build \
           ~/mini210s-debian13/rootfs/usr/lib/modules/7.3.11/source
```

### 3.2. Ajouter `firmware-libertas` (Wi-Fi SDIO Marvell `WM-G-MR-9`)

```bash
cd ~/mini210s-debian13
# Télécharger le paquet firmware-libertas depuis non-free-firmware (ou apt download sur Debian)
curl -fSL -o firmware-libertas.deb \
  "$(curl -fsSL https://deb.debian.org/debian/dists/trixie/non-free-firmware/binary-all/Packages.gz \
     | gzip -dc | awk '/^Package: firmware-libertas$/{f=1} f && /^Filename:/{print "https://deb.debian.org/debian/"$2; exit}')"
sudo dpkg-deb -x firmware-libertas.deb ./rootfs
```

---

## 4. Étape 3 — Configurer le système et le script de premier démarrage

### 4.1. Hostname, `fstab`, dépôts `apt` et réseau DHCP (`eth0`)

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

### 4.2. Script de premier démarrage (`/usr/local/sbin/mini210s-firstboot.sh`)

Ce script exécute `debootstrap --second-stage` nativement sur la Mini210s, configure les locales françaises (`fr_FR.UTF-8`), le fuseau horaire, crée l'utilisateur `mini210s` (`sudo`), active SSH / `ttySAC0` / `systemd-networkd` puis passe la main à `systemd` :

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

### 4.3. Script d'installation des outils de développement et SDL2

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

## 5. Étape 4 — Générer l'image UBIFS (`debian13-mini210s-trixie.ubifs`)

Les paramètres `mkfs.ubifs` doivent correspondre exactement à la géométrie de la NAND MLC BCH40 de la Mini210s :
- `-m 8192` : taille d'une page (8 Kio)
- `-e 1032192` : taille d'un LEB (1 Mio PEB − 2 pages d'en-tête UBI = 1 008 Kio)
- `-c 3990` : nombre maximal de LEB (~3,9 Gio utilisables sur la partition `rootfs` de 4 080 Mio)
- `-x lzo` : compression LZO rapide

```bash
sudo mkfs.ubifs \
  -r ./rootfs \
  -m 8192 \
  -e 1032192 \
  -c 3990 \
  -x lzo \
  -o debian13-mini210s-trixie.ubifs
```

L'image générée pèse environ **160–170 Mio**. Copier `debian13-mini210s-trixie.ubifs` à la racine d'une carte SD (FAT32).

---

## 6. Étape 5 — Flasher l'image et configurer le boot automatique dans Barebox

Insérer la carte SD dans la Mini210s et ouvrir le prompt `barebox:/` (115200 bauds, 8N1) :

```sh
# 1. Monter la carte SD (détection auto + noms longs FAT actifs)
mkdir /sd
mount /dev/disk0.0 /sd

# 2. Attacher UBI et créer un volume 'rootfs' occupant tout l'espace (~3,9 Gio)
ubiattach /dev/nand0.rootfs
ubirmvol /dev/nand0.rootfs.ubi rootfs       # si un ancien volume existe
ubimkvol /dev/nand0.rootfs.ubi rootfs 0

# 3. Flasher l'image UBIFS (~10-15 min en BCH40 logiciel)
ubiupdatevol /dev/nand0.rootfs.ubi.rootfs /sd/debian13-mini210s-trixie.ubifs

# 4. Configurer et sauvegarder le boot automatique dans /dev/env0
echo -o /env/bin/boot "#!/bin/sh"
echo -a /env/bin/boot "nand -a /dev/nand0.dtb"
echo -a /env/bin/boot "global.bootm.boot_atag=0"
echo -a /env/bin/boot 'bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw"'
echo -a /env/bin/boot "bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb"
saveenv
```

---

## 7. Étape 6 — Premier démarrage (`--second-stage`) et finition

1. Taper `reset` dans Barebox et appuyer sur une touche pour interrompre le compte à rebours **une seule fois**.
2. Lancer le premier démarrage avec `init=/usr/local/sbin/mini210s-firstboot.sh` :
   ```sh
   nand -a /dev/nand0.dtb
   global.bootm.boot_atag=0
   bootargs="console=tty0 console=ttySAC0,115200 ubi.mtd=4 root=ubi0:rootfs rootfstype=ubifs rw init=/usr/local/sbin/mini210s-firstboot.sh"
   bootm -o /dev/nand0.dtb.bb /dev/nand0.kernel.bb
   ```
3. Après quelques minutes (`debootstrap --second-stage` + `locale-gen`), `systemd` démarre et affiche **`mini210s login:`**.
4. Se connecter avec **`mini210s` / `mini210s`** (ou `root` / `mini210s`), changer les mots de passe (`passwd`), puis une fois la carte reliée en Ethernet :
   ```bash
   sudo /usr/local/sbin/mini210s-install-dev.sh
   ```

Aux redémarrages suivants, Barebox démarrera **automatiquement** Debian 13 sur les ~3,9 Gio de NAND !

---

## 8. Bonus : mettre à jour le noyau ou le DTB directement depuis Debian (sans carte SD)

```bash
# Depuis votre PC :
scp zImage-mini210s-7.3.11 s5pv210-mini210s-7.3.11.dtb mini210s@<IP>:/tmp/

# Sur la Mini210s :
sudo flash_erase /dev/mtd3 0 0 && sudo nandwrite -p /dev/mtd3 /tmp/s5pv210-mini210s-7.3.11.dtb
sudo flash_erase /dev/mtd2 0 0 && sudo nandwrite -p /dev/mtd2 /tmp/zImage-mini210s-7.3.11
sudo reboot
```
*(Ne jamais écrire `/dev/mtd0` avec `nandwrite` : le bootloader PEB 0 utilise le format iROM Samsung et doit toujours être mis à jour via `barebox_update -t s5pv210-nand` dans Barebox.)*

---

## 9. Sortie HDMI & Double écran (LCD S700 + HDMI)

La Mini210s dispose de deux contrôleurs vidéo indépendants dans le noyau Linux 7.3.11 (`exynos-drm`) : le **LCD S700** (`DPI-1`, `800×480`) et la sortie **HDMI** (`HDMI-A-1`, jusqu'à `1920×1080@60 Hz`).

### Comportement par défaut du framebuffer (`/dev/fb0`)
Lorsque le LCD S700 et un écran HDMI sont branchés simultanément, l'émulation framebuffer DRM (`drm_fbdev_dma`) crée un seul `/dev/fb0` **cloné** sur les deux écrans, dimensionné à la **plus petite résolution commune (`800×480`)** :
- Le LCD S700 affiche `/dev/fb0` (bootlog, console `fbcon`, dashboards `fbdev`) en plein écran `800×480`.
- L'écran HDMI reçoit bien un signal natif `1920×1080@60 Hz`, avec `/dev/fb0` affiché dans le **quadrant supérieur gauche (`800×480`)** et le reste en noir. C'est tout à fait normal.

### Forcer le plein écran HDMI ou une autre résolution via `bootargs`
Vous pouvez contrôler les connecteurs et résolutions directement dans `bootargs` (`/env/bin/boot` dans Barebox) via le paramètre noyau `video=` :

| Option `video=` dans `bootargs` | Effet |
| --- | --- |
| `video=DPI-1:d` | Désactive le LCD S700 : `/dev/fb0` (bootlog et console) passe en **`1920×1080` plein écran** sur HDMI (ou résolution préférée EDID) |
| `video=DPI-1:d video=HDMI-A-1:1280x720@60` | HDMI seul en **720p60** plein écran |
| `video=DPI-1:d video=HDMI-A-1:1920x1080@50` | HDMI seul en **1080p50** plein écran |
| `video=DPI-1:d video=HDMI-A-1:720x576@50` | HDMI seul en **576p50** (PAL) |
| `video=DPI-1:d video=HDMI-A-1:720x480@60` | HDMI seul en **480p60** (NTSC) |
| `video=HDMI-A-1:d` | Désactive la sortie HDMI (LCD S700 seul) |

### Mode double écran indépendant (DRM/KMS)
En dehors de `/dev/fb0`, toute application **DRM/KMS** (`modetest`, `SDL2` avec `SDL_VIDEODRIVER=kmsdrm`, `Weston`, `Xorg` ou une application DRM dédiée) pilote **indépendamment** le **CRTC LCD (`800×480`)** et le **CRTC HDMI (`1920×1080`)**. Il est ainsi possible d'afficher **deux contenus totalement différents en simultané** — par exemple un tableau de bord tactile sur le LCD S700 et une sortie vidéo ou graphique Full HD `1920×1080` sur le moniteur HDMI.

Exemple de test rapide en `1920×1080@60 Hz` plein écran sur le connecteur HDMI :
```bash
# Lister les connecteurs et CRTC disponibles
modetest -M exynos -c

# Afficher la mire Full HD 1080p60 plein écran sur HDMI-A-1 (adapter les IDs si besoin)
sudo modetest -M exynos -s 77@75:1920x1080
```

---

## 10. Accélérateurs multimédias matériels (`s5p-mfc`, `s5p-g2d`, `s5p-jpeg`, `exynos-rotator`)

Les 4 accélérateurs DMA matériels du S5PV210 sont activés et chargés automatiquement par `udev` au démarrage :
- **`exynos-rotator`** (compilé en dur dans `zImage`) : rotation 90°/180°/270° et miroir matériels via DRM.
- **`s5p-g2d`** (`=m`, `/dev/video4`) : accélération 2D V4L2 M2M (blitting, remplissage, alpha-blending, mise à l'échelle).
- **`s5p-jpeg`** (`=m`, `/dev/video5` encodeur, `/dev/video6` décodeur) : encodage/décodage JPEG matériel.
- **`s5p-mfc`** (`=m`, MFC v5 H.264/MPEG-4/VC-1 jusqu'à 1080p30) : nécessite le firmware binaire `/lib/firmware/s5p-mfc.fw` fourni par le paquet Debian `firmware-samsung` (`sudo apt install firmware-samsung`, dépôt `non-free-firmware`) ainsi que deux régions mémoire réservées dans `s5pv210-mini210s.dts`.

### Mémoire réservée du MFC (`reserved-memory`) — Dimensionnement et diagnostic
Pour préserver la RAM sur les 512 Mio de la Mini210s, `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` réserve par défaut **24 Mio** en `no-map` :
- `mfc_left` (Port A) : **`16 Mio`** (`0x1000000`)
- `mfc_right` (Port B) : **`8 Mio`** (`0x800000`)

Ce budget suffit pour du décodage 720p/1080p mono-flux. Si vous lisez des flux H.264 1080p lourds (beaucoup d'images de référence) ou faites de l'encodage + décodage simultanés, **comment détecter un manque de mémoire MFC** :
- Surveiller `dmesg | grep s5p-mfc` : l'apparition de messages `dma_alloc_coherent ... failed`, `Not enough memory` ou d'erreurs `-ENOMEM` à l'ouverture d'un flux indique que `mfc_left` est trop petit.
- Pour l'augmenter : éditer `size = <0x1000000>;` dans le nœud `region-mfc-left` de `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` (par exemple jusqu'à `0x2400000` = **36 Mio**, valeur du `exynos-mfc-reserved-memory.dtsi` upstream), recompiler `samsung/s5pv210-mini210s.dtb`, et le reflasher sur `/dev/mtd3`.
- **Pour récupérer les 24 Mio de RAM** (si vous n'utilisez pas le décodage/encodage vidéo matériel MFC) : désactiver le module dans `menuconfig` ne suffit **pas**, car la réservation `no-map` est effectuée très tôt au démarrage par le Device Tree. Il faut ajouter `status = "disabled";` dans `region-mfc-left`, `region-mfc-right` et `&mfc` dans `arch/arm/boot/dts/samsung/s5pv210-mini210s.dts` (ou commenter ces blocs), puis recompiler et reflasher uniquement le DTB sur `/dev/mtd3` (pas besoin de recompiler `zImage`).


