#!/usr/bin/env bash
# 生成 W11 测试用自签 CA + 带 IP SAN 的服务器证书
# 用法: bash gen_cert.sh <PC局域网IP> [输出目录，默认 tests/w11/certs]
# 把 certs/ca.crt 拷到 SD 卡 /config/ca.pem；服务器用 certs/server.crt + server.key 启动
set -euo pipefail
# Git Bash (MSYS) 下避免把 -subj "/CN=..." 当成路径转换
export MSYS_NO_PATHCONV=1
IP="${1:?usage: bash gen_cert.sh <pc_lan_ip> [outdir]}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${2:-$HERE/certs}"
if command -v cygpath >/dev/null 2>&1; then OUT="$(cygpath -m "$OUT")"; fi
mkdir -p "$OUT"
cat > "$OUT/server.ext" <<EOF
basicConstraints=CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=IP:${IP}
EOF
openssl req -x509 -newkey rsa:2048 -nodes -sha256 \
  -keyout "$OUT/ca.key" -out "$OUT/ca.crt" -days 3650 \
  -subj "/CN=W11 Test CA" \
  -addext "basicConstraints=critical,CA:TRUE" \
  -addext "keyUsage=critical,keyCertSign,cRLSign" >/dev/null 2>&1
openssl req -newkey rsa:2048 -nodes -sha256 \
  -keyout "$OUT/server.key" -out "$OUT/server.csr" \
  -subj "/CN=${IP}" >/dev/null 2>&1
openssl x509 -req -in "$OUT/server.csr" -CA "$OUT/ca.crt" -CAkey "$OUT/ca.key" \
  -CAcreateserial -out "$OUT/server.crt" -days 3650 \
  -extfile "$OUT/server.ext" -sha256 >/dev/null 2>&1
rm -f "$OUT/server.csr" "$OUT/server.ext" "$OUT/ca.srl"
echo "cert generated: ca.crt(->SD /config/ca.pem) server.crt/server.key  SAN=IP:${IP}"
