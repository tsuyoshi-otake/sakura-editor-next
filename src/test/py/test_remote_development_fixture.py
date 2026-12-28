"""Linux-only contracts for #318's disposable local fixture builder."""

from __future__ import annotations

import json
import os
from pathlib import Path
import select
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[3] / "tools/new-remote-development-fixture.py"
GIT = shutil.which("git", path="/usr/bin:/bin")


@unittest.skipUnless(sys.platform == "linux" and GIT, "Needs Linux and system Git")
class RemoteFixtureTests(unittest.TestCase):
    def setUp(self) -> None:
        parent = Path.home() / "tmp"
        parent.mkdir(exist_ok=True)
        scratch = tempfile.TemporaryDirectory(prefix="senext-fixture-test-", dir=parent)
        self.addCleanup(scratch.cleanup)
        self.home = Path(scratch.name)
        self.root = self.home / "tmp" / "sample fixture"
        self.env = {
            "HOME": str(self.home), "PATH": "/usr/bin:/bin", "TMPDIR": str(self.home),
            "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/dev/null",
            "GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0",
        }

    def invoke(self, path: Path) -> subprocess.CompletedProcess:
        # Detect unintended inheritance without involving a real user repository.
        poison = {"GIT_DIR": str(self.home / "unrelated"), "GIT_AUTHOR_NAME": "Unexpected",
                  "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.bare", "GIT_CONFIG_VALUE_0": "true"}
        return subprocess.run([sys.executable, "-I", str(TOOL), str(path)], cwd=self.home,
                              env={**self.env, **poison}, capture_output=True, timeout=75)

    def git(self, folder: Path, *args: str) -> str:
        return subprocess.check_output([GIT, *args], cwd=folder, env=self.env, timeout=10, text=True).strip()

    def test_separate_local_origins_and_deterministic_fixture(self) -> None:
        created = self.invoke(self.root)
        self.assertEqual(0, created.returncode, created.stderr)
        self.assertNotIn(os.fsencode(self.home), created.stdout)
        self.assertFalse((self.home / "unrelated").exists())
        contract = json.loads(created.stdout)
        self.assertTrue(all("/" not in value for value in contract.values()))
        self.assertEqual("senext-on-linux", contract["query"])
        self.assertEqual("Hello.txt", contract["gitFile"])
        self.assertEqual("senext-git-fixture", contract["gitFolder"])
        self.assertEqual("senext-edit-fixture", contract["editFolder"])
        self.assertNotEqual(contract["workspaceOrigin"], contract["gitOrigin"])
        commits = set()
        for key, origin in (("workspace", "workspaceOrigin"), ("gitFolder", "gitOrigin")):
            folder = self.root / contract[key]
            bare = self.root / contract[origin]
            self.assertEqual("main", self.git(folder, "branch", "--show-current"))
            self.assertEqual("origin/main", self.git(folder, "rev-parse", "--abbrev-ref", "@{upstream}"))
            self.assertEqual(str(bare), self.git(folder, "remote", "get-url", "origin"))
            self.assertEqual("true", self.git(bare, "rev-parse", "--is-bare-repository"))
            self.assertEqual("Sakura Fixture", self.git(folder, "show", "-s", "--format=%an"))
            self.assertEqual("fixture@example.invalid", self.git(folder, "config", "--local", "user.email"))
            self.assertEqual(self.git(bare, "rev-parse", "main"), self.git(folder, "rev-parse", "HEAD"))
            commits.add(self.git(folder, "rev-parse", "HEAD"))
            self.assertEqual("Hello.txt", self.git(folder, "diff", "--name-only"))
            self.assertIn(contract["query"], self.git(folder, "diff", "--", contract["gitFile"]))
            self.assertEqual(["Hello.txt", "hello.txt"], self.git(folder, "ls-files").splitlines())
            untracked = self.git(folder, "ls-files", "--others", "--exclude-standard")
            self.assertEqual("to-stage.txt" if key == "gitFolder" else "", untracked)
        self.assertEqual(1, len(commits))
        for transport in ("wsl", "ssh"):
            parent = self.root / contract["syncFolder"] / transport
            for case in ("pull", "rebase", "conflict"):
                folder = parent / case
                with self.subTest(transport=transport, case=case):
                    self.assertEqual(str(parent / (case + ".git")),
                                     self.git(folder, "remote", "get-url", "--push", "--all", "origin"))
                    self.assertEqual("never", self.git(folder, "config", "protocol.allow"))
                    self.assertEqual("always", self.git(folder, "config", "protocol.file.allow"))
                    self.assertEqual({"git.autoStash": True}, json.loads((folder / ".vscode/settings.json").read_bytes()))
                    self.assertEqual("0\t1" if case == "pull" else "1\t1",
                                     self.git(folder, "rev-list", "--left-right", "--count", "HEAD...@{upstream}"))
                    self.assertEqual("saved before sync", self.git(folder, "show", "stash@{0}:Hello.txt"))
                    self.assertEqual("M Hello.txt", self.git(folder, "status", "--porcelain"))
                    self.assertIn(b"mine", (folder / "Hello.txt").read_bytes())
        probes = self.root / contract["editFolder"] / "file-kinds"
        target = probes / "target"
        self.assertEqual(b"link target\n", target.read_bytes())
        self.assertEqual(0o640, stat.S_IMODE(target.stat().st_mode))
        self.assertEqual(2, target.stat().st_nlink)
        self.assertTrue(target.samefile(probes / "alias"))
        self.assertEqual("target", os.readlink(probes / "symlink"))
        self.assertTrue(stat.S_ISFIFO((probes / "pipe").lstat().st_mode))
        settings = self.root / contract["editFolder"] / ".vscode" / "settings.json"
        self.assertEqual({"editor.minimap.enabled": False, "editor.guides.indentation": False},
                         json.loads(settings.read_bytes()))
        markdown = settings.parent.parent / "markdown"
        self.assertNotEqual((markdown / "Badge.svg").read_bytes(), (markdown / "badge.svg").read_bytes())
        self.assertIn(b"Next%20%E5%90%8D.md", (markdown / "Readme.md").read_bytes())
        self.assertEqual(b"# Linked document\n", (markdown / "Next \u540d.md").read_bytes())
        self.assertIn(b"$E=mc^2$", (markdown / "Readme.md").read_bytes())
        self.assertIn(b"$$\n\\frac{1}{2}\n$$", (markdown / "Readme.md").read_bytes())
        tex = settings.parent.parent / "tex"
        self.assertTrue((tex / "Preview \u540d.tex").is_file())
        self.assertFalse((tex / "preview \u540d.pdf").exists())
        self.assertTrue((tex / "outside.pdf").is_symlink())
        self.assertEqual(self.root / contract["httpRoot"] / "index.html", (tex / "outside.pdf").resolve())
        pdf = (tex / "Preview \u540d.pdf").read_bytes()
        offset = int(pdf.split(b"\nstartxref\n")[1].splitlines()[0])
        self.assertTrue(pdf[offset:].startswith(b"xref\n0 7\n"))
        for number, row in enumerate(pdf[offset:].splitlines()[3:9], 1):
            self.assertTrue(pdf[int(row[:10]):].startswith(b"%d 0 obj\n" % number))
        self.assertTrue((markdown / "escape.svg").is_symlink())
        self.assertEqual((self.root / contract["httpRoot"] / "index.html"), (markdown / "escape.svg").resolve())
        self.assertEqual(b"sakura-ports-ok\n", (self.root / contract["httpRoot"] / "index.html").read_bytes())

    def test_no_reuse_traversal_symlinks_or_nested_repositories(self) -> None:
        self.root.mkdir(parents=True)
        marker = self.root / "keep"
        marker.write_bytes(b"preserve")
        link = self.root.parent / "link"
        link.symlink_to(self.root, target_is_directory=True)
        repository = self.root.parent / "repository"
        repository.mkdir()
        (repository / ".git").write_bytes(b"gitdir: nonexistent\n")
        for path in (self.root, self.home / "outside", self.root / ".." / "escaped",
                     link / "nested", repository / "nested", Path("relative")):
            with self.subTest(path=path):
                result = self.invoke(path)
                self.assertNotEqual(0, result.returncode)
                self.assertFalse(result.stdout)
                self.assertNotIn(os.fsencode(self.home), result.stderr)
                self.assertEqual(b"preserve", marker.read_bytes())
                if path != self.root:
                    self.assertFalse((self.home / path).exists())

    def test_linux_task_defaults_diagnostics_shell_arguments_and_interrupt(self) -> None:
        created = self.invoke(self.root)
        self.assertEqual(0, created.returncode, created.stderr)
        contract = json.loads(created.stdout)
        self.assertEqual("senext-tasks-fixture", contract["taskFolder"])
        folder = self.root / contract["taskFolder"]
        catalog = json.loads((folder / ".vscode/tasks.json").read_bytes())
        self.assertEqual("2.0.0", catalog["version"])
        tasks = catalog["tasks"]
        self.assertEqual(["Linux build", "Linux test", "Linux interrupt"], [t["label"] for t in tasks])
        self.assertEqual(["process", "shell", "process"], [t["type"] for t in tasks])
        build, test, interrupt = tasks
        self.assertEqual({"kind": "build", "isDefault": True}, build["group"])
        self.assertEqual({"kind": "test", "isDefault": True}, test["group"])
        self.assertNotIn("group", interrupt)
        self.assertEqual("$gcc", build["problemMatcher"])
        self.assertEqual("  return 1;", (folder / "source/Case.c").read_text("ascii").splitlines()[1])
        self.assertEqual("  return 2;", (folder / "source/case.c").read_text("ascii").splitlines()[1])

        def launch(task):
            self.assertNotIn("runOptions", task)
            self.assertEqual("/bin/false", task["command"])
            self.assertEqual("/senext/windows-must-not-run.exe", task["windows"]["command"])
            self.assertEqual("/usr/bin/python3", task["linux"]["command"])
            self.assertEqual(["-I", "${workspaceFolder}/task_fixture.py"], task["args"][:2])
            args = [task["linux"]["command"], *task["args"]]
            args = [value.replace("${workspaceFolder}", str(folder)) for value in args]
            if task["type"] == "shell":
                args = ["/bin/sh", "-c", "exec " + shlex.join(args)]
            options = task["options"]
            cwd = options["cwd"].replace("${workspaceFolder}", str(folder))
            return {"args": args, "cwd": cwd, "env": {**self.env, **options.get("env", {})}}

        result = subprocess.run(**launch(build), capture_output=True, timeout=10)
        self.assertEqual(7, result.returncode)
        self.assertEqual(b"source/Case.c:2:3: error: senext-build-failure\n", result.stderr)
        result = subprocess.run(**launch(test), capture_output=True, timeout=10)
        self.assertEqual(0, result.returncode)
        self.assertEqual(b"senext-test-ok\n", result.stdout)
        for field, code in (("cwd", 3), ("env", 4), ("args", 5)):
            broken = launch(test)
            if field == "cwd":
                broken["cwd"] = folder
            elif field == "env":
                del broken["env"]["SENEXT_TASK"]
            else:
                broken["args"][-1] += " unexpected"
            result = subprocess.run(**broken, capture_output=True, timeout=10)
            self.assertEqual(code, result.returncode)
            self.assertFalse(result.stdout)

        with subprocess.Popen(**launch(interrupt), stdout=subprocess.PIPE) as child:
            try:
                self.assertTrue(select.select([child.stdout], [], [], 8)[0])
                self.assertEqual(b"senext-interrupt-ready\n", os.read(child.stdout.fileno(), 256))
                child.terminate()
                self.assertEqual(-signal.SIGTERM, child.wait(timeout=5))
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
