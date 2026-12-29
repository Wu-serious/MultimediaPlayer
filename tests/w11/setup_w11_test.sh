#!/usr/bin/env bash
# 一键重生成 W11 测试证书、清单用例与 SD 配置目录（PC 局域网 IP 变化后重新运行）
# 用法: bash setup_w11_test.sh <PC局域网IP> [端口，默认8443]
set -euo pipefail
IP="${1:?usage: bash setup_w11_test.sh <pc_lan_ip> [port]}"
PORT="${2:-8443}"
HERE="$(cd "$(dirname "$0")" && pwd)"
PY="python"
if [ -x "C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe" ]; then PY="C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe"; fi
bash "$HERE/gen_cert.sh" "$IP"
"$PY" "$HERE/gen_w11_manifests.py" --ip "$IP" --port "$PORT" --fw-version 0.6.1-w11
mkdir -p "$HERE/sd_config"
cp "$HERE/certs/ca.crt" "$HERE/sd_config/ca.pem"
printf 'https://%s:%s/manifest.json\n' "$IP" "$PORT" > "$HERE/sd_config/online.txt"
echo "sd_config ready -> copy sd_config/online.txt and ca.pem to SD /config/"
