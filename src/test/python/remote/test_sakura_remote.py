"""Linux-only contract fixtures for the in-memory Sakura Editor NEXT agent (#318)."""

import base64
import errno
import importlib.util
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[4] / "sakura_core/remote/agent/sakura_remote.py"
if sys.platform == "linux":
    spec = importlib.util.spec_from_file_location("sakura_remote", SOURCE)
    agent = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(agent)


def request(sequence, method, **params):
    return (json.dumps({"v": 1, "id": sequence, "method": method, "params": params})
            + "\n").encode("ascii")


@unittest.skipUnless(sys.platform == "linux", "Requires the target Linux filesystem")
class RemoteAgentTests(unittest.TestCase):
    def setUp(self):
        temporary = Path.home() / "tmp"
        temporary.mkdir(mode=0o700, exist_ok=True)
        fixture = tempfile.TemporaryDirectory(prefix="sakura-remote-", dir=temporary)
        self.addCleanup(fixture.cleanup)
        self.root = Path(fixture.name) / "work space_日本"
        self.root.mkdir()
        self.sequence = 0
        self.session = self.connect()

    def connect(self, open_folder=True):
        session = agent.Session()
        self.addCleanup(session.close)
        if open_folder:
            self.call("hello", session=session)
            self.call("openFolder", session=session, path=str(self.root))
        return session

    def call(self, method, error=None, session=None, **params):
        self.sequence += 1
        line = request(self.sequence, method, **params)
        reply = agent.dispatch(session or self.session, line)
        self.assertLessEqual(len(reply), agent.MAX_FRAME)
        message = json.loads(reply)
        self.assertEqual(message["v"], 1)
        self.assertEqual(message["id"], self.sequence)
        if error:
            self.assertIs(message["ok"], False, message)
            self.assertNotIn("result", message)
            self.assertEqual(message["error"]["code"], error)
            return
        self.assertIs(message["ok"], True, message)
        self.assertNotIn("error", message)
        return message["result"]

    def start(self, path, data, version=None, session=None):
        result = self.call("writeBegin", path=path, version=version, size=len(data),
                           session=session)
        handle = result["writeId"]
        for offset in range(0, len(data), agent.MAX_CHUNK):
            chunk = data[offset:offset + agent.MAX_CHUNK]
            result = self.call("writeChunk", writeId=handle, offset=offset, session=session,
                               data=base64.b64encode(chunk).decode("ascii"))
            self.assertEqual(result["offset"], offset + len(chunk))
        return handle

    def assert_clean(self):
        self.assertEqual(list(self.root.rglob(".sakura-write-*")), [])

    def test_isolated_bootstrap_and_eof_cleanup(self):
        source = SOURCE.read_bytes()
        self.assertLessEqual(len(source), agent.MAX_FRAME)
        bootstrap = ("import sys; s=sys.stdin.buffer; n=int(s.readline()); "
                     "exec(compile(s.read(n), '<sakura-remote>', 'exec'))")
        payload = (str(len(source)).encode("ascii") + b"\n" + source
                   + request(1, "hello") + request(2, "openFolder", path=str(self.root))
                   + request(3, "writeBegin", path="pending", version=None, size=1024))
        process = subprocess.run([sys.executable, "-I", "-B", "-u", "-c", bootstrap],
                                 input=payload, capture_output=True, timeout=10)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(process.stderr, b"")
        replies = [json.loads(line) for line in process.stdout.splitlines()]
        self.assertEqual([reply["id"] for reply in replies], [1, 2, 3])
        self.assertTrue(all(reply["ok"] for reply in replies), replies)
        self.assertFalse((self.root / "pending").exists())
        self.assert_clean()

    def test_bad_frames_and_envelopes_do_not_dispatch(self):
        for frame in (b"{}\n", b"\xff\n", b'{"id":1,"id":2}\n',
                      request(True, "hello"), request(-1, "hello"),
                      request(2**63, "hello"), request(1, "hello", x=1.5)):
            self.assertFalse(json.loads(agent.dispatch(self.session, frame))["ok"])
        for malformed in (b"{}", b" " * agent.MAX_FRAME + b"\n" + request(2, "hello")):
            output = io.BytesIO()
            agent.serve(io.BytesIO(malformed), output)
            self.assertEqual(json.loads(output.getvalue())["error"]["code"], "invalid_frame")
        line = request(10, "delete", path="bad").replace(b'"v": 1', b'"v": 9')
        reply = json.loads(agent.dispatch(self.session, line))
        self.assertEqual(reply["error"]["code"], "unsupported_version")
        self.call("exec", error="unsupported")
        self.assertEqual(list(self.root.iterdir()), [])

    def test_workspace_service_lifetime_and_method_registration(self):
        events = []

        class FixtureService:
            def __init__(self, workspace):
                self.workspace = workspace
                events.append("created")

            def info(self, params):
                return self.workspace.metadata(params)

            def close(self):
                os.fstat(self.workspace.root)
                events.append("closed")

            METHODS = {"fixtureInfo": info}

        with self.assertRaises(ValueError):
            agent.Session((FixtureService, FixtureService))
        session = agent.Session((FixtureService,))
        self.addCleanup(session.close)
        self.assertIn("fixtureInfo", self.call("hello", session=session)["capabilities"])
        self.call("browse", session=session)
        self.call("fixtureInfo", session=session, path="", error="not_ready")
        self.assertEqual(events, [])
        self.call("openFolder", session=session, path=str(self.root))
        result = self.call("fixtureInfo", session=session, path="")
        self.assertEqual(result["name"], self.root.name)
        session.close()
        self.assertEqual(events, ["created", "closed"])

    def test_explicit_browse_can_only_list_and_cannot_rebind(self):
        other = self.connect(open_folder=False)
        self.call("openFolder", session=other, path=str(self.root), error="not_ready")
        hello = self.call("hello", session=other)
        self.assertIn("browse", hello["capabilities"])
        self.assertIn("writeAbort", hello["capabilities"])
        self.assertEqual(hello["os"], "Linux")
        self.assertFalse(hello["conditionalAtomicReplace"])
        self.assertTrue(hello["home"].startswith("/"))
        self.assertNotEqual(hello["sessionId"], self.call("hello")["sessionId"])
        self.call("list", session=other, path="", error="not_ready")
        self.assertEqual(self.call("browse", session=other)["path"], "/")
        (self.root / "one").touch()
        (self.root / "two").touch()
        page = self.call("list", session=other, path=str(self.root)[1:], limit=1)
        self.assertIsNotNone(page["nextCursor"])
        self.call("read", session=other, path=str(self.root)[1:] + "/one",
                  offset=0, length=1, error="not_ready")
        self.call("mkdir", session=other, path="bad", error="not_ready")
        self.call("openFolder", session=other, path="relative", error="invalid_params")
        self.call("openFolder", session=other, path=str(self.root))
        self.call("list", session=other, path="", cursor=page["nextCursor"],
                  error="invalid_cursor")
        self.call("openFolder", session=other, path="/", error="already_open")
        self.call("browse", session=other, error="already_open")

    def test_pagination_preserves_case_symbols_and_reports_invalid_utf8(self):
        names = {"File", "file", "末尾. ", "a\\b:*?|", "🙂", "line\nbreak", "\ufffd"}
        for name in names:
            (self.root / name).touch()
        fd = os.open(os.fsencode(self.root) + b"/\xff", os.O_CREAT | os.O_WRONLY, 0o600)
        os.close(fd)
        found = []
        skipped = 0
        cursor = None
        for _ in range(len(names) + 1):
            page = self.call("list", path="", limit=2, cursor=cursor)
            self.assertLessEqual(len(page["entries"]), 2)
            found.extend(entry["name"] for entry in page["entries"])
            skipped += page["unsupportedNames"]
            if cursor:
                self.call("list", path="", cursor=cursor, error="invalid_cursor")
            cursor = page["nextCursor"]
            if cursor is None:
                break
        self.assertIsNone(cursor)
        self.assertCountEqual(found, names)
        self.assertEqual(skipped, 1)
        self.assertEqual(self.call("stat", path="\ufffd")["name"], "\ufffd")
        self.assertEqual(self.call("stat", path="")["type"], "directory")

    def test_cursor_eviction_changes_and_bounds(self):
        (self.root / "a").touch()
        (self.root / "b").touch()
        cursors = [self.call("list", path="", limit=1)["nextCursor"]
                   for _ in range(agent.MAX_CURSORS + 1)]
        self.call("list", path="", cursor=cursors[0], error="invalid_cursor")
        (self.root / "third").mkdir()
        self.call("list", path="", cursor=cursors[-1], error="conflict")
        for bad_limit in (True, 0, -1, 513):
            self.call("list", path="", limit=bad_limit, error="invalid_params")

    def test_watch_requires_explicit_listed_directories_in_selected_session(self):
        other = self.connect(False)
        hello = self.call("hello", session=other)
        self.assertIn("watchDirectories", hello["capabilities"])
        self.assertIn("pollChanges", hello["capabilities"])
        self.call("browse", session=other)
        self.call("list", path=str(self.root)[1:], session=other)
        self.call("watchDirectories", paths=[""], session=other, error="not_ready")
        self.call("openFolder", path=str(self.root), session=other)
        self.call("list", path="")
        self.call("watchDirectories", paths=[""], session=other, error="not_listed")
        self.call("watchDirectories", paths=["../"], error="outside_root")
        self.call("watchDirectories", paths=["", ""], error="invalid_params")
        self.call("watchDirectories", paths=[""] * 129, error="too_large")
        self.call("watchDirectories", paths="untyped", error="invalid_params")
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})

    def test_watch_coalesces_changes_only_under_subscribed_directories(self):
        subdir = self.root / "sub 日本"
        subdir.mkdir()
        self.call("list", path="")
        self.call("list", path=subdir.name)
        self.assertEqual(self.call("watchDirectories", paths=[""]), {"count": 1})
        self.call("list", path="")
        (subdir / "outside-subscription").write_bytes(b"no hint for the parent")
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})
        (self.root / "a").write_bytes(b"first")
        (self.root / "a").rename(self.root / "b")
        (self.root / "b").unlink()
        # Adding a watch must retain changes queued for the existing watch.
        self.call("watchDirectories", paths=["", subdir.name])
        (subdir / "test").write_bytes(b"two")
        (subdir / "test").write_bytes(b"three")
        self.assertEqual(self.call("pollChanges"),
                         {"paths": ["", subdir.name], "overflow": False})
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})
        self.call("watchDirectories", paths=[subdir.name])
        with (subdir / "test").open("ab") as output:
            output.write(b"still open")
            output.flush()
            self.assertEqual(self.call("pollChanges"), {"paths": [subdir.name], "overflow": False})
        self.call("pollChanges")  # close-write can produce its own later hint
        (self.root / "not-watched").touch()
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})
        self.call("watchDirectories", paths=[])
        (subdir / "after-stop").touch()
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})

    def test_watch_rejects_replaced_directories_and_preserves_previous_registration(self):
        subdir = self.root / "sub"
        subdir.mkdir()
        self.call("list", path="")
        self.call("list", path="sub")
        self.call("watchDirectories", paths=[""])
        subdir.rename(self.root / "old")
        subdir.mkdir()
        self.call("watchDirectories", paths=["", "sub"], error="conflict")
        subdir.rmdir()
        subdir.symlink_to(self.root.parent)
        self.call("watchDirectories", paths=["", "sub"], error="outside_root")
        self.assertEqual(self.call("pollChanges"), {"paths": [""], "overflow": False})

    def test_watch_overflow_drops_registration_once_and_closes_descriptor(self):
        self.call("list", path="")
        self.call("watchDirectories", paths=[""])
        watch = self.session.handlers["pollChanges"][0]
        old_fd = watch.fd
        overflow = agent.DirectoryWatch.EVENT.pack(-1, agent.DirectoryWatch.IN_Q_OVERFLOW,
                                                   0, 0)
        with patch.object(os, "read", return_value=overflow) as read:
            self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": True})
            read.assert_called_once_with(old_fd, 64 << 10)
        with self.assertRaises(OSError):
            os.fstat(old_fd)
        (self.root / "later").touch()
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})
        self.call("list", path="")
        self.call("watchDirectories", paths=[""])
        (self.root / "resumed").touch()
        self.assertEqual(self.call("pollChanges"), {"paths": [""], "overflow": False})
        active_fd = watch.fd
        self.session.close()
        with self.assertRaises(OSError):
            os.fstat(active_fd)

    def test_watch_moved_directory_invalidates_all_and_staged_files_are_hidden(self):
        subdir = self.root / "before"
        subdir.mkdir()
        self.call("list", path="")
        self.call("list", path="before")
        self.call("watchDirectories", paths=["", "before"])
        write = self.start("new", b"contents")
        self.call("writeAbort", writeId=write)
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})
        subdir.rename(self.root / "after")
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": True})
        self.assertEqual(self.call("pollChanges"), {"paths": [], "overflow": False})

    def test_root_symlink_fifo_traversal_and_hardlink(self):
        outside = self.root.parent / "outside"
        outside.write_bytes(b"original")
        (self.root / "alias").symlink_to(outside)
        (self.root / "dir").symlink_to(self.root.parent)
        (self.root / "loop").symlink_to(self.root / "loop")
        os.mkfifo(self.root / "fifo")
        os.link(outside, self.root / "hard")
        for path in ("..", "../outside", "/absolute", "./alias", "a//b", "x/",
                     "dir/outside", "loop/x"):
            self.call("stat", path=path, error="outside_root")
        self.call("stat", path="a\0b", error="invalid_params")
        self.call("stat", path="\ud800", error="invalid_request")
        self.call("openFolder", session=self.connect(False), path="/", error="not_ready")
        other = self.connect(False)
        self.call("hello", session=other)
        self.call("openFolder", session=other, path=str(self.root / "dir"),
                  error="outside_root")
        for path, code in (("alias", "outside_root"), ("fifo", "not_file"),
                           ("hard", "unsupported"), ("loop", "outside_root")):
            version = self.call("stat", path=path)["version"]
            self.call("read", path=path, offset=0, length=10, error=code)
            self.call("writeBegin", path=path, version=version, size=1, error=code)
            self.call("delete", path=path, version=version, error=code)
            self.call("rename", path=path, newPath="moved", version=version, error=code)
        self.call("delete", path="", version=self.call("stat", path="")["version"],
                  error="outside_root")
        self.assertEqual(outside.read_bytes(), b"original")

    def test_chunked_raw_bytes_version_pin_and_empty_file(self):
        raw = b"\xff\xfe\0\r\n\x81" + bytes(range(256)) * 1600
        handle = self.start("data", raw)
        self.assertFalse((self.root / "data").exists())
        self.assertEqual(self.call("list", path="")["entries"], [])
        result = self.call("writeCommit", writeId=handle)
        self.assertEqual(result["size"], len(raw))
        first = self.call("read", path="data", offset=0, length=agent.MAX_CHUNK)
        self.assertEqual(first["version"], result["version"])
        self.assertFalse(first["eof"])
        self.call("read", path="data", offset=agent.MAX_CHUNK, length=10,
                  error="invalid_params")
        last = self.call("read", path="data", offset=agent.MAX_CHUNK, length=agent.MAX_CHUNK,
                         version=first["version"])
        self.assertTrue(last["eof"])
        self.assertEqual(base64.b64decode(first["data"]) + base64.b64decode(last["data"]), raw)
        self.assertEqual((self.root / "data").read_bytes(), raw)
        self.call("read", path="data", offset=0, length=agent.MAX_CHUNK + 1,
                  error="invalid_params")
        handle = self.start("empty", b"")
        self.call("writeCommit", writeId=handle)
        self.assertTrue(self.call("read", path="empty", offset=0, length=10)["eof"])

    def test_external_change_disconnect_and_stale_version_conflict(self):
        target = self.root / "script"
        target.write_bytes(b"first")
        target.chmod(0o750)
        current = self.call("stat", path="script")["version"]
        other = self.connect()
        self.call("writeBegin", path="script", version=current, size=1, session=other,
                  error="conflict")
        handle = self.start("script", b"update", current)
        target.write_bytes(b"changed by another writer")
        self.call("writeCommit", writeId=handle, error="conflict")
        self.call("writeCommit", writeId=handle, error="unknown_write")
        self.call("read", path="script", offset=1, length=2, version=current, error="conflict")
        self.call("delete", path="script", version=current, error="conflict")
        self.assertEqual(target.read_bytes(), b"changed by another writer")
        current = self.call("stat", path="script")["version"]
        one = self.start("script", b"one", current)
        two = self.start("script", b"two", current)
        self.call("writeCommit", writeId=two)
        self.call("writeCommit", writeId=one, error="conflict")
        self.assertEqual(target.read_bytes(), b"two")
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o750)
        target.chmod(0o440)
        self.call("writeBegin", path="script", version=self.call("stat", path="script")["version"],
                  size=0, error="permission_denied")
        self.assert_clean()

    def test_create_collision_abort_bad_chunk_and_limits(self):
        handle = self.start("data", b"mine")
        (self.root / "data").write_bytes(b"theirs")
        self.call("writeCommit", writeId=handle, error="exists")
        self.assertEqual((self.root / "data").read_bytes(), b"theirs")
        self.call("writeBegin", path="x", size=1, error="invalid_params")
        self.call("writeBegin", path="x", size=agent.MAX_FILE + 1, version=None,
                  error="too_large")
        for offset, data in ((0, "????"), (1, "YQ=="), (0, "YWI="), (0, "")):
            handle = self.call("writeBegin", path="x", size=1, version=None)["writeId"]
            self.call("writeChunk", writeId=handle, offset=offset, data=data,
                      error="invalid_params")
            self.call("writeAbort", writeId=handle, error="unknown_write")
        handle = self.call("writeBegin", path="x", size=1, version=None)["writeId"]
        self.call("writeCommit", writeId=handle, error="invalid_params")
        pending = [self.start(str(i), b"") for i in range(agent.MAX_WRITES)]
        self.call("writeBegin", path="x", size=1, version=None, error="busy")
        for handle in pending:
            self.call("writeAbort", writeId=handle)
        self.assert_clean()

    def test_disk_full_before_and_failure_after_publication(self):
        handle = self.start("new", b"payload")
        with patch.object(os, "fsync", side_effect=OSError(errno.ENOSPC, "disk full")):
            self.call("writeCommit", writeId=handle, error="no_space")
        self.assertFalse((self.root / "new").exists())
        handle = self.start("new", b"payload")
        with patch.object(os, "fsync", side_effect=[None, OSError(errno.EIO, "directory")]):
            self.call("writeCommit", writeId=handle, error="outcome_unknown")
        self.assertEqual((self.root / "new").read_bytes(), b"payload")
        self.call("writeCommit", writeId=handle, error="unknown_write")
        self.assert_clean()

    def test_changed_parent_is_not_retargeted_on_commit(self):
        directory = self.root / "a"
        directory.mkdir()
        handle = self.start("a/x", b"new contents")
        pending = self.call("writeBegin", path="a/y", version=None, size=1)["writeId"]
        directory.rename(self.root / "b")
        directory.mkdir()
        self.call("writeChunk", writeId=pending, data="YQ==", offset=0, error="conflict")
        self.call("writeCommit", writeId=handle, error="conflict")
        self.assertFalse((directory / "x").exists())
        self.assertFalse((self.root / "b/x").exists())
        self.assert_clean()

    def test_nonrecursive_delete_case_only_rename_and_no_overwrite(self):
        self.call("mkdir", path="dir")
        self.call("mkdir", path="dir", error="exists")
        (self.root / "dir/FILE").write_bytes(b"one")
        (self.root / "dir/other").write_bytes(b"two")
        directory = self.call("stat", path="dir")
        self.call("delete", path="dir", version=directory["version"], error="not_empty")
        info = self.call("stat", path="dir/FILE")
        self.call("rename", path="dir/FILE", newPath="dir/other", version=info["version"],
                  error="exists")
        moved = self.call("rename", path="dir/FILE", newPath="dir/file", version=info["version"])
        self.assertEqual(moved["name"], "file")
        self.assertEqual((self.root / "dir/file").read_bytes(), b"one")
        self.assertEqual((self.root / "dir/other").read_bytes(), b"two")
        for path in ("dir/file", "dir/other", "dir"):
            self.call("delete", path=path, version=self.call("stat", path=path)["version"])
        self.assertFalse((self.root / "dir").exists())

    def test_literal_search_utf16_preview_and_version_pin(self):
        path = self.root / "search.txt"
        path.write_bytes(("\ufeffabc Needle\r\n🙂 Needle\n" + "ab" * 2500 +
                          "🙂 Needle" + "🌸" * 200).encode("utf-8"))
        response = self.call("search", query="needle", caseSensitive=False)
        self.assertFalse(response["truncated"])
        self.assertEqual(response["skipped"], 0)
        matches = response["matches"]
        self.assertEqual([(item["line"], item["column"]) for item in matches],
                         [(1, 5), (2, 4), (3, 5004)])
        self.assertEqual(matches[0]["previewOffset"], 4)
        self.assertEqual(matches[1]["previewOffset"], 3)
        for match in matches:
            preview = match["preview"].encode("utf-16-le")
            self.assertLessEqual(len(preview), 500)
            start = match["previewOffset"] * 2
            end = start + match["length"] * 2
            self.assertEqual(preview[start:end].decode("utf-16-le"), "Needle")
            self.assertEqual(match["version"], self.call("stat", path="search.txt")["version"])
        self.assertEqual(self.call("search", query="needle", caseSensitive=True)["matches"], [])
        self.assertEqual(self.call("search", query=".*", caseSensitive=True)["matches"], [])
        limited = self.call("search", query="Needle", caseSensitive=True, limit=2)
        self.assertEqual(len(limited["matches"]), 2)
        self.assertTrue(limited["truncated"])
        self.call("search", query="🌸" * 65, caseSensitive=True, error="invalid_params")
        self.call("search", query="x\ny", caseSensitive=True, error="invalid_params")
        self.call("search", query="x", caseSensitive=True, regex=True, error="invalid_params")

    def test_native_candidates_bound_scope_and_versions_without_returning_content(self):
        folder = self.root / "src"
        folder.mkdir()
        for leaf in ("sub", "skip", ".git"):
            (folder / leaf).mkdir()
            (folder / leaf / "A.txt").write_bytes(b"needle")
        (folder / "a.txt").write_bytes(b"other")
        (folder / "x.txt").write_bytes(b"excluded")
        (folder / "sample.md").write_bytes(b"excluded")
        (folder / "\U0001f331.txt").write_bytes(b"x")
        (folder / "bad.txt").write_bytes(b"\0")
        (folder / "q.txt").symlink_to("a.txt")
        request = dict(mode="nativeCandidates", folder="src", recursive=True,
                       include="?.txt", exclude="x.*", excludeFolders="skip", encoding="auto")
        response = self.call("search", **request)
        self.assertFalse(response["truncated"])
        self.assertEqual(response["skipped"], 1)
        self.assertCountEqual([item["path"] for item in response["files"]],
                              ["src/a.txt", "src/sub/A.txt", "src/\U0001f331.txt"])
        for item in response["files"]:
            self.assertEqual(set(item), {"path", "version", "size"})
            self.assertEqual(item["version"], self.call("stat", path=item["path"])["version"])
            self.assertEqual(item["size"], (self.root / item["path"]).stat().st_size)
        request["recursive"] = False
        self.assertCountEqual([item["path"] for item in self.call("search", **request)["files"]],
                              ["src/a.txt", "src/\U0001f331.txt"])
        for invalid in ({"query": ".*"}, {"recursive": 1}, {"include": [""]}, {"exclude": "a/b"}, {"include": "a\n\nb"},
                        {"encoding": "guess"}, {"excludeFolders": "\n".join(["x"] * 33)}, {"folder": "src/.git"}):
            self.call("search", error="invalid_params", **{**request, **invalid})

    def test_native_candidates_keep_windows_codec_authority_and_no_link_following(self):
        (self.root / "legacy").write_bytes("日本語".encode("cp932"))
        (self.root / "be").write_bytes(b"\xfe\xff" + "左\n右".encode("utf-16-be"))
        (self.root / "le").write_bytes(b"\xff\xfe" + "左\n右".encode("utf-16-le"))
        (self.root / "utf8").write_bytes(b"\xef\xbb\xbf" + "日本語".encode())
        (self.root / "link").symlink_to("legacy")
        request = dict(mode="nativeCandidates", folder="", recursive=True,
                       include="", exclude="", excludeFolders="")
        for codec, expected in (("auto", ["utf8", "le", "be"]), ("utf8", ["utf8"]),
                                ("utf16le", ["le"]), ("utf16be", ["be"]), ("cp932", ["legacy"])):
            response = self.call("search", encoding=codec, **request)
            self.assertCountEqual([item["path"] for item in response["files"]], expected)
            self.assertEqual(response["skipped"], 5 - len(expected))

    def test_word_candidates_and_native_folding_are_bounded_literal_data(self):
        sample = "needleBox _needle needle2 " * 400 + "\r\n"
        sample += "🌱 Needle NEEDLE 🌱日本語 日本 カタカナ ひらがな\r\n.* x"
        (self.root / "words.txt").write_text(sample, encoding="utf-8")
        pairs = "NnEeDdLl"
        result = self.call("search", query="needle 日本 .*", words=["needle", "日本", ".*"],
                           foldPairs=pairs, caseSensitive=False)
        self.assertFalse(result["truncated"])
        self.assertEqual(0, result["skipped"])
        self.assertEqual([(2, 4, 6), (2, 11, 6), (2, 24, 2), (3, 1, 2)],
                         [(row["line"], row["column"], row["length"]) for row in result["matches"]])
        sensitive = self.call("search", query="needle", words=["needle"], caseSensitive=True)
        self.assertEqual([], sensitive["matches"])
        limited = self.call("search", query="needle", words=["needle"], caseSensitive=False,
                            foldPairs=pairs, limit=1)
        self.assertTrue(limited["truncated"])
        self.assertEqual(1, len(limited["matches"]))
        for invalid in (dict(words=None), dict(words=[]), dict(words=[""]), dict(words=[17]),
                        dict(words=["other"]), dict(words=["n", "n"]), dict(foldPairs="Nn"),
                        dict(words=["n"], foldPairs="N"), dict(words=["n"], foldPairs="😀x"),
                        dict(words=["n"], foldPairs="nN" * 1025)):
            self.call("search", query="needle", caseSensitive=False, error="invalid_params", **invalid)
        self.call("search", query="needle", caseSensitive=True, words=["needle"], foldPairs=pairs,
                  error="invalid_params")

    def test_candidate_boundary_next_to_variation_selector_needs_native_classification(self):
        (self.root / "ivs").write_text("fooA\U000e0100 fooA\n", encoding="utf-8")
        for term, column in [("foo", 1), ("A\U000e0100", 4)]:
            reply = self.call("search", query=term, words=[term], caseSensitive=True)
            self.assertEqual([column], [hit["column"] for hit in reply["matches"]])

    def test_bom_utf16_search_keeps_surrogates_and_rejects_malformed_binary(self):
        sample = "名🙂 needle\r\nnothing\rneedle\n"
        for name, bom, codec in [("le", b"\xff\xfe", "utf-16-le"), ("be", b"\xfe\xff", "utf-16-be")]:
            (self.root / name).write_bytes(bom + sample.encode(codec))
        for i, raw in enumerate((b"\xff\xfe" + sample.encode("utf-16-le") + b"x",
                                 b"\xfe\xff\xd8\x00" + sample.encode("utf-16-be"),
                                 b"\xff\xfe" + ("\0" + sample).encode("utf-16-le"),
                                 sample.encode("utf-16-le"))):
            (self.root / f"bad-{i}").write_bytes(raw)
        for options in ({}, {"words": ["needle"]}):
            reply = self.call("search", query="needle", caseSensitive=True, **options)
            self.assertEqual(4, reply["skipped"])
            self.assertFalse(reply["truncated"])
            self.assertEqual(sorted((name, line, column) for name in ("le", "be")
                                    for line, column in ((1, 5), (3, 1))),
                             sorted((row["path"], row["line"], row["column"]) for row in reply["matches"]))

    def test_search_never_follows_links_or_reads_internal_or_binary_data(self):
        outside = self.root.parent / "hidden"
        outside.write_bytes(b"needle")
        (self.root / "symlink").symlink_to(outside)
        (self.root / "parent").symlink_to(self.root.parent)
        os.mkfifo(self.root / "fifo")
        (self.root / ".git").mkdir()
        (self.root / ".git/config").write_bytes(b"needle")
        (self.root / "binary").write_bytes(b"\0needle")
        (self.root / "invalid").write_bytes(b"\xffneedle")
        (self.root / "sub").mkdir()
        (self.root / "sub/ordinary").write_bytes(b"needle")
        handle = self.start("pending", b"needle")
        result = self.call("search", query="needle", caseSensitive=True)
        self.assertFalse(result["truncated"])
        self.assertEqual([match["path"] for match in result["matches"]], ["sub/ordinary"])
        self.assertEqual(result["skipped"], 5)
        self.call("writeAbort", writeId=handle)

    def make_git_fixture(self):
        if not os.access("/usr/bin/git", os.X_OK):
            self.skipTest("Linux /usr/bin/git required")
        env = {"PATH": "/usr/bin:/bin", "HOME": str(self.root.parent),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/dev/null",
               "GIT_TERMINAL_PROMPT": "0", "GIT_ALLOW_PROTOCOL": "", "LC_ALL": "C"}

        def git(*args):
            return subprocess.run(
                ["/usr/bin/git", "-c", "core.hooksPath=/dev/null", "-c", "user.name=Fixture",
                 "-c", "user.email=fixture@invalid", *args], cwd=self.root, env=env,
                check=True, capture_output=True, timeout=10, stdin=subprocess.DEVNULL).stdout

        git("init", "--quiet")
        (self.root / "Hello.txt").write_bytes(b"original\n")
        git("add", "--", "Hello.txt")
        git("commit", "--quiet", "--no-gpg-sign", "-m", "initial")
        (self.root / "Hello.txt").write_bytes(b"staged\n")
        git("add", "--", "Hello.txt")
        (self.root / "Hello.txt").write_bytes(b"senext-on-linux\n")
        (self.root / "-odd 日本.txt").write_bytes(b"untracked")
        return git

    def test_git_uses_only_private_inputs_and_literal_paths(self):
        self.make_git_fixture()
        # Invalid config would stop Git immediately if the original were loaded.
        (self.root / ".git/config").write_bytes(b"[not a valid config\n")
        (self.root / ".gitattributes").write_bytes(b"* filter=custom diff=custom\n")
        index = self.root / ".git/index"
        original = index.read_bytes(), index.stat().st_mtime_ns
        with patch.dict(os.environ, {"GIT_DIR": "/unrelated", "GIT_EXTERNAL_DIFF": "false",
                                     "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "invalid"}):
            status = self.call("gitStatus")
            self.assertFalse(status["truncated"])
            self.assertIn("# branch.head ", status["porcelain"])
            self.assertIn("1 MM ", status["porcelain"])
            self.assertIn(" Hello.txt\0", status["porcelain"])
            self.assertIn("? -odd 日本.txt\0", status["porcelain"])
            unstaged = self.call("gitDiff", path="Hello.txt", staged=False)["patch"]
            self.assertIn("-staged\n+senext-on-linux\n", unstaged)
            staged = self.call("gitDiff", path="Hello.txt", staged=True)["patch"]
            self.assertIn("-original\n+staged\n", staged)
            self.assertEqual(self.call("gitDiff", path="*.txt", staged=False)["patch"], "")
        self.assertEqual((index.read_bytes(), index.stat().st_mtime_ns), original)
        self.assertFalse((self.root / ".git/index.lock").exists())
        self.call("gitDiff", path="../outside", staged=False, error="outside_root")
        self.call("gitDiff", path=".git/config", staged=False, error="invalid_params")
        self.call("gitStatus", args=["commit"], error="invalid_params")

    def test_git_rejects_discovery_links_and_unbounded_results(self):
        self.call("gitStatus", error="not_repository")
        self.make_git_fixture()
        nested = self.root / "nested"
        nested.mkdir()
        other = self.connect(open_folder=False)
        self.call("hello", session=other)
        self.call("openFolder", session=other, path=str(nested))
        self.call("gitStatus", session=other, error="not_repository")
        link = self.root / "link"
        link.symlink_to(self.root.parent)
        self.call("gitStatus", error="outside_root")
        link.unlink()
        (self.root / "Hello.txt").write_bytes(b"x" * (130 << 10) + b"\n")
        self.call("gitDiff", path="Hello.txt", staged=False, error="too_large")
        head = self.root / ".git/HEAD"
        head.unlink()
        head.symlink_to(self.root / "Hello.txt")
        self.call("gitStatus", error="outside_root")

    def git_proof(self, session=None):
        info = self.root.stat()
        return {"path": str(self.root),
                "device": info.st_dev if info.st_dev <= agent.MAX_ID else str(info.st_dev),
                "inode": info.st_ino if info.st_ino <= agent.MAX_ID else str(info.st_ino),
                "sessionId": self.call("hello", session=session)["sessionId"]}

    def native_fixture(self, authorize=True):
        git = self.make_git_fixture()
        git("config", "user.name", "Fixture")
        git("config", "user.email", "fixture@invalid")
        # Exercise repository configuration but never the account's own
        # Git settings, credential helpers, hooks, network or SSH targets.
        env = agent.native_git_environment()
        env.update({"HOME": str(self.root.parent), "GIT_CONFIG_NOSYSTEM": "1",
                    "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_ALLOW_PROTOCOL": "file"})
        for name in ("SSH_AUTH_SOCK", "XDG_CONFIG_HOME", "GNUPGHOME"):
            env.pop(name, None)
        override = patch.object(agent, "native_git_environment", return_value=env)
        override.start()
        self.addCleanup(override.stop)
        if authorize:
            self.assertEqual(self.call("gitAuthorize", **self.git_proof()), {"authorized": True})
        return git

    def test_git_live_authorization_bound_to_selected_session_and_repository(self):
        self.native_fixture(authorize=False)
        proof = self.git_proof()
        other = self.connect()
        with patch.object(agent.subprocess, "Popen", side_effect=AssertionError("Unexpected Git")):
            for key, value in (("device", True), ("inode", "123"), ("path", "/other"),
                               ("sessionId", self.git_proof(other)["sessionId"])):
                self.call("gitAuthorize", **{**proof, key: value}, error="stale_session")
            self.call("gitStatus", native=True, error="authorization_required")
            self.call("gitStage", path="Hello.txt", error="authorization_required")
            self.call("gitAuthorize", **proof)
            self.call("gitAuthorize", session=other, **proof, error="stale_session")
            self.call("gitHistory", session=other, error="authorization_required")
            (self.root / ".git").rename(self.root.parent / "retired")
            (self.root / ".git").mkdir()
            self.call("gitStatus", native=True, error="stale_session")
            self.root.rename(self.root.parent / "moved")
            self.root.mkdir()
            self.call("gitCommit", message="must not run", error="stale_session")

    def test_git_revision_reads_one_literal_blob_and_keeps_index_and_worktree(self):
        git = self.native_fixture()
        commit = git("rev-parse", "HEAD").decode().strip()
        index = (self.root / ".git/index").read_bytes()
        for ref, expected in (("HEAD", "original\n"), (commit, "original\n"),
                              ("", "staged\n"), ("~", "staged\n"), ("~0", "staged\n")):
            self.assertEqual(self.call("gitRevision", path="Hello.txt", ref=ref),
                             {"text": expected, "ref": "" if ref == "~" else ref})
        self.assertEqual((self.root / ".git/index").read_bytes(), index)
        self.assertEqual((self.root / "Hello.txt").read_bytes(), b"senext-on-linux\n")
        special = "-odd [*] 日本#%.txt"
        for name, data in ((special, b""), ("hello.txt", b"other\n"), ("nested/file", b"nested")):
            (self.root / name).parent.mkdir(exist_ok=True)
            (self.root / name).write_bytes(data)
            git("add", "--", name)
        git("commit", "--quiet", "--no-gpg-sign", "-m", "next")
        (self.root / "Hello.txt").unlink()
        (self.root / special).unlink()
        git("add", "-u")
        self.assertEqual(self.call("gitRevision", path=special, ref="HEAD")["text"], "")
        self.assertEqual(self.call("gitRevision", path="Hello.txt", ref="HEAD~1")["text"], "original\n")
        self.assertEqual(self.call("gitRevision", path="hello.txt", ref="~"), {"text": "other\n", "ref": "HEAD"})
        self.call("gitRevision", path="Hello.txt", ref="", error="not_found")
        self.call("gitRevision", path="HELLO.txt", ref="HEAD", error="not_found")
        self.call("gitRevision", path="nested", ref="HEAD", error="unsupported")
        self.call("gitRevision", path="nested", ref="", error="unsupported")
        self.assertFalse((self.root / "Hello.txt").exists())

    def test_git_compare_preserves_both_sides_without_touching_worktree_or_index(self):
        git = self.native_fixture()
        path = "Hello.txt"
        args = {"originalPath": path, "modifiedPath": path, "originalRef": "HEAD"}
        index = (self.root / ".git/index").read_bytes()
        self.assertEqual(self.call("gitCompare", **args, modifiedRef=""),
                         {"original": "original\n", "originalRef": "HEAD",
                          "modified": "staged\n", "modifiedRef": ""})
        args["originalRef"] = "~"
        self.assertEqual(self.call("gitCompare", **args),
                         {"original": "staged\n", "originalRef": "", "modified": "senext-on-linux\n"})
        self.assertEqual((self.root / ".git/index").read_bytes(), index)
        self.assertEqual((self.root / path).read_bytes(), b"senext-on-linux\n")
        (self.root / "hello.txt").write_bytes(b"")
        self.assertEqual(self.call("gitCompare", originalPath="hello.txt", modifiedPath=path, modifiedRef=""),
                         {"original": "", "modified": "staged\n", "modifiedRef": ""})
        git("rm", "--quiet", "--cached", "-f", "--", path)
        self.call("gitCompare", **args, error="not_found")
        (self.root / path).unlink()
        args["originalRef"] = "HEAD"
        self.call("gitCompare", **args, error="not_found")

    def test_git_compare_refuses_untrusted_or_invalid_pairs_and_working_file_changes(self):
        self.native_fixture(authorize=False)
        args = {"originalPath": "Hello.txt", "originalRef": "HEAD", "modifiedPath": "hello.txt"}
        self.call("gitCompare", **args, error="authorization_required")
        self.call("gitAuthorize", **self.git_proof())
        with patch.object(agent.subprocess, "Popen", side_effect=AssertionError("Unexpected Git")):
            for extra in ({"modifiedRef": None}, {"modifiedRef": "--help"},
                          {"modifiedPath": ".git/HEAD"}, {"extra": "x"}):
                self.call("gitCompare", **{**args, **extra}, error="invalid_params")
            self.call("gitCompare", originalPath="Hello.txt", modifiedPath="hello.txt", error="invalid_params")
            self.call("gitCompare", **{**args, "modifiedPath": "../other"}, error="outside_root")
        target = self.root / "hello.txt"
        target.symlink_to("Hello.txt")
        self.call("gitCompare", **args, error="outside_root")
        target.unlink()
        for data, code in ((b"\xff", "unsupported"), (b"\0", "unsupported"),
                           (b"z" * (1 + agent.GIT_OUTPUT_LIMIT), "too_large")):
            target.write_bytes(data)
            self.call("gitCompare", **args, error=code)
        target.write_text("before")
        read = os.pread
        def replace_during_read(fd, length, offset):
            data = read(fd, length, offset)
            target.write_text("changed after read")
            return data
        with patch.object(agent.os, "pread", side_effect=replace_during_read):
            self.call("gitCompare", **args, error="conflict")

    def test_git_revision_fails_closed_for_invalid_or_unsupported_inputs(self):
        git = self.native_fixture(authorize=False)
        self.call("gitRevision", path="Hello.txt", ref="HEAD", error="authorization_required")
        self.call("gitAuthorize", **self.git_proof())
        with patch.object(agent.subprocess, "Popen", side_effect=AssertionError("Unexpected Git")):
            for ref in (True, None, "HEAD:other", "-p", "^HEAD", "HEAD..main", "~4", "a" * 129):
                self.call("gitRevision", path="Hello.txt", ref=ref, error="invalid_params")
            self.call("gitRevision", path=".git/HEAD", ref="", error="invalid_params")
            self.call("gitRevision", path="../Hello.txt", ref="", error="outside_root")
            self.call("gitRevision", path="Hello.txt", ref="", extra=True, error="invalid_params")
        (self.root / "link").symlink_to("Hello.txt")
        for name, data in (("binary", b"x\0y"), ("invalid", b"\xff"), ("huge", b"x" * (129 << 10))):
            (self.root / name).write_bytes(data)
        git("add", "--", "link", "binary", "invalid", "huge")
        for name in ("link", "binary", "invalid"):
            self.call("gitRevision", path=name, ref="", error="unsupported")
        self.call("gitRevision", path="huge", ref="", error="too_large")
        self.call("gitRevision", path="Hello.txt", ref="~1", error="not_found")
        self.call("gitRevision", path="Hello.txt", ref="HEAD~10", error="git_failed")

    def test_git_live_keeps_passive_status_isolated_and_exposes_real_hook_refusal(self):
        git = self.native_fixture()
        marker = self.root / "hook-marker"
        hook = self.root / ".git/hooks/pre-commit"
        hook.parent.mkdir(exist_ok=True)
        hook.write_text("#!/bin/sh\nprintf invoked >hook-marker\n"
                        "echo 'hook refused private-test-marker' >&2\nexit 1\n")
        hook.chmod(0o700)
        git("config", "status.showUntrackedFiles", "no")
        self.assertIn("1 MM ", self.call("gitStatus")["porcelain"])
        self.assertFalse(marker.exists())
        self.assertIn("1 MM ", self.call("gitStatus", native=True)["porcelain"])
        before = git("rev-parse", "HEAD")
        self.sequence += 1
        reply = agent.dispatch(self.session, request(self.sequence, "gitCommit", message="hook-check"))
        self.assertEqual(json.loads(reply)["error"]["code"], "git_hook")
        self.assertNotIn(b"private-test-marker", reply)
        self.assertEqual(marker.read_text(), "invoked")
        self.assertEqual(git("rev-parse", "HEAD"), before)
        # An authorization ACK does not opt a later passive read into config.
        (self.root / ".git/config").write_text("[broken\n")
        self.assertIn("1 MM ", self.call("gitStatus")["porcelain"])
        self.call("gitStatus", native=True, error="git_failed")

    def test_git_live_literal_stage_unstage_commit_history_and_duplicate_id(self):
        git = self.native_fixture()
        odd = "-odd 日本.txt"
        self.call("gitStage", path=odd)
        self.assertEqual(git("show", ":" + odd), b"untracked")
        self.call("gitUnstage", path=odd)
        self.assertIn("? " + odd + "\0", self.call("gitStatus", native=True)["porcelain"])
        self.call("gitStage", path="Hello.txt")
        self.assertEqual(git("show", ":Hello.txt"), b"senext-on-linux\n")
        self.sequence += 1
        line = request(self.sequence, "gitCommit", message="literal --no-verify $(echo inert)")
        first = json.loads(agent.dispatch(self.session, line))
        self.assertTrue(first["ok"], first)
        # Losing the first ACK must not run another commit with the same id.
        duplicate = json.loads(agent.dispatch(self.session, line))
        self.assertEqual(duplicate["error"]["code"], "outcome_unknown")
        self.assertEqual(git("rev-list", "--count", "HEAD").strip(), b"2")
        history = self.call("gitHistory", limit=1)["text"]
        self.assertEqual(len(history.splitlines()), 1)
        self.assertIn("literal --no-verify $(echo inert)", history)
        (self.root / "Hello.txt").unlink()
        self.call("gitStage", path="Hello.txt")
        self.call("gitUnstage", path="Hello.txt")
        self.assertEqual(git("show", ":Hello.txt"), b"senext-on-linux\n")
        self.assertFalse((self.root / "Hello.txt").exists())

    def test_git_live_only_exact_current_hunks_can_change_the_index(self):
        git = self.native_fixture()
        path = self.root / "Hello.txt"
        data = [str(i) + "\n" for i in range(30)]
        path.write_text("".join(data))
        git("add", "--", path.name)
        git("commit", "-qm", "baseline")
        data[1] = "first new\n"
        data[28] = "last new\n"
        path.write_text("".join(data))
        diff = self.call("gitDiff", path=path.name, staged=False, native=True)["patch"]
        second = diff.index("\n@@ ", diff.index("\n@@ ") + 1) + 1
        selected = diff[:second]
        for invalid in (selected.replace("a/Hello.txt", "a/other"), selected + selected,
                        selected.replace("+first new", "+forged")):
            self.call("gitApplyPatch", path=path.name, patch=invalid, reverse=False, error="conflict")
        self.call("gitApplyPatch", path=path.name, patch=selected, reverse=False)
        staged = self.call("gitDiff", path=path.name, staged=True, native=True)["patch"]
        self.assertIn("+first new", staged)
        self.assertNotIn("+last new", staged)
        self.call("gitApplyPatch", path=path.name, patch=selected, reverse=False, error="conflict")
        self.call("gitApplyPatch", path=path.name, patch=staged, reverse=True)
        self.assertEqual(git("diff", "--cached"), b"")
        self.assertEqual(path.read_text(), "".join(data))

    def test_git_live_rejects_option_injection_traversal_and_whole_directory_stage(self):
        git = self.native_fixture()
        directory = self.root / "tracked"
        directory.mkdir()
        (directory / "one").write_bytes(b"one")
        git("add", "--", "tracked/one")
        (directory / "one").unlink()
        directory.rmdir()
        self.call("gitStage", path="tracked", error="unsupported")
        directory.write_text("file instead of directory")
        self.call("gitStage", path="tracked", error="unsupported")
        self.assertEqual(git("show", ":tracked/one"), b"one")
        (self.root / "link").symlink_to(self.root.parent)
        self.call("gitStage", path="link/out", error="outside_root")
        self.call("gitStage", path=":/*.txt", error="not_found")
        self.call("gitUnstage", path="../outside", error="outside_root")
        self.call("gitStage", path=".git/config", error="invalid_params")
        self.call("gitBranch", name="--detach", create=False, error="invalid_params")
        self.call("gitHistory", limit=101, error="invalid_params")
        self.call("gitCommit", message=" ", error="invalid_params")
        self.call("gitCommit", message="ok", args=["--amend"], error="invalid_params")
        self.call("gitStatus", native=1, error="invalid_params")
        self.call("gitPush", force=True, error="invalid_params")
        self.call("gitStash", action="clear", error="invalid_params")
        self.call("gitStash", action="apply", index=-1, error="invalid_params")
        self.assertEqual(git("show", ":Hello.txt"), b"staged\n")

    def test_git_live_branches_stash_and_topology(self):
        git = self.native_fixture()
        original = git("branch", "--show-current").decode().strip()
        self.call("gitStash", action="push", message="fixture changes")
        self.assertIn("fixture changes", self.call("gitStashList")["text"])
        self.assertTrue((self.root / "-odd 日本.txt").exists())
        self.call("gitBranch", name="test/topic", create=True)
        self.assertIn("* test/topic", self.call("gitBranches")["text"])
        self.call("gitBranch", name=original, create=False)
        self.assertIn("refs/heads/" + original, self.call("gitWorktrees")["text"])
        self.assertEqual(self.call("gitSubmodules")["text"], "")
        self.call("gitStash", action="pop", index=0)
        self.assertEqual((self.root / "Hello.txt").read_bytes(), b"senext-on-linux\n")
        self.assertEqual(self.call("gitStashList")["text"], "")

    def test_git_live_signing_failure_cannot_fall_back_to_an_unsigned_commit(self):
        git = self.native_fixture()
        git("config", "commit.gpgSign", "true")
        git("config", "gpg.program", "/bin/false")
        before = git("rev-parse", "HEAD")
        self.call("gitCommit", message="must be signed", error="git_signing")
        self.assertEqual(git("rev-parse", "HEAD"), before)
        self.assertEqual(git("show", ":Hello.txt"), b"staged\n")

    def test_git_live_upstream_sync_is_local_only_and_does_not_force(self):
        git = self.native_fixture()
        origin = self.root.parent / "origin.git"
        git("init", "--bare", "--quiet", str(origin))
        git("remote", "add", "origin", str(origin))
        self.call("gitPush", error="no_upstream")
        git("branch", "-M", "main")
        self.call("gitStage", path="Hello.txt")
        self.call("gitCommit", message="first update")
        # Fixture creation disables all Git network protocols, including
        # filesystem transports. Seed only this one local test repository.
        env = {"PATH": "/usr/bin:/bin", "HOME": str(self.root.parent),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/dev/null",
               "GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0"}
        subprocess.run(["/usr/bin/git", "push", "-u", "origin", "main"], cwd=self.root,
                       stdin=subprocess.DEVNULL, capture_output=True, timeout=10, check=True, env=env)
        self.call("gitFetch")
        self.call("gitPull")
        (self.root / "Hello.txt").write_bytes(b"publish\n")
        self.call("gitStage", path="Hello.txt")
        self.call("gitCommit", message="publish")
        self.call("gitPush")
        bare = "--git-dir=" + str(origin)
        self.assertEqual(git(bare, "rev-parse", "main"), git("rev-parse", "HEAD"))
        # A configured force refspec must not replace unrelated remote work.
        extra = git(bare, "commit-tree", "main^{tree}", "-p", "main", "-m", "independent")
        git(bare, "update-ref", "refs/heads/main", extra.decode().strip())
        git("config", "remote.origin.push", "+refs/heads/main:refs/heads/main")
        self.call("gitFetch")
        self.call("gitPush", error="conflict")
        self.assertEqual(git(bare, "rev-parse", "main"), extra)

    def incoming_change(self):
        git = self.native_fixture()
        git("branch", "-M", "main")
        git("stash", "push", "-m", "existing")
        saved = git("rev-parse", "refs/stash")
        path = self.root / "Hello.txt"
        path.write_bytes(b"top\n1\n2\n3\n4\n5\n6\nbottom\n")
        git("add", "--", "Hello.txt")
        git("commit", "-qm", "common")
        base = git("rev-parse", "HEAD").decode().strip()
        origin = self.root.parent / "sync.git"
        git("init", "--quiet", "--bare", str(origin))
        git("remote", "add", "origin", str(origin))
        git("config", "branch.main.remote", "origin")
        git("config", "branch.main.merge", "refs/heads/main")
        path.write_bytes(path.read_bytes().replace(b"top", b"incoming"))
        git("commit", "-qam", "incoming")
        self.call("gitPush")
        # Move only this fixture's branch back to the shared base.
        git("reset", "--hard", base)
        return git, path, "--git-dir=" + str(origin), saved

    @staticmethod
    def pull_options(**extra):
        return {"branch": "main", "upstream": "origin/main", "autoStash": True, "rebase": False, **extra}

    def test_pull_preserves_existing_stash_and_requires_explicit_auto_stash(self):
        git, path, bare, saved = self.incoming_change()
        original = path.read_bytes().replace(b"bottom", b"mine")
        path.write_bytes(original)
        for options in ({}, self.pull_options(autoStash=False)):
            self.call("gitPull", **options, error="conflict")
            self.assertEqual(original, path.read_bytes())
            self.assertEqual(saved, git("rev-parse", "refs/stash"))
        self.call("gitPull", **self.pull_options())
        self.assertEqual(git(bare, "rev-parse", "main"), git("rev-parse", "HEAD"))
        self.assertEqual(original.replace(b"top", b"incoming"), path.read_bytes())
        self.assertEqual(saved, git("rev-parse", "refs/stash"))
        self.assertEqual(b"untracked", (self.root / "-odd 日本.txt").read_bytes())

    def test_sync_rebase_preserves_dirty_edits_and_only_pushes_ahead_commits(self):
        git, path, bare, saved = self.incoming_change()
        (self.root / "other").write_bytes(b"local commit\n")
        git("add", "--", "other")
        git("commit", "-qm", "other")
        original = path.read_bytes().replace(b"bottom", b"dirty")
        path.write_bytes(original)
        remote = git(bare, "rev-parse", "main")
        self.call("gitSync", **self.pull_options(), error="conflict")
        self.assertEqual(remote, git(bare, "rev-parse", "main"))
        self.assertEqual(original, path.read_bytes())
        self.call("gitSync", **self.pull_options(rebase=True))
        self.assertEqual(git(bare, "rev-parse", "main"), git("rev-parse", "HEAD"))
        self.assertEqual(remote, git("rev-parse", "HEAD^"))
        self.assertEqual(original.replace(b"top", b"incoming"), path.read_bytes())
        self.assertNotIn(b"dirty", git(bare, "show", "main:Hello.txt"))
        self.assertEqual(saved, git("rev-parse", "refs/stash"))
        # A second sync at parity must not even run the pre-push hook.
        hook = self.root / ".git/hooks/pre-push"
        hook.write_text("#!/bin/sh\nexit 1\n", encoding="ascii")
        hook.chmod(0o700)
        self.call("gitSync", **self.pull_options())

    def test_rebase_conflict_leaves_the_manual_abort_and_autostash_to_git(self):
        git, path, bare, saved = self.incoming_change()
        path.write_bytes(path.read_bytes().replace(b"top", b"local commit"))
        git("commit", "-qam", "local")
        local = git("rev-parse", "HEAD")
        remote = git(bare, "rev-parse", "main")
        dirty = path.read_bytes().replace(b"bottom", b"dirty")
        path.write_bytes(dirty)
        self.call("gitSync", **self.pull_options(rebase=True), error="git_rebase_conflict")
        self.assertIn(b"Hello.txt", git("ls-files", "--unmerged"))
        self.assertEqual(remote, git(bare, "rev-parse", "main"))
        git("rebase", "--abort")
        self.assertEqual(local, git("rev-parse", "HEAD"))
        self.assertEqual(dirty, path.read_bytes())
        self.assertEqual(saved, git("rev-parse", "refs/stash"))

    def test_sync_distinguishes_push_failure_after_a_successful_pull(self):
        git, path, bare, saved = self.incoming_change()
        (self.root / "extra").write_bytes(b"local commit\n")
        git("add", "--", "extra")
        git("commit", "-qm", "local")
        remote = git(bare, "rev-parse", "main")
        path.write_bytes(path.read_bytes().replace(b"bottom", b"dirty"))
        hook = self.root / ".git/hooks/pre-push"
        hook.write_text("#!/bin/sh\nexit 1\n", encoding="ascii")
        hook.chmod(0o700)
        self.call("gitSync", **self.pull_options(rebase=True), error="git_sync_push_failed")
        self.assertEqual(remote, git(bare, "rev-parse", "main"))
        self.assertEqual(remote, git("rev-parse", "HEAD^"))
        self.assertEqual(b"incoming\n1\n2\n3\n4\n5\n6\ndirty\n", path.read_bytes())
        self.assertEqual(saved, git("rev-parse", "refs/stash"))

    def test_autostash_restore_conflict_stops_before_push_and_retains_both_stashes(self):
        git, path, bare, saved = self.incoming_change()
        (self.root / "other").write_bytes(b"local\n")
        git("add", "--", "other")
        git("commit", "-qm", "local")
        remote = git(bare, "rev-parse", "main")
        path.write_bytes(b"mine\n")
        self.call("gitSync", **self.pull_options(rebase=True), error="git_autostash_conflict")
        self.assertEqual(remote, git(bare, "rev-parse", "main"))
        self.assertIn(b"Hello.txt", git("ls-files", "--unmerged"))
        self.assertEqual(b"mine\n", git("show", "stash@{0}:Hello.txt"))
        self.assertEqual(saved, git("rev-parse", "stash@{1}"))

    def test_sync_rejects_stale_or_changed_destinations_and_untyped_options(self):
        git, path, bare, saved = self.incoming_change()
        before = git("rev-parse", "HEAD")
        for invalid in ({}, self.pull_options(rebase=1), self.pull_options(autoStash=1),
                        self.pull_options(force=True), self.pull_options(upstream="")):
            self.call("gitSync", **invalid, error="invalid_params")
        for key in ("branch", "upstream"):
            self.call("gitSync", **self.pull_options(**{key: "different"}), error="stale_version")
        self.assertEqual(before, git("rev-parse", "HEAD"))
        hook = self.root / ".git/hooks/post-merge"
        hook.write_text("#!/bin/sh\n/usr/bin/git config remote.origin.pushurl /changed\n", encoding="ascii")
        hook.chmod(0o700)
        self.call("gitSync", **self.pull_options(), error="stale_version")
        self.assertEqual(git(bare, "rev-parse", "main"), git("rev-parse", "HEAD"))
        self.assertTrue(path.read_bytes().startswith(b"incoming"))
        self.assertEqual(saved, git("rev-parse", "refs/stash"))

    def test_git_live_missing_tool_interruption_and_bounded_redacted_diagnostics(self):
        self.native_fixture()
        with patch.object(agent.subprocess, "Popen", side_effect=FileNotFoundError()):
            self.call("gitStage", path="Hello.txt", error="git_unavailable")
        with patch.object(agent, "communicate_git", side_effect=agent.Failure("timeout", "injected")):
            self.call("gitStatus", native=True, error="timeout")
            self.call("gitCommit", message="interrupted", error="outcome_unknown")
        for error, code in ((b"gpg failed to sign the data", "git_signing"),
                            (b"authentication failed", "git_authentication"),
                            (b"pre-receive hook declined", "git_hook")):
            failure = agent.git_command_failure(error + b" secret-marker")
            self.assertEqual(failure.code, code)
            self.assertNotIn("secret-marker", str(failure))
        env = agent.native_git_environment()
        self.assertEqual(env["GIT_TERMINAL_PROMPT"], "0")
        self.assertIn("BatchMode=yes", env["GIT_SSH_COMMAND"])
        self.assertIn("StrictHostKeyChecking=yes", env["GIT_SSH_COMMAND"])
