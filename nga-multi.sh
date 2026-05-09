#!/bin/bash
# NGA 一键多开脚本 —— 文件隔离 + 进程隔离 + 可选代理分配
# 用法: ./nga-multi.sh <程序路径> <实例数量> [代理配置文件]

set -e

PROGRAM=$1
COUNT=$2
PROXY_FILE=$3

if [ -z "$PROGRAM" ] || [ -z "$COUNT" ]; then
    echo "Usage: $0 <program> <count> [proxy-file]"
    echo ""
    echo "Examples:"
    echo "  # 纯本地隔离（单机无代理）"
    echo "  $0 ~/bin/nga-client 5"
    echo ""
    echo "  # 本地隔离 + 代理分配（需要代理配置文件）"
    echo "  $0 ~/bin/nga-client 5 proxies.txt"
    echo ""
    echo "Proxy file format (SOCKS5, no auth):"
    echo "  1.2.3.4:1080"
    echo "  proxy.example.com:8080"
    exit 1
fi

if [ ! -f "$PROGRAM" ]; then
    echo "Error: program not found: $PROGRAM"
    exit 1
fi

PROXY_PID=""

# 如果有代理配置，启动 proxy-pool
if [ -n "$PROXY_FILE" ] && [ -f "$PROXY_FILE" ]; then
    echo "[multi] Starting proxy-pool with $PROXY_FILE ..."
    ./proxy-pool "$PROXY_FILE" &
    PROXY_PID=$!
    sleep 2
fi

echo "[multi] Starting $COUNT instances of $PROGRAM ..."
echo ""

for i in $(seq 1 "$COUNT"); do
    if [ -n "$PROXY_PID" ]; then
        PORT=$((1080 + i))
        export ALL_PROXY="socks5://127.0.0.1:$PORT"
        export HTTP_PROXY="socks5://127.0.0.1:$PORT"
        export HTTPS_PROXY="socks5://127.0.0.1:$PORT"
        export http_proxy="socks5://127.0.0.1:$PORT"
        export https_proxy="socks5://127.0.0.1:$PORT"
        echo "[multi] Instance $i -> proxy 127.0.0.1:$PORT"
    else
        echo "[multi] Instance $i (no proxy)"
    fi

    ./nga-launcher "nga$i" "$PROGRAM" &
done

echo ""
echo "[multi] All $COUNT instances started. Press Ctrl+C to stop all."

# 等待所有后台进程
wait

# 清理 proxy-pool
if [ -n "$PROXY_PID" ]; then
    kill $PROXY_PID 2>/dev/null || true
fi

echo "[multi] All instances stopped."
