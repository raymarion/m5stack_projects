#!/usr/bin/env python3
"""Compile CoreS3 sketches and receive DeskPet build and voice traffic over Wi-Fi."""

import argparse
from collections import deque
from contextlib import ExitStack
import fcntl
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from importlib.util import find_spec
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unicodedata

from voice_todo import MAX_AUDIO_BYTES, MIN_AUDIO_BYTES, SAMPLE_BYTES, VoiceInbox
from device_console import DevicePresence, dashboard_server, discovery_server, run_in_background
from codex_tasks import CodexTasks


ROOT = Path(__file__).resolve().parents[1]
FQBN = "m5stack:esp32:m5stack_cores3:USBMode=hwcdc,CDCOnBoot=cdc"
CARDPUTER_FQBN = (
    "m5stack:esp32:m5stack_cardputer:USBMode=hwcdc,CDCOnBoot=cdc,"
    "FlashSize=8M,PartitionScheme=default_8MB"
)
DEFAULT_STATE = Path.home() / "Library" / "Application Support" / "DeskPet" / "build.status"
DEFAULT_TODOS = DEFAULT_STATE.with_name("todos.sqlite3")
DEFAULT_TOKEN_FILE = DEFAULT_STATE.with_name("pairing-token")
PREFIX = b"DESKPET/1\t"
REASON_LENGTH = 176
ANSI = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
DIAGNOSTIC = re.compile(r"\berror:|undefined reference", re.IGNORECASE)
SOURCE_LOCATION = re.compile(r"^(.+?):(\d+(?::\d+)?):\s*(.*)$")


def packet(status, reason=""):
    text = status if not reason else f"{status}\t{reason}"
    return PREFIX + text.encode("ascii")


class BuildState:
    def __init__(self, path):
        self.path = path
        self.path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)

    def lock_file(self):
        return self.path.with_name(self.path.name + ".lock").open("a+b")

    def read(self):
        try:
            return self.path.read_bytes()
        except FileNotFoundError:
            return packet("WAITING")

    def snapshot(self):
        result = self.read()
        if result != packet("RUNNING"):
            return result
        with self.lock_file() as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                return result
            # Re-read under the lock in case the build just published its result.
            result = self.read()
            if result == packet("RUNNING"):
                return packet("FAILED", "Build process exited before publishing its result")
            return result

    def publish(self, result):
        temporary = tempfile.NamedTemporaryFile(dir=self.path.parent, delete=False)
        temporary_path = Path(temporary.name)
        try:
            with temporary:
                temporary.write(result)
            temporary_path.replace(self.path)
        finally:
            temporary_path.unlink(missing_ok=True)


def serve(args, state):
    token = args.token_file.read_text().strip() if args.token_file else os.environ.get("DESKPET_STATUS_TOKEN", "")
    if not re.fullmatch(r"[A-Za-z0-9_-]{16,128}", token):
        raise ValueError("Set DESKPET_STATUS_TOKEN to 16-128 letters, digits, underscores or hyphens")
    authorization = f"Bearer {token}".encode("ascii")
    presence = DevicePresence()
    inbox = None
    if args.voice_model is not None:
        model = args.voice_model.expanduser().resolve()
        if not all((model / name).is_file() for name in ("model.bin", "config.json", "tokenizer.json", "vocabulary.txt")):
            raise ValueError(f"Incomplete faster-whisper model directory: {model}")
        if find_spec("faster_whisper") is None:
            raise ValueError("Install faster-whisper in the Python environment used to start the service")
        transcriber = [sys.executable, str(ROOT / "tools" / "transcribe.py"), str(model)]
        inbox = VoiceInbox(args.todo_db, transcriber, args.voice_locale)

    class StatusHandler(BaseHTTPRequestHandler):
        def setup(self):
            self.request.settimeout(3)
            super().setup()

        def log_message(self, *_):
            pass  # Polls should not flood the console.

        def may_read(self, route):
            if self.path != route:
                self.send_error(404)
                return False
            provided = self.headers.get("Authorization", "").encode("latin-1")
            if not hmac.compare_digest(authorization, provided):
                self.send_error(401)
                return False
            return True

        def respond(self, status, result):
            self.send_response(status)
            self.send_header("Content-Type", "text/plain; charset=us-ascii")
            self.send_header("Content-Length", str(len(result)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(result)

        def do_GET(self):
            if self.path == "/presence":
                if not self.may_read("/presence"):
                    return
                device = self.headers.get("X-DeskPet-Device", "")
                if not presence.touch(device, self.client_address[0]):
                    self.send_error(400)
                    return
                self.send_response(204)
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                return
            if not self.may_read("/status"):
                return
            try:
                result = state.snapshot()
            except OSError:
                self.send_error(503)
                return
            self.respond(200, result)
            presence.touch(self.headers.get("X-DeskPet-Device", ""), self.client_address[0])

        def do_POST(self):
            if not self.may_read("/voice"):
                return
            if inbox is None:
                self.respond(501, packet("NO_TRANSCRIBER"))
                return
            recording_id = self.headers.get("X-DeskPet-Recording", "")
            length = self.headers.get("Content-Length", "")
            if (not re.fullmatch(r"[0-9a-f]{32}", recording_id) or
                not re.fullmatch(r"[0-9]{1,6}", length) or
                self.headers.get("Content-Type") != "application/octet-stream"):
                self.respond(400, packet("INVALID_AUDIO"))
                return
            length = int(length)
            if not MIN_AUDIO_BYTES <= length <= MAX_AUDIO_BYTES or length % SAMPLE_BYTES:
                self.respond(400, packet("INVALID_AUDIO"))
                return
            try:
                audio = self.rfile.read(length)
                if len(audio) != length:
                    self.respond(400, packet("INVALID_AUDIO"))
                    return
                status, result = inbox.save(recording_id, audio)
            except subprocess.CalledProcessError as error:
                print(f"[DeskPet] Local transcriber exited with status {error.returncode}", file=sys.stderr)
                status, result = 503, "RETRY"
            except (OSError, subprocess.TimeoutExpired, sqlite3.Error) as error:
                print(f"[DeskPet] Voice processing failed ({type(error).__name__})", file=sys.stderr)
                status, result = 503, "RETRY"
            self.respond(status, packet(result))

    with ExitStack() as stack:
        server = stack.enter_context(ThreadingHTTPServer((args.bind, args.port), StatusHandler))
        if args.discover:
            finder = stack.enter_context(discovery_server(server.server_address, token.encode("ascii")))
            stack.callback(run_in_background(finder))
        if args.dashboard_port is not None:
            projects = [ROOT] if (ROOT / ".git").exists() else []
            codex = CodexTasks([*projects, *args.codex_project], args.codex_bin)
            dashboard = stack.enter_context(
                dashboard_server(args.dashboard_port, presence, args.todo_db, inbox is not None, codex)
            )
            stack.callback(run_in_background(dashboard))
            print(f"[DeskPet] Dashboard http://127.0.0.1:{dashboard.server_port}/", flush=True)
        print(f"[DeskPet] Serving http://{args.bind}:{server.server_port}/status", flush=True)
        server.serve_forever()


def build_command(args):
    ide_cli = Path("/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli")
    cli = shutil.which("arduino-cli") or (str(ide_cli) if ide_cli.is_file() else "arduino-cli")
    command = [cli]
    config = args.config_file or Path.home() / ".arduinoIDE" / "arduino-cli.yaml"
    if args.config_file or config.is_file():
        command.extend(["--config-file", str(config)])
    fqbn, default_sketch = (CARDPUTER_FQBN, "CardputerConsole") if args.board == "cardputer" else (FQBN, "DeskPet")
    command.extend(["compile", "--fqbn", fqbn, "--library", str(ROOT / "libraries" / "DeskPetBuildStatus")])
    if args.build_path:
        command.extend(["--build-path", str(args.build_path)])
    return command + [str(args.sketch or ROOT / default_sketch)]


def printable_reason(message):
    text = " ".join(ANSI.sub("", message).split())
    location = SOURCE_LOCATION.match(text)
    if location:
        filename, line, detail = location.groups()
        text = f"{Path(filename).name}:{line}: {detail}"
    ascii_text = unicodedata.normalize("NFKD", text).encode("ascii", "replace").decode("ascii")
    if len(ascii_text) > REASON_LENGTH:
        return ascii_text[:REASON_LENGTH - 3] + "..."
    return ascii_text


def run_build(command):
    tail = deque(maxlen=8)
    diagnostic = None
    try:
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              encoding="utf-8", errors="replace") as process:
            try:
                for line in process.stdout:
                    print(line, end="", flush=True)
                    cleaned = ANSI.sub("", line).strip()
                    if cleaned:
                        tail.append(cleaned)
                        if diagnostic is None and DIAGNOSTIC.search(cleaned):
                            diagnostic = cleaned
                code = process.wait()
            except KeyboardInterrupt:
                if process.poll() is None:
                    process.terminate()
                return 130, "Build interrupted on the Mac"
    except OSError as error:
        print(f"[DeskPet] Could not start build: {error}", file=sys.stderr)
        return 127, printable_reason(f"Could not start build: {error}")

    if code == 0:
        return 0, ""
    generic = re.compile(r"^exit status \d+$|^error during build: exit status \d+$", re.IGNORECASE)
    summary = next((line for line in reversed(tail) if not generic.match(line)), "")
    reason = diagnostic or f"Exit {code}" + (f": {summary}" if summary else "")
    return (code if code > 0 else 128 - code), printable_reason(reason)


def compile_and_publish(args):
    command = build_command(args)
    if args.dry_run:
        print(f"[DeskPet preview] {packet('RUNNING').decode('ascii')}", flush=True)
        code, reason = run_build(command)
        result = packet("SUCCESS" if code == 0 else "FAILED", reason).decode("ascii")
        print(f"[DeskPet preview] {result}", flush=True)
        return code

    state = BuildState(args.state_file)
    with state.lock_file() as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print("[DeskPet] Another build is already reporting to this status file", file=sys.stderr)
            return 1
        state.publish(packet("RUNNING"))
        code, reason = run_build(command)
        status = "SUCCESS" if code == 0 else "FAILED"
        state.publish(packet(status, reason))
    print(f"[DeskPet] {status} saved", flush=True)
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    server = modes.add_parser("serve", help="Serve the latest status on the Mac")
    server.add_argument("--bind", default="127.0.0.1", help="Mac LAN IP (default: loopback only)")
    server.add_argument("--port", type=int, default=8765)
    server.add_argument("--discover", action="store_true", help="Respond to paired devices looking for this server on the LAN")
    server.add_argument("--dashboard-port", type=int, help="Serve the dashboard on this Mac at 127.0.0.1")
    server.add_argument("--codex-project", action="append", type=Path, default=[],
                        help="Add a Git checkout to the dashboard project list")
    server.add_argument("--codex-bin", type=Path, help="Override the local Codex CLI executable")
    server.add_argument("--token-file", type=Path, help="Read the pairing token from a local file")
    server.add_argument("--voice-model", type=Path, help="Enable voice with a local faster-whisper model directory")
    server.add_argument("--voice-locale", default="zh-CN", help="Transcription locale")
    server.add_argument("--todo-db", type=Path, default=DEFAULT_TODOS, help="Local SQLite inbox")
    build = modes.add_parser("build", help="Compile on the Mac and save the status")
    build.add_argument("--dry-run", action="store_true", help="Compile and preview status without saving it")
    build.add_argument("--board", choices=("cores3", "cardputer"), default="cores3", help="Target board (default: cores3)")
    build.add_argument("--sketch", type=Path, help="Override the default sketch for the selected board")
    build.add_argument("--config-file", type=Path, help="Arduino CLI config override")
    build.add_argument("--build-path", type=Path, help="Arduino CLI build directory override")
    for mode in (server, build):
        mode.add_argument("--state-file", type=Path, default=DEFAULT_STATE, help="Shared build status file")

    arguments = sys.argv[1:]
    if arguments[:1] == ["--dry-run"]:
        arguments.insert(0, "build")
    args = parser.parse_args(arguments)
    try:
        if args.mode == "serve":
            serve(args, BuildState(args.state_file))
            return 0
        return compile_and_publish(args)
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError, sqlite3.Error) as error:
        print(f"[DeskPet] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
