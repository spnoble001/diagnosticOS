#!/usr/bin/env bash
set -euo pipefail

IMG="${IMG:-build/diagnostics-uefi.img}"
DEV="${1:-}"

if [[ -z "$DEV" || "$DEV" == "-h" || "$DEV" == "--help" ]]; then
    echo "Usage: sudo $0 /dev/sdX" >&2
    echo "Environment: IMG=build/diagnostics-uefi.img" >&2
    exit 2
fi

if [[ ! -f "$IMG" ]]; then
    echo "Error: image not found: $IMG (run 'make -j8 uefi' first)" >&2
    exit 1
fi

if [[ ! -b "$DEV" ]]; then
    echo "Error: $DEV is not a block device" >&2
    exit 1
fi

BASE="$(basename "$DEV")"
SYS="/sys/block/$BASE"
if [[ ! -d "$SYS" ]]; then
    echo "Error: $DEV must be a whole disk (e.g. /dev/sdb), not a partition" >&2
    exit 1
fi

REAL="$(readlink -f "$SYS")"
if [[ "$REAL" != *"/usb"* ]]; then
    echo "Refusing to write to $DEV: device is not on a USB bus ($REAL)" >&2
    exit 1
fi

RM="$(cat "$SYS/removable" 2>/dev/null || echo 0)"
if [[ "$RM" != "1" ]]; then
    echo "Refusing to write to $DEV: removable=$RM (expected 1)" >&2
    exit 1
fi

if lsblk -nr -o MOUNTPOINT "$DEV" | grep -q '[^[:space:]]'; then
    echo "Refusing to write to $DEV: one or more partitions are currently mounted" >&2
    lsblk -o NAME,SIZE,TRAN,RM,MOUNTPOINT "$DEV" >&2
    exit 1
fi

echo "Target USB device:"
lsblk -o NAME,MODEL,SIZE,TRAN,RM "$DEV"
echo "Image: $IMG ($(stat -c%s "$IMG") bytes)"
read -r -p "Type YES to overwrite $DEV completely: " CONFIRM
if [[ "$CONFIRM" != "YES" ]]; then
    echo "Aborted."
    exit 1
fi

dd if="$IMG" of="$DEV" bs=4M status=progress conv=fsync
sync
if command -v sgdisk >/dev/null 2>&1; then
    sgdisk -v "$DEV"
fi
echo "Done. Safe to unplug $DEV."
