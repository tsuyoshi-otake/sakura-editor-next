"""Dedicated, non-persistent Linux terminal service for the embedded v1 agent.

The launcher loads sakura_remote.py definitions into this module first. The
regular workspace process never loads this service. Each separate channel
launches either the fixed interactive shell or one explicitly requested task.
"""

import fcntl
import select
import shlex
import struct
import termios
import time
from contextlib import contextmanager


@contextmanager
def pty_ownership_change():
    """Publish fork/reap results before an asynchronous shutdown can run."""
    previous = signal.pthread_sigmask(signal.SIG_BLOCK,
                                      (signal.SIGTERM, signal.SIGHUP, signal.SIGALRM))
    try:
        yield
    finally:
        signal.pthread_sigmask(signal.SIG_SETMASK, previous)


def pty_dimensions(params):
    return (number(params.get("rows"), 1, 65535),
            number(params.get("columns"), 1, 65535))


def pty_resize(fd, dimensions):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", *dimensions, 0, 0))


def task_bytes(value, limit):
    require(isinstance(value, str) and "\0" not in value)
    try:
        length = len(value.encode("utf-8"))
    except UnicodeError:
        raise Failure("invalid_params", "Task text must be valid UTF-8")
    require(length <= limit)
    return length


def task_launch_options(params):
    """Keep the v1 wire flat; decode only the two typed task fields."""
    require(set(params) == {"rows", "columns", "executable", "arguments", "cwd", "environment"})
    executable, cwd = params["executable"], params["cwd"]
    total = task_bytes(executable, 4095) + 1
    require(executable and not re.search(r"[\\\x00-\x1f\x7f-\x9f]", executable))
    components = executable[2:] if executable.startswith("./") else executable.lstrip("/")
    require(not executable.startswith("//"))
    checked_path(components)
    task_bytes(cwd, 4095)
    require(cwd.startswith("/") and not re.search(r"[\x00-\x1f\x7f-\x9f]", cwd))
    require(isinstance(params["arguments"], str) and isinstance(params["environment"], str))
    try:
        options = dict(object_pairs_hook=unique_object, parse_int=invalid_number,
                       parse_float=invalid_number, parse_constant=invalid_number)
        args = json.loads(params["arguments"], **options)
        env = json.loads(params["environment"], **options)
    except (ValueError, RecursionError):
        raise Failure("invalid_params", "Malformed Linux task options")
    require(isinstance(args, list) and len(args) <= 256)
    require(isinstance(env, dict) and len(env) <= 256)
    for value in args:
        total += task_bytes(value, 32768) + 1
    for name, value in env.items():
        require(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,254}", name))
        upper = name.upper()
        require(not upper.startswith(("SAKURA_", "HARNESS_"))
                and upper not in ("WSLENV", "WSL_INTEROP"))
        total += len(name) + 2
        if value is not None:
            total += task_bytes(value, 32768)
    require(total <= 128 * 1024)
    # execvpe otherwise silently searches its default after explicit removal.
    require("/" in executable or "PATH" not in env or env["PATH"])
    return cwd, [executable, *args], env


def task_directory(workspace, cwd):
    check_directory(workspace.root, workspace.path)
    if cwd == workspace.path:
        relative = ""
    else:
        prefix = workspace.path.rstrip("/") + "/"
        if not cwd.startswith(prefix):
            raise Failure("outside_root", "Task directory outside the workspace")
        relative = checked_path(cwd[len(prefix):])
    return walk_directory(workspace.root, relative, cwd)


def pty_launch(directory, cwd, dimensions, error_fd, argv, overrides):
    """Runs only in the forkpty child; the exec error pipe is close-on-exec."""
    try:
        for sig in (signal.SIGHUP, signal.SIGTERM, signal.SIGINT, signal.SIGQUIT,
                    signal.SIGPIPE, signal.SIGALRM, signal.SIGTSTP,
                    signal.SIGTTIN, signal.SIGTTOU):
            signal.signal(sig, signal.SIG_DFL)
        signal.pthread_sigmask(signal.SIG_SETMASK, [])
        os.fchdir(directory)
        if os.getcwd() != cwd:
            raise OSError("Workspace moved")
        pty_resize(0, dimensions)
        account = pwd.getpwuid(os.geteuid())
        environment = {
            "HOME": account.pw_dir, "USER": account.pw_name, "LOGNAME": account.pw_name,
            "SHELL": "/bin/bash", "PWD": cwd, "LANG": "C.UTF-8",
            "TERM": "xterm-256color", "COLORTERM": "truecolor",
            "PATH": "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin",
        }
        for name, value in overrides.items():
            if value is None:
                environment.pop(name, None)
            else:
                environment[name] = value
        # Python's execvpe preserves argv and never retries ENOEXEC in a shell.
        os.execvpe(argv[0], argv, environment)
    except BaseException:
        try:
            os.write(error_fd, b"!")
        finally:
            os._exit(127)


# The client never chooses a parent directory or a shell command. Reservations
# are shared across every process using this Linux account and temp directory.
PTY_TRANSFER_PARENT = "/tmp"
PTY_TRANSFER_LIMIT = 64 << 20
PTY_TRANSFER_QUOTA = 256 << 20
PTY_TRANSFER_COUNT = 128
PTY_TRANSFER_TTL = 3600
PTY_UPLOAD_TTL = 300
PTY_RECEIPT = ".sakura-transfer-v1"
PTY_INCOMING = ".incoming-"


def transfer_root():
    return os.path.join(PTY_TRANSFER_PARENT, "sakura-terminal-%d" % os.geteuid())


def transfer_private(info, directory=False):
    expected = stat.S_IFDIR | 0o700 if directory else stat.S_IFREG | 0o600
    if (info.st_uid != os.geteuid() or info.st_mode != expected
            or not directory and info.st_nlink != 1):
        raise Failure("unsafe_transfer", "Invalid private transfer storage")


@contextmanager
def transfer_fd(name, flags, parent=None):
    fd = os.open(name, flags | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK,
                 0o600, dir_fd=parent)
    try:
        if flags & os.O_CREAT:
            os.fchmod(fd, 0o600)
        transfer_private(os.fstat(fd), bool(flags & os.O_DIRECTORY))
        yield fd
    finally:
        os.close(fd)


@contextmanager
def transfer_lock():
    root = transfer_root()
    try:
        os.mkdir(root, 0o700)
    except FileExistsError:
        pass
    with transfer_fd(root, DIRECTORY_FLAGS) as fd:
        for delay in (0.01, 0.04, 0.16, 0.32, None):
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if delay is None:
                    raise Failure("transfer_busy", "Transfer storage is busy")
                time.sleep(delay + secrets.randbelow(10) / 1000)
        check_directory(fd, root)
        yield fd


def transfer_manifest(files):
    require(isinstance(files, list) and 1 <= len(files) <= 16)
    for item in files:
        require(isinstance(item, dict) and set(item) == {"name", "size", "sha256"})
        name = item["name"]
        require(isinstance(name, str) and name not in ("", ".", "..")
                and len(name.encode("utf-8")) <= 240
                and not re.search(r"[/\\\x00-\x1f\x7f-\x9f]", name))
        number(item["size"], 0, PTY_TRANSFER_LIMIT)
        token(item["sha256"])
    require(sum(item["size"] for item in files) <= PTY_TRANSFER_LIMIT)
    return files


def transfer_leaf(index, item):
    return "%d-%s" % (index, item["name"])


def transfer_identity(fd):
    return list(identity(os.fstat(fd)))


def transfer_receipt(folder, transfer_id):
    with transfer_fd(PTY_RECEIPT, os.O_RDONLY, folder) as fd:
        info = os.fstat(fd)
        require(0 < info.st_size <= 32768)
        record = json.loads(os.read(fd, 32769).decode("utf-8"), object_pairs_hook=unique_object)
        require(isinstance(record, dict) and record.get("id") == transfer_id
                and record.get("folder") == transfer_identity(folder))
        token(record.get("owner"))
        files = transfer_manifest(record.get("files"))
        identities = record.get("identities")
        require(isinstance(identities, list) and len(identities) == len(files))
        for pair in identities:
            require(isinstance(pair, list) and len(pair) == 2
                    and all(type(value) is int and value > 0 for value in pair))
        return record, info.st_mtime


def transfer_delete(root, name, folder, record):
    # Never recursively remove a path. Only these exact files, still in the
    # original private directory with their recorded identities, are ours.
    same_inode(os.fstat(folder), os.stat(name, dir_fd=root, follow_symlinks=False))
    owned = []
    for index, item in enumerate(record["files"]):
        leaf = transfer_leaf(index, item)
        try:
            info = os.stat(leaf, dir_fd=folder, follow_symlinks=False)
        except FileNotFoundError:
            continue
        transfer_private(info)
        if list(identity(info)) != record["identities"][index]:
            raise Failure("unsafe_transfer", "A protected file was replaced")
        owned.append(leaf)
    with os.scandir(folder) as entries:
        if any(entry.name != PTY_RECEIPT and entry.name not in owned for entry in entries):
            raise Failure("unsafe_transfer", "Unrecognized transfer contents")
    for leaf in owned:
        os.unlink(leaf, dir_fd=folder)
    os.unlink(PTY_RECEIPT, dir_fd=folder)
    os.rmdir(name, dir_fd=root)


def transfer_usage(root):
    """Count declared bytes, including incomplete files, under the same lock."""
    count = size = 0
    with os.scandir(root) as entries:
        for scanned, entry in enumerate(entries):
            if scanned >= 512:
                raise Failure("quota_exceeded", "Too many transfer entries")
            match = re.fullmatch(r"(\.incoming-)?([0-9a-f]{32})", entry.name)
            if not match:
                continue
            with transfer_fd(entry.name, DIRECTORY_FLAGS, root) as folder:
                record, touched = transfer_receipt(folder, match[2])
                ttl = PTY_UPLOAD_TTL if match[1] else PTY_TRANSFER_TTL
                if time.time() >= touched + ttl:
                    transfer_delete(root, entry.name, folder, record)
                    continue
                count += len(record["files"])
                size += sum(item["size"] for item in record["files"])
    return count, size


def transfer_write(fd, data):
    pending = memoryview(data)
    while pending:
        count = os.write(fd, pending)
        if count <= 0:
            raise Failure("io_error", "Cannot write transferred file")
        pending = pending[count:]


class PtyTransfer:
    """One immutable manifest, with a private publication and input boundary."""

    def __init__(self, ident, files, receiver):
        self.ident = ident
        self.record = {"id": ident, "owner": secrets.token_hex(32), "files": files,
                       "identities": []}
        self.receiver = receiver
        self.state = "Transferring"

    @property
    def name(self):
        return PTY_INCOMING + self.ident if self.state == "Transferring" else self.ident

    @property
    def paths(self):
        return [os.path.join(transfer_root(), self.ident, transfer_leaf(index, item))
                for index, item in enumerate(self.record["files"])]

    def reply(self, **extra):
        return dict(transferId=self.ident, state=self.state, **extra)

    def reserve(self, root):
        count, size = transfer_usage(root)
        files = self.record["files"]
        if (count + len(files) > PTY_TRANSFER_COUNT
                or size + sum(item["size"] for item in files) > PTY_TRANSFER_QUOTA):
            raise Failure("quota_exceeded", "Protected transfers fill the Linux quota")
        try:
            os.stat(self.ident, dir_fd=root, follow_symlinks=False)
        except FileNotFoundError:
            pass
        else:
            raise Failure("already_exists", "Transfer ID is already protected")
        os.mkdir(self.name, 0o700, dir_fd=root)
        created = []
        try:
            with transfer_fd(self.name, DIRECTORY_FLAGS, root) as folder:
                self.record["folder"] = transfer_identity(folder)
                flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY
                for index, item in enumerate(files):
                    leaf = transfer_leaf(index, item)
                    with transfer_fd(leaf, flags, folder) as fd:
                        created.append(leaf)
                        self.record["identities"].append(transfer_identity(fd))
                with transfer_fd(PTY_RECEIPT, flags, folder) as fd:
                    created.append(PTY_RECEIPT)
                    transfer_write(fd, encode(self.record))
                    os.fsync(fd)
                os.fsync(folder)
        except BaseException:
            with transfer_fd(self.name, DIRECTORY_FLAGS, root) as folder:
                for leaf in created:
                    os.unlink(leaf, dir_fd=folder)
            os.rmdir(self.name, dir_fd=root)
            raise

    @contextmanager
    def folder(self, root):
        try:
            folder = os.open(self.name, DIRECTORY_FLAGS, dir_fd=root)
        except FileNotFoundError:
            self.state = "Expired"
            raise Failure("expired", "The transfer no longer exists")
        try:
            transfer_private(os.fstat(folder), True)
            stored, touched = transfer_receipt(folder, self.ident)
            if stored != self.record:
                raise Failure("invalid_transfer", "Transfer ownership changed")
            ttl = PTY_UPLOAD_TTL if self.state == "Transferring" else PTY_TRANSFER_TTL
            if time.time() >= touched + ttl:
                transfer_delete(root, self.name, folder, stored)
                self.state = "Expired"
                raise Failure("expired", "Transfer lease expired")
            yield folder
        finally:
            os.close(folder)

    def cancel(self, root):
        if self.state in ("Transferring", "PastePending"):
            with self.folder(root) as folder:
                transfer_delete(root, self.name, folder, self.record)
                self.state = "Cancelled"
        return self.reply()

    def chunk(self, folder, params):
        require(self.state == "Transferring")
        files = self.record["files"]
        index = number(params["index"], 0, len(files) - 1)
        item = files[index]
        offset = number(params["offset"], 0, item["size"])
        data = params["data"]
        require(isinstance(data, str) and 0 < len(data) <= MAX_CHUNK * 4 // 3)
        try:
            raw = base64.b64decode(data, validate=True)
        except (ValueError, binascii.Error):
            raise Failure("invalid_params", "Invalid transfer encoding")
        require(base64.b64encode(raw).decode("ascii") == data and offset + len(raw) <= item["size"])
        with transfer_fd(transfer_leaf(index, item), os.O_RDWR, folder) as fd:
            require(transfer_identity(fd) == self.record["identities"][index])
            end = os.lseek(fd, 0, os.SEEK_END)
            if end == offset:
                transfer_write(fd, raw)
            elif end < offset + len(raw) or os.pread(fd, len(raw), offset) != raw:
                raise Failure("conflict", "Transfer offset or payload changed")
        os.utime(PTY_RECEIPT, dir_fd=folder, follow_symlinks=False)
        return self.reply(offset=offset + len(raw))

    def verify(self, folder, publishing):
        for index, item in enumerate(self.record["files"]):
            with transfer_fd(transfer_leaf(index, item), os.O_RDONLY, folder) as fd:
                if (transfer_identity(fd) != self.record["identities"][index]
                        or os.fstat(fd).st_size != item["size"]):
                    raise Failure("transfer_mismatch", "File identity or byte count changed")
                digest = hashlib.sha256()
                remaining = item["size"]
                while remaining:
                    data = os.read(fd, min(remaining, 256 << 10))
                    if not data:
                        raise Failure("transfer_mismatch", "Incomplete transfer")
                    remaining -= len(data)
                    digest.update(data)
                if os.read(fd, 1) or digest.hexdigest() != item["sha256"]:
                    raise Failure("transfer_mismatch", "Transferred bytes failed verification")
                if publishing:
                    os.fsync(fd)

    def publish(self, root, folder):
        require(self.state in ("Transferring", "PastePending"))
        self.verify(folder, self.state == "Transferring")
        os.utime(PTY_RECEIPT, dir_fd=folder, follow_symlinks=False)
        if self.state == "Transferring":
            with pty_ownership_change():
                rename_exclusive(root, self.name, root, self.ident)
                self.state = "PastePending"
            os.fsync(root)
        return self.reply(paths=self.paths, leaseSeconds=PTY_TRANSFER_TTL)

    def paste(self, pty, folder):
        require(self.state == "PastePending")
        if not self.receiver or self.receiver != pty.transfer_receiver():
            return self.reply(reason="receiver_changed")
        text = " ".join(shlex.quote(path) for path in self.paths).encode("utf-8")
        if len(text) > 4095:
            return self.reply(reason="path_too_long")
        self.verify(folder, False)
        check_directory(folder, os.path.join(transfer_root(), self.ident))
        os.utime(PTY_RECEIPT, dir_fd=folder, follow_symlinks=False)
        if self.receiver != pty.transfer_receiver():
            return self.reply(reason="receiver_changed")
        # Once an attempt starts even partial input is protected and final.
        # Only EAGAIN proves that no byte entered the non-blocking PTY.
        self.state = "InputOutcomeUnknown"
        try:
            if os.write(pty.master, text) == len(text):
                self.state = "InputAccepted"
        except BlockingIOError:
            self.state = "PastePending"
            return self.reply(reason="would_block")
        except OSError:
            pass
        return self.reply()


class PtyService:
    """Own a single PTY and the shell session, excluding detached sessions."""

    def __init__(self, workspace):
        self.workspace = workspace
        self.master = -1
        self.child = 0
        self.dimensions = None
        self.outcome = None
        self.eof = False
        self.started = False
        self.task = False
        self.transfer = None
        self.next_sweep = None

    def transfer_receiver(self):
        """Only our original, foreground, interactive Bash can take a path.

        A title, the agent's ability to open a file, or just the foreground
        process number cannot establish that the receiver shares this path.
        """
        pid = self.child
        if not pid or self.master < 0 or self.eof or self.outcome is not None:
            return None
        proc = "/proc/%d" % pid
        try:
            if (os.tcgetpgrp(self.master) != pid or os.getsid(pid) != pid
                    or os.getpgid(pid) != pid):
                return None
            # With job control disabled an external reader can share Bash's
            # foreground group. Do not deliver input to an ambiguous group.
            with os.scandir("/proc") as processes:
                for item in processes:
                    if item.name.isdecimal() and int(item.name) != pid:
                        try:
                            if os.getpgid(int(item.name)) == pid:
                                return None
                        except ProcessLookupError:
                            continue
            with open(proc + "/cmdline", "rb") as stream:
                if stream.read(128) != b"/bin/bash\0-i\0":
                    return None
            with open(proc + "/status", "rb") as stream:
                match = re.search(rb"^Uid:\s*([0-9 \t]+)$", stream.read(8192), re.M)
                if not match or match[1].split() != [str(os.geteuid()).encode("ascii")] * 4:
                    return None
            for name in ("/ns/mnt", "/ns/user", "/root"):
                if identity(os.stat(proc + name)) != identity(os.stat("/proc/self" + name)):
                    return None
            executable = identity(os.stat(proc + "/exe"))
            if executable != identity(os.stat("/bin/bash")):
                return None
            slave = ctypes.create_string_buffer(128)
            if ctypes.CDLL(None).ptsname_r(self.master, slave, len(slave)) != 0:
                return None
            tty = identity(os.stat(slave.value))
            if tty != identity(os.stat(proc + "/fd/0")):
                return None
            mode = termios.tcgetattr(self.master)
            # Readline normally switches off both canonical mode and echo.
            # A canonical password read with echo disabled is never eligible.
            if (not mode[3] & termios.ISIG or mode[0] & termios.ISTRIP
                    or (mode[3] & termios.ICANON and not mode[3] & termios.ECHO)):
                return None
            if os.tcgetpgrp(self.master) != pid:
                return None
            return pid, executable, tty
        except (OSError, AttributeError, termios.error):
            return None

    def transfer_request(self, action, params):
        if self.task:
            raise Failure("unsupported", "Task terminals cannot accept file transfers")
        ident = params.get("transferId")
        require(isinstance(ident, str) and re.fullmatch("[0-9a-f]{32}", ident))
        keys = {"Begin": {"manifest"}, "Chunk": {"index", "offset", "data"}}
        require(set(params) == {"transferId"} | keys.get(action, set()))
        batch = self.transfer
        if action != "Begin" and (batch is None or batch.ident != ident):
            raise Failure("invalid_transfer", "No matching transfer on this terminal")
        if action in ("Paste", "Abort") and batch.state in ("InputAccepted", "InputOutcomeUnknown"):
            return batch.reply()
        if action == "Abort" and batch.state == "Cancelled":
            return batch.reply()
        if action != "Abort":
            if self.master < 0 or self.eof or not self.child or self.outcome is not None:
                raise Failure("not_ready", "Terminal is not active")
            check_directory(self.workspace.root, self.workspace.path)
        with transfer_lock() as root:
            if action == "Begin":
                text = params["manifest"]
                require(isinstance(text, str) and len(text) <= 32768)
                files = transfer_manifest(json.loads(
                    text, object_pairs_hook=unique_object, parse_int=parse_integer,
                    parse_float=invalid_number, parse_constant=invalid_number))
                if batch and batch.state in ("Transferring", "PastePending"):
                    try:
                        with batch.folder(root):
                            if batch.ident == ident and batch.record["files"] == files:
                                return batch.reply()
                            raise Failure("transfer_busy", "Finish the pending transfer first")
                    except Failure as exc:
                        if exc.code != "expired":
                            raise
                if batch and batch.ident == ident:
                    raise Failure("invalid_transfer", "Transfer ID already settled")
                batch = PtyTransfer(ident, files, self.transfer_receiver())
                with pty_ownership_change():
                    batch.reserve(root)
                    self.transfer = batch
                self.next_sweep = time.monotonic() + 60
                return batch.reply()
            if batch.state == "Expired":
                raise Failure("expired", "Transfer lease expired")
            if action == "Abort":
                return batch.cancel(root)
            if batch.state not in ("Transferring", "PastePending"):
                raise Failure("invalid_transfer", "Transfer is already settled")
            try:
                with batch.folder(root) as folder:
                    if action == "Chunk":
                        return batch.chunk(folder, params)
                    if action == "Commit":
                        return batch.publish(root, folder)
                    return batch.paste(self, folder)
            except Exception:
                if batch.state == "Transferring":
                    batch.cancel(root)
                elif action == "Paste" and batch.state == "PastePending":
                    # No write was attempted. A replaced file, directory or
                    # invalid receipt can no longer be used for this paste.
                    batch.state = "TransferFailed"
                    raise Failure("invalid_transfer", "Protected transfer is unavailable")
                raise

    def terminal_open(self, params):
        if self.started or self.task:
            raise Failure("already_open", "A terminal cannot be restarted")
        require(set(params) == {"rows", "columns"})
        return self._start(pty_dimensions(params), self.workspace.root, self.workspace.path,
                           ["/bin/bash", "-i"], {})

    def terminal_task_open(self, params):
        if self.started or self.task:
            raise Failure("already_open", "A terminal cannot be restarted")
        self.task = True
        dimensions = pty_dimensions(params)
        cwd, argv, overrides = task_launch_options(params)
        directory = task_directory(self.workspace, cwd)
        try:
            return self._start(dimensions, directory, cwd, argv, overrides)
        finally:
            os.close(directory)

    def _start(self, dimensions, directory, cwd, argv, overrides):
        if not hasattr(os, "pidfd_open") or not hasattr(signal, "pidfd_send_signal"):
            raise Failure("unsupported", "The terminal requires Linux pidfd support")
        # Probe kernel support before launching a child we cannot supervise.
        os.close(os.pidfd_open(os.getpid()))
        check_directory(self.workspace.root, self.workspace.path)
        self.started = True
        read_fd, write_fd = os.pipe2(os.O_CLOEXEC)
        try:
            try:
                with pty_ownership_change():
                    self.child, self.master = os.forkpty()
                    if not self.child:
                        pty_launch(directory, cwd, dimensions, write_fd, argv, overrides)
            finally:
                os.close(write_fd)
            if not select.select([read_fd], [], [], 5)[0] or os.read(read_fd, 1):
                raise Failure("launch_failed", "Cannot start the Linux process")
            os.set_blocking(self.master, False)
            self.dimensions = dimensions
            return {"running": True}
        except BaseException:
            self.close()
            raise
        finally:
            os.close(read_fd)

    def _jobs(self, action=None):
        """Keep the leader unreaped so its session ID cannot be recycled.

        Only signal a pidfd after checking session membership. A daemon or
        tmux server that has created another session is outside our ownership.
        """
        count = 0
        with os.scandir("/proc") as processes:
            for item in processes:
                if not item.name.isdecimal():
                    continue
                pid = int(item.name)
                same_session = False
                try:
                    if os.getsid(pid) != self.child:
                        continue
                    same_session = True
                    with open("/proc/%d/stat" % pid, "rb") as info:
                        if info.read(4096).rsplit(b") ", 1)[-1][:1] in (b"Z", b"X"):
                            continue
                    count += 1
                    if action is None:
                        continue
                    fd = os.pidfd_open(pid)
                    try:
                        if os.getsid(pid) == self.child:
                            signal.pidfd_send_signal(fd, action)
                            if action == signal.SIGHUP:
                                signal.pidfd_send_signal(fd, signal.SIGCONT)
                    finally:
                        os.close(fd)
                except (ProcessLookupError, FileNotFoundError):
                    continue
                except PermissionError:
                    # Privileged processes must not turn into a clean exit.
                    if same_session:
                        count += 1
        return count

    def _settle(self, seconds):
        deadline = time.monotonic() + seconds
        while self._jobs():
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.025)
        return True

    def _finish(self, explicit):
        if not self.child:
            return
        options = os.WEXITED | os.WNOHANG | os.WNOWAIT
        if not explicit and os.waitid(os.P_PID, self.child, options) is None:
            return
        if self._jobs(signal.SIGHUP) and not self._settle(0.20):
            self._jobs(signal.SIGKILL)
            if not self._settle(0.45):
                raise Failure("stop_unconfirmed", "Remote jobs may still be running")
        with pty_ownership_change():
            pid, status = os.waitpid(self.child, os.WNOHANG)
            if not pid:
                raise Failure("stop_unconfirmed", "Remote shell exit was not confirmed")
            self.child = 0
            self.outcome = ((os.WEXITSTATUS(status), 0) if os.WIFEXITED(status)
                            else (0, os.WTERMSIG(status)))

    def _result(self, data=b"", accepted=0):
        code, sig = self.outcome or (0, 0)
        return {"data": data.hex(), "accepted": accepted, "eof": self.eof,
                "exited": self.outcome is not None, "code": code, "signal": sig}

    def terminal_io(self, params):
        if self.master < 0:
            raise Failure("not_ready", "The terminal is not open")
        require(set(params) == {"rows", "columns", "input", "limit", "waitMs"})
        dimensions = pty_dimensions(params)
        limit = number(params.get("limit"), 0, 65536)
        timeout = number(params.get("waitMs"), 0, 150) / 1000
        text = params.get("input")
        require(isinstance(text, str) and len(text) <= 32768 and len(text) % 2 == 0
                and re.fullmatch("[0-9a-f]*", text) is not None)
        incoming = bytes.fromhex(text)
        if self.next_sweep is not None and time.monotonic() >= self.next_sweep:
            self.next_sweep = time.monotonic() + 60
            try:
                with transfer_lock() as root:
                    count, _ = transfer_usage(root)
                    if count == 0:
                        self.next_sweep = None
            except (OSError, Failure, ValueError):
                # Storage is independent of terminal I/O. A later sweep or
                # reservation will retry, never evicting a protected batch.
                pass
        self._finish(False)
        if not self.eof and self.child and dimensions != self.dimensions:
            pty_resize(self.master, dimensions)
            self.dimensions = dimensions

        readers = [self.master] if limit and not self.eof else []
        writers = [self.master] if self.child and incoming and not self.eof else []
        if self.outcome is not None:
            timeout = 0
        ready, writable, _ = select.select(readers, writers, [], timeout)
        data = b""
        accepted = 0
        if ready:
            try:
                data = os.read(self.master, limit)
                self.eof = not data
            except BlockingIOError:
                pass
            except OSError as exc:
                if exc.errno != errno.EIO:
                    raise
                self.eof = True
        elif readers and self.outcome is not None:
            # The supervised session ended. Don't wait for an unrelated
            # detached process holding a duplicate slave descriptor.
            self.eof = True
        if writable and not self.eof:
            try:
                accepted = os.write(self.master, incoming)
            except BlockingIOError:
                pass
        self._finish(False)
        return self._result(data, accepted)

    def close(self):
        try:
            self._finish(True)
        finally:
            if self.master >= 0:
                os.close(self.master)
                self.master = -1
            self.eof = True
            if self.transfer and self.transfer.state == "Transferring":
                with transfer_lock() as root:
                    self.transfer.cancel(root)

    def terminal_close(self, params):
        require(not params and self.started)
        self.close()
        return self._result()

    METHODS = {"terminalOpen": terminal_open, "terminalTaskOpen": terminal_task_open,
               "terminalIo": terminal_io,
               "terminalClose": terminal_close,
               "terminalTransferBegin": lambda s, p: s.transfer_request("Begin", p),
               "terminalTransferChunk": lambda s, p: s.transfer_request("Chunk", p),
               "terminalTransferCommit": lambda s, p: s.transfer_request("Commit", p),
               "terminalTransferAbort": lambda s, p: s.transfer_request("Abort", p),
               "terminalTransferPaste": lambda s, p: s.transfer_request("Paste", p)}


if __name__ == "__main__":
    # The client always keeps one bounded exchange going, even when its
    # display queue fills. A half-open channel cannot lease a PTY indefinitely.
    class LeasedPtyService(PtyService):
        def transfer_request(self, action, params):
            signal.alarm(30)
            return super().transfer_request(action, params)

        def terminal_open(self, params):
            signal.alarm(30)
            return super().terminal_open(params)

        def terminal_task_open(self, params):
            signal.alarm(30)
            return super().terminal_task_open(params)

        def _result(self, data=b"", accepted=0):
            signal.alarm(30)
            return super()._result(data, accepted)

        METHODS = dict(PtyService.METHODS, terminalOpen=terminal_open,
                       terminalTaskOpen=terminal_task_open)

    signal.signal(signal.SIGTERM, stop_agent)
    signal.signal(signal.SIGHUP, stop_agent)
    signal.signal(signal.SIGALRM, stop_agent)
    signal.alarm(30)
    try:
        serve(sys.stdin.buffer, sys.stdout.buffer, (LeasedPtyService,))
    except (BrokenPipeError, Failure):
        sys.exit(1)
    finally:
        signal.alarm(0)
