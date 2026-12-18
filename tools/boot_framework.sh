#!/bin/sh
# Write build/coil-framework-usb.img to the Framework's SanDisk stick, verify
# it, and boot it once. The normal boot order is unchanged.
# THIS REBOOTS THE HOST.
# With --wifi, the key of the host's own Wi-Fi network goes onto the stick, so
# that Coil OS can join it. Anyone who has the stick can then join as well.
# usage: tools/boot_framework.sh [--wifi] HOST
set -eu
wifi=no
[ "${1:-}" != --wifi ] || { wifi=yes; shift; }
[ $# -eq 1 ] || { echo "usage: $0 [--wifi] HOST" >&2; exit 2; }
host=$1
cd "$(dirname "$0")/.."
image=build/coil-framework-usb.img
bytes=$(stat -f %z "$image")
hash=$(shasum -a 256 "$image" | cut -d' ' -f1)
scp -q "$image" "$host:coil-framework-usb.img"
[ $wifi = no ] || scp -q tools/wifi_key.py "$host:coil-wifi-key.py"
ssh "$host" sh -s "$bytes" "$hash" $wifi <<'REMOTE'
set -eu
bytes=$1 hash=$2 wifi=$3 image=$HOME/coil-framework-usb.img
echo "$hash  $image" | sha256sum -c --quiet
set -- /dev/disk/by-id/usb-*SanDisk_3.2Gen1*-0:0
[ $# -eq 1 ] && [ -b "$1" ] || { echo "Expected exactly one SanDisk 3.2Gen1 stick" >&2; exit 1; }
disk=$(readlink -f "$1")
if findmnt -rno SOURCE | grep -q "^$disk"; then echo "$disk is mounted" >&2; exit 1; fi
sudo -n dd if="$image" of="$disk" bs=1M conv=fsync status=none
sudo -n cmp -n "$bytes" "$image" "$disk"
sudo -n partprobe "$disk"
sudo -n udevadm settle
if [ "$wifi" = yes ]; then
    set -- /run/netplan/wpa-*.conf
    [ $# -eq 1 ] && sudo -n test -f "$1" || { echo "Expected one Wi-Fi configuration" >&2; exit 1; }
    mount=$(mktemp -d)
    sudo -n mount -o umask=077 "${disk}1" "$mount"
    sudo -n python3 -I "$HOME/coil-wifi-key.py" "$1" "$mount/WIFI.KEY" || { sudo -n umount "$mount"; exit 1; }
    sudo -n umount "$mount"
    rmdir "$mount"
    echo "Wi-Fi key written to the stick"
fi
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
