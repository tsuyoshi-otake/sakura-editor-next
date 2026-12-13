"""Linux-only v1 task channel fixtures for #318 F10."""

import json
import os
from pathlib import Path
import shlex
import signal
import sys
import tempfile
import time
import types
import unittest
from unittest.mock import patch


if sys.platform == "linux":
    remote = Path(__file__).resolve().parents[4] / "sakura_core/remote"
    agent = types.ModuleType("sakura_task_test")
    for source in (remote / "agent/sakura_remote.py", remote / "terminal/sakura_pty.py"):
        exec(compile(source.read_bytes(), str(source), "exec"), agent.__dict__)


@unittest.skipUnless(sys.platform == "linux" and hasattr(os, "pidfd_open")
                     and hasattr(signal, "pidfd_send_signal"), "Linux pidfd supervision required")
class PtyTaskTests(unittest.TestCase):
    def setUp(self):
        parent = Path.home() / "tmp"
        parent.mkdir(mode=0o700, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="sakura-task-", dir=parent)
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve() / "project"
        self.cwd = self.root / "Build \u65e5"
        self.cwd.mkdir(parents=True)
        self.sequence = 0
        self.connect()

    def connect(self):
        self.session = agent.Session((agent.PtyService,))
        self.addCleanup(self.session.close)
        self.assertIn("terminalTaskOpen", self.request("hello")["capabilities"])
        self.request("openFolder", path=str(self.root))

    def request(self, method, error=None, **params):
        self.sequence += 1
        raw = agent.encode(dict(v=1, id=self.sequence, method=method, params=params))
        reply = json.loads(agent.dispatch(self.session, raw))
        self.assertEqual(reply["id"], self.sequence)
        if error:
            self.assertFalse(reply["ok"])
            self.assertEqual(reply["error"]["code"], error)
            return reply["error"]
        self.assertTrue(reply["ok"], reply.get("error"))
        return reply["result"]

    def options(self, executable=sys.executable, args=(), env=None, cwd=None):
        return dict(columns=89, rows=31, executable=executable,
                    cwd=str(self.cwd if cwd is None else cwd),
                    arguments=json.dumps(args), environment=json.dumps(env or {}))

    def launch(self, *args, **kwargs):
        result = self.request("terminalTaskOpen", **self.options(*args, **kwargs))
        self.assertEqual(result, {"running": True})

    def read(self, marker=None):
        deadline = time.monotonic() + 5
        output = bytearray()
        while time.monotonic() < deadline and len(output) < 256 * 1024:
            result = self.request("terminalIo", columns=89, rows=31, limit=65536,
                                  input="", waitMs=50)
            output.extend(bytes.fromhex(result["data"]))
            if marker is not None and marker in output:
                return bytes(output), result
            if result["eof"] and result["exited"]:
                return bytes(output), result
        self.fail("Linux task did not produce a bounded terminal result")

    def test_process_arguments_cwd_tty_and_environment_are_literal_and_child_local(self):
        args = ["", "two words", "a'b", '"quote"', "$HOME", "$(printf BAD)",
                "a\nb", "\u2603", "--", "; exit 99"]
        code = ("import json, os, sys; "
                "print(json.dumps([sys.argv[1:], os.getcwd(), os.getenv('PWD'), "
                "os.isatty(0), os.tcgetpgrp(0)==os.getpgrp(), list(os.get_terminal_size()), "
                "{k:os.getenv(k) for k in ('Mixed','MIXED','LANG','WSLENV','SAKURA_TOKEN',"
                "'HARNESS_TOKEN','UNRELATED')}]))")
        env = {"Mixed": "\u65e5", "MIXED": "case", "LANG": None}
        inherited = {"WSLENV": "ignored", "SAKURA_TOKEN": "ignored", "HARNESS_TOKEN": "ignored",
                     "UNRELATED": "ignored", "Mixed": "parent"}
        with patch.dict(os.environ, inherited):
            self.launch(sys.executable, ["-I", "-c", code, *args], env)
            output, result = self.read()
            self.assertEqual(os.environ["Mixed"], "parent")
        self.assertEqual((result["code"], result["signal"]), (0, 0))
        self.assertEqual(json.loads(output),
                         [args, str(self.cwd), str(self.cwd), True, True, [89, 31],
                          {"Mixed": "\u65e5", "MIXED": "case", "LANG": None, "WSLENV": None,
                           "SAKURA_TOKEN": None, "HARNESS_TOKEN": None, "UNRELATED": None}])

    def test_explicit_shell_uses_exact_quoted_command_and_preserves_exit_code(self):
        value = "literal $(echo nope) ' $HOME \u65e5"
        command = "printf '%s' " + shlex.quote(value) + "; exit 7"
        self.launch("/bin/bash", ["-c", command], cwd=self.root)
        output, status = self.read()
        self.assertEqual(output.decode("utf-8"), value)
        self.assertEqual((status["code"], status["signal"]), (7, 0))

    def test_relative_executable_and_explicit_or_default_linux_path(self):
        script = self.cwd / "fixture"
        script.write_text("#!/bin/sh\nprintf '%s' \"$1\"\n", encoding="utf-8")
        script.chmod(0o700)
        for executable, args, env in (("./fixture", ["relative"], {}),
                                      ("fixture", ["explicit"], {"PATH": str(self.cwd)}),
                                      ("printf", ["default"], {})):
            self.connect()
            self.launch(executable, args, env)
            output, status = self.read()
            self.assertEqual(output.decode("ascii"), args[0])
            self.assertEqual(status["code"], 0)

    def test_cwd_must_be_inside_selected_root_without_links_or_traversal(self):
        outside = self.root.parent / "project-other"
        outside.mkdir()
        (self.root / "link").symlink_to(outside, target_is_directory=True)
        for cwd, error in ((str(outside), "outside_root"),
                           (str(self.root / "link"), "outside_root"),
                           (str(self.root) + "/../project-other", "outside_root"),
                           (str(self.root) + "//child", "outside_root"),
                           ("relative", "invalid_params"), ("C:\\work", "invalid_params")):
            self.connect()
            self.request("terminalTaskOpen", error, **self.options(cwd=cwd))

    def test_rejects_invalid_payloads_before_starting_any_process(self):
        for invalid in ({"arguments": "[1]"}, {"arguments": "null"},
                        {"arguments": '["\\ud800"]'}, {"arguments": '["\\u0000"]'},
                        {"arguments": json.dumps([""] * 257)},
                        {"arguments": json.dumps(["a" * 32769])},
                        {"arguments": json.dumps(["a" * 32768] * 4)},
                        {"environment": '{"Name":"x","Name":"y"}'},
                        {"environment": '{"Name":false}'}, {"environment": '{"BAD=KEY":"x"}'},
                        {"environment": '{"sakura_Token":"x"}'},
                        {"environment": '{"HARNESS_SECRET":"x"}'},
                        {"environment": '{"WSLENV":"x"}'},
                        {"environment": json.dumps({"k%d" % i: "v" for i in range(257)})},
                        {"executable": "cmd.exe\\name"}, {"executable": ""},
                        {"executable": "tool", "environment": '{"PATH":null}'},
                        {"unexpected": True}, {"rows": 0}):
            self.connect()
            options = self.options()
            options.update(invalid)
            with patch.object(agent.os, "forkpty", side_effect=AssertionError) as fork:
                self.request("terminalTaskOpen", "invalid_params", **options)
                fork.assert_not_called()
        malformed = agent.dispatch(self.session, b'{"v":1,"id":99,"method":"terminalTaskOpen",'
                                   b'"params":{"executable":"bad\xff"}}\n')
        self.assertEqual(json.loads(malformed)["error"]["code"], "invalid_request")

    def test_missing_and_unexecutable_programs_do_not_start_a_fallback_shell(self):
        plain = self.cwd / "plain"
        plain.write_text("printf 'never execute me'\n", encoding="ascii")
        plain.chmod(0o700)
        for exe in ("./not-found", "./plain"):
            self.connect()
            failure = self.request("terminalTaskOpen", "launch_failed",
                                   **self.options(exe, ["private argument"]))
            self.assertNotIn("private argument", failure["message"])
            self.request("terminalOpen", "already_open", rows=30, columns=80)

    def test_one_task_per_channel_and_no_interactive_paste_methods(self):
        self.launch(sys.executable, ["-I", "-c", "print('ok')"])
        self.request("terminalTaskOpen", "already_open", **self.options())
        self.request("terminalOpen", "already_open", rows=30, columns=80)
        for action in ("Begin", "Chunk", "Commit", "Paste", "Abort"):
            self.request("terminalTransfer" + action, "unsupported", transferId="a" * 32)
        self.assertIn(b"ok", self.read()[0])
        self.request("terminalTaskOpen", "already_open", **self.options())
        self.connect()
        self.request("terminalOpen", "invalid_params", **self.options())

    def test_signal_exit_is_distinct_from_shell_exit_code(self):
        self.launch(sys.executable, ["-I", "-c",
                    "import os,signal; os.kill(os.getpid(), signal.SIGTERM)"])
        _, result = self.read()
        self.assertEqual((result["code"], result["signal"]), (0, signal.SIGTERM))

    def test_close_escalates_ignored_hangup_and_reaps_the_root(self):
        self.launch(sys.executable, ["-I", "-c",
                    "import os,signal,time; signal.signal(signal.SIGHUP,signal.SIG_IGN); "
                    "print(os.getpid(), 'ready', flush=True); time.sleep(15)"])
        output, _ = self.read(b"ready")
        self.assertIn(b"ready", output)
        pid = int(output.split()[0])
        result = self.request("terminalClose")
        self.assertTrue(result["exited"] and result["eof"])
        self.assertEqual(result["signal"], signal.SIGKILL)
        with self.assertRaises(ChildProcessError):
            os.waitpid(pid, os.WNOHANG)


if __name__ == "__main__":
    unittest.main()
