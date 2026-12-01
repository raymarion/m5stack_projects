"""Run explicitly confirmed DeskPet prompts with the local Codex CLI."""

from pathlib import Path
from collections import OrderedDict
from dataclasses import dataclass
import os
import secrets
import shutil
import signal
import subprocess
import tempfile
from threading import Lock, Thread
from time import monotonic


BUNDLED_CODEX = Path("/Applications/ChatGPT.app/Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex")
MAX_PROMPT = 8000
REVIEW_SECONDS = 1800
MAX_REVIEWS = 128
MAX_JOBS = 30
MAX_OUTPUT = 32768
RUN_SECONDS = 900


class CodexInputError(ValueError):
    pass


def find_codex():
    found = shutil.which("codex")
    if found:
        return Path(found)
    return BUNDLED_CODEX if os.access(BUNDLED_CODEX, os.X_OK) else None


def git_projects(paths):
    projects = []
    for path in paths:
        root = path.expanduser().resolve()
        if not root.is_dir() or not (root / ".git").exists():
            raise ValueError(f"Codex project must be a Git checkout: {root}")
        if root not in projects:
            projects.append(root)
    return tuple(projects)


@dataclass(frozen=True)
class Job:
    project: Path
    state: str = "running"
    output: str = ""


class CodexTasks:
    def __init__(self, projects, binary=None):
        self.projects = git_projects(projects)
        self.binary = binary.expanduser().absolute() if binary else find_codex()
        self.lock = Lock()
        self.reviews = OrderedDict()
        self.jobs = OrderedDict()
        self.active = None

    @property
    def available(self):
        return bool(self.binary and self.projects)

    def review(self):
        with self.lock:
            form_id = secrets.token_hex(16)
            self.reviews[form_id] = monotonic() + REVIEW_SECONDS
            if len(self.reviews) > MAX_REVIEWS:
                self.reviews.popitem(last=False)
            return form_id

    def job(self, job_id):
        with self.lock:
            return self.jobs.get(job_id)

    def recent(self):
        with self.lock:
            return list(reversed(self.jobs.items()))[:5]

    def send(self, form_id, project_id, prompt):
        with self.lock:
            if form_id in self.jobs:
                return
            if self.reviews.get(form_id, 0) <= monotonic():
                raise CodexInputError("确认页面已过期，请从待办重新打开。")
            if not self.binary:
                raise CodexInputError("Mac 上没有找到 Codex CLI。")
            if self.active:
                raise RuntimeError("已有一个 Codex 任务在运行，请稍后再发送。")
            if not 0 <= project_id < len(self.projects):
                raise CodexInputError("请选择列表里的项目。")
            if not prompt.strip() or len(prompt) > MAX_PROMPT or "\x00" in prompt:
                raise CodexInputError(f"请输入 1 到 {MAX_PROMPT} 个字符。")
            project = self.projects[project_id]
            self.active = form_id
            self.jobs[form_id] = Job(project)
            try:
                Thread(target=self._run, args=(form_id, project, prompt), daemon=True).start()
            except RuntimeError:
                self.jobs.pop(form_id)
                self.active = None
                raise
            self.reviews.pop(form_id)
            if len(self.jobs) > MAX_JOBS:
                self.jobs.popitem(last=False)

    def _run(self, job_id, project, prompt):
        state = "failed"
        output = "Codex 未能启动。请检查 CLI 和项目目录。"
        try:
            with tempfile.TemporaryDirectory(prefix="deskpet-codex-") as work, tempfile.TemporaryFile() as errors:
                result = Path(work) / "reply.txt"
                command = [
                    str(self.binary), "--ask-for-approval", "never", "exec",
                    "--sandbox", "workspace-write", "--cd", str(project),
                    "--output-last-message", str(result), "-",
                ]
                with subprocess.Popen(command, cwd=project, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                      stderr=errors, start_new_session=True) as child:
                    try:
                        child.communicate(prompt.encode("utf-8"), timeout=RUN_SECONDS)
                    except subprocess.TimeoutExpired:
                        try:
                            os.killpg(child.pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                        child.communicate()
                        raise
                    if child.returncode == 0:
                        state = "finished"
                        output = "Codex 已完成。"
                        if result.is_file():
                            with result.open("rb") as response:
                                output = response.read(MAX_OUTPUT).decode("utf-8", errors="replace") or output
                    else:
                        errors.seek(max(0, errors.tell() - 4096))
                        output = errors.read().decode("utf-8", errors="replace").strip() or "Codex 运行失败。"
        except subprocess.TimeoutExpired:
            output = "Codex 任务超时。"
        except OSError:
            pass
        finally:
            with self.lock:
                self.jobs[job_id] = Job(project, state, output)
                self.active = None
