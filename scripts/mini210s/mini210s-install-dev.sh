#!/bin/sh
# FriendlyARM Mini210s - Install C/C++ development, hardware, Wi-Fi and SDL2 packages
set -e

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root: sudo $0" >&2
    exit 1
fi

apt-get update
apt-get install -y \
    build-essential gcc g++ make git vim nano htop \
    mtd-utils i2c-tools alsa-utils evtest fbset \
    wpasupplicant iw wireless-tools \
    libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev

echo "All Mini210s development, hardware, Wi-Fi and SDL2 packages installed!"
