#!/usr/bin/env python3
"""Prepare or enable the DeskPet user service on macOS."""

import argparse
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

from build_pet import DEFAULT_TOKEN_FILE, ROOT
from codex_tasks import git_projects


LABEL = "local.deskpet.service"
SUPPORT = DEFAULT_TOKEN_FILE.parent
AGENT = Path.home() / "Library" / "LaunchAgents" / f"{LABEL}.plist"
MODEL_FILES = ("model.bin", "config.json", "tokenizer.json", "vocabulary.txt")


def has_model(path):
    return all((path / filename).is_file() for filename in MODEL_FILES)


def default_model():
    cache = Path(os.environ.get("HF_HOME", Path.home() / ".cache" / "huggingface"))
    snapshots = cache / "hub" / "models--Systran--faster-whisper-small" / "snapshots"
    return max((path for path in snapshots.glob("*") if has_model(path)),
               key=lambda path: path.stat().st_mtime, default=None)


def definition(python, model, token_file, projects=()):
    log = str(SUPPORT / "login-service.log")
    return {
        "Label": LABEL,
        "ProgramArguments": [
            str(python), "-u", str(ROOT / "tools" / "build_pet.py"), "serve",
            "--bind", "0.0.0.0", "--discover", "--dashboard-port", "8766",
            "--voice-model", str(model), "--voice-locale", "zh-CN",
            "--token-file", str(token_file),
            *[argument for project in projects for argument in ("--codex-project", str(project))],
        ],
        "WorkingDirectory": str(ROOT),
        "RunAtLoad": True,
        "KeepAlive": True,
        "ThrottleInterval": 10,
        "StandardOutPath": log,
        "StandardErrorPath": log,
    }


def write_agent(contents):
    AGENT.parent.mkdir(parents=True, exist_ok=True)
    temp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=AGENT.parent, delete=False) as temporary:
            temp_path = Path(temporary.name)
            temporary.write(contents)
        temp_path.replace(AGENT)
    finally:
        if temp_path:
            temp_path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--python", type=Path, default=SUPPORT / "voice-env" / "bin" / "python")
    parser.add_argument("--model", type=Path)
    parser.add_argument("--token-file", type=Path, default=DEFAULT_TOKEN_FILE)
    parser.add_argument("--codex-project", action="append", type=Path, default=[],
                        help="Add a Git checkout to the dashboard project list")
    parser.add_argument("--enable", action="store_true", help="Install and load the user LaunchAgent")
    args = parser.parse_args()
    python = args.python.expanduser().absolute()
    model = args.model.expanduser().resolve() if args.model else default_model()
    token_file = args.token_file.expanduser().resolve()
    if not python.is_file() or not os.access(python, os.X_OK):
        parser.error(f"Voice Python is unavailable: {python}")
    if model is None or not has_model(model):
        parser.error("Provide the local faster-whisper model directory with --model")
    if not token_file.is_file() or not re.fullmatch(r"[A-Za-z0-9_-]{16,128}", token_file.read_text().strip()):
        parser.error("Provide the existing pairing token file with --token-file")

    try:
        projects = git_projects(args.codex_project)
    except ValueError as error:
        parser.error(str(error))
    contents = plistlib.dumps(definition(python, model, token_file, projects))
    if not args.enable:
        sys.stdout.buffer.write(contents)
        return
    if sys.platform != "darwin":
        parser.error("--enable requires macOS")

    domain = f"gui/{os.getuid()}"
    target = f"{domain}/{LABEL}"
    loaded = subprocess.run(["launchctl", "print", target], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL).returncode == 0
    if not loaded:
        listeners = subprocess.run(
            ["/usr/sbin/lsof", "-nP", "-iTCP:8765", "-iTCP:8766", "-sTCP:LISTEN", "-t"],
            capture_output=True, text=True, check=False,
        ).stdout.strip()
        if listeners:
            parser.error("Stop the existing DeskPet service or other listener on TCP 8765/8766, then retry")
    else:
        subprocess.run(["launchctl", "bootout", target], check=True)
    SUPPORT.mkdir(mode=0o700, parents=True, exist_ok=True)
    write_agent(contents)
    subprocess.run(["launchctl", "bootstrap", domain, str(AGENT)], check=True)
    print("DeskPet starts after Mac login. Dashboard: http://127.0.0.1:8766/")


if __name__ == "__main__":
    main()
