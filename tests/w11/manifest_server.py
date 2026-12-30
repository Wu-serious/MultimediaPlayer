#!/usr/bin/env python3
"""W11 本地 HTTPS 资源清单/固件测试服务器（仅测试用，标准库实现）。

用法：
  python manifest_server.py --port 8443
  python manifest_server.py --port 8443 --root ../w12/serve   # 指定静态根目录（W12 测试）
  python manifest_server.py --port 8443 --cert certs/server.crt --key certs/server.key

路由：
  GET /manifest.json       返回 serve/cases/<active>.json（active 由 set_case.py 写入 serve/active.txt，默认 valid）
  GET /cases/<name>.json   直接返回指定用例
  GET /firmware_b.bin      返回待 OTA 固件 B
  GET /media/<file>        返回任意测试媒体文件（可选）
  W13 故障注入（仅本地测试）：
    GET /fault/abort/<file>?bytes=N   发 N 字节后直接断开连接（模拟断网/截断，默认 N=总长一半）
    GET /fault/stall/<file>           连接建立后不发任何数据直接挂起（模拟服务器无响应）
    GET /fault/slow/<file>?bps=65536  按指定速率缓慢发送（模拟弱网，供取消测试）
文本中的 {HOST} 会替换为请求 Host 头（例如 192.168.1.20:8443），便于生成清单 URL。
"""
import argparse
import os
import socket
import ssl
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.abspath(__file__))
SERVE = os.path.join(ROOT, "serve")
CERT = os.path.join(ROOT, "certs", "server.crt")
KEY = os.path.join(ROOT, "certs", "server.key")


def read_active(root=None):
    p = os.path.join(root or SERVE, "active.txt")
    try:
        with open(p, "r", encoding="utf-8") as f:
            name = f.read().strip()
        return name or "valid"
    except OSError:
        return "valid"


def safe_join(base, rel):
    p = os.path.normpath(os.path.join(base, rel))
    if not p.startswith(os.path.normpath(base)):
        return None
    return p


class Handler(BaseHTTPRequestHandler):
    server_version = "W11Test/1.0"

    def log_message(self, fmt, *args):
        sys.stdout.write("[HTTPS] %s %s\n" % (self.address_string(), fmt % args))
        sys.stdout.flush()

    def send_bytes(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def fault_headers(self, length):
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(length))
        self.end_headers()

    def fault_file(self, rel, mode):
        """W13 故障注入：rel 相对 root（不含前导 /）；mode ∈ abort/stall/slow"""
        root = getattr(self.server, "root", SERVE)
        full = safe_join(root, rel.lstrip("/"))
        if not full or not os.path.isfile(full):
            sys.stdout.write("[FAULT] MISS %s (root=%s)\n" % (rel, root))
            sys.stdout.flush()
            self.send_bytes(404, b"not found\n", "text/plain")
            return
        data = open(full, "rb").read()
        qs = {}
        if "?" in self.path:
            for p in self.path.split("?", 1)[1].split("&"):
                if "=" in p:
                    k, v = p.split("=", 1)
                    qs[k] = v
        sys.stdout.write("[FAULT] %s %s full=%s (%d bytes)\n" % (mode, rel, full, len(data)))
        sys.stdout.flush()
        if mode == "stall":
            self.fault_headers(len(data))
            # 挂起不发送任何数据，等客户端超时/取消（连接由对端关闭）
            try:
                while True:
                    pass
            except Exception:
                pass
            return
        if mode == "abort":
            n = int(qs.get("bytes", len(data) // 2))
            n = max(0, min(n, len(data)))
            self.fault_headers(len(data))
            self.wfile.write(data[:n])
            self.wfile.flush()
            # 直接断开：不发送剩余数据，也不 FIN（模拟网络中断）
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except Exception:
                pass
            self.close_connection = True
            return
        if mode == "slow":
            bps = int(qs.get("bps", 65536))
            chunk = max(1024, bps // 8)
            self.fault_headers(len(data))
            for i in range(0, len(data), chunk):
                try:
                    self.wfile.write(data[i:i + chunk])
                    self.wfile.flush()
                except Exception:
                    sys.stdout.write("[FAULT] slow client gone %s\n" % rel)
                    sys.stdout.flush()
                    return
                time.sleep(chunk / float(bps))
            return

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        name = None
        if path.startswith("/fault/"):
            parts = [p for p in path.split("/") if p]
            # /fault/<mode>/<file...>
            if len(parts) >= 3 and parts[1] in ("abort", "stall", "slow"):
                self.fault_file("/".join(parts[2:]), parts[1])
            else:
                self.send_bytes(404, b"bad fault path\n", "text/plain")
            return
        if path in ("/", "/index.html"):
            body = ("W11 test server\n"
                    "  /manifest.json -> active case (serve/active.txt)\n"
                    "  /cases/<name>.json\n"
                    "  /firmware_b.bin\n").encode("utf-8")
            self.send_bytes(200, body, "text/plain; charset=utf-8")
            return
        root = getattr(self.server, "root", SERVE)
        if path == "/manifest.json":
            name = read_active(root)
            rel = os.path.join("cases", name if name.endswith(".json") else name + ".json")
        elif path.startswith("/cases/"):
            rel = path.lstrip("/")
        elif path == "/firmware_b.bin":
            rel = "firmware_b.bin"
        elif path.startswith("/media/"):
            rel = path.lstrip("/")
        else:
            self.send_bytes(404, b"not found\n", "text/plain")
            return
        full = safe_join(root, rel)
        if not full or not os.path.isfile(full):
            sys.stdout.write("[HTTPS] MISS %s (case=%s)\n" % (path, name or "-"))
            sys.stdout.flush()
            self.send_bytes(404, b"not found\n", "text/plain")
            return
        with open(full, "rb") as f:
            data = f.read()
        if path.endswith(".json") or path.endswith(".txt"):
            host = self.headers.get("Host", "")
            text = data.decode("utf-8").replace("{HOST}", host)
            data = text.encode("utf-8")
            ctype = "application/json; charset=utf-8"
        else:
            ctype = "application/octet-stream"
        sys.stdout.write("[HTTPS] GET %s -> 200 %d bytes (case=%s host=%s)\n" % (
            path, len(data), name or "-", self.headers.get("Host", "")))
        sys.stdout.flush()
        self.send_bytes(200, data, ctype)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--cert", default=CERT)
    ap.add_argument("--key", default=KEY)
    ap.add_argument("--root", default=SERVE, help="静态根目录（默认 tests/w11/serve）")
    args = ap.parse_args()
    if not os.path.isfile(args.cert) or not os.path.isfile(args.key):
        sys.stderr.write("缺少证书，请先运行: bash gen_cert.sh <PC局域网IP>\n")
        sys.exit(1)
    httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    httpd.root = os.path.abspath(args.root)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(args.cert, args.key)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    sys.stdout.write("[HTTPS] listening https://%s:%d  root=%s active=%s\n" % (
        args.host, args.port, httpd.root, read_active(httpd.root)))
    sys.stdout.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
