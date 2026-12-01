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
from urllib.parse import parse_qs, urlsplit

from codex_markdown import read_project_file, render_markdown
from codex_tasks import CodexInputError, MAX_PROMPT


DISCOVER = re.compile(rb"DESKPET-DISCOVER/1 ([0-9a-f]{32})")
HOST_PREFIX = b"DESKPET-HOST/1 "
DEVICE_ID = re.compile(r"cores3-[0-9a-f]{12}")
ONLINE_SECONDS = 8
RECORD_ID = re.compile(r"[0-9a-f]{32}")
JOB_LABELS = {"running": "正在运行", "finished": "已完成", "failed": "执行失败"}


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


def page(title, content, refresh=None):
    refresh_tag = f'<meta http-equiv="refresh" content="{refresh}">' if refresh else ""
    return f"""<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
{refresh_tag}<title>{escape(title)}</title>
<style>
body{{margin:0;background:#eef4f2;color:#182b27;font:1rem/1.5 system-ui,sans-serif}}
main{{max-width:58rem;padding:2rem 1.25rem;margin:auto}}h1{{margin-bottom:.25rem}}h2{{margin-top:0}}
section{{overflow:auto;background:#fff;border:1px solid #d6e4df;border-radius:.75rem;margin:1.2rem 0;padding:1.25rem}}
table{{border-collapse:collapse;width:100%;text-align:left}}th,td{{padding:.55rem;border-bottom:1px solid #e5eeeb}}
ol{{padding-left:1.5rem}}li{{margin-bottom:1rem}}li p{{margin:.15rem 0;white-space:pre-wrap;overflow-wrap:anywhere}}
time{{color:#526760;font-size:.9rem}}a{{color:#1a6151}}a:focus-visible,button:focus-visible{{outline:2px solid #176451;outline-offset:3px}}
.send,button{{display:inline-block;background:#e4f1ec;color:#174b3d;border:1px solid #bad8cc;border-radius:.4rem;padding:.35rem .7rem;text-decoration:none;font:inherit}}
button{{background:#176451;color:#fff;cursor:pointer}}
label{{display:block;margin:1rem 0 .25rem}}textarea,select{{font:inherit;box-sizing:border-box;width:100%;padding:.6rem;border:1px solid #93aea3;border-radius:.35rem}}
textarea{{min-height:10rem;resize:vertical}}pre{{white-space:pre-wrap;overflow-wrap:anywhere}}
.markdown pre,.source{{background:#eef4f2;border-radius:.4rem;padding:.8rem;overflow:auto;white-space:pre}}
.markdown h2,.markdown h3{{margin-top:1rem}}.markdown a{{overflow-wrap:anywhere}}
.source a{{display:inline-block;min-width:3.5em;text-align:right;margin-right:1em;color:#526760}}
.source span:target{{background:#ffedb5}}
</style></head><body><main>{content}</main></body></html>""".encode("utf-8")


def read_todos(database, recording_id=None):
    if not database.is_file():
        return []
    with closing(sqlite3.connect(database.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        if recording_id:
            return db.execute(
                "SELECT recording_id,saved_at,text FROM todos WHERE recording_id=?", (recording_id,)
            ).fetchall()
        return db.execute("SELECT recording_id,saved_at,text FROM todos ORDER BY saved_at DESC LIMIT 50").fetchall()


def dashboard_html(presence, database, voice_enabled, codex):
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
    todo_rows = []
    for recording_id, saved_at, text in read_todos(database):
        try:
            display_time = local_time(datetime.fromisoformat(saved_at))
        except ValueError:
            display_time = escape(saved_at)
        action = ""
        if codex.available and RECORD_ID.fullmatch(recording_id):
            action = f'<a class="send" href="/codex/review?id={recording_id}">发给 Codex</a>'
        todo_rows.append(f"<li><time>{display_time}</time><p>{escape(text)}</p>{action}</li>")
    todo_list = "<ol>" + "".join(todo_rows) + "</ol>" if todo_rows else "<p>还没有待办。</p>"
    voice = "语音转写已启用" if voice_enabled else "语音转写未启用"
    recent = "".join(
        f'<li><a href="/codex/jobs/{job_id}">{escape(job.project.name)} · {JOB_LABELS[job.state]}</a></li>'
        for job_id, job in codex.recent()
    )
    tasks = f"<section><h2>最近的 Codex 任务</h2><ul>{recent}</ul></section>" if recent else ""
    return page("DeskPet", f"""<h1>DeskPet</h1><p>Mac 服务在运行 · {voice}</p>
<section><h2>设备</h2>{devices}</section><section><h2>最近 50 条待办</h2>{todo_list}</section>{tasks}""", refresh=5)


def review_html(text, projects, form_id):
    items = "".join(
        f'<option value="{index}">{escape(str(project))}</option>'
        for index, project in enumerate(projects)
    )
    return page("确认发送给 Codex", f"""<p><a href="/">返回待办</a></p><h1>确认发送给 Codex</h1>
<section><form method="post" action="/codex/send">
<input type="hidden" name="form" value="{form_id}">
<label for="prompt">转写内容</label>
<textarea id="prompt" name="prompt" maxlength="{MAX_PROMPT}" required>
{escape(text)}</textarea>
<label for="project">目标项目</label>
<select id="project" name="project" required><option value="">请选择项目</option>{items}</select>
<p>确认后会在所选项目启动一个新的 Codex 任务，任务可修改项目文件。</p>
<button type="submit">确认发送</button>
</form></section>""")


def job_html(job_id, job):
    output = ""
    if job.output:
        if job.state == "finished":
            output = '<article class="markdown">' + render_markdown(job.output, job_id, job.project) + "</article>"
        else:
            output = f"<pre>{escape(job.output)}</pre>"
    return page("Codex 任务", f"""<p><a href="/">返回待办</a></p><h1>Codex 任务</h1>
<section><h2>{JOB_LABELS[job.state]}</h2><p>{escape(str(job.project))}</p>{output}</section>""",
                refresh=3 if job.state == "running" else None)


def source_html(job_id, name, text):
    lines = "\n".join(
        f'<span id="L{number}"><a href="#L{number}">{number}</a>{escape(line)}</span>'
        for number, line in enumerate(text.splitlines(), 1)
    )
    return page(name, f'<p><a href="/codex/jobs/{job_id}">返回任务结果</a></p>'
                      f'<h1>{escape(name)}</h1><pre class="source">{lines}</pre>')


def dashboard_server(port, presence, database, voice_enabled, codex):
    class Dashboard(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def setup(self):
            self.request.settimeout(3)
            super().setup()

        def local_host(self):
            port = self.server.server_port
            return self.headers.get("Host") in (f"127.0.0.1:{port}", f"localhost:{port}")

        def html(self, status, body):
            self.send_response(status)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            # no-referrer also suppresses Origin on native form submissions.
            self.send_header("Referrer-Policy", "same-origin")
            self.send_header("Content-Security-Policy",
                             "default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'; "
                             "form-action 'self'; base-uri 'none'")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if not self.local_host():
                self.send_error(403)
                return
            url = urlsplit(self.path)
            try:
                if url.path == "/":
                    body = dashboard_html(presence, database, voice_enabled, codex)
                elif url.path == "/codex/review" and codex.available:
                    recording_id = parse_qs(url.query).get("id", [""])[0]
                    todos = read_todos(database, recording_id) if RECORD_ID.fullmatch(recording_id) else []
                    if not todos:
                        self.send_error(404)
                        return
                    body = review_html(todos[0][2], codex.projects, codex.review())
                elif url.path.startswith("/codex/jobs/"):
                    job_id, _, action = url.path.removeprefix("/codex/jobs/").partition("/")
                    job = codex.job(job_id) if RECORD_ID.fullmatch(job_id) else None
                    if job is None or action not in ("", "file"):
                        self.send_error(404)
                        return
                    if action == "file":
                        name = parse_qs(url.query).get("path", [""])[0]
                        source = read_project_file(job.project, name)
                        if source is None:
                            self.send_error(404)
                            return
                        body = source_html(job_id, *source)
                    else:
                        body = job_html(job_id, job)
                else:
                    self.send_error(404)
                    return
            except sqlite3.Error:
                self.send_error(503, "Todo database unavailable")
                return
            self.html(200, body)

        def do_POST(self):
            if not self.local_host() or self.headers.get("Origin") != f"http://{self.headers.get('Host')}":
                self.send_error(403)
                return
            if self.path != "/codex/send":
                self.send_error(404)
                return
            if self.headers.get_content_type() != "application/x-www-form-urlencoded":
                self.send_error(415)
                return
            length = self.headers.get("Content-Length", "")
            if not re.fullmatch(r"[0-9]{1,6}", length) or not 0 < int(length) <= 104000:
                self.send_error(400)
                return
            try:
                fields = parse_qs(self.rfile.read(int(length)).decode("utf-8"), max_num_fields=3)
                form_id, = fields.get("form", [])
                project, = fields.get("project", [])
                prompt, = fields.get("prompt", [])
                if not RECORD_ID.fullmatch(form_id) or not re.fullmatch(r"[0-9]{1,6}", project):
                    raise ValueError()
                codex.send(form_id, int(project), prompt)
            except (ValueError, RuntimeError) as error:
                message = str(error) if isinstance(error, (CodexInputError, RuntimeError)) else (
                    "表单有误，请返回待办重新确认。"
                )
                self.html(409 if isinstance(error, RuntimeError) else 400,
                          page("发送失败", f'<h1>发送失败</h1><p>{escape(message)}</p><a href="/">返回待办</a>'))
                return
            self.send_response(303)
            self.send_header("Location", f"/codex/jobs/{form_id}")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()

    return ThreadingHTTPServer(("127.0.0.1", port), Dashboard)
