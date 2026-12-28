"""Sakura Editor NEXT Linux stdio agent. See PROTOCOL.md for the v1 contract."""

import base64
import binascii
import ctypes
import errno
import hashlib
import fnmatch
import hmac
import json
import os
import pwd
import re
import resource
import secrets
import select
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import time
from collections import namedtuple
from contextlib import contextmanager


MAX_FRAME = 1 << 20
MAX_CHUNK = 384 << 10
MAX_FILE = 256 << 20
MAX_ID = (1 << 63) - 1
MAX_CURSORS = 8
MAX_WRITES = 4
MAX_WATCH_DIRECTORIES = 128
STAGING_NAME = re.compile(r"\.sakura-write-[0-9a-f]{32}\.tmp")
DIRECTORY_FLAGS = os.O_DIRECTORY | os.O_CLOEXEC | os.O_RDONLY | os.O_NOFOLLOW
READ_FLAGS = os.O_RDONLY | os.O_CLOEXEC | os.O_NONBLOCK | os.O_NOFOLLOW


class Failure(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


def os_failure(exc):
    code = {
        errno.ENOENT: "not_found", errno.ENOTDIR: "not_directory",
        errno.ELOOP: "outside_root", errno.EISDIR: "not_file",
        errno.EEXIST: "exists", errno.ENOTEMPTY: "not_empty",
        errno.EPERM: "permission_denied", errno.EACCES: "permission_denied",
        errno.EROFS: "read_only", errno.ENOSPC: "no_space", errno.EDQUOT: "no_space",
        errno.ENAMETOOLONG: "too_large", errno.EFBIG: "too_large",
        errno.EXDEV: "cross_device", errno.ENOSYS: "unsupported",
        errno.EOPNOTSUPP: "unsupported",
    }.get(exc.errno, "io_error")
    # Never put paths, request data, or a traceback in the reply.
    return Failure(code, errno.errorcode.get(exc.errno, "I/O failure"))


def require(condition, message="Invalid parameters"):
    if not condition:
        raise Failure("invalid_params", message)


def number(value, low, high):
    require(type(value) is int and low <= value <= high)
    return value


def token(value):
    require(isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value))
    return value


def checked_path(path, allow_root=False):
    require(isinstance(path, str) and "\0" not in path)
    if not path and allow_root:
        return ""
    if not path or path.startswith("/"):
        raise Failure("outside_root", "Expected a workspace-relative path")
    require(len(path.encode("utf-8")) <= 4095, "Path too long")
    for part in path.split("/"):
        if part in ("", ".", "..") or STAGING_NAME.fullmatch(part):
            raise Failure("outside_root", "Invalid or reserved path component")
        require(len(part.encode("utf-8")) <= 255, "Component too long")
    return path


def identity(info):
    return info.st_dev, info.st_ino


def same_inode(first, second):
    if identity(first) != identity(second):
        raise Failure("conflict", "File identity changed")


def file_kind(info):
    mode = info.st_mode
    if stat.S_ISREG(mode):
        return "file"
    if stat.S_ISDIR(mode):
        return "directory"
    if stat.S_ISLNK(mode):
        return "symlink"
    return "other"


def check_regular(info, directory_allowed=False):
    if directory_allowed and stat.S_ISDIR(info.st_mode):
        return
    if stat.S_ISLNK(info.st_mode):
        raise Failure("outside_root", "Symbolic link traversal is disabled")
    if not stat.S_ISREG(info.st_mode):
        raise Failure("not_file", "Expected a regular file")
    if info.st_nlink != 1:
        raise Failure("unsupported", "Hard-linked files are unsupported")


def check_directory(fd, expected):
    # Reject a directory renamed away from the selected workspace while a
    # cursor or staged upload was open. This also detects a removed root.
    if os.readlink("/proc/self/fd/%d" % fd) != expected:
        raise Failure("conflict", "Directory moved or was removed")


def walk_directory(base_fd, path, expected):
    fd = os.dup(base_fd)
    try:
        if path:
            for part in path.split("/"):
                try:
                    child = os.open(part, DIRECTORY_FLAGS, dir_fd=fd)
                except NotADirectoryError:
                    if stat.S_ISLNK(os.stat(part, dir_fd=fd, follow_symlinks=False).st_mode):
                        raise Failure("outside_root", "Symbolic link traversal is disabled")
                    raise
                os.close(fd)
                fd = child
        check_directory(fd, expected)
        return fd
    except BaseException:
        os.close(fd)
        raise


def rename_exclusive(src_dir, src, dest_dir, dest):
    # A check for absence followed by rename() would clobber a racing create.
    try:
        renameat2 = ctypes.CDLL(None, use_errno=True).renameat2
    except AttributeError:
        raise Failure("unsupported", "renameat2 is unavailable")
    renameat2.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_int,
                          ctypes.c_char_p, ctypes.c_uint)
    renameat2.restype = ctypes.c_int
    if renameat2(src_dir, os.fsencode(src), dest_dir, os.fsencode(dest), 1) != 0:
        err = ctypes.get_errno()
        if err == errno.EINVAL:
            raise Failure("unsupported", "RENAME_NOREPLACE is unavailable for this path")
        raise OSError(err, os.strerror(err))


@contextmanager
def after_mutation():
    """A mutation has already happened. Do not report a retryable precondition error."""
    try:
        yield
    except Exception as exc:
        raise Failure("outcome_unknown", "Check the affected paths before continuing") from exc


def host_info():
    if sys.platform != "linux" or sys.getfilesystemencoding() != "utf-8":
        raise Failure("unsupported", "Linux with a UTF-8 filesystem encoding required")
    user = pwd.getpwuid(os.geteuid())
    host = os.uname()
    machine_id = ""
    try:
        with open("/etc/machine-id", "rb") as stream:
            raw = stream.read(64).strip()
        if re.fullmatch(b"[0-9a-f]{32}", raw) and raw != b"0" * 32:
            machine_id = hmac.new(raw, b"Sakura Editor NEXT remote v1", "sha256").hexdigest()
    except OSError:
        pass  # An unavailable binding must remain distinguishable from a stable one.
    distribution = "Linux"
    try:
        with open("/etc/os-release", "r", encoding="utf-8") as stream:
            for line in stream.read(16384).splitlines():
                if line.startswith("PRETTY_NAME="):
                    distribution = line.partition("=")[2].strip('"') or distribution
                    break
    except (OSError, UnicodeError):
        pass
    try:
        libc = os.confstr("CS_GNU_LIBC_VERSION") or "unknown"
    except (OSError, ValueError):
        libc = "unknown"
    return {
        "user": user.pw_name, "uid": user.pw_uid, "home": user.pw_dir,
        "machineId": machine_id, "hostname": host.nodename,
        "distribution": distribution, "kernel": host.release,
        "os": host.sysname, "arch": host.machine,
        "libc": libc, "python": sys.version.split()[0],
    }


class DirectoryPage:
    def __init__(self, fd, path, version):
        self.fd = fd
        self.path = path
        self.version = version
        self.entries = os.scandir(fd)
        self.next_entry = next(self.entries, None)

    def take(self):
        entry = self.next_entry
        self.next_entry = next(self.entries, None)
        return entry

    def close(self):
        self.entries.close()
        os.close(self.fd)


class StagedWrite:
    def __init__(self, parent_fd, path, version, size, mode):
        self.parent = os.dup(parent_fd)
        self.path = path
        self.version = version
        self.size = size
        self.mode = mode
        self.offset = 0
        self.temporary = ".sakura-write-" + secrets.token_hex(16) + ".tmp"
        try:
            self.fd = os.open(self.temporary, os.O_CREAT | os.O_EXCL | os.O_WRONLY |
                              os.O_CLOEXEC | os.O_NOFOLLOW, 0o600, dir_fd=self.parent)
        except BaseException:
            os.close(self.parent)
            raise

    def append(self, offset, data):
        require(number(offset, 0, self.size) == self.offset, "Unexpected write offset")
        require(isinstance(data, str) and 0 < len(data) <= MAX_CHUNK * 4 // 3)
        try:
            raw = base64.b64decode(data, validate=True)
        except (ValueError, binascii.Error):
            raise Failure("invalid_params", "Invalid base64")
        require(base64.b64encode(raw).decode("ascii") == data and len(raw) <= MAX_CHUNK)
        require(self.offset + len(raw) <= self.size, "Declared byte count exceeded")
        pending = memoryview(raw)
        while pending:
            count = os.write(self.fd, pending)
            if count <= 0:
                raise Failure("io_error", "Incomplete write")
            self.offset += count
            pending = pending[count:]
        return {"offset": self.offset}

    def check_staging(self):
        info = os.fstat(self.fd)
        check_regular(info)
        same_inode(info, os.stat(self.temporary, dir_fd=self.parent, follow_symlinks=False))
        if info.st_size != self.offset:
            raise Failure("conflict", "Staging file changed")
        return info

    def close(self):
        try:
            if self.temporary:
                try:
                    entry = os.stat(self.temporary, dir_fd=self.parent, follow_symlinks=False)
                    same_inode(entry, os.fstat(self.fd))
                    os.unlink(self.temporary, dir_fd=self.parent)
                except FileNotFoundError:
                    pass
                except (Failure, OSError) as exc:
                    raise Failure("cleanup_failed", "Staging file cleanup unconfirmed") from exc
        finally:
            try:
                os.close(self.fd)
            finally:
                os.close(self.parent)


class Workspace:
    def __init__(self, path, session_id=None):
        require(isinstance(path, str) and path.startswith("/"))
        relative = checked_path(path[1:], allow_root=True)
        base = os.open("/", DIRECTORY_FLAGS)
        try:
            self.root = walk_directory(base, relative, path)
        finally:
            os.close(base)
        self.path = path
        self.session_id = session_id
        self.key = secrets.token_bytes(32)
        self.cursors = {}
        self.writes = {}
        self.listed = {}
        # The agent is single-threaded. New files should respect the user's umask.
        mask = os.umask(0o077)
        os.umask(mask)
        self.creation_mode = 0o666 & ~mask

    def close(self):
        failed = False
        for resource in (*self.writes.values(), *self.cursors.values()):
            try:
                resource.close()
            except (Failure, OSError):
                failed = True
        self.writes.clear()
        self.cursors.clear()
        self.listed.clear()
        os.close(self.root)
        if failed:
            raise Failure("cleanup_failed", "Workspace cleanup unconfirmed")

    def version(self, path, info):
        values = (path, info.st_dev, info.st_ino, info.st_size, info.st_mode,
                  info.st_nlink, info.st_mtime_ns, info.st_ctime_ns)
        encoded = json.dumps(values, separators=(",", ":")).encode("ascii")
        return hmac.new(self.key, encoded, hashlib.sha256).hexdigest()

    def check_version(self, path, info, expected):
        if not hmac.compare_digest(token(expected), self.version(path, info)):
            raise Failure("conflict", "File version changed")

    def entry(self, path, info):
        if not -(1 << 63) <= info.st_mtime_ns <= MAX_ID:
            raise Failure("unsupported", "Timestamp outside the wire integer range")
        return {
            "name": os.path.basename(path or self.path) or "/",
            "type": file_kind(info), "size": info.st_size, "mtimeNs": info.st_mtime_ns,
            "mode": stat.S_IMODE(info.st_mode), "links": info.st_nlink,
            "version": self.version(path, info),
        }

    def describe(self):
        info = os.fstat(self.root)
        device, inode = identity(info)
        return {"path": self.path, "version": self.version("", info),
                "device": device if device <= MAX_ID else str(device),
                "inode": inode if inode <= MAX_ID else str(inode)}

    @contextmanager
    def parent(self, path):
        directory, name = os.path.split(checked_path(path))
        fd = walk_directory(self.root, directory, self.absolute(directory))
        try:
            yield fd, name
        finally:
            os.close(fd)

    def absolute(self, path):
        return os.path.join(self.path, path) if path else self.path

    def metadata(self, params):
        path = checked_path(params.get("path"), allow_root=True)
        if not path:
            check_directory(self.root, self.path)
            return self.entry("", os.fstat(self.root))
        with self.parent(path) as (parent, name):
            return self.entry(path, os.stat(name, dir_fd=parent, follow_symlinks=False))

    def list_page(self, params):
        path = checked_path(params.get("path"), allow_root=True)
        limit = number(params.get("limit", 128), 1, 512)
        cursor = params.get("cursor")
        if cursor is None:
            # A dup of the root shares its seek position. Open "." for an
            # independent directory stream per enumeration, including the root.
            handle = walk_directory(self.root, path, self.absolute(path))
            try:
                fd = os.open(".", DIRECTORY_FLAGS, dir_fd=handle)
            finally:
                os.close(handle)
            try:
                page = DirectoryPage(fd, path, self.version(path, os.fstat(fd)))
            except BaseException:
                os.close(fd)
                raise
        else:
            page = self.cursors.pop(token(cursor), None)
            if page is None:
                raise Failure("invalid_cursor", "Expired directory cursor")
        try:
            require(page.path == path, "Cursor belongs to another directory")
            check_directory(page.fd, self.absolute(path))
            entries = []
            unsupported = 0
            for _ in range(limit):
                if page.next_entry is None:
                    break
                name = page.take().name
                child = os.path.join(path, name)
                try:
                    representable = len(child.encode("utf-8")) <= 4095
                except UnicodeError:
                    representable = False
                if not representable:
                    unsupported += 1
                    continue
                if STAGING_NAME.fullmatch(name):
                    continue
                entries.append(self.entry(child, os.stat(name, dir_fd=page.fd,
                                                         follow_symlinks=False)))
            directory_info = os.fstat(page.fd)
            self.check_version(path, directory_info, page.version)
            # Browsing has a separate Workspace, discarded before selection.
            # Retain no directory handles merely because a listing was viewed.
            self.listed.pop(path, None)
            self.listed[path] = identity(directory_info)
            if len(self.listed) > 2 * MAX_WATCH_DIRECTORIES:
                self.listed.pop(next(iter(self.listed)))
            next_cursor = None
            if page.next_entry is not None:
                if len(self.cursors) == MAX_CURSORS:
                    self.cursors.pop(next(iter(self.cursors))).close()
                next_cursor = secrets.token_hex(32)
                self.cursors[next_cursor] = page
                page = None
            return {"entries": entries, "nextCursor": next_cursor,
                    "unsupportedNames": unsupported}
        finally:
            if page is not None:
                page.close()

    def read(self, params):
        path = params.get("path")
        offset = number(params.get("offset"), 0, MAX_FILE)
        length = number(params.get("length"), 1, MAX_CHUNK)
        with self.parent(path) as (parent, name):
            before = os.stat(name, dir_fd=parent, follow_symlinks=False)
            check_regular(before)
            if before.st_size > MAX_FILE:
                raise Failure("too_large", "File exceeds transfer limit")
            version = self.version(path, before)
            if offset or "version" in params:
                self.check_version(path, before, params.get("version"))
            require(offset <= before.st_size, "Read beyond end of file")
            fd = os.open(name, READ_FLAGS, dir_fd=parent)
            try:
                self.check_version(path, os.fstat(fd), version)
                data = os.pread(fd, length, offset)
                self.check_version(path, os.fstat(fd), version)
            finally:
                os.close(fd)
            self.check_version(path, os.stat(name, dir_fd=parent, follow_symlinks=False),
                               version)
            if len(data) != min(length, before.st_size - offset):
                raise Failure("io_error", "Unexpected file length")
            return {"data": base64.b64encode(data).decode("ascii"), "offset": offset,
                    "eof": offset + len(data) == before.st_size,
                    "version": version, "size": before.st_size}

    def existing(self, parent, path, version, directory_allowed=False):
        try:
            info = os.stat(os.path.basename(path), dir_fd=parent, follow_symlinks=False)
        except FileNotFoundError:
            raise Failure("conflict", "Expected file disappeared")
        check_regular(info, directory_allowed)
        self.check_version(path, info, version)
        return info

    def write_target(self, parent, path, version):
        name = os.path.basename(path)
        if version is None:
            try:
                os.stat(name, dir_fd=parent, follow_symlinks=False)
            except FileNotFoundError:
                return None
            raise Failure("exists", "Destination already exists")
        info = self.existing(parent, path, version)
        if info.st_uid != os.geteuid() or not info.st_mode & stat.S_IWUSR:
            raise Failure("permission_denied", "Expected an owner-writable file")
        if info.st_mode & (stat.S_ISUID | stat.S_ISGID | stat.S_ISVTX):
            raise Failure("unsupported", "Cannot preserve special permission bits")
        fd = os.open(name, READ_FLAGS, dir_fd=parent)
        try:
            self.check_version(path, os.fstat(fd), version)
            if os.listxattr(fd):
                raise Failure("unsupported", "Cannot preserve extended attributes or ACLs")
        finally:
            os.close(fd)
        return info

    def begin(self, params):
        path = params.get("path")
        require("version" in params, "Explicit version or null required")
        version = params["version"]
        size = number(params.get("size"), 0, MAX_ID)
        if size > MAX_FILE:
            raise Failure("too_large", "File exceeds transfer limit")
        if len(self.writes) >= MAX_WRITES:
            raise Failure("busy", "Too many pending writes")
        with self.parent(path) as (parent, _):
            target = self.write_target(parent, path, version)
            mode = stat.S_IMODE(target.st_mode) if target else self.creation_mode
            write_id = secrets.token_hex(32)
            self.writes[write_id] = StagedWrite(parent, path, version, size, mode)
            return {"writeId": write_id}

    def take_write(self, params):
        write_id = token(params.get("writeId"))
        upload = self.writes.pop(write_id, None)
        if upload is None:
            raise Failure("unknown_write", "Write is absent or already finalized")
        return write_id, upload

    def chunk(self, params):
        write_id, upload = self.take_write(params)
        try:
            check_directory(upload.parent, self.absolute(os.path.dirname(upload.path)))
            upload.check_staging()
            result = upload.append(params.get("offset"), params.get("data"))
            self.writes[write_id] = upload
            return result
        except BaseException:
            upload.close()
            raise

    def abort(self, params):
        _, upload = self.take_write(params)
        upload.close()
        return {}

    def publish(self, upload):
        require(upload.offset == upload.size, "Incomplete write")
        with self.parent(upload.path) as (parent, name):
            same_inode(os.fstat(upload.parent), os.fstat(parent))
            upload.check_staging()
            if os.listxattr(upload.fd):
                raise Failure("unsupported", "Staging file inherited extended attributes or ACLs")
            os.fchmod(upload.fd, upload.mode)
            os.fsync(upload.fd)
            check_directory(parent, self.absolute(os.path.dirname(upload.path)))
            staged = upload.check_staging()
            if upload.version is None:
                rename_exclusive(parent, upload.temporary, parent, name)
            else:
                # Optimistic check only. Linux rename is atomic publication, not
                # ConditionalAtomicReplace against arbitrary external writers.
                target = self.write_target(parent, upload.path, upload.version)
                if target.st_gid != staged.st_gid:
                    raise Failure("unsupported", "Cannot preserve file group")
                os.replace(upload.temporary, name, src_dir_fd=parent, dst_dir_fd=parent)
            upload.temporary = None
            with after_mutation():
                os.fsync(parent)
                info = os.stat(name, dir_fd=parent, follow_symlinks=False)
                same_inode(staged, info)
                return self.entry(upload.path, info)

    def commit(self, params):
        _, upload = self.take_write(params)
        try:
            return self.publish(upload)
        finally:
            if upload.temporary:
                upload.close()
            else:
                with after_mutation():
                    upload.close()

    def mkdir(self, params):
        path = params.get("path")
        with self.parent(path) as (parent, name):
            os.mkdir(name, dir_fd=parent)
            with after_mutation():
                os.fsync(parent)
                info = os.stat(name, dir_fd=parent, follow_symlinks=False)
                if not stat.S_ISDIR(info.st_mode):
                    raise Failure("conflict", "Directory changed")
                return self.entry(path, info)

    def rename(self, params):
        path = checked_path(params.get("path"))
        dest = checked_path(params.get("newPath"))
        require(path != dest, "Source and destination must differ")
        if any(write.path.startswith(path + "/") for write in self.writes.values()):
            raise Failure("busy", "Directory has pending writes")
        with self.parent(path) as (source, name), self.parent(dest) as (target, new_name):
            info = self.existing(source, path, params.get("version"), directory_allowed=True)
            rename_exclusive(source, name, target, new_name)
            with after_mutation():
                os.fsync(source)
                if os.path.dirname(path) != os.path.dirname(dest):
                    os.fsync(target)
                moved = os.stat(new_name, dir_fd=target, follow_symlinks=False)
                same_inode(info, moved)
                return self.entry(dest, moved)

    def delete(self, params):
        path = params.get("path")
        with self.parent(path) as (parent, name):
            info = self.existing(parent, path, params.get("version"), directory_allowed=True)
            if stat.S_ISDIR(info.st_mode):
                os.rmdir(name, dir_fd=parent)
            else:
                os.unlink(name, dir_fd=parent)
            with after_mutation():
                os.fsync(parent)
                return {}

    METHODS = {
        "stat": metadata, "list": list_page, "read": read,
        "writeBegin": begin, "writeChunk": chunk, "writeCommit": commit,
        "writeAbort": abort, "mkdir": mkdir, "rename": rename, "delete": delete,
    }


class DirectoryWatch:
    """One nonblocking Linux inotify queue, read only on explicit client polls."""

    # Linux UAPI <sys/inotify.h>. Never watch opens or reads: refreshing a
    # listing in response to a hint must not itself generate another hint.
    IN_MODIFY = 0x00000002
    IN_ATTRIB = 0x00000004
    IN_CLOSE_WRITE = 0x00000008
    IN_MOVED_FROM = 0x00000040
    IN_MOVED_TO = 0x00000080
    IN_CREATE = 0x00000100
    IN_DELETE = 0x00000200
    IN_DELETE_SELF = 0x00000400
    IN_MOVE_SELF = 0x00000800
    IN_UNMOUNT = 0x00002000
    IN_Q_OVERFLOW = 0x00004000
    IN_IGNORED = 0x00008000
    IN_ONLYDIR = 0x01000000
    MASK = (IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO |
            IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR)
    INVALIDATED = IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_Q_OVERFLOW | IN_IGNORED
    EVENT = struct.Struct("=iIII")
    POLL_BYTES = 64 << 10

    def __init__(self, workspace):
        self.workspace = workspace
        self.fd = None
        self.paths = {}
        self.bindings = {}
        self.pending = set()

    def close(self):
        fd, self.fd = self.fd, None
        self.paths.clear()
        self.bindings.clear()
        self.pending.clear()
        if fd is not None:
            os.close(fd)

    @staticmethod
    def checked_result(value):
        if value >= 0:
            return value
        err = ctypes.get_errno()
        if err in (errno.ENOSPC, errno.EMFILE, errno.ENFILE, errno.ENOMEM):
            raise Failure("watch_limit", "Linux watch limit reached")
        if err in (errno.ENOSYS, errno.EOPNOTSUPP, errno.ENODEV):
            raise Failure("unsupported", "Directory notifications are unavailable")
        raise OSError(err, os.strerror(err))

    def configure(self, params):
        require(set(params) == {"paths"} and isinstance(params["paths"], list))
        if len(params["paths"]) > MAX_WATCH_DIRECTORIES:
            raise Failure("too_large", "Directory watch limit exceeded")
        selected = {}
        for value in params["paths"]:
            path = checked_path(value, allow_root=True)
            require(path not in selected, "Duplicate directory")
            observed = self.workspace.listed.get(path, self.paths.get(path))
            if observed is None:
                raise Failure("not_listed", "List this directory before watching it")
            selected[path] = observed
        if not selected:
            self.close()
            return {"count": 0}
        if selected == self.paths:
            return {"count": len(selected)}

        try:
            libc = ctypes.CDLL(None, use_errno=True)
            init = libc.inotify_init1
            add = libc.inotify_add_watch
        except AttributeError:
            raise Failure("unsupported", "Linux inotify is unavailable")
        init.argtypes = (ctypes.c_int,)
        add.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_uint32)
        queue = self.checked_result(init(os.O_NONBLOCK | os.O_CLOEXEC))
        bindings = {}
        try:
            for path, expected in selected.items():
                absolute = self.workspace.absolute(path)
                directory = walk_directory(self.workspace.root, path, absolute)
                try:
                    if identity(os.fstat(directory)) != expected:
                        raise Failure("conflict", "Directory changed since listing")
                    # Follow only our own pinned fd, never a caller-supplied symlink.
                    name = b"/proc/self/fd/%d" % directory
                    wd = self.checked_result(add(queue, name, self.MASK))
                    check_directory(directory, absolute)
                    if wd in bindings:
                        raise Failure("unsupported", "Aliased directory watches")
                    bindings[wd] = path
                finally:
                    os.close(directory)
            # Arm the replacement first. Preserve changes to retained directories
            # from the old queue, including a conservative hint on old overflow.
            retained = self.paths.keys() & selected.keys()
            if retained:
                previous = self.changes()
                if previous is not None:
                    retained.intersection_update(previous)
            self.close()
            self.paths = selected
            self.bindings = bindings
            self.pending = retained
            self.fd = queue
        except BaseException:
            os.close(queue)
            raise
        return {"count": len(selected)}

    def changes(self):
        changed = self.pending.copy()
        try:
            data = os.read(self.fd, self.POLL_BYTES)
        except BlockingIOError:
            return changed
        except OSError:
            return None
        if not data:
            return None
        position = 0
        while position < len(data):
            if len(data) - position < self.EVENT.size:
                return None
            wd, mask, _, length = self.EVENT.unpack_from(data, position)
            position += self.EVENT.size
            end = position + length
            if end > len(data) or mask & self.INVALIDATED or wd not in self.bindings:
                return None
            name = data[position:end].split(b"\0", 1)[0]
            if not STAGING_NAME.fullmatch(os.fsdecode(name)):
                changed.add(self.bindings[wd])
            position = end
        # If even a maximum-size event would have fit, events arriving while
        # parsing this batch can wait for the next poll without a false overflow.
        if len(data) + self.EVENT.size + 256 > self.POLL_BYTES:
            ready = select.poll()
            ready.register(self.fd, select.POLLIN)
            if ready.poll(0):
                return None
        return changed

    def poll(self, params):
        require(not params)
        changed = self.changes() if self.fd is not None else set()
        self.pending.clear()
        if changed is not None:
            result = {"paths": sorted(changed), "overflow": False}
            if len(encode(result)) <= MAX_FRAME - 256:
                return result
        self.close()
        return {"paths": [], "overflow": True}

    METHODS = {"watchDirectories": configure, "pollChanges": poll}


class WorkspaceScan:
    """One bounded pass, reading only pinned, ordinary files. Never follow links."""

    def __init__(self, workspace):
        self.workspace = workspace
        self.deadline = time.monotonic() + 10
        self.remaining_entries = 16384
        self.remaining_bytes = 64 << 20
        self.skipped = 0

    def remaining(self):
        seconds = self.deadline - time.monotonic()
        if seconds <= 0:
            raise Failure("timeout", "Workspace scan timed out")
        return seconds

    def contents(self, parent, path, info, maximum):
        check_regular(info)
        self.remaining()
        if info.st_size > min(self.remaining_bytes, maximum):
            raise Failure("too_large", "Workspace scan byte limit exceeded")
        self.remaining_bytes -= info.st_size
        name = os.path.basename(path)
        version = self.workspace.version(path, info)
        fd = os.open(name, READ_FLAGS, dir_fd=parent)
        try:
            self.workspace.check_version(path, os.fstat(fd), version)
            data = os.pread(fd, info.st_size + 1, 0)
            self.workspace.check_version(path, os.fstat(fd), version)
        finally:
            os.close(fd)
        if len(data) != info.st_size:
            raise Failure("conflict", "Workspace file changed during scan")
        self.workspace.check_version(path, os.stat(name, dir_fd=parent, follow_symlinks=False),
                                     version)
        return data, version

    def metadata_file(self, path, maximum):
        try:
            with self.workspace.parent(path) as (parent, name):
                info = os.stat(name, dir_fd=parent, follow_symlinks=False)
                return self.contents(parent, path, info, maximum)[0]
        except FileNotFoundError:
            return None

    def walk(self, visit, directory="", *, search=False, depth=0, scope=None):
        if depth > 64:
            raise Failure("too_large", "Directory nesting limit exceeded")
        expected = self.workspace.absolute(directory)
        handle = walk_directory(self.workspace.root, directory, expected)
        try:
            fd = os.open(".", DIRECTORY_FLAGS, dir_fd=handle)
        finally:
            os.close(handle)
        try:
            with os.scandir(fd) as children:
                for item in children:
                    self.remaining()
                    self.remaining_entries -= 1
                    if self.remaining_entries < 0:
                        raise Failure("too_large", "Workspace scan entry limit exceeded")
                    if item.name == ".git":
                        if directory and not search:
                            raise Failure("unsupported", "Nested Git repositories are unsupported")
                        continue
                    if STAGING_NAME.fullmatch(item.name):
                        continue
                    path = os.path.join(directory, item.name)
                    try:
                        checked_path(path)
                    except (UnicodeError, Failure):
                        if not search:
                            raise Failure("unsupported", "Unrepresentable Git path")
                        self.skipped += 1
                        continue
                    check_directory(fd, expected)
                    try:
                        info = os.stat(item.name, dir_fd=fd, follow_symlinks=False)
                        if stat.S_ISDIR(info.st_mode):
                            if scope is None or scope.descend(item.name):
                                self.walk(visit, path, search=search, depth=depth + 1, scope=scope)
                        elif scope is not None and not scope.include(item.name):
                            continue
                        elif search and (not stat.S_ISREG(info.st_mode) or
                                         info.st_nlink != 1 or info.st_size > 2 << 20):
                            self.skipped += 1
                        else:
                            check_regular(info)
                            visit(fd, path, info)
                    except (FileNotFoundError, PermissionError):
                        if not search:
                            raise Failure("conflict", "Git input disappeared or is unreadable")
                        self.skipped += 1
            check_directory(fd, expected)
        finally:
            os.close(fd)


def utf16_length(text):
    return len(text.encode("utf-16-le")) // 2


def search_text(data):
    """Use the same unambiguous BOMs as the pinned replacement reader."""
    codec = "utf-16" if data.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    try:
        text = data.decode(codec)
    except UnicodeError:
        return None
    return None if "\0" in text else text


# Only reject joins guaranteed by CWordParse. The native parser decides
# ambiguous boundaries, including font-dependent character widths. Both sides
# of a join must belong to the same class. Never infer a boundary from Python
# Unicode word characters or a regular expression supplied by a workspace.
WORD_CLASSES = (
    re.compile(r"[0-9A-Z_a-z\u00c0-\u00d6\u00d8-\u00f6\u00f8-\u017f]"),
    re.compile(r"[\u3041-\u3096\u309d\u309e]"),
    re.compile(r"[\u30a1-\u30fa\u30fd\u30fe]"),
    re.compile(r"[\uff61-\uff9f]"),
    re.compile(r"[\u4e00-\u9fbb\u3400-\u4db5]"),
    re.compile(r"[\uff10-\uff19\uff21-\uff3a\uff41-\uff5a]"),
)


def word_join(line, index):
    # CNativeW treats a BMP character followed by an ideographic variation
    # selector as one unit. Leave that classification to the native parser.
    if index + 1 < len(line) and "\U000e0100" <= line[index + 1] <= "\U000e01ef":
        return False
    left, right = line[index - 1], line[index]
    if left.isascii() and right.isascii():
        return (left.isalnum() or left == "_") and (right.isalnum() or right == "_")
    return any(group.fullmatch(left) and group.fullmatch(right) for group in WORD_CLASSES)


class WordCandidates:
    """Bounded literal terms and one-to-one native case mappings."""
    def __init__(self, query, sensitive, words, pairs):
        require(isinstance(words, list) and 0 < len(words) <= 128)
        cursor = 0
        for term in words:
            require(isinstance(term, str) and term)
            position = query.find(term, cursor)
            require(position >= 0)
            cursor = position + len(term)
        require(isinstance(pairs, str) and len(pairs) <= 2048 and len(pairs) % 2 == 0)
        require(not sensitive or not pairs)
        require(all(ord(ch) <= 0xffff and ch not in "\0\r\n" for ch in pairs))
        self.fold = str.maketrans(pairs[::2], pairs[1::2])
        terms = sorted({term.translate(self.fold) for term in words}, key=len, reverse=True)
        self.pattern = re.compile("(?=(" + "|".join(map(re.escape, terms)) + "))")

    def spans(self, line, remaining):
        folded = line.translate(self.fold) if self.fold else line
        for i, match in enumerate(self.pattern.finditer(folded)):
            if i % 1024 == 0:
                remaining()
            start, end = match.span(1)
            if start and word_join(line, start):
                continue
            if end < len(line) and word_join(line, end):
                continue
            yield start, end


class NativeSearchCandidates:
    """Bounded metadata only. Windows owns expression syntax, ranges and substitution."""

    def __init__(self, workspace, params):
        require(set(params) == {"mode", "folder", "recursive", "include", "exclude",
                                "excludeFolders", "encoding"})
        self.folder = checked_path(params["folder"], allow_root=True)
        require(".git" not in self.folder.split("/"))
        self.recursive = params["recursive"]
        require(type(self.recursive) is bool)
        self.encoding = params["encoding"]
        require(self.encoding in ("auto", "utf8", "utf16le", "utf16be", "cp932"))
        self.includes = self.masks(params["include"])
        self.excludes = self.masks(params["exclude"])
        self.excluded_directories = self.masks(params["excludeFolders"])
        self.scan = WorkspaceScan(workspace)
        self.room = MAX_FRAME - 1024
        self.files = []

    @staticmethod
    def masks(items):
        require(isinstance(items, str))
        items = items.split("\n") if items else []
        require(len(items) <= 32)
        for mask in items:
            require(isinstance(mask, str) and 0 < utf16_length(mask) <= 255
                    and not any(c in mask for c in "\0\r\n/\\"))
        # Grep treats [ literally. Only * and ? have special meanings here.
        return tuple(mask.replace("[", "[[]") for mask in items)

    def descend(self, name):
        return self.recursive and not any(fnmatch.fnmatchcase(name, mask) for mask in self.excluded_directories)

    def include(self, name):
        return ((not self.includes or any(fnmatch.fnmatchcase(name, mask) for mask in self.includes))
                and not any(fnmatch.fnmatchcase(name, mask) for mask in self.excludes))

    def inspect(self, parent, path, info):
        data, version = self.scan.contents(parent, path, info, 2 << 20)
        kind = ("utf16le" if data.startswith(b"\xff\xfe") else
                "utf16be" if data.startswith(b"\xfe\xff") else "utf8")
        if self.encoding == "cp932":
            # Only Windows can decide whether a candidate round-trips through
            # its CP932 tables. Do not reinterpret BOM-marked Unicode as CP932.
            allowed = kind == "utf8" and not data.startswith(b"\xef\xbb\xbf") and b"\0" not in data
        else:
            allowed = self.encoding in ("auto", kind) and search_text(data) is not None
        if not allowed:
            self.scan.skipped += 1
            return
        candidate = {"path": path, "version": version, "size": len(data)}
        self.room -= len(encode(candidate))
        if self.room < 0:
            raise Failure("too_large", "Search candidate frame limit exceeded")
        self.files.append(candidate)

    def run(self):
        truncated = False
        try:
            self.scan.walk(self.inspect, self.folder, search=True, scope=self)
        except Failure as exc:
            if exc.code != "too_large":
                raise
            truncated = True
        return {"files": self.files, "truncated": truncated, "skipped": self.scan.skipped}


class SearchResults:
    def __init__(self, workspace, params):
        require(set(params) <= {"query", "caseSensitive", "limit", "words", "foldPairs"})
        require("words" in params or "foldPairs" not in params)
        query = params.get("query")
        require(isinstance(query, str) and 0 < utf16_length(query) <= 128)
        require(not any(character in query for character in "\0\r\n"))
        sensitive = params.get("caseSensitive")
        require(type(sensitive) is bool)
        self.words = None
        if "words" in params:
            self.words = WordCandidates(query, sensitive, params["words"], params.get("foldPairs", ""))
        else:
            self.pattern = re.compile(re.escape(query), 0 if sensitive else re.IGNORECASE)
        self.limit = number(params.get("limit", 128), 1, 256)
        self.scan = WorkspaceScan(workspace)
        self.matches = []
        self.room = MAX_FRAME - 1024

    def inspect(self, parent, path, info):
        data, version = self.scan.contents(parent, path, info, 2 << 20)
        text = search_text(data)
        if text is None:
            self.scan.skipped += 1
            return
        for line_number, line in enumerate(re.finditer(r"[^\r\n]*(?:\r\n?|\n|$)", text), 1):
            if line_number % 256 == 0:
                self.scan.remaining()
            content = line.group().rstrip("\r\n")
            previous = units = 0
            spans = (self.words.spans(content, self.scan.remaining) if self.words else
                     (match.span() for match in self.pattern.finditer(content)))
            for start, end in spans:
                if len(self.matches) == self.limit:
                    raise Failure("too_large", "Search result limit exceeded")
                units += utf16_length(content[previous:start])
                previous = start
                prefix = content[max(0, previous - 50):previous]
                preview = prefix + content[start:end + 250]
                # Clip only the trailing context, never half a surrogate pair.
                preview = preview.encode("utf-16-le")[:500].decode("utf-16-le", "ignore")
                result = {"path": path, "line": line_number, "column": units + 1,
                          "length": utf16_length(content[start:end]), "preview": preview,
                          "previewOffset": utf16_length(prefix), "version": version}
                self.room -= len(encode(result))
                if self.room < 0:
                    raise Failure("too_large", "Search frame limit exceeded")
                self.matches.append(result)

    def run(self):
        truncated = False
        try:
            self.scan.walk(self.inspect, search=True)
        except Failure as exc:
            if exc.code != "too_large":
                raise
            truncated = True
        return {"matches": self.matches, "skipped": self.scan.skipped, "truncated": truncated}


def isolated_index(data):
    """Accept only complete, ordinary v2/v3 SHA-1 indexes. Drop optional caches."""
    if len(data) < 32 or hashlib.sha1(data[:-20]).digest() != data[-20:]:
        raise Failure("unsupported", "Invalid or unsupported Git index")
    magic, version, count = struct.unpack_from(">4sII", data)
    if magic != b"DIRC" or version not in (2, 3) or count > 16384:
        raise Failure("unsupported", "Unsupported Git index layout")
    pos = 12
    end = len(data) - 20
    for _ in range(count):
        if pos + 62 >= end:
            raise Failure("unsupported", "Incomplete Git index")
        mode = struct.unpack_from(">I", data, pos + 24)[0]
        flags = struct.unpack_from(">H", data, pos + 60)[0]
        stop = data.find(b"\0", pos + 62, min(end, pos + 62 + 4096))
        if (mode not in (0o100644, 0o100755) or flags & 0x4000 or stop < 0 or
                flags & 0xfff != min(stop - pos - 62, 4095)):
            raise Failure("unsupported", "Unsupported Git index entry")
        path = checked_path(data[pos + 62:stop].decode("utf-8"))
        if ".git" in path.split("/"):
            raise Failure("unsupported", "Reserved Git index path")
        pos += (stop - pos + 8) & ~7
        if pos > end:
            raise Failure("unsupported", "Incomplete Git index entry")
    core = data[:pos]
    while pos < end:
        if pos + 8 > end or not 65 <= data[pos] <= 90:
            raise Failure("unsupported", "Required Git index extension is unsupported")
        pos += 8 + struct.unpack_from(">I", data, pos + 4)[0]
    if pos != end:
        raise Failure("unsupported", "Incomplete Git index extension")
    return core + hashlib.sha1(core).digest()


def limit_git():
    # The stdio agent is single-threaded. These limits apply only to its
    # dedicated, non-interactive Git child, including malformed object data.
    for kind, value in ((resource.RLIMIT_AS, 512 << 20), (resource.RLIMIT_CPU, 5),
                        (resource.RLIMIT_CORE, 0), (resource.RLIMIT_FSIZE, 0)):
        _, hard = resource.getrlimit(kind)
        if hard != resource.RLIM_INFINITY:
            value = min(value, hard)
        resource.setrlimit(kind, (value, value))


def capture_git(directory, args, scan):
    # Nothing inherited from the login shell, SSH agent, Git configuration,
    # credential helpers or user PATH. The only work tree is the private copy.
    env = {
        "PATH": "/usr/bin:/bin", "HOME": ".git", "LC_ALL": "C",
        "GIT_DIR": ".git", "GIT_WORK_TREE": ".", "GIT_CONFIG_NOSYSTEM": "1",
        "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_ATTR_NOSYSTEM": "1",
        "GIT_TERMINAL_PROMPT": "0", "GIT_ALLOW_PROTOCOL": "",
        "GIT_NO_LAZY_FETCH": "1", "GIT_NO_REPLACE_OBJECTS": "1",
        "GIT_LITERAL_PATHSPECS": "1", "GIT_OPTIONAL_LOCKS": "0",
    }
    command = ["/usr/bin/git", "--no-pager", "-c", "core.hooksPath=/dev/null",
               "-c", "core.fsmonitor=false", "-c", "protocol.allow=never",
               "-c", "maintenance.auto=false", *args]
    scan.remaining()
    try:
        child = subprocess.Popen(command, cwd=directory, env=env, stdin=subprocess.DEVNULL,
                                 stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                 start_new_session=True, preexec_fn=limit_git)
    except FileNotFoundError:
        raise Failure("git_unavailable", "Linux /usr/bin/git is unavailable")
    except subprocess.SubprocessError:
        raise Failure("unsupported", "Unable to apply Git process limits")
    output = bytearray()
    try:
        while True:
            if not select.select([child.stdout], [], [], scan.remaining())[0]:
                raise Failure("timeout", "Git command timed out")
            chunk = os.read(child.stdout.fileno(), 65536)
            if not chunk:
                break
            output.extend(chunk)
            if len(output) > 128 << 10:
                raise Failure("too_large", "Git output exceeds limit")
        try:
            if child.wait(timeout=scan.remaining()) != 0:
                raise Failure("git_failed", "Git could not read the isolated repository")
        except subprocess.TimeoutExpired:
            raise Failure("timeout", "Git command timed out")
    finally:
        child.stdout.close()
        if child.poll() is None:
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            child.wait()
    try:
        return output.decode("utf-8")
    except UnicodeError:
        raise Failure("unsupported", "Git output cannot be represented as UTF-8")


class GitSnapshot:
    """Run Git only over private, finite inputs. Never open the user's repo with Git."""

    def __init__(self, workspace):
        self.scan = WorkspaceScan(workspace)
        self.directory = None

    def store(self, path, data, executable=False):
        target = os.path.join(self.directory, checked_path(path))
        os.makedirs(os.path.dirname(target), mode=0o700, exist_ok=True)
        with open(target, "xb") as file:
            os.fchmod(file.fileno(), 0o700 if executable else 0o600)
            file.write(data)

    def copy(self, parent, path, info):
        if path.startswith(".git/objects/"):
            if not re.fullmatch(r"\.git/objects/(?:[0-9a-f]{2}/[0-9a-f]{38}|"
                                r"pack/pack-[0-9a-f]{40}\.(?:idx|pack))", path):
                if path.endswith(("/alternates", "/http-alternates", ".promisor")):
                    raise Failure("unsupported", "Shared or partial Git objects are unsupported")
                return
        data, _ = self.scan.contents(parent, path, info, 32 << 20)
        self.store(path, data, bool(info.st_mode & stat.S_IXUSR))

    def prepare(self):
        read = self.scan.metadata_file
        head = read(".git/HEAD", 4096)
        if head is None:
            raise Failure("not_repository", "Open a Git repository root")
        head = head.rstrip(b"\n")
        if head.startswith(b"ref: refs/heads/"):
            ref = checked_path(head[5:].decode("utf-8"))
            if any(c < 33 or c == 127 for c in head[5:]) or b"\\" in head:
                raise Failure("unsupported", "Invalid Git branch")
            commit = read(".git/" + ref, 128)
            if commit is None:
                packed = read(".git/packed-refs", 4 << 20) or b""
                for record in packed.splitlines():
                    if record[40:] == b" " + head[5:]:
                        commit = record[:40]
                        break
            if commit is not None:
                if not re.fullmatch(b"[0-9a-f]{40}\n?", commit):
                    raise Failure("unsupported", "Unsupported Git reference")
                self.store(".git/" + ref, commit.rstrip(b"\n") + b"\n")
        elif not re.fullmatch(b"[0-9a-f]{40}", head):
            raise Failure("unsupported", "Unsupported Git HEAD")
        self.store(".git/HEAD", head + b"\n")
        os.makedirs(os.path.join(self.directory, ".git/refs/heads"), exist_ok=True)
        os.mkdir(os.path.join(self.directory, ".git/objects"), 0o700)
        index = read(".git/index", 8 << 20)
        if index is not None:
            self.store(".git/index", isolated_index(index))
        exclude = read(".git/info/exclude", 1 << 20)
        if exclude is not None:
            self.store(".git/info/exclude", exclude)
        self.scan.walk(self.copy, ".git/objects")
        self.scan.walk(self.copy)

    def run(self, args):
        workspace = self.scan.workspace
        try:
            metadata = workspace.metadata({"path": ".git"})
        except FileNotFoundError:
            raise Failure("not_repository", "Open a Git repository root")
        if metadata["type"] != "directory":
            raise Failure("unsupported", "A local .git directory is required")
        home = pwd.getpwuid(os.geteuid()).pw_dir
        base = os.path.join(home, "tmp")
        if (not os.path.isabs(home) or os.path.realpath(home) != home or
                os.path.commonpath((base, workspace.path)) == workspace.path):
            raise Failure("unsupported", "A separate private temporary area is required")
        try:
            os.mkdir(base, 0o700)
        except FileExistsError:
            pass
        parent = os.open(base, DIRECTORY_FLAGS)
        try:
            check_directory(parent, base)
            info = os.fstat(parent)
            if info.st_uid != os.geteuid() or info.st_mode & 0o022:
                raise Failure("unsupported", "Temporary directory must be user-controlled")
            with tempfile.TemporaryDirectory(prefix="sakura-git-",
                                             dir="/proc/self/fd/%d" % parent) as scratch:
                self.directory = scratch
                try:
                    self.prepare()
                    return capture_git(scratch, args, self.scan)
                except UnicodeError:
                    raise Failure("unsupported", "Unsupported Git metadata encoding")
        finally:
            os.close(parent)


GIT_MUTATIONS = frozenset({
    "gitStage", "gitUnstage", "gitApplyPatch", "gitCommit", "gitFetch",
    "gitPull", "gitSync", "gitPush", "gitBranch", "gitStash",
})
GIT_OUTPUT_LIMIT = 128 << 10
GIT_NATIVE_TIMEOUT = 20


def git_repository_identity(workspace):
    """Bind both directories. Never discover a repository above the selected root."""
    check_directory(workspace.root, workspace.path)
    root = os.fstat(workspace.root)
    same_inode(root, os.stat(workspace.path, follow_symlinks=False))
    try:
        directory = os.open(".git", DIRECTORY_FLAGS, dir_fd=workspace.root)
    except FileNotFoundError:
        raise Failure("not_repository", "Select the Linux Git repository root")
    except (NotADirectoryError, IsADirectoryError):
        raise Failure("unsupported", "A repository-local .git directory is required")
    try:
        check_directory(directory, workspace.absolute(".git"))
        for name in ("HEAD", "config", "index", "refs", "objects", "commondir"):
            try:
                info = os.stat(name, dir_fd=directory, follow_symlinks=False)
            except FileNotFoundError:
                continue
            if name == "commondir" or stat.S_ISLNK(info.st_mode):
                raise Failure("unsupported", "Redirected Git metadata is unsupported")
            if name in ("objects", "refs"):
                if not stat.S_ISDIR(info.st_mode):
                    raise Failure("unsupported", "Invalid Git metadata directory")
            else:
                check_regular(info)
        return identity(root), identity(os.fstat(directory))
    finally:
        os.close(directory)


def native_git_limits():
    # Unlike passive Git, authorized operations can update refs, index and files.
    for kind, value in ((resource.RLIMIT_AS, 1 << 30), (resource.RLIMIT_CPU, 15),
                        (resource.RLIMIT_CORE, 0), (resource.RLIMIT_FSIZE, 1 << 30)):
        _, hard = resource.getrlimit(kind)
        if hard != resource.RLIM_INFINITY:
            value = min(value, hard)
        resource.setrlimit(kind, (value, value))


def native_git_environment():
    # Linux user and system Git configuration are deliberately active only on
    # the explicitly authorized channel. Never inherit Git environment overrides.
    user = pwd.getpwuid(os.geteuid())
    env = {
        "PATH": "/usr/bin:/bin", "HOME": user.pw_dir, "USER": user.pw_name,
        "LOGNAME": user.pw_name, "LC_ALL": "C", "GIT_DIR": ".git",
        "GIT_WORK_TREE": ".", "GIT_LITERAL_PATHSPECS": "1", "GIT_OPTIONAL_LOCKS": "0",
        "GIT_NO_LAZY_FETCH": "1", "GIT_TERMINAL_PROMPT": "0", "GIT_ASKPASS": "/bin/false",
        "SSH_ASKPASS": "/bin/false", "SSH_ASKPASS_REQUIRE": "never",
        "GIT_SSH_COMMAND": ("/usr/bin/ssh -oBatchMode=yes -oStrictHostKeyChecking=yes "
                            "-oUpdateHostKeys=no -oForwardAgent=no -oClearAllForwardings=yes"),
        "GIT_EDITOR": "/bin/false", "GIT_SEQUENCE_EDITOR": "/bin/false",
        "GIT_MERGE_AUTOEDIT": "no", "GCM_INTERACTIVE": "Never",
    }
    for key in ("SSH_AUTH_SOCK", "XDG_CONFIG_HOME", "GNUPGHOME"):
        if os.environ.get(key, "").startswith("/"):
            env[key] = os.environ[key]
    return env


def git_command_failure(stderr):
    # Do not forward raw hook/credential-helper diagnostics, URLs or tokens.
    text = bytes(stderr).lower()
    for fragments, code, message in (
        ((b"signing failed", b"failed to sign", b"no secret key", b"signing key"),
         "git_signing", "Linux Git signing failed. Check the signing key and non-interactive access."),
        ((b"authentication failed", b"terminal prompts disabled", b"could not read username",
          b"could not read password", b"permission denied (publickey", b"host key verification failed"),
         "git_authentication", "Linux Git authentication failed. Check credentials and host keys on Linux."),
        ((b"hook",), "git_hook", "A Linux Git hook refused the operation."),
        ((b"not a git repository",), "not_repository", "The selected Linux folder is not a Git repository."),
        ((b"non-fast-forward", b"not possible to fast-forward", b"would be overwritten", b"unmerged",
          b"updates were rejected"),
         "conflict", "Linux Git reported a conflict. Inspect the repository before continuing."),
    ):
        if any(fragment in text for fragment in fragments):
            return Failure(code, message)
    return Failure("git_failed", "Linux Git refused the operation. Check repository state, configuration and hooks.")


def communicate_git(child, data, deadline, *, pull=False):
    """Bound the input, both output streams and the complete child lifetime."""
    def remaining():
        left = deadline - time.monotonic()
        if left <= 0:
            raise Failure("timeout", "Linux Git exceeded its deadline")
        return left

    output, error = bytearray(), bytearray()
    readers = {child.stdout: output, child.stderr: error}
    source = memoryview(data)
    incomplete = False
    writers = []
    if source:
        os.set_blocking(child.stdin.fileno(), False)
        writers.append(child.stdin)
    while readers or writers:
        ready, writable, _ = select.select(list(readers), writers, [], remaining())
        if writable:
            try:
                count = os.write(child.stdin.fileno(), source[:65536])
                source = source[count:]
            except BlockingIOError:
                pass
            except BrokenPipeError:
                incomplete = True
                source = source[:0]
            if not source:
                child.stdin.close()
                writers.clear()
        for pipe in ready:
            chunk = os.read(pipe.fileno(), 65536)
            if not chunk:
                del readers[pipe]
                continue
            readers[pipe].extend(chunk)
            if len(readers[pipe]) > GIT_OUTPUT_LIMIT:
                raise Failure("too_large", "Linux Git output exceeded its limit")
    try:
        status = child.wait(timeout=remaining())
    except subprocess.TimeoutExpired:
        raise Failure("timeout", "Linux Git exceeded its deadline")
    if status < 0:
        raise Failure("git_interrupted", "Linux Git exited by signal")
    if pull and b"Applying autostash resulted in conflicts." in error:
        raise Failure("git_autostash_conflict", "Resolve conflicts and inspect the Linux stash list")
    if status:
        if pull and b"git rebase --" in error:
            raise Failure("git_rebase_conflict", "Resolve or abort the rebase on Linux")
        raise git_command_failure(error)
    if incomplete:
        raise Failure("git_interrupted", "Linux Git closed its input before accepting the request")
    return bytes(output)


def git_message(value, *, optional=False):
    require(isinstance(value, str) and "\0" not in value and len(value.encode("utf-8")) <= 8192)
    require(optional or value.strip(), "A commit message is required")
    return value


GitTracking = namedtuple("GitTracking", "branch remote ref short tracking")


class NativeGit:
    """One explicitly trusted operation. No Git command is selected by raw argv."""

    def __init__(self, workspace, binding):
        if binding is None:
            raise Failure("authorization_required", "Authorize Git for this Linux workspace first")
        self.workspace = workspace
        self.binding = binding
        self.deadline = time.monotonic() + GIT_NATIVE_TIMEOUT

    def verify(self):
        try:
            if git_repository_identity(self.workspace) == self.binding:
                return
        except (Failure, OSError) as exc:
            if isinstance(exc, Failure) and exc.code == "not_repository":
                raise
        raise Failure("stale_session", "The authorized Linux repository changed")

    def run(self, args, *, data=b"", mutation=False, pull=False):
        self.verify()
        if time.monotonic() >= self.deadline:
            raise Failure("timeout", "Linux Git exceeded its deadline")
        command = ["/usr/bin/git", "--no-pager", "-c", "color.ui=false",
                   "-c", "maintenance.auto=false", "-c", "gc.auto=0",
                   "-c", "credential.interactive=false", "-c", "submodule.recurse=false",
                   *args]
        try:
            child = subprocess.Popen(
                command, cwd="/proc/self/fd/%d" % self.workspace.root,
                env=native_git_environment(), stdin=subprocess.PIPE if data else subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                start_new_session=True, preexec_fn=native_git_limits)
        except FileNotFoundError:
            raise Failure("git_unavailable", "Linux /usr/bin/git is unavailable")
        except subprocess.SubprocessError:
            raise Failure("unsupported", "Unable to apply Linux Git process limits")
        try:
            result = communicate_git(child, data, self.deadline, pull=pull)
            try:
                self.verify()
            except (Failure, OSError):
                if mutation:
                    raise Failure("outcome_unknown", "The repository changed during the operation")
                raise
        except (Failure, OSError) as exc:
            if mutation and (isinstance(exc, OSError) or exc.code in ("timeout", "too_large", "git_interrupted")):
                raise Failure("outcome_unknown", "Linux Git was interrupted. Inspect the repository before retrying")
            raise
        finally:
            try:
                if child.returncode is None:
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    child.wait(timeout=1)
            except (subprocess.TimeoutExpired, OSError):
                raise Failure("outcome_unknown" if mutation else "cleanup_failed", "Linux Git cleanup unconfirmed")
            finally:
                for pipe in (child.stdin, child.stdout, child.stderr):
                    if pipe is not None:
                        pipe.close()
        if mutation:
            return {}
        try:
            return result.decode("utf-8")
        except UnicodeError:
            raise Failure("unsupported", "Git output cannot be represented as UTF-8")

    @staticmethod
    def check_revision(path, ref):
        checked_path(path)
        require(".git" not in path.split("/") and all(ord(c) >= 32 for c in path))
        require(isinstance(ref, str) and len(ref) <= 128)
        require(not ref or ref == "~" or re.fullmatch(r"[~:][0-3]", ref)
                or re.fullmatch(r"(?:HEAD|[a-fA-F0-9]{4,64})(?:[~^][0-9]*)*", ref))

    def revision(self, path, ref):
        # The working file may no longer exist. Resolve one literal entry in the
        # requested tree/index and pin the blob before reading any content.
        self.check_revision(path, ref)
        if ref == "~":
            staged = self.run(["diff", "--cached", "--name-only", "--no-renames",
                               "--no-ext-diff", "--no-textconv", "-z", "--", path])
            if staged and staged != path + "\0":
                raise Failure("unsupported", "Select a single Git file")
            ref = "" if staged else "HEAD"
        if not ref or re.fullmatch(r"[~:][0-3]", ref):
            stage = ref[-1:] or "0"
            entries = self.run(["ls-files", "--stage", "-z", "--", path])
        else:
            commit = self.run(["rev-parse", "--verify", "--end-of-options", ref + "^{commit}"]).rstrip("\n")
            require(re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", commit))
            stage = None
            entries = self.run(["ls-tree", "-z", commit, "--", path])
        blob = None
        for entry in entries.split("\0"):
            if not entry:
                continue
            header, _, name = entry.partition("\t")
            fields = header.split()
            if name != path or len(fields) != 3 or fields[0] not in ("100644", "100755"):
                raise Failure("unsupported", "Select a regular Git file")
            if stage is not None and fields[2] != stage:
                continue
            if blob is not None or (stage is None and fields[1] != "blob"):
                raise Failure("unsupported", "Select one Git blob")
            blob = fields[1] if stage is not None else fields[2]
            require(re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", blob))
        if blob is None:
            raise Failure("not_found", "No file at the selected Git revision")
        text = self.run(["cat-file", "blob", blob])
        if "\0" in text:
            raise Failure("unsupported", "Binary Git files are unsupported")
        return {"text": text, "ref": ref}

    def compare(self, params):
        # Both sides share a repository grant, one deadline and one terminal
        # reply. An omitted ref means a working file, an empty ref the index.
        paths = {"originalPath", "modifiedPath"}
        refs = {"originalRef", "modifiedRef"}
        require(paths <= params.keys() <= paths | refs and refs.intersection(params))
        for side in ("original", "modified"):
            self.check_revision(params[side + "Path"], params.get(side + "Ref", ""))
        result = {}
        for side in ("original", "modified"):
            path, key = params[side + "Path"], side + "Ref"
            if key in params:
                item = self.revision(path, params[key])
                result[side] = item["text"]
                result[key] = item["ref"]
            else:
                self.verify()
                data = self.workspace.read({"path": path, "offset": 0, "length": GIT_OUTPUT_LIMIT})
                if not data["eof"]:
                    raise Failure("too_large", "Working file exceeds Git comparison limit")
                try:
                    text = base64.b64decode(data["data"]).decode("utf-8")
                except UnicodeError:
                    raise Failure("unsupported", "Working file cannot be represented as UTF-8")
                if "\0" in text:
                    raise Failure("unsupported", "Binary working files are unsupported")
                result[side] = text
        self.verify()
        return result

    def file(self, path, *, staged=False):
        path = checked_path(path)
        require(".git" not in path.split("/") and all(ord(c) >= 32 for c in path))
        exists = True
        try:
            with self.workspace.parent(path) as (parent, name):
                check_regular(os.stat(name, dir_fd=parent, follow_symlinks=False))
        except FileNotFoundError:
            exists = False
        # Git expands a literal directory pathspec to its descendants, even
        # when that directory has since been removed or replaced by a file.
        listed = self.run(["ls-files", "--cached", "-z", "--", path])
        if any(item != path for item in listed.split("\0") if item):
            raise Failure("unsupported", "Select a single Git file")
        if not exists and not listed:
            if not staged or self.run(["ls-tree", "-r", "--name-only", "-z", "HEAD", "--", path]) != path + "\0":
                raise Failure("not_found", "The selected Git file no longer exists")
        return path

    def diff(self, path, staged):
        args = ["diff", "--no-color", "--no-ext-diff", "--no-textconv", "--no-renames",
                "--no-relative", "--src-prefix=a/", "--dst-prefix=b/", "--ignore-submodules=all"]
        if staged:
            args.append("--cached")
        patch = self.run([*args, "--", self.file(path, staged=staged)])
        if "\0" in patch:
            raise Failure("unsupported", "Binary patch content is unsupported")
        return patch

    def apply_patch(self, params):
        require(set(params) == {"path", "patch", "reverse"} and type(params["reverse"]) is bool)
        patch = params["patch"]
        require(isinstance(patch, str) and "\0" not in patch and
                0 < len(patch.encode("utf-8")) <= GIT_OUTPUT_LIMIT)
        reverse = params["reverse"]
        current = self.diff(params["path"], reverse)
        # Only a subsequence of the *current* hunks of one literal file.
        # Never interpret a caller-supplied path, mode change or binary patch.
        header = re.compile(r"(?m)(?=^@@ -[0-9]+(?:,[0-9]+)? \+[0-9]+(?:,[0-9]+)? @@)")
        original = header.split(current)
        selected = header.split(patch)
        if (len(selected) < 2 or len(original) < 2 or selected[0] != original[0] or
                not re.fullmatch(r"diff --git .+\nindex [0-9a-f]+\.\.[0-9a-f]+ 100(?:644|755)\n"
                                 r"--- .+\n\+\+\+ .+\n", original[0])):
            raise Failure("conflict", "Refresh the diff and select complete text hunks")
        remaining = iter(original[1:])
        if not all(hunk in remaining for hunk in selected[1:]):
            raise Failure("conflict", "The selected hunks no longer match the current diff")
        args = ["apply", "--cached", "--whitespace=nowarn", "-p1"]
        if reverse:
            args.append("--reverse")
        return self.run([*args, "-"], data=patch.encode("utf-8"), mutation=True)

    def branch(self, params):
        require(set(params) == {"name", "create"} and type(params["create"]) is bool)
        name = params["name"]
        require(isinstance(name, str) and 0 < len(name.encode("utf-8")) <= 255 and
                name not in ("@", "HEAD") and not name.startswith(("-", "refs/")) and "\0" not in name)
        self.run(["check-ref-format", "refs/heads/" + name])
        args = ["switch", "--no-guess"]
        if params["create"]:
            args.append("--create")
        return self.run([*args, name], mutation=True)

    def stash(self, params):
        action = params.get("action")
        if action == "push":
            require(set(params) <= {"action", "message"})
            message = git_message(params.get("message", ""), optional=True)
            args = ["stash", "push"]
            if message:
                args.extend(["--message", message])
        else:
            require(action in ("apply", "pop") and set(params) == {"action", "index"})
            index = number(params["index"], 0, 9999)
            args = ["stash", action, "stash@{%d}" % index]
        return self.run(args, mutation=True)

    def tracking(self):
        branch = self.run(["symbolic-ref", "--quiet", "HEAD"]).rstrip("\n")
        require(branch.startswith("refs/heads/"))
        fields = self.run(["for-each-ref", "--format=%(refname)%00%(upstream:remotename)%00"
                           "%(upstream:remoteref)%00%(upstream:short)%00%(upstream)", "--", branch]
                          ).rstrip("\n").split("\0")
        if (len(fields) != 5 or fields[0] != branch or
                not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]*", fields[1]) or
                not fields[2].startswith("refs/heads/") or not fields[3] or
                not fields[4].startswith("refs/remotes/")):
            raise Failure("no_upstream", "Configure an upstream for the current Linux branch")
        self.run(["check-ref-format", fields[2]])
        return GitTracking(*fields)

    def push(self, target, revision="HEAD"):
        # Never inherit a force/mirror/multi-ref push policy from a remote.
        return self.run(["-c", "remote." + target.remote + ".mirror=false", "-c", "push.followTags=false",
                         "push", "--porcelain", "--no-force", "--recurse-submodules=no",
                         "--", target.remote, revision + ":" + target.ref], mutation=True)

    def push_destination(self, target):
        # A hook or a pulled configuration include can change where a push
        # would go. Keep the comparison local, never return URLs to the client.
        urls = self.run(["remote", "get-url", "--push", "--all", target.remote]).splitlines()
        if len(urls) != 1 or not urls[0]:
            raise Failure("unsupported", "Sync requires a single push destination")
        return urls[0]

    def integrate(self, params, sync):
        # Only the original, option-free pull RPC predates the consent tuple.
        if not params and not sync:
            return self.run(["pull", "--no-recurse-submodules", "--no-prune", "--ff-only",
                             "--no-rebase", "--no-autostash"], mutation=True)
        require(set(params) == {"branch", "upstream", "rebase", "autoStash"})
        require(type(params["rebase"]) is bool and type(params["autoStash"]) is bool)
        for key in ("branch", "upstream"):
            require(isinstance(params[key], str) and 0 < len(params[key].encode("utf-8")) <= 4095
                    and not any(ord(c) < 32 for c in params[key]))
        target = self.tracking()
        if (target.branch != "refs/heads/" + params["branch"] or target.short != params["upstream"]):
            raise Failure("stale_version", "The Linux branch or its upstream changed")
        if params["autoStash"]:
            version = re.match(r"git version (\d+)\.(\d+)", self.run(["--version"]))
            if not version or tuple(map(int, version.groups())) < (2, 27):
                raise Failure("git_autostash_version", "Automatic stash requires Git 2.27 or later")
        destination = self.push_destination(target) if sync else None
        args = ["pull", "--no-recurse-submodules", "--no-prune"]
        args.extend(["--rebase"] if params["rebase"] else ["--ff-only", "--no-rebase"])
        args.append("--autostash" if params["autoStash"] else "--no-autostash")
        self.run([*args, "--", target.remote, target.ref], mutation=True, pull=True)

        # Git can exit zero even if restoring local changes left unmerged
        # entries. Never publish after a conflict or an inconclusive check.
        if self.run(["ls-files", "--unmerged", "-z"]):
            raise Failure("git_autostash_conflict" if params["autoStash"] else "conflict",
                          "Resolve unmerged files and inspect the Linux stash list")
        if not sync:
            return {}
        if self.tracking() != target or self.push_destination(target) != destination:
            raise Failure("stale_version", "Sync destination changed after pull")
        head = self.run(["rev-parse", "--verify", "HEAD"]).strip()
        require(re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", head))
        counts = self.run(["rev-list", "--left-right", "--count", head + "..." + target.tracking, "--"]).split()
        if len(counts) != 2 or not all(n.isdecimal() for n in counts) or counts[1] != "0":
            raise Failure("conflict", "Check the Linux upstream after pull")
        if counts[0] == "0":
            return {}
        try:
            return self.push(target, head)
        except Failure as exc:
            # Preserve specific recovery instructions and unknown outcomes.
            if exc.code not in ("git_failed", "conflict"):
                raise
            raise Failure("git_sync_push_failed", "Pull completed. Check the Linux branch and push destination.") from exc


class DevelopmentService:
    def __init__(self, workspace):
        self.workspace = workspace
        self.git_binding = None

    def close(self):
        self.git_binding = None
        self.workspace = None

    def search(self, params):
        if params.get("mode") == "nativeCandidates":
            return NativeSearchCandidates(self.workspace, params).run()
        return SearchResults(self.workspace, params).run()

    def git_authorize(self, params):
        require(set(params) == {"path", "device", "inode", "sessionId"})
        scope = self.workspace.describe()
        if (not self.workspace.session_id or params["sessionId"] != self.workspace.session_id or
                any(type(params[key]) is not type(scope[key]) or params[key] != scope[key]
                    for key in ("path", "device", "inode"))):
            raise Failure("stale_session", "Git authorization does not match the selected Linux session")
        self.git_binding = git_repository_identity(self.workspace)
        return {"authorized": True}

    def native(self):
        return NativeGit(self.workspace, self.git_binding)

    def git_status(self, params):
        require(not params or (set(params) == {"native"} and params["native"] is True))
        runner = self.native() if params else GitSnapshot(self.workspace)
        text = runner.run([
            "status", "--porcelain=v2", "-z", "--branch", "--untracked-files=all",
            "--no-renames", "--ignore-submodules=all"])
        return {"porcelain": text, "truncated": False}

    def git_diff(self, params):
        require(set(params) in ({"path", "staged"}, {"path", "staged", "native"})
                and type(params["staged"]) is bool)
        if "native" in params:
            require(params["native"] is True)
            return {"patch": self.native().diff(params["path"], params["staged"])}
        path = checked_path(params["path"])
        require(".git" not in path.split("/"))
        args = ["diff", "--no-color", "--no-ext-diff", "--no-textconv",
                "--no-renames", "--ignore-submodules=all"]
        if params["staged"]:
            args.append("--cached")
        patch = GitSnapshot(self.workspace).run([*args, "--", path])
        if "\0" in patch:
            raise Failure("unsupported", "Binary patch content is unsupported")
        return {"patch": patch}

    def git_stage(self, params):
        require(set(params) == {"path"})
        runner = self.native()
        return runner.run(["add", "--", runner.file(params["path"])], mutation=True)

    def git_unstage(self, params):
        require(set(params) == {"path"})
        runner = self.native()
        return runner.run(["reset", "--quiet", "--", runner.file(params["path"], staged=True)], mutation=True)

    def git_commit(self, params):
        require(set(params) == {"message"})
        message = git_message(params["message"])
        return self.native().run(["commit", "--file=-"], data=message.encode("utf-8"), mutation=True)

    def git_revision(self, params):
        require(set(params) == {"path", "ref"})
        return self.native().revision(params["path"], params["ref"])

    def git_history(self, params):
        require(set(params) <= {"limit"})
        count = number(params.get("limit", 50), 1, 100)
        return {"text": self.native().run(["log", "--no-show-signature", "--format=%h %as %s", "-n", str(count)])}

    def git_list(self, params, args):
        require(not params)
        return {"text": self.native().run(args)}

    def git_sync(self, params, operation):
        if operation in ("pull", "sync"):
            return self.native().integrate(params, operation == "sync")
        require(not params)
        runner = self.native()
        if operation == "push":
            return runner.push(runner.tracking())
        return runner.run(["fetch", "--no-recurse-submodules", "--no-prune"], mutation=True)

    METHODS = {
        "search": search,
        "gitAuthorize": git_authorize, "gitStatus": git_status, "gitDiff": git_diff,
        "gitStage": git_stage, "gitUnstage": git_unstage, "gitCommit": git_commit,
        "gitApplyPatch": lambda self, params: self.native().apply_patch(params),
        "gitHistory": git_history,
        "gitRevision": git_revision,
        "gitCompare": lambda self, params: self.native().compare(params),
        "gitFetch": lambda self, params: self.git_sync(params, "fetch"),
        "gitPull": lambda self, params: self.git_sync(params, "pull"),
        "gitSync": lambda self, params: self.git_sync(params, "sync"),
        "gitPush": lambda self, params: self.git_sync(params, "push"),
        "gitBranches": lambda self, params: self.git_list(params, ["branch", "--no-color", "--list"]),
        "gitBranch": lambda self, params: self.native().branch(params),
        "gitStashList": lambda self, params: self.git_list(params, ["stash", "list"]),
        "gitStash": lambda self, params: self.native().stash(params),
        "gitSubmodules": lambda self, params: self.git_list(params, ["submodule", "status", "--cached"]),
        "gitWorktrees": lambda self, params: self.git_list(params, ["worktree", "list", "--porcelain"]),
    }


WORKSPACE_SERVICES = (DirectoryWatch, DevelopmentService)


class Session:
    """Own the handshake, the single workspace and all workspace-scoped services."""

    def __init__(self, service_types=WORKSPACE_SERVICES):
        self.service_types = service_types
        self.services = []
        self.browser = None
        self.handlers = {}
        self.session_id = secrets.token_hex(32)
        self.last_git_mutation = 0
        self.greeted = False
        self.capabilities = ["hello", "browse", "openFolder", *Workspace.METHODS]
        for service in service_types:
            if set(service.METHODS).intersection(self.capabilities):
                raise ValueError("Duplicate service method")
            self.capabilities.extend(service.METHODS)

    def close(self):
        self.handlers.clear()
        failed = False
        if self.browser is not None:
            self.services.append(self.browser)
            self.browser = None
        while self.services:
            try:
                self.services.pop().close()
            except Exception:
                failed = True
        if failed:
            raise Failure("cleanup_failed", "Service cleanup unconfirmed")

    def call(self, method, params):
        if method == "hello":
            info = host_info()
            self.greeted = True
            return dict(info, sessionId=self.session_id, agentVersion=1, protocolMinor=0,
                        capabilities=self.capabilities, maxChunkBytes=MAX_CHUNK,
                        maxFileBytes=MAX_FILE, conditionalAtomicReplace=False)
        if not self.greeted:
            raise Failure("not_ready", "hello required")
        if method == "browse":
            require(not params)
            if self.services:
                raise Failure("already_open", "Workspace already selected")
            if self.browser is None:
                self.browser = Workspace("/")
            return self.browser.describe()
        if method == "openFolder":
            if self.services:
                raise Failure("already_open", "Only one workspace per session")
            workspace = Workspace(params.get("path"), self.session_id)
            self.services.append(workspace)
            try:
                if self.browser is not None:
                    browser = self.browser
                    self.browser = None
                    browser.close()
                for service in self.service_types:
                    self.services.append(service(workspace))
                for service in self.services:
                    for name, handler in service.METHODS.items():
                        self.handlers[name] = (service, handler)
                return workspace.describe()
            except BaseException:
                self.close()
                raise
        if not self.services:
            if method == "list" and self.browser is not None:
                return self.browser.list_page(params)
            raise Failure("not_ready", "openFolder required")
        if method not in self.handlers:
            raise Failure("unsupported", "Unknown method")
        service, handler = self.handlers[method]
        return handler(service, params)


def unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("Duplicate field")
    return obj


def parse_integer(value):
    if len(value) > 20:
        raise ValueError("Oversized integer")
    return int(value)


def invalid_number(_):
    raise ValueError("Expected integer")


def encode(obj):
    return (json.dumps(obj, ensure_ascii=False, allow_nan=False,
                       separators=(",", ":")) + "\n").encode("utf-8")


def error_reply(request_id, failure):
    return encode({"v": 1, "id": request_id, "ok": False,
                   "error": {"code": failure.code, "message": str(failure)}})


def dispatch(session, line):
    request_id = 0
    try:
        request = json.loads(line.decode("utf-8"), object_pairs_hook=unique_object,
                             parse_int=parse_integer, parse_float=invalid_number,
                             parse_constant=invalid_number)
        require(isinstance(request, dict))
        request_id = number(request.get("id"), 1, MAX_ID)
        if type(request.get("v")) is not int or request.get("v") != 1:
            raise Failure("unsupported_version", "Expected protocol v1")
        method = request.get("method")
        params = request.get("params")
        require(isinstance(method, str) and 0 < len(method) <= 128)
        require(isinstance(params, dict))
        if method in GIT_MUTATIONS:
            if request_id <= session.last_git_mutation:
                raise Failure("outcome_unknown", "A Linux Git mutation cannot be replayed")
            session.last_git_mutation = request_id
        result = session.call(method, params)
        require(isinstance(result, dict), "Service returned an invalid result")
        reply = encode({"v": 1, "id": request_id, "ok": True, "result": result})
        if len(reply) > MAX_FRAME:
            raise Failure("too_large", "Reply exceeds frame limit")
        return reply
    except Failure as exc:
        return error_reply(request_id, exc)
    except OSError as exc:
        return error_reply(request_id, os_failure(exc))
    except (ValueError, RecursionError):
        return error_reply(request_id, Failure("invalid_request", "Invalid JSON or UTF-8"))
    except Exception:
        return error_reply(request_id, Failure("internal", "Service error"))


def serve(source, sink, service_types=WORKSPACE_SERVICES):
    session = Session(service_types)
    try:
        while True:
            line = source.readline(MAX_FRAME + 1)
            if not line:
                return
            malformed = len(line) > MAX_FRAME or not line.endswith(b"\n")
            if malformed:
                response = error_reply(0, Failure("invalid_frame", "Incomplete or large frame"))
            else:
                response = dispatch(session, line)
            pending = memoryview(response)
            while pending:
                count = sink.write(pending)
                if not count:
                    raise BrokenPipeError()
                pending = pending[count:]
            sink.flush()
            if malformed:
                return
    finally:
        session.close()


def stop_agent(signum, _frame):
    raise SystemExit(128 + signum)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, stop_agent)
    signal.signal(signal.SIGHUP, stop_agent)
    try:
        serve(sys.stdin.buffer, sys.stdout.buffer)
    except (BrokenPipeError, Failure):
        sys.exit(1)
