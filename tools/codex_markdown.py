"""Render Codex replies and resolve links to project source files."""

from html import escape
from pathlib import Path
import re
import subprocess
from urllib.parse import urlencode, unquote, urlsplit

try:
    from markdown_it import MarkdownIt
except ImportError:
    MarkdownIt = None


MAX_SOURCE_BYTES = 512 * 1024
FILE_LINE = re.compile(r"^(.+?):([1-9][0-9]{0,8})(?::[1-9][0-9]{0,8})?$")
LINE_FRAGMENT = re.compile(r"L([1-9][0-9]{0,8})(?:-L[1-9][0-9]{0,8})?")
MARKDOWN = (
    MarkdownIt("commonmark", {"html": False}).enable("table").disable("image")
    if MarkdownIt else None
)


def project_path(project, name):
    if not name or "\x00" in name:
        return None
    try:
        relative = (project / name).resolve().relative_to(project)
    except (OSError, RuntimeError, ValueError):
        return None
    if not relative.parts or ".git" in relative.parts:
        return None
    return relative


def link_destination(href, job_id, project):
    try:
        url = urlsplit(href)
    except ValueError:
        return None
    if url.scheme in ("http", "https"):
        return href if url.hostname else None
    if url.scheme == "mailto":
        return href if url.path else None
    if url.netloc or href.startswith(("//", "\\")):
        return None
    if href.startswith("#"):
        return href

    # Codex emits both absolute paths with :line and relative paths with #Lline.
    name = unquote(href.split("#", 1)[0])
    line = None
    match = FILE_LINE.fullmatch(name)
    if match:
        name, line = match.groups()
    elif url.scheme:
        return None
    elif fragment := LINE_FRAGMENT.fullmatch(url.fragment):
        line = fragment[1]
    relative = project_path(project, name)
    if relative is None:
        return None
    query = urlencode({"path": relative.as_posix()})
    return f"/codex/jobs/{job_id}/file?{query}" + (f"#L{line}" if line else "")


def render_markdown(text, job_id, project):
    if MARKDOWN is None:
        return f"<pre>{escape(text)}</pre>"
    tokens = MARKDOWN.parse(text)
    for block in tokens:
        for token in block.children or ():
            if token.type != "link_open":
                continue
            destination = link_destination(token.attrGet("href"), job_id, project)
            if destination:
                token.attrSet("href", destination)
            else:
                token.attrs.pop("href", None)
    return MARKDOWN.renderer.render(tokens, MARKDOWN.options, {})


def read_project_file(project, name):
    relative = project_path(project, name)
    if relative is None:
        return None
    path = project / relative
    try:
        if not path.is_file() or path.stat().st_size > MAX_SOURCE_BYTES:
            return None
        listed = subprocess.run(
            ["git", "--literal-pathspecs", "-C", str(project), "ls-files", "-z",
             "--cached", "--others", "--exclude-standard", "--", relative.as_posix()],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True, timeout=3,
        ).stdout.split(b"\x00")
        if bytes(relative.as_posix(), "utf-8") not in listed:
            return None
        with path.open("rb") as source:
            data = source.read(MAX_SOURCE_BYTES + 1)
        if len(data) > MAX_SOURCE_BYTES or b"\x00" in data:
            return None
        return relative.as_posix(), data.decode("utf-8")
    except (OSError, UnicodeError, subprocess.SubprocessError):
        return None
