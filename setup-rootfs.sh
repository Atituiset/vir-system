#!/bin/bash
set -e

ROOTFS="./rootfs"

if [ -d "$ROOTFS/bin" ]; then
    echo "Rootfs already exists at $ROOTFS"
    exit 0
fi

echo "Setting up rootfs at $ROOTFS ..."
mkdir -p "$ROOTFS"/{bin,proc,tmp,dev,home,etc}

if command -v busybox &>/dev/null; then
    cp $(command -v busybox) "$ROOTFS/bin/busybox"
elif [ -f /bin/busybox ]; then
    cp /bin/busybox "$ROOTFS/bin/busybox"
else
    echo "busybox not found. Please install busybox-static or place busybox in PATH."
    echo "  SUSE: zypper install busybox-static"
    exit 1
fi

chmod +x "$ROOTFS/bin/busybox"

cd "$ROOTFS/bin"
for applet in sh ls cat ps echo mkdir rm mv cp pwd clear head tail; do
    ln -sf busybox "$applet"
done
cd - >/dev/null

mknod "$ROOTFS/dev/null" c 1 3 2>/dev/null || true
mknod "$ROOTFS/dev/zero" c 1 5 2>/dev/null || true
mknod "$ROOTFS/dev/random" c 1 8 2>/dev/null || true
mknod "$ROOTFS/dev/urandom" c 1 9 2>/dev/null || true

echo "Rootfs ready at $ROOTFS"
