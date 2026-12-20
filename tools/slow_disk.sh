#!/bin/sh
# A slow disk for the testbed, made from an ordinary file.
#
#   sudo tools/slow_disk.sh up [delay_ms]   create it (default 20 ms per access)
#   sudo tools/slow_disk.sh down            remove every trace of it
#
# The file pretends to be a disk (loop device). dm-delay, a part of the kernel,
# sits on top and holds back every access. An ext4 file system goes on that and
# appears at build/slow-disk. No real disk is touched, and nothing survives a
# restart except the file, which "down" deletes.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
image=$root/build/slow-disk.img
mount_point=$root/build/slow-disk
name=autopsy-slow

down() {
    if mountpoint -q "$mount_point"; then umount "$mount_point"; fi
    # A system service that started meanwhile can have its own view of the disk and
    # keep it busy until it ends (bugs.md, B43). Wait for it, up to 3 minutes.
    tries=0
    while dmsetup info "$name" >/dev/null 2>&1 && ! dmsetup remove "$name" 2>/dev/null; do
        tries=$((tries + 1))
        if [ $tries -eq 1 ]; then echo "something still uses the slow disk, waiting for it" >&2; fi
        if [ $tries -ge 90 ]; then
            echo "still in use; nothing more was removed, try '$0 down' again later" >&2
            return 1
        fi
        sleep 2
    done
    for device in $(losetup -j "$image" -O NAME -n 2>/dev/null); do losetup -d "$device"; done
    rm -f "$image"
    if [ -d "$mount_point" ]; then rmdir "$mount_point"; fi
}

[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
case "${1:-}" in
up)
    delay=${2:-20}
    case $delay in '' | *[!0-9]*) echo "delay must be a whole number of ms" >&2; exit 2 ;; esac
    [ ! -e "$image" ] || { echo "already there; run '$0 down' first" >&2; exit 1; }
    trap 'status=$?; [ $status -eq 0 ] || down; exit $status' EXIT
    modprobe dm_delay
    mkdir -p "$mount_point"
    truncate -s 256M "$image"
    # Formatted before the delay is added, or it would take minutes.
    mkfs.ext4 -q "$image"
    device=$(losetup --find --show "$image")
    sectors=$(blockdev --getsz "$device")
    echo "0 $sectors delay $device 0 $delay" | dmsetup create "$name"
    mount "/dev/mapper/$name" "$mount_point"
    chmod 1777 "$mount_point"
    echo "slow disk at $mount_point, $delay ms per access"
    ;;
down) down; echo "slow disk removed" ;;
*) echo "usage: sudo $0 up [delay_ms] | down" >&2; exit 2 ;;
esac
