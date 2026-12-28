#!/usr/bin/env python3
"""Create #318's disposable Linux test data. Never reuse or remove a directory."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


CONTRACT = {
    "workspace": "workspace",
    "workspaceOrigin": "workspace-origin.git",
    "editFolder": "senext-edit-fixture",
    "gitFolder": "senext-git-fixture",
    "syncFolder": "senext-sync-fixture",
    "taskFolder": "senext-tasks-fixture",
    "gitOrigin": "senext-git-origin.git",
    "gitFile": "Hello.txt",
    "query": "senext-on-linux",
    "stageFile": "to-stage.txt",
    "httpRoot": "http",
}
SYSTEM_PATH = "/usr/bin:/bin"

# This script is data until an operator explicitly starts a task. It never
# builds a shell command from workspace input, and writes no workspace files.
TASK_SCRIPT = b'''import os
from pathlib import Path
import sys
import time

script = Path(__file__).resolve()
if sys.platform != "linux" or Path(sys.argv[0]) != script or len(sys.argv) < 2:
    sys.exit(2)
mode = sys.argv[1]
directory = script.parent / "source" if mode == "test" else script.parent
if Path.cwd() != directory:
    sys.exit(3)
if mode == "build":
    print("source/Case.c:2:3: error: senext-build-failure", file=sys.stderr, flush=True)
    sys.exit(7)
if mode == "test":
    if os.environ.get("SENEXT_TASK") != "fixture-env" or os.environ.get("SENEXT_DOLLAR") != "must-not-expand":
        sys.exit(4)
    if sys.argv[2:] != ["space argument", "cost:$SENEXT_DOLLAR", "single'quote", 'double"quote']:
        sys.exit(5)
    print("senext-test-ok", flush=True)
    sys.exit(0)
if mode == "interrupt":
    print("senext-interrupt-ready", flush=True)
    time.sleep(120)
    sys.exit(124)
sys.exit(2)
'''


class FixtureError(Exception):
    """Only fixed messages can be reported, never paths or Git diagnostics."""


def create_root(value: str) -> Path:
    home = Path(os.environ.get("HOME", ""))
    base = home / "tmp"
    root = Path(value)
    if (not home.is_absolute() or home == Path("/") or str(root) != value
            or value.startswith("//") or ".." in root.parts or base not in root.parents
            or any(ord(c) < 32 or ord(c) == 127 or c == "\\" for c in value)):
        raise FixtureError("Use a new absolute Linux directory below HOME/tmp.")

    # Validate the whole prefix before entering a candidate, including dangling
    # links and linked worktrees. Only HOME/tmp itself may be absent.
    for parent in reversed(root.parents):
        if parent == base:
            parent.mkdir(mode=0o700, exist_ok=True)
        if parent.is_symlink() or not parent.is_dir():
            raise FixtureError("Parents must be existing directories without symbolic links.")
        if (os.path.lexists(parent / ".git") or
                all(os.path.lexists(parent / name) for name in ("HEAD", "objects", "refs"))):
            raise FixtureError("Fixture directories cannot be inside a Git repository.")
    try:
        root.mkdir(mode=0o700)
    except FileExistsError:
        raise FixtureError("The fixture root already exists.") from None
    return root


def seed_repository(root: Path, workspace: str, origin: str, *, stage_file: bool,
                    executable: str, deadline: float, sync_case: str = "") -> None:
    # Start from an allowlist. In particular, neither GIT_DIR, GIT_CONFIG_*,
    # templates, hooks, credentials, filters nor URL rewrites come from the caller.
    environment = {
        "PATH": SYSTEM_PATH, "LC_ALL": "C", "HOME": str(root), "TMPDIR": str(root),
        "XDG_CONFIG_HOME": str(root), "GIT_CEILING_DIRECTORIES": str(root),
        "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/dev/null",
        "GIT_ATTR_NOSYSTEM": "1", "GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0",
        "GIT_AUTHOR_DATE": "2020-01-01T00:00:00+00:00",
        "GIT_COMMITTER_DATE": "2020-01-01T00:00:00+00:00",
    }
    folder = root / workspace
    folder.mkdir()

    def git(*args: str) -> bytes:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise FixtureError("Git fixture setup timed out.")
        result = subprocess.run(
            [executable, "-c", "core.hooksPath=/dev/null", "-c", "gc.auto=0", *args],
            cwd=folder, env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=min(15, remaining), check=True,
        )
        return result.stdout

    git("init", "--quiet", "--initial-branch=main", "--template=")
    git("config", "--local", "user.name", "Sakura Fixture")
    git("config", "--local", "user.email", "fixture@example.invalid")
    upper = folder / CONTRACT["gitFile"]
    baseline = b"Tracked fixture\n"
    upper.write_bytes(baseline)
    # Exclusive creation also rejects filesystems that fold these two names.
    with (folder / "hello.txt").open("xb") as stream:
        stream.write(b"Lowercase fixture\n")
    git("add", "--", "Hello.txt", "hello.txt")
    if sync_case:
        # One-shot clients have a known file-only origin, a tracked folder
        # setting and an incoming edit to the first line of Hello.txt.
        git("config", "protocol.allow", "never")
        git("config", "protocol.file.allow", "always")
        (folder / ".vscode").mkdir()
        (folder / ".vscode/settings.json").write_bytes(b'{"git.autoStash":true}\n')
        git("add", "--", ".vscode/settings.json")
        baseline = b"top\n1\n2\n3\n4\n5\n6\nbottom\n"
        upper.write_bytes(baseline)
        git("add", "--", "Hello.txt")
    git("commit", "--quiet", "-m", "Seed disposable remote development fixture")
    if sync_case:
        upper.write_bytes(baseline.replace(b"top", b"incoming"))
        git("commit", "-qam", "Incoming fixture edit")

    # Each workspace gets its own independent upstream. No system templates,
    # hardlinked object store or network transports are used.
    bare = str(root / origin)
    git("clone", "--quiet", "--bare", "--local", "--no-hardlinks", "--template=", "--", ".", bare)
    git("remote", "add", "origin", bare)
    git("fetch", "--quiet", "--no-tags", "origin")
    git("branch", "--set-upstream-to=origin/main", "main")
    if sync_case:
        # Only the newly initialized disposable client goes back one commit.
        # The bare copy keeps the incoming tip. No push is needed for setup.
        git("update-ref", "refs/heads/main", "HEAD^", "HEAD")
        git("restore", "--staged", "--worktree", "--source=HEAD", "--", "Hello.txt")
        upper.write_bytes(b"saved before sync\n")
        git("stash", "push", "-qm", "existing fixture stash")
        if sync_case != "pull":
            (folder / "outgoing.txt").write_bytes(b"committed locally\n")
            git("add", "--", "outgoing.txt")
            git("commit", "-qm", "Outgoing fixture edit")
        dirty = baseline.replace(b"top" if sync_case == "conflict" else b"bottom", b"mine")
        upper.write_bytes(dirty)
        if (git("status", "--porcelain=v1") != b" M Hello.txt\n" or
                git("remote", "get-url", "--push", "--all", "origin").rstrip(b"\n") != os.fsencode(bare)):
            raise FixtureError("Invalid disposable sync repository")
        return
    upper.write_bytes(baseline + CONTRACT["query"].encode("ascii") + b"\n")
    expected = b" M Hello.txt\n"
    if stage_file:
        (folder / CONTRACT["stageFile"]).write_bytes(b"Stage this fixture\n")
        expected += b"?? to-stage.txt\n"
    if (git("status", "--porcelain=v1", "--untracked-files=all") != expected
            or git("rev-parse", "--verify", "HEAD") != git("rev-parse", "--verify", "@{upstream}")):
        raise FixtureError("The created Git workspace does not match the fixture contract.")


def seed_tasks(folder: Path) -> None:
    source = folder / "source"
    source.mkdir(parents=True)
    (source / "Case.c").write_bytes(b"int upper_case(void) {\n  return 1;\n}\n")
    with (source / "case.c").open("xb") as stream:
        stream.write(b"int lower_case(void) {\n  return 2;\n}\n")
    (folder / "task_fixture.py").write_bytes(TASK_SCRIPT)

    workspace = "${workspaceFolder}"
    tasks = []
    for mode in ("build", "test", "interrupt"):
        args = ["-I", workspace + "/task_fixture.py", mode]
        options = {"cwd": workspace}
        task = {
            "label": "Linux " + mode,
            "type": "shell" if mode == "test" else "process",
            "command": "/bin/false",
            "linux": {"command": "/usr/bin/python3"},
            "windows": {"command": "/senext/windows-must-not-run.exe"},
            "args": args,
            "options": options,
        }
        if mode in ("build", "test"):
            task["group"] = {"kind": mode, "isDefault": True}
        if mode == "build":
            task["problemMatcher"] = "$gcc"
        elif mode == "test":
            options["cwd"] = workspace + "/source"
            options["env"] = {"SENEXT_TASK": "fixture-env", "SENEXT_DOLLAR": "must-not-expand"}
            args.extend(["space argument", "cost:$SENEXT_DOLLAR", "single'quote", 'double"quote'])
        tasks.append(task)
    settings = folder / ".vscode"
    settings.mkdir()
    payload = json.dumps({"version": "2.0.0", "tasks": tasks}, indent=2) + "\n"
    (settings / "tasks.json").write_bytes(payload.encode("ascii"))


def seed_markdown(folder: Path) -> None:
    folder.mkdir()
    for name, color in (("Badge.svg", "e31455"), ("badge.svg", "007ec6")):
        (folder / name).write_text(
            '<svg xmlns="http://www.w3.org/2000/svg" width="100" height="40">'
            f'<rect width="100" height="40" fill="#{color}"/></svg>', encoding="ascii")
    (folder / "escape.svg").symlink_to("../../http/index.html")
    (folder / "Next \u540d.md").write_bytes(b"# Linked document\n")
    (folder / "Readme.md").write_bytes(
        b"# Linux preview\n\n[Open next](Next%20%E5%90%8D.md)\n\n"
        b"![one](./Badge.svg) ![two](/markdown/badge.svg)\n\n![blocked](escape.svg)\n\n"
        b"Inline $E=mc^2$ and `$plain$`\n\n$$\n\\frac{1}{2}\n$$\n")


def seed_tex(folder: Path) -> None:
    """Two pages with ink on opposite sides, without fonts, a compiler or network."""
    folder.mkdir()
    name = folder / "Preview \u540d.tex"
    name.write_bytes(b"\\documentclass{article}\n\\begin{document}\nLeft\\newpage Right\n\\end{document}\n")
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Count 2 /Kids [3 0 R 5 0 R] /MediaBox [0 0 192 96] /Resources << >> >>",
    ]
    for x in (12, 108):
        content = f"{x} 12 72 72 re f\n".encode("ascii")
        objects.append(b"<< /Type /Page /Parent 2 0 R /Contents %d 0 R >>" % (len(objects) + 2))
        objects.append(b"<< /Length %d >>\nstream\n" % len(content) + content + b"endstream")

    pdf = bytearray(b"%PDF-1.4\n")
    references = [b"0000000000 65535 f \n"]
    for number, obj in enumerate(objects, 1):
        references.append(b"%010d 00000 n \n" % len(pdf))
        pdf.extend(b"%d 0 obj\n" % number + obj + b"\nendobj\n")
    offset = len(pdf)
    pdf.extend(b"xref\n0 %d\n" % len(references) + b"".join(references))
    pdf.extend(b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(references), offset))
    name.with_suffix(".pdf").write_bytes(pdf)
    (folder / "outside.pdf").symlink_to("../../http/index.html")


def build(value: str) -> None:
    if sys.platform != "linux":
        raise FixtureError("Run this builder only on the disposable Linux target.")
    executable = shutil.which("git", path=SYSTEM_PATH)
    if not executable:
        raise FixtureError("System Git is required.")
    root = create_root(value)
    deadline = time.monotonic() + 60
    seed_repository(root, CONTRACT["workspace"], CONTRACT["workspaceOrigin"],
                    stage_file=False, executable=executable, deadline=deadline)
    seed_repository(root, CONTRACT["gitFolder"], CONTRACT["gitOrigin"],
                    stage_file=True, executable=executable, deadline=deadline)
    for transport in ("wsl", "ssh"):
        parent = root / CONTRACT["syncFolder"] / transport
        parent.mkdir(parents=True)
        for case in ("pull", "rebase", "conflict"):
            seed_repository(parent, case, case + ".git", stage_file=False,
                            executable=executable, deadline=deadline, sync_case=case)
    seed_tasks(root / CONTRACT["taskFolder"])
    settings = root / CONTRACT["editFolder"] / ".vscode"
    settings.mkdir(parents=True)
    (settings / "settings.json").write_bytes(
        b'{"editor.minimap.enabled":false,"editor.guides.indentation":false}\n')
    # Link and FIFO probes stay below a single disposable root.
    probes = settings.parent / "file-kinds"
    probes.mkdir()
    target = probes / "target"
    target.write_bytes(b"link target\n")
    target.chmod(0o640)
    os.link(target, probes / "alias")
    (probes / "symlink").symlink_to("target")
    os.mkfifo(probes / "pipe", 0o600)
    (probes / "pipe").chmod(0o600)
    seed_markdown(settings.parent / "markdown")
    seed_tex(settings.parent / "tex")
    http = root / CONTRACT["httpRoot"]
    http.mkdir()
    (http / "index.html").write_bytes(b"sakura-ports-ok\n")


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: new-remote-development-fixture.py /absolute/new/directory", file=sys.stderr)
        return 2
    try:
        build(sys.argv[1])
    except FixtureError as error:
        print(error, file=sys.stderr)
        return 1
    except (OSError, subprocess.SubprocessError, UnicodeError):
        print("Fixture setup failed. Existing data and partial output were left in place.", file=sys.stderr)
        return 1
    print(json.dumps(CONTRACT, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
