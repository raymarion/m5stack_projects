"""Local DeskPet dashboard and authenticated LAN discovery."""

from contextlib import closing
from datetime import datetime
from html import escape
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import hmac
import re
import socket
import socketserver
import sqlite3
from threading import Lock, Thread
from time import monotonic, time


DISCOVER = re.compile(rb"DESKPET-DISCOVER/1 ([0-9a-f]{32})")
HOST_PREFIX = b"DESKPET-HOST/1 "
DEVICE_ID = re.compile(r"cores3-[0-9a-f]{12}")
ONLINE_SECONDS = 8


class DevicePresence:
    def __init__(self):
        self.devices = {}
        self.lock = Lock()

    def touch(self, device, address):
        if not DEVICE_ID.fullmatch(device):
            return False
        with self.lock:
            self.devices[device] = (address, time(), monotonic())
        return True

    def snapshot(self):
        with self.lock:
            return sorted(self.devices.items())


def run_in_background(server):
    worker = Thread(target=server.serve_forever, kwargs={"poll_interval": 0.2}, daemon=True)
    worker.start()

    def stop():
        server.shutdown()
        worker.join()

    return stop


def discovery_server(address, token):
    class Discovery(socketserver.BaseRequestHandler):
        def handle(self):
            data, sock = self.request
            match = DISCOVER.fullmatch(data)
            if not match:
                return
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
                route.connect(self.client_address)
                address = route.getsockname()[0].encode("ascii")
            reply = HOST_PREFIX + match[1]
            signature = hmac.digest(token, reply + b" " + address, "sha256").hex().encode("ascii")
            sock.sendto(reply + b" " + signature, self.client_address)

    return socketserver.UDPServer(address, Discovery)


def local_time(value):
    return value.astimezone().strftime("%Y-%m-%d %H:%M:%S")


def dashboard_html(presence, database, voice_enabled):
    device_rows = []
    for device, (address, seen_at, tick) in presence.snapshot():
        online = monotonic() - tick < ONLINE_SECONDS
        device_rows.append(
            f"<tr><td>{escape(device)}</td><td>{'在线' if online else '离线'}</td>"
            f"<td>{escape(address)}</td><td>{local_time(datetime.fromtimestamp(seen_at))}</td></tr>"
        )
    devices = (
        "<table><thead><tr><th>设备</th><th>状态</th><th>IP</th><th>最后在线</th></tr></thead><tbody>"
        + "".join(device_rows) + "</tbody></table>" if device_rows else "<p>尚未收到设备连接。</p>"
    )
    todos = []
    if database.is_file():
        with closing(sqlite3.connect(database.resolve().as_uri() + "?mode=ro", uri=True)) as db:
            todos = db.execute("SELECT saved_at,text FROM todos ORDER BY saved_at DESC LIMIT 50").fetchall()
    todo_rows = []
    for saved_at, text in todos:
        try:
            display_time = local_time(datetime.fromisoformat(saved_at))
        except ValueError:
            display_time = escape(saved_at)
        todo_rows.append(f"<li><time>{display_time}</time><p>{escape(text)}</p></li>")
    todo_list = "<ol>" + "".join(todo_rows) + "</ol>" if todo_rows else "<p>还没有待办。</p>"
    voice = "语音转写已启用" if voice_enabled else "语音转写未启用"
    return f"""<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="refresh" content="5"><title>DeskPet</title>
<style>
body{{margin:0;background:#eef4f2;color:#182b27;font:1rem/1.5 system-ui,sans-serif}}
main{{max-width:58rem;padding:2rem 1.25rem;margin:auto}}h1{{margin-bottom:.25rem}}h2{{margin-top:0}}
section{{overflow:auto;background:#fff;border:1px solid #d6e4df;border-radius:.75rem;margin:1.2rem 0;padding:1.25rem}}
table{{border-collapse:collapse;width:100%;text-align:left}}th,td{{padding:.55rem;border-bottom:1px solid #e5eeeb}}
ol{{padding-left:1.5rem}}li{{margin-bottom:1rem}}li p{{margin:.15rem 0;white-space:pre-wrap;overflow-wrap:anywhere}}
time{{color:#526760;font-size:.9rem}}
</style></head><body><main><h1>DeskPet</h1><p>Mac 服务在运行 · {voice}</p>
<section><h2>设备</h2>{devices}</section><section><h2>最近 50 条待办</h2>{todo_list}</section>
</main></body></html>""".encode("utf-8")


def dashboard_server(port, presence, database, voice_enabled):
    class Dashboard(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def setup(self):
            self.request.settimeout(3)
            super().setup()

        def do_GET(self):
            allowed_hosts = (f"127.0.0.1:{self.server.server_port}", f"localhost:{self.server.server_port}")
            if self.headers.get("Host") not in allowed_hosts:
                self.send_error(403)
                return
            if self.path != "/":
                self.send_error(404)
                return
            try:
                body = dashboard_html(presence, database, voice_enabled)
            except sqlite3.Error:
                self.send_error(503, "Todo database unavailable")
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'")
            self.end_headers()
            self.wfile.write(body)

    return ThreadingHTTPServer(("127.0.0.1", port), Dashboard)
