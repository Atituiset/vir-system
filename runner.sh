#!/bin/bash
# Usage: ./runner.sh <program> [args...]

export QUOTA_SOCK="/tmp/quota-sched.sock"
export QUOTA_BYTES="536870912"   # 512 MB initial, scheduler will override soon
export LD_PRELOAD="./libquota.so"

exec "$@"
