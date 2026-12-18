#!/bin/sh
# Write build/coil-framework-usb.img to the Framework's SanDisk stick, verify
# it, and boot it once. The normal boot order is unchanged.
# THIS REBOOTS THE HOST.
# usage: tools/boot_framework.sh HOST
set -eu
[ $# -eq 1 ] || { echo "usage: $0 HOST" >&2; exit 2; }
host=$1
cd "$(dirname "$0")/.."
image=build/coil-framework-usb.img
bytes=$(stat -f %z "$image")
hash=$(shasum -a 256 "$image" | cut -d' ' -f1)
scp -q "$image" "$host:coil-framework-usb.img"
ssh "$host" sh -s "$bytes" "$hash" <<'REMOTE'
set -eu
bytes=$1 hash=$2 image=$HOME/coil-framework-usb.img
echo "$hash  $image" | sha256sum -c --quiet
set -- /dev/disk/by-id/usb-*SanDisk_3.2Gen1*-0:0
[ $# -eq 1 ] && [ -b "$1" ] || { echo "Expected exactly one SanDisk 3.2Gen1 stick" >&2; exit 1; }
disk=$(readlink -f "$1")
if findmnt -rno SOURCE | grep -q "^$disk"; then echo "$disk is mounted" >&2; exit 1; fi
sudo -n dd if="$image" of="$disk" bs=1M conv=fsync status=none
sudo -n cmp -n "$bytes" "$image" "$disk"
sudo -n partprobe "$disk"
sudo -n udevadm settle
guid=$(lsblk -no PARTUUID "${disk}1")
for entry in $(efibootmgr | sed -n 's/^Boot\([0-9A-F]\{4\}\)\*\{0,1\} Coil OS.*/\1/p'); do
    sudo -n efibootmgr -q -b "$entry" -B
done
sudo -n efibootmgr -q -C -d "$disk" -p 1 -L "Coil OS" -l '\EFI\BOOT\BOOTX64.EFI'
entry=$(efibootmgr | grep -i "Coil OS.*$guid" | sed -n 's/^Boot\([0-9A-F]\{4\}\).*/\1/p')
[ -n "$entry" ] || { echo "Boot entry was not created" >&2; exit 1; }
sudo -n efibootmgr -q -n "$entry"
echo "Booting $disk once through Boot$entry"
sudo -n systemctl reboot
REMOTE
