"""Linux contracts for the dedicated PTY channel and its private transfer area."""

import base64
import errno
import hashlib
import json
import multiprocessing
import os
from pathlib import Path
import shlex
import signal
import stat
import struct
import sys
import tempfile
import time
import types
import unittest
from unittest.mock import patch
import zlib


if sys.platform == "linux":
    remote = Path(__file__).resolve().parents[4] / "sakura_core/remote"
    agent = types.ModuleType("sakura_transfer_test")
    for source in (remote / "agent/sakura_remote.py", remote / "terminal/sakura_pty.py"):
        exec(compile(source.read_bytes(), str(source), "exec"), agent.__dict__)


def manifest(entries):
    return [{"name": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in entries]


def reserve_simultaneously(ident, start, results):
    # Independent agent addresses, one shared Linux account and temp directory.
    start.wait(timeout=5)
    try:
        batch = agent.PtyTransfer(ident, manifest([("clip.png", b"xyz")]), None)
        with agent.transfer_lock() as root:
            batch.reserve(root)
        results.put("reserved")
    except agent.Failure as exc:
        results.put(exc.code)


def one_pixel_png():
    def block(kind, data):
        return (struct.pack("!I", len(data)) + kind + data
                + struct.pack("!I", zlib.crc32(kind + data)))
    return (b"\x89PNG\r\n\x1a\n"
            + block(b"IHDR", struct.pack("!2I5B", 1, 1, 8, 6, 0, 0, 0))
            + block(b"IDAT", zlib.compress(b"\x00\x10\x20\x30\x80"))
            + block(b"IEND", b""))


@unittest.skipUnless(sys.platform == "linux", "Requires the Linux PTY and storage contracts")
class PtyTransferTests(unittest.TestCase):
    def setUp(self):
        parent = Path.home() / "tmp"
        parent.mkdir(mode=0o700, exist_ok=True)
        fixture = tempfile.TemporaryDirectory(prefix="sakura-pty-", dir=parent)
        self.addCleanup(fixture.cleanup)
        self.private = Path(fixture.name).resolve()
        patcher = patch.object(agent, "PTY_TRANSFER_PARENT", str(self.private))
        patcher.start()
        self.addCleanup(patcher.stop)
        self.root = Path(agent.transfer_root())
        self.work = self.private / "project"
        self.work.mkdir()
        self.workspace = agent.Workspace(str(self.work))
        self.addCleanup(self.workspace.close)
        self.pty = self.fixture()
        self.ident = "a" * 32

    def fixture(self):
        class Sink(agent.PtyService):
            # A nonblocking pipe captures one submission and cannot launch a shell.
            receiver = "foreground"

            def transfer_receiver(self):
                return self.receiver

            def _finish(self, explicit):
                self.child = 0

        terminal = Sink(self.workspace)
        terminal.reader, terminal.master = os.pipe2(os.O_NONBLOCK | os.O_CLOEXEC)
        terminal.child = 1
        self.addCleanup(os.close, terminal.reader)
        self.addCleanup(terminal.close)
        return terminal

    def call(self, action, expected=None, terminal=None, **params):
        service = terminal or self.pty
        args = dict(transferId=self.ident, **params)
        handler = service.METHODS["terminalTransfer" + action]
        if expected:
            with self.assertRaises(agent.Failure) as raised:
                handler(service, args)
            self.assertEqual(raised.exception.code, expected)
            return
        result = handler(service, args)
        self.assertEqual(result["transferId"], self.ident)
        return result

    def begin(self, entries, **kwargs):
        return self.call("Begin", manifest=json.dumps(manifest(entries)), **kwargs)

    def chunk(self, data, index=0, offset=0, **kwargs):
        return self.call("Chunk", index=index, offset=offset,
                         data=base64.b64encode(data).decode("ascii"), **kwargs)

    def publish(self, entries, terminal=None):
        self.begin(entries, terminal=terminal)
        for index, (_, data) in enumerate(entries):
            if data:
                self.chunk(data, index=index, terminal=terminal)
        return self.call("Commit", terminal=terminal)

    def no_input(self):
        with self.assertRaises(BlockingIOError):
            os.read(self.pty.reader, 1)

    def test_publication_is_atomic_private_verified_and_never_enters(self):
        entries = [("with 'quotes' \u65e5.png", one_pixel_png()), ("empty", b""),
                   ("with 'quotes' \u65e5.png", b"\x00\xfe\xff")]
        first = self.begin(entries)
        self.assertEqual(first["state"], "Transferring")
        self.assertNotIn("paths", first)
        self.assertEqual(self.begin(entries), first)
        self.ident = "b" * 32
        self.begin(entries, expected="transfer_busy")
        self.ident = "a" * 32
        part = entries[0][1][:10]
        self.assertEqual(self.chunk(part)["offset"], 10)
        self.assertEqual(self.chunk(part)["offset"], 10)
        self.chunk(entries[0][1][10:], offset=10)
        self.chunk(entries[2][1], index=2)
        self.assertFalse((self.root / self.ident).exists())
        result = self.call("Commit")
        self.assertEqual(result["state"], "PastePending")
        self.assertEqual(result["leaseSeconds"], 3600)
        self.no_input()
        for directory in (self.root, self.root / self.ident):
            self.assertEqual(stat.S_IMODE(directory.stat().st_mode), 0o700)
        for index, (name, data) in enumerate(entries):
            path = Path(result["paths"][index])
            self.assertEqual(path, self.root / self.ident / ("%d-%s" % (index, name)))
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
        self.assertEqual(self.call("Paste")["state"], "InputAccepted")
        submitted = os.read(self.pty.reader, 4096).decode("utf-8")
        self.assertNotRegex(submitted, r"[\r\n]")
        self.assertEqual(shlex.split(submitted), result["paths"])
        self.assertEqual(self.call("Paste")["state"], "InputAccepted")
        self.assertEqual(self.call("Abort")["state"], "InputAccepted")
        self.no_input()
        self.pty.close()
        self.assertEqual(Path(result["paths"][0]).read_bytes(), entries[0][1])

    def test_invalid_paths_size_and_manifest_never_reserve(self):
        for name in ("", ".", "..", "a/b", "a\\b", "a\nb", "\0", "\x7f", "\x85", "\u65e5" * 81):
            self.begin([(name, b"x")], expected="invalid_params")
        self.begin([("x", b"")] * 17, expected="invalid_params")
        files = manifest([("large", b"")])
        files[0]["size"] = (64 << 20) + 1
        self.call("Begin", expected="invalid_params", manifest=json.dumps(files))
        self.assertEqual(list(self.root.iterdir()), [])
        self.no_input()

    def test_abort_disconnect_and_bad_hash_release_every_unpublished_file(self):
        entries = [("one", b"abc"), ("two", b"def")]
        self.begin(entries)
        self.chunk(b"abc")
        self.chunk(b"BAD", index=1)
        self.call("Commit", expected="transfer_mismatch")
        self.assertEqual(self.call("Abort")["state"], "Cancelled")
        self.assertEqual(list(self.root.iterdir()), [])
        self.ident = "b" * 32
        self.begin(entries)
        self.chunk(b"a")
        self.pty.close()
        self.assertEqual(list(self.root.iterdir()), [])

    def test_non_private_parent_is_refused_without_relaxing_permissions(self):
        self.root.mkdir()
        self.root.chmod(0o755)
        self.begin([("clip", b"x")], expected="unsafe_transfer")
        self.assertEqual(stat.S_IMODE(self.root.stat().st_mode), 0o755)
        self.assertEqual(list(self.root.iterdir()), [])

    def test_blocked_write_stays_pending_until_another_explicit_confirmation(self):
        self.publish([("clip", b"x")])
        with patch.object(agent.os, "write", side_effect=BlockingIOError(errno.EAGAIN, "busy")):
            result = self.call("Paste")
        self.assertEqual(result["state"], "PastePending")
        self.assertEqual(result["reason"], "would_block")
        self.no_input()
        self.assertEqual(self.call("Paste")["state"], "InputAccepted")
        self.assertTrue(shlex.split(os.read(self.pty.reader, 4096).decode())[0].endswith("0-clip"))

    def test_failed_write_and_ambiguous_input_have_different_cleanup(self):
        self.begin([("clip", b"x")])
        with patch.object(agent, "transfer_write", side_effect=OSError(errno.ENOSPC, "capacity")):
            with self.assertRaises(OSError):
                self.chunk(b"x")
        self.assertEqual(list(self.root.iterdir()), [])
        self.ident = "b" * 32
        paths = self.publish([("clip", b"x")])["paths"]
        with patch.object(agent.os, "write", return_value=3) as write:
            for action in ("Paste", "Paste", "Abort"):
                self.assertEqual(self.call(action)["state"], "InputOutcomeUnknown")
            write.assert_called_once()
        self.assertEqual(Path(paths[0]).read_bytes(), b"x")

    def test_only_owning_terminal_can_cancel_or_paste_and_receiver_is_rechecked(self):
        paths = self.publish([("clip", b"x")])["paths"]
        other = self.fixture()
        self.call("Abort", expected="invalid_transfer", terminal=other)
        self.call("Paste", expected="invalid_transfer", terminal=other)
        self.begin([("clip", b"y")], expected="already_exists", terminal=other)
        self.pty.receiver = "another process"
        self.assertEqual(self.call("Paste")["reason"], "receiver_changed")
        self.no_input()
        self.assertEqual(Path(paths[0]).read_bytes(), b"x")
        self.assertEqual(self.call("Abort")["state"], "Cancelled")
        self.assertFalse(Path(paths[0]).exists())
        self.ident = "b" * 32
        self.pty.receiver = None
        self.publish([("clip", b"x")])
        self.pty.receiver = "foreground"
        self.assertEqual(self.call("Paste")["reason"], "receiver_changed")
        self.no_input()

    def test_publish_does_not_overwrite_and_cleanup_never_follows_a_link(self):
        self.begin([("clip", b"x")])
        self.chunk(b"x")
        (self.root / self.ident).mkdir(mode=0o700)
        with self.assertRaises(FileExistsError):
            self.call("Commit")
        self.assertTrue((self.root / self.ident).is_dir())
        (self.root / self.ident).rmdir()
        self.ident = "b" * 32
        file = Path(self.publish([("clip", b"x")])["paths"][0])
        other = self.private / "unrelated"
        other.write_bytes(b"original")
        file.unlink()
        file.symlink_to(other)
        self.call("Paste", expected="invalid_transfer")
        self.no_input()
        self.assertEqual(other.read_bytes(), b"original")

    def test_near_expiry_renews_before_input_and_expired_paths_cannot_be_sent(self):
        path = Path(self.publish([("clip", b"x")])["paths"][0])
        receipt = path.parent / agent.PTY_RECEIPT
        before = time.time()
        os.utime(receipt, (before - 3590, before - 3590))
        self.assertEqual(self.call("Paste")["state"], "InputAccepted")
        self.assertGreaterEqual(receipt.stat().st_mtime, before - 1)
        os.read(self.pty.reader, 4096)
        self.ident = "b" * 32
        other = Path(self.publish([("clip", b"y")])["paths"][0])
        os.utime(other.parent / agent.PTY_RECEIPT, (before - 3700, before - 3700))
        self.call("Paste", expected="expired")
        self.no_input()
        self.assertFalse(other.exists())
        self.assertTrue(path.exists())

    def test_protected_files_survive_more_than_32_pastes_and_new_work_is_refused(self):
        paths = []
        with patch.object(agent, "PTY_TRANSFER_COUNT", 33):
            for index in range(33):
                self.ident = "%032x" % index
                paths.extend(self.publish([("clip", b"x")])["paths"])
                self.assertEqual(self.call("Paste")["state"], "InputAccepted")
                os.read(self.pty.reader, 4096)
            self.ident = "f" * 32
            self.begin([("overflow", b"x")], expected="quota_exceeded")
        self.assertEqual([Path(p).read_bytes() for p in paths], [b"x"] * 33)

    def test_two_processes_cannot_overbook_and_stale_reservation_expires(self):
        ctx = multiprocessing.get_context("fork")
        barrier = ctx.Barrier(2)
        results = ctx.Queue()
        self.addCleanup(results.close)
        with patch.object(agent, "PTY_TRANSFER_QUOTA", 4):
            workers = [ctx.Process(target=reserve_simultaneously, args=(c * 32, barrier, results))
                       for c in "bc"]
            try:
                for child in workers:
                    child.start()
                for child in workers:
                    child.join(timeout=8)
                    self.assertEqual(child.exitcode, 0)
                self.assertCountEqual([results.get(timeout=2), results.get(timeout=2)],
                                      ["reserved", "quota_exceeded"])
            finally:
                for child in workers:
                    if child.is_alive():
                        child.kill()
                        child.join(timeout=3)
            self.begin([("file", b"xy")], expected="quota_exceeded")
            staged = next(self.root.iterdir())
            os.utime(staged / agent.PTY_RECEIPT, (1, 1))
            self.begin([("file", b"xy")])
            self.assertFalse(staged.exists())

    @unittest.skipUnless(hasattr(os, "pidfd_open") and hasattr(signal, "pidfd_send_signal"),
                         "Requires Bash and pidfd supervision")
    def test_real_bash_explicit_path_is_read_by_an_interactive_linux_process(self):
        live = agent.PtyService(self.workspace)
        self.addCleanup(live.close)
        dimensions = {"rows": 24, "columns": 100}
        account = types.SimpleNamespace(pw_dir=str(self.private), pw_name="fixture")
        with patch.object(agent.pwd, "getpwuid", return_value=account):
            live.terminal_open(dimensions)

        def send(data, marker):
            output = b""
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and len(output) < 65536:
                result = live.terminal_io(dict(dimensions, input=data.hex(), limit=4096, waitMs=50))
                data = data[result["accepted"]:]
                output += bytes.fromhex(result["data"])
                if not data and marker in output:
                    return
            self.fail("Expected output marker was not delivered by Linux terminal")

        send(b"unset HISTFILE; printf '__FIX%s__\\n' TURE\r", b"__FIXTURE__")
        self.assertIsNotNone(live.transfer_receiver())
        png = one_pixel_png()
        self.publish([("alpha ' \u65e5.png", png)], terminal=live)
        # The CLI receives the argument via Bash. No Windows path translation
        # and no newline is inserted by the paste operation.
        code = ("import hashlib,sys,zlib; b=open(sys.argv[1],\"rb\").read(); "
                "assert hashlib.sha256(b).hexdigest()==\"" + hashlib.sha256(png).hexdigest()
                + "\"; assert b[16:24]==bytes.fromhex(\"0000000100000001\"); "
                "assert zlib.decompress(b[41:])==bytes.fromhex(\"0010203080\"); "
                "print(\"__PIX\"+\"EL__\")")
        send(("python3 -I -c " + shlex.quote(code) + " ").encode("ascii"), b"")
        self.assertEqual(self.call("Paste", terminal=live)["state"], "InputAccepted")
        send(b"\r", b"__PIXEL__")
        self.ident = "c" * 32
        send(b"bash -c 'printf \"fore%s\\n\" ground; exec sleep 8'\r", b"foreground")
        self.assertIsNone(live.transfer_receiver())
        self.publish([("other", b"x")], terminal=live)
        send(b"\x03", b"^C")
        self.assertEqual(self.call("Paste", terminal=live)["reason"], "receiver_changed")
        self.call("Abort", terminal=live)


if __name__ == "__main__":
    unittest.main()
