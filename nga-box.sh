#!/bin/bash
# NGA / opencode 多开 — 纯目录隔离版（无需 namespace，100% 兼容）
# 当 nga-launcher 因权限失败时，用这个脚本做降级方案

set -e

NAME=$1
PROGRAM=$2
shift 2

if [ -z "$NAME" ] || [ -z "$PROGRAM" ]; then
    echo "Usage: $0 <instance-name> <program> [args...]"
    echo "Example: $0 nga1 ~/bin/nga-client"
    exit 1
fi

HOME_DIR="${HOME:-/tmp}"
INSTANCE_DIR="/tmp/nga-instances/$NAME"
mkdir -p "$INSTANCE_DIR"

# 复制程序到实例目录（避免共享目录下的锁文件冲突）
if [ -f "$PROGRAM" ]; then
    cp "$PROGRAM" "$INSTANCE_DIR/"
    PROGRAM="$INSTANCE_DIR/$(basename "$PROGRAM")"
fi

# 复制配置文件到实例目录
mkdir -p "$INSTANCE_DIR/.config" "$INSTANCE_DIR/.local/share" "$INSTANCE_DIR/.cache" "$INSTANCE_DIR/.nga"

for src in "$HOME_DIR/.nga" "$HOME_DIR/.config/nga" "$HOME_DIR/.config/opencode" \
           "$HOME_DIR/.local/share/nga" "$HOME_DIR/.local/share/opencode" \
           "$HOME_DIR/.cache/nga" "$HOME_DIR/.cache/opencode"; do
    if [ -d "$src" ]; then
        dst="$INSTANCE_DIR/$(basename $(dirname "$src"))/$(basename "$src")"
        mkdir -p "$(dirname "$dst")"
        cp -rL "$src" "$dst" 2>/dev/null || true
    fi
done

export HOME="$INSTANCE_DIR"
export XDG_CONFIG_HOME="$INSTANCE_DIR/.config"
export XDG_CACHE_HOME="$INSTANCE_DIR/.cache"
export XDG_DATA_HOME="$INSTANCE_DIR/.local/share"
export TMPDIR="$INSTANCE_DIR/tmp"
mkdir -p "$TMPDIR"

# 确保 ~/bin 在 PATH 中（很多 home 安装的程序放这里）
export PATH="$HOME_DIR/bin:$PATH"

echo "[nga-box] Instance '$NAME' starting..."
echo "[nga-box] HOME=$HOME"
echo "[nga-box] Config copied from: $HOME_DIR/.nga -> $INSTANCE_DIR/.nga"

cd "$INSTANCE_DIR"
exec "$PROGRAM" "$@"
