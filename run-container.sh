#!/bin/bash
set -e

ID=$1
ROOTFS=${2:-"./rootfs"}

if [ -z "$ID" ]; then
    echo "Usage: $0 <container-id> [rootfs-dir]"
    exit 1
fi

if [ "$EUID" -ne 0 ]; then
    echo "Please run as root (required for mount/cgroup)"
    exit 1
fi

UPPER="/tmp/vir-${ID}-upper"
WORK="/tmp/vir-${ID}-work"
MERGED="/tmp/vir-${ID}-merged"

rm -rf "$UPPER" "$WORK" "$MERGED"
mkdir -p "$UPPER" "$WORK" "$MERGED"

mount -t overlay overlay \
    -o "lowerdir=$ROOTFS,upperdir=$UPPER,workdir=$WORK" \
    "$MERGED"

cp ./agent "$MERGED/agent" 2>/dev/null || true

echo "[run] Starting container $ID ..."
./container-run "$MERGED" "$ID" &
CRPID=$!

PIDFILE="/tmp/vir-${ID}.pid"
for i in $(seq 1 20); do
    if [ -f "$PIDFILE" ]; then break; fi
    sleep 0.1
done

if [ ! -f "$PIDFILE" ]; then
    echo "[run] Failed to get container PID"
    kill $CRPID 2>/dev/null || true
    exit 1
fi

PID=$(cat "$PIDFILE")
echo "[run] Container init PID: $PID"

echo "SPAWN $ID $PID" | nc -U /tmp/quota-sched.sock -q 0 2>/dev/null || \
    echo "[run] Warning: failed to notify scheduler"

echo "[run] Container $ID started."
echo "[run] Use: nsenter -t $PID -m -p /bin/sh"

wait $CRPID

umount "$MERGED" 2>/dev/null || true
rm -rf "$UPPER" "$WORK" "$MERGED"
echo "[run] Container $ID cleaned up"
