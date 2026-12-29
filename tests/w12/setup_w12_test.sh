#!/usr/bin/env bash
# 生成 W12 测试素材与清单；复用 tests/w11 的证书/CA（同一 PC IP 时 SD 无需重配）
# 用法: bash setup_w12_test.sh [PC_IP] [port]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
IP="${1:-192.168.43.130}"
PORT="${2:-8443}"
PY="python"
if [ -x "C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe" ]; then PY="C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe"; fi
"$PY" "$HERE/gen_w12_media.py"
"$PY" "$HERE/gen_w12_manifests.py" --ip "$IP" --port "$PORT"
echo "start server: $PY $HERE/../w11/manifest_server.py --port $PORT --root $HERE/serve --cert $HERE/../w11/certs/server.crt --key $HERE/../w11/certs/server.key"
