"""Native backend command construction and execution.

The canonical CLI owns validation and the build intent.  MSBuild and CMake
remain the execution engines and own their native task schedulers.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Mapping, Sequence, TextIO


COMPONENT_ISOLATED_ENVIRONMENT = (
    "CMAKE_TOOLCHAIN_FILE",
    "CMAKE_PROJECT_TOP_LEVEL_INCLUDES",
    "CMAKE_PREFIX_PATH",
    "CMAKE_USER_MAKE_RULES_OVERRIDE",
    "CMAKE_USER_MAKE_RULES_OVERRIDE_CXX",
    "VCPKG_ROOT",
    "VCPKG_DEFAULT_TRIPLET",
    "VCPKG_TARGET_TRIPLET",
    "VCPKG_FEATURE_FLAGS",
)
_CMAKE_DISCOVERY_ENVIRONMENT_VARIABLES = frozenset(COMPONENT_ISOLATED_ENVIRONMENT)
NATIVE_PATH_IDENTITY_FILE = ".sakura-native-path.json"
# A parent that may have to kill a child tree passes this token so that every
# junction the tree creates carries an owner the parent knows.  Popen.pid is not
# that owner: a venv launcher runs the real interpreter as a separate process.
NATIVE_ALIAS_OWNER_ENVIRONMENT = "SAKURA_NATIVE_ALIAS_OWNER"
_NATIVE_ALIAS_OWNER_LENGTH = 8
# The process that leaves a shared ``.snp`` parent empty removes it.  Unless every
# change to the parent's existence holds one lock, that removal can land between
# another creator's mkdir and its mklink; six parallel creators lost 3 to 6 of
# 240 cycles to it, with or without a retry.  A holder only runs mkdir and one
# bounded mklink, so the lock bound is reached only when something is wedged.
_NATIVE_ALIAS_LOCK_TIMEOUT_MILLISECONDS = 60_000
_NATIVE_ALIAS_MKLINK_TIMEOUT_SECONDS = 30
MSVC_SHOWINCLUDES_PREFIX = "Note: including file:"


def cmake_component_build_dir(repo_root: Path, component_id: str, context_id: str) -> Path:
    """Return a stable, short CMake build directory for one component closure.

    Generated component roots intentionally live below a descriptive source
    directory, but reproducing that full context/component spelling in the
    native build directory pushes MSVC object and PDB paths past MAX_PATH for
    otherwise valid contract runners.  The generated source path and every
    command record retain the human-readable identity; the disposable native
    cache uses a collision-resistant token solely to keep its path budget
    bounded on normal checkouts as well as cloned rebuild workspaces.
    """

    identity = f"{context_id}\0{component_id}".encode("utf-8")
    token = hashlib.sha256(identity).hexdigest()[:16]
    return repo_root / "build/components/cmake" / token


class BuildError(RuntimeError):
    def __init__(self, code: str, message: str, exit_code: int = 6) -> None:
        super().__init__(message)
        self.code = code
        self.exit_code = exit_code


_NATIVE_BACKEND_VARIABLES = (
    ("SAKURA_UTF16_BACKEND", "SAKURA_UTF16_PRODUCTION_PACKAGE"),
    ("SAKURA_OUTPUT_BACKEND", "SAKURA_OUTPUT_PRODUCTION_PACKAGE"),
)
_PRODUCTION_FLAG_VALUES = frozenset({"true", "false"})


def native_selector_preflight(
    toolchain: str,
    environment: Mapping[str, str] | None = None,
    *,
    production_package: bool = False,
) -> dict[str, str]:
    """Validate native backend selectors before package restore or compilation.

    The selectors are deliberately validated as raw environment values.  A
    value that is present must be one of the exact lowercase spellings; only
    an absent selector receives its toolchain default. MSVC Output defaults to
    Rust; UTF-16 and MinGW remain C++. Production package contexts force both
    independent package flags to ``true``; only UTF-16 still requires C++.

    The returned mapping contains the resolved selectors and any supplied
    production flags.  Callers pass it to the native command runner so a
    validated explicit selection cannot be replaced by a later helper.
    """
    source = os.environ if environment is None else environment
    normalized_toolchain = toolchain.lower()
    if normalized_toolchain in {"msvc", "x64"}:
        allowed_backends = ("cpp", "rust")
    elif normalized_toolchain in {"mingw", "gnu"}:
        allowed_backends = ("cpp",)
    else:
        raise BuildError(
            "NATIVE_TOOLCHAIN_INVALID",
            f"unsupported native toolchain: {toolchain}",
            2,
        )

    resolved: dict[str, str] = {}
    for selector, _production_flag in _NATIVE_BACKEND_VARIABLES:
        if selector not in source:
            resolved[selector] = (
                "rust"
                if selector == "SAKURA_OUTPUT_BACKEND"
                and normalized_toolchain in {"msvc", "x64"}
                else "cpp"
            )
            continue
        value = source[selector]
        if value not in allowed_backends:
            accepted = "|".join(allowed_backends)
            raise BuildError(
                "NATIVE_BACKEND_SELECTOR_INVALID",
                f"{selector} must be exactly one of {accepted} for {toolchain}; got {value!r}",
                2,
            )
        resolved[selector] = value

    for selector, production_flag in _NATIVE_BACKEND_VARIABLES:
        supplied = production_flag in source
        value = source.get(production_flag)
        if supplied and value not in _PRODUCTION_FLAG_VALUES:
            raise BuildError(
                "NATIVE_PRODUCTION_FLAG_INVALID",
                f"{production_flag} must be exactly true or false; got {value!r}",
                2,
            )
        production_enabled = production_package or value == "true"
        if (
            production_enabled
            and selector == "SAKURA_UTF16_BACKEND"
            and resolved[selector] != "cpp"
        ):
            raise BuildError(
                "UTF16_PRODUCTION_BACKEND_INVALID",
                f"{production_flag}=true requires {selector}=cpp; got {resolved[selector]}",
                2,
            )
        if production_package:
            resolved[production_flag] = "true"
        elif supplied and value is not None:
            # Preserve the validated canonical spelling for normal native
            # builds so later command helpers cannot mask the caller's choice.
            resolved[production_flag] = value

    return resolved


@dataclass(frozen=True)
class Parallelism:
    budget: int
    projects: int
    compiler_processes: int


def allocate_parallelism(budget: int) -> Parallelism:
    """Give the MSBuild node count and the per-project compiler count the whole budget.

    The budget is how many logical processors the build may saturate, not a
    product to be divided between nodes and compilers.  The former
    ``int(budget**0.5)`` split assumed every MSBuild node compiles at the same
    time.  This graph never does: ``tests1`` carries a ``ProjectReference`` on
    ``sakura``, so the two large projects (552 and 192 ``ClCompile`` entries)
    compile one at a time.  Through both dominant phases the node budget bought
    nothing and a 16-processor machine ran four compilers.

    The product is a ceiling nothing reaches, because ``/MP`` never spawns more
    children than the project has files left to compile.  A measured
    ``/m:16 /p:CL_MPCount=16`` rebuild of ``sakura.sln`` peaked at 17 ``cl.exe``
    and 2.3 GiB resident, not at 256 processes, and finished in 60.8 s against
    90.6 s for ``/m:4 /p:CL_MPCount=4``.  MultiToolTask is the one mechanism
    that caps the compiler across nodes, but it invokes ``cl.exe`` once per file
    and measured slower than every ``/MP`` setting above 8.  See issue #201.
    """
    if budget < 1:
        raise BuildError("JOBS_INVALID", "--jobs must be at least 1", 2)
    return Parallelism(budget, budget, budget)


class EventWriter:
    def __init__(self, stream: TextIO | None = None) -> None:
        self._stream = stream
        self._command_id = str(uuid.uuid4())

    def emit(self, event: str, **payload: object) -> None:
        if self._stream is None:
            return
        record = {
            "schema_version": 1,
            "timestamp": time.time_ns(),
            "command_id": self._command_id,
            "task_id": payload.pop("task_id", None),
            "phase": event,
            "component_id": payload.pop("component_id", None),
            "context_id": payload.pop("context_id", None),
            "status": payload.pop("status", None),
            "exit_code": payload.pop("exit_code", None),
            "dependency_reason": payload.pop("dependency_reason", None),
            **payload,
        }
        self._stream.write(json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n")
        self._stream.flush()


def _is_ascii_path(path: Path) -> bool:
    try:
        str(path).encode("ascii")
    except UnicodeEncodeError:
        return False
    return True


def requires_native_alias(repo_root: Path) -> bool:
    """Return whether ``native_execution_root`` would alias this checkout."""
    return os.name == "nt" and not _is_ascii_path(repo_root.resolve())


def new_native_alias_owner() -> str:
    return uuid.uuid4().hex[:_NATIVE_ALIAS_OWNER_LENGTH]


def _is_native_alias_owner(value: str) -> bool:
    return len(value) == _NATIVE_ALIAS_OWNER_LENGTH and all(character in "0123456789abcdef" for character in value)


def _native_alias_owner() -> str:
    inherited = os.environ.get(NATIVE_ALIAS_OWNER_ENVIRONMENT)
    if inherited is None:
        return f"{os.getpid():x}"
    if not _is_native_alias_owner(inherited):
        raise BuildError(
            "NATIVE_PATH_ALIAS_OWNER_INVALID",
            f"{NATIVE_ALIAS_OWNER_ENVIRONMENT} must be {_NATIVE_ALIAS_OWNER_LENGTH} lowercase hex digits: {inherited!r}",
            3,
        )
    return inherited


def _is_native_alias_name(name: str) -> bool:
    owner, separator, suffix = name.partition("-")
    hexadecimal = "0123456789abcdef"
    return (
        bool(separator and owner)
        and len(suffix) == 8
        and all(character in hexadecimal for character in owner + suffix)
    )


def _is_junction(path: str | os.PathLike[str]) -> bool:
    # os.path.isjunction needs Python 3.12; this API supports 3.10.
    try:
        return os.lstat(path).st_reparse_tag == stat.IO_REPARSE_TAG_MOUNT_POINT
    except (AttributeError, OSError):
        return False


def _remove_dead_native_aliases(base: Path) -> None:
    """Reclaim aliases whose checkout no longer exists.

    A creator killed from outside (CI cancellation, ``taskkill /F``, power
    loss) never reaches its own cleanup, and nothing else knows its owner
    token.  A junction whose target is gone can never serve any process
    again, so the next creator sharing ``base`` removes it.  ``rmdir`` on a
    junction removes only the link.  Live junctions, plain directories, and
    names this module does not generate are left alone, and a removal that
    fails is left for the next creator rather than failing this one.
    """
    try:
        entries = list(os.scandir(base))
    except OSError:
        return
    for entry in entries:
        if not _is_native_alias_name(entry.name) or not _is_junction(entry.path):
            continue
        if os.path.exists(entry.path):
            continue
        try:
            os.rmdir(entry.path)
        except OSError:
            pass


def _create_junction(link: Path, target: Path) -> None:
    # ``/u`` makes cmd's built-ins write UTF-16LE to a pipe; without it the
    # message arrives in the console code page and cannot be decoded reliably.
    # It runs under the alias lock, so it is bounded like every wait on that lock.
    try:
        completed = subprocess.run(
            [os.environ.get("COMSPEC", "cmd.exe"), "/d", "/u", "/c", "mklink", "/J", str(link), str(target)],
            capture_output=True,
            check=False,
            timeout=_NATIVE_ALIAS_MKLINK_TIMEOUT_SECONDS,
        )
    except subprocess.TimeoutExpired as error:
        raise OSError(f"mklink did not finish within {_NATIVE_ALIAS_MKLINK_TIMEOUT_SECONDS} s") from error
    if completed.returncode or not link.is_dir():
        detail = (completed.stderr or completed.stdout).decode("utf-16-le", errors="replace").strip()
        raise OSError(f"mklink exit {completed.returncode}: {detail}")


@contextmanager
def _native_alias_parent_lock(base: Path):
    """Hold the cross-process lock that serializes changes to ``base``'s existence.

    It is a named mutex rather than a lock file, so it leaves nothing behind
    and the OS releases it when its holder dies: a holder killed mid-mklink
    hands ownership to the next waiter (``WAIT_ABANDONED``) instead of wedging
    it.  The name lives in the session namespace (``Local\\``): an ancestor
    ``.snp`` such as ``C:\\Codes\\.snp`` can be shared by several users, and a
    ``Global\\`` mutex created by one user denies the others access.  Processes
    in different sessions therefore still race on such a parent; that rare
    case fails closed with ``NATIVE_PATH_ALIAS_UNAVAILABLE``, as before.
    """
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateMutexW.argtypes = (ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR)
    kernel32.CreateMutexW.restype = wintypes.HANDLE
    kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
    kernel32.WaitForSingleObject.restype = wintypes.DWORD
    kernel32.ReleaseMutex.argtypes = (wintypes.HANDLE,)
    kernel32.ReleaseMutex.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel32.CloseHandle.restype = wintypes.BOOL
    wait_object_0, wait_abandoned, wait_timeout = 0x0, 0x80, 0x102

    key = hashlib.sha256(os.path.normcase(os.path.abspath(base)).encode("utf-8")).hexdigest()[:32]
    handle = kernel32.CreateMutexW(None, False, f"Local\\sakura-native-alias-{key}")
    if not handle:
        raise OSError(ctypes.get_last_error(), f"could not open the alias lock for {base}")
    try:
        state = kernel32.WaitForSingleObject(handle, _NATIVE_ALIAS_LOCK_TIMEOUT_MILLISECONDS)
        if state == wait_timeout:
            raise OSError(f"timed out after {_NATIVE_ALIAS_LOCK_TIMEOUT_MILLISECONDS} ms waiting for the alias lock for {base}")
        if state not in (wait_object_0, wait_abandoned):
            raise OSError(ctypes.get_last_error(), f"could not wait for the alias lock for {base} (state {state:#x})")
        try:
            yield
        finally:
            kernel32.ReleaseMutex(handle)
    finally:
        kernel32.CloseHandle(handle)


def _remove_empty_native_alias_parent(base: Path) -> None:
    try:
        with _native_alias_parent_lock(base):
            base.rmdir()
    except OSError:
        # Concurrent aliases legitimately keep the shared parent non-empty, and
        # a parent that cannot be locked now is left for the next process.
        pass


def _native_alias_candidates(repo_root: Path) -> tuple[Path, ...]:
    candidates: list[Path] = []
    home = Path.home().resolve()
    for candidate in repo_root.parents:
        if (
            candidate == Path(candidate.anchor)
            or candidate == home
            or candidate in home.parents
            or not _is_ascii_path(candidate)
        ):
            continue
        candidates.append(candidate)
    temporary = Path(tempfile.gettempdir()).resolve()
    if temporary != Path(temporary.anchor) and _is_ascii_path(temporary):
        candidates.append(temporary)
    return tuple(sorted(dict.fromkeys(candidates), key=lambda item: (len(str(item)), str(item).lower())))


@contextmanager
def native_execution_root(
    repo_root: Path,
    events: EventWriter | None = None,
    *,
    preferred_alias: Path | None = None,
):
    """Yield an ASCII path to the same checkout for fragile Windows tools.

    VS-bundled CMake 3.31 can terminate with ``0xC0000409`` before compiler
    detection when either its source or build tree contains non-ASCII path
    segments.  A short-lived directory junction keeps the checkout and output
    identity unchanged while preventing the native tool from seeing a lossy
    path spelling.  The junction is never a copy and is removed on every exit
    this process survives; a parent that kills it instead removes the aliases
    named with the owner token it passed in ``SAKURA_NATIVE_ALIAS_OWNER``.
    Aliases nobody could clean up are reclaimed by the next creator once
    their checkout is gone (``_remove_dead_native_aliases``).
    """
    resolved = repo_root.resolve()
    if not requires_native_alias(resolved):
        yield resolved
        return

    candidates = _native_alias_candidates(resolved)
    if preferred_alias is not None:
        requested = Path(os.path.abspath(preferred_alias))
        allowed_parents = {candidate / ".snp" for candidate in candidates}
        if not _is_ascii_path(requested) or requested.parent not in allowed_parents:
            raise BuildError(
                "NATIVE_PATH_ALIAS_INVALID",
                f"recorded native path alias is outside an allowed ASCII temporary root: {requested}",
                3,
            )
        aliases = (requested,)
    else:
        owner = _native_alias_owner()
        aliases = tuple(candidate / ".snp" / f"{owner}-{uuid.uuid4().hex[:8]}" for candidate in candidates)

    errors: list[str] = []
    alias: Path | None = None
    for current_alias in aliases:
        base = current_alias.parent
        _remove_dead_native_aliases(base)
        try:
            with _native_alias_parent_lock(base):
                base.mkdir(parents=True, exist_ok=True)
                if os.path.lexists(current_alias):
                    # Another process owns this path (a recorded alias it recreated);
                    # removing it here would pull the checkout out from under it.
                    raise OSError("alias path is already in use")
                try:
                    _create_junction(current_alias, resolved)
                except OSError:
                    try:
                        current_alias.rmdir()
                    except OSError:
                        pass
                    try:
                        base.rmdir()
                    except OSError:
                        pass
                    raise
        except OSError as error:
            errors.append(f"{current_alias}: {error}")
            continue
        alias = current_alias
        break

    if alias is None:
        detail = "; ".join(errors) if errors else "no writable ASCII ancestor or temporary directory"
        raise BuildError("NATIVE_PATH_ALIAS_UNAVAILABLE", f"could not create an ASCII checkout alias for {resolved}: {detail}", 3)

    if events is not None:
        events.emit("native_path_alias_created", cwd=str(resolved), alias=str(alias))
    try:
        yield alias
    finally:
        cleanup_error: OSError | None = None
        try:
            alias.rmdir()
        except OSError as error:
            # An owner or a later creator may already have reclaimed it;
            # the outcome that matters is that no alias is left behind.
            if os.path.lexists(alias):
                cleanup_error = error
        _remove_empty_native_alias_parent(alias.parent)
        if events is not None:
            events.emit(
                "native_path_alias_removed",
                cwd=str(resolved),
                alias=str(alias),
                status="failed" if cleanup_error else "success",
            )
        if cleanup_error is not None:
            raise BuildError("NATIVE_PATH_ALIAS_CLEANUP_FAILED", f"could not remove native path alias {alias}: {cleanup_error}", 9)


def write_native_path_identity(build_dir: Path, repo_root: Path, execution_root: Path) -> None:
    """Persist the lexical native root so later evidence can recreate it."""
    try:
        same_checkout = os.path.samefile(repo_root, execution_root)
    except OSError as error:
        raise BuildError("NATIVE_PATH_IDENTITY_UNAVAILABLE", f"could not compare {repo_root} and {execution_root}: {error}", 9) from error
    if not same_checkout:
        raise BuildError("NATIVE_PATH_IDENTITY_MISMATCH", f"native path alias does not reference the checkout: {execution_root}", 9)
    payload = {
        "schema_version": 1,
        "repo_root": str(repo_root.resolve()),
        "execution_root": str(execution_root.absolute()),
    }
    destination = build_dir / NATIVE_PATH_IDENTITY_FILE
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_name(f"{destination.name}.{os.getpid()}.{uuid.uuid4().hex}.tmp")
    try:
        temporary.write_text(json.dumps(payload, ensure_ascii=False, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
        os.replace(temporary, destination)
    finally:
        temporary.unlink(missing_ok=True)


def cleanup_native_aliases_for_owner(repo_root: Path, owner: str) -> tuple[str, ...]:
    """Remove only junctions to ``repo_root`` named with a killed tree's owner token."""
    if not _is_native_alias_owner(owner):
        raise BuildError("NATIVE_PATH_ALIAS_OWNER_INVALID", f"native alias owner token is malformed: {owner!r}", 3)
    if os.name != "nt":
        return ()
    resolved = repo_root.resolve()
    removed: list[str] = []
    failures: list[str] = []
    prefix = f"{owner}-"
    for candidate in _native_alias_candidates(resolved):
        base = candidate / ".snp"
        try:
            entries = list(base.iterdir())
        except (FileNotFoundError, NotADirectoryError):
            continue
        except OSError as error:
            # An unreadable parent may still hold this tree's alias; report it
            # as a cleanup failure instead of escaping the caller's contract.
            failures.append(f"{base}: {error}")
            continue
        for alias in entries:
            if not alias.name.startswith(prefix) or not _is_junction(alias):
                continue
            try:
                # A dangling junction carrying this token is dead and
                # cannot be compared, but it is still this tree's to remove.
                if os.path.exists(alias) and not os.path.samefile(resolved, alias):
                    continue
                alias.rmdir()
                removed.append(str(alias))
            except OSError as error:
                failures.append(f"{alias}: {error}")
        _remove_empty_native_alias_parent(base)
    if failures:
        raise BuildError("NATIVE_PATH_ALIAS_CLEANUP_FAILED", "; ".join(failures), 9)
    return tuple(removed)


def _existing_executable(value: str | None) -> str | None:
    if not value:
        return None
    candidate = Path(value.strip('"'))
    if candidate.is_file():
        return str(candidate)
    located = shutil.which(value)
    return located


def find_msbuild(repo_root: Path, environment: Mapping[str, str] | None = None) -> str:
    env = dict(environment or os.environ)
    explicit = _existing_executable(env.get("CMD_MSBUILD"))
    if explicit:
        return explicit
    direct = shutil.which("MSBuild.exe") or shutil.which("msbuild.exe")
    if direct:
        return direct

    candidates = [
        Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
        / "Microsoft Visual Studio/Installer/vswhere.exe",
        repo_root / "tools/vswhere/vswhere.exe",
    ]
    vswhere = next((path for path in candidates if path.is_file()), None)
    if vswhere is None:
        raise BuildError("TOOL_MSBUILD_NOT_FOUND", "MSBuild.exe was not found; set CMD_MSBUILD or install Visual Studio", 3)
    version = env.get("NUM_VSVERSION")
    version_args: list[str] = []
    if version:
        try:
            major = int(version)
        except ValueError as error:
            raise BuildError("VS_VERSION_INVALID", f"NUM_VSVERSION must be an integer, got {version!r}", 2) from error
        version_args = ["-version", f"[{major}.0,{major + 1}.0)"]
    command = [
        str(vswhere),
        "-latest",
        "-products",
        "*",
        "-requires",
        "Microsoft.Component.MSBuild",
        *version_args,
        "-find",
        r"MSBuild\**\Bin\MSBuild.exe",
    ]
    result = subprocess.run(command, cwd=repo_root, check=False, capture_output=True, text=True)
    match = next((line.strip() for line in result.stdout.splitlines() if Path(line.strip()).is_file()), None)
    if not match:
        raise BuildError("TOOL_MSBUILD_NOT_FOUND", "vswhere did not find MSBuild.exe", 3)
    return match


def find_cmake_tool(name: str) -> str:
    direct = shutil.which(f"{name}.exe") or shutil.which(name)
    if direct:
        return direct
    program_files = Path(os.environ.get("ProgramFiles", r"C:\Program Files"))
    candidates = [
        program_files / f"Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/{name}.exe",
        program_files / f"Microsoft Visual Studio/2022/Professional/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/{name}.exe",
        program_files / f"Microsoft Visual Studio/2022/Enterprise/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/{name}.exe",
        program_files / f"Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/{name}.exe",
        program_files / f"Microsoft Visual Studio/2022/Professional/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/{name}.exe",
        program_files / f"Microsoft Visual Studio/2022/Enterprise/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/{name}.exe",
    ]
    match = next((path for path in candidates if path.is_file()), None)
    if match is None:
        raise BuildError("TOOL_CMAKE_NOT_FOUND", f"{name}.exe was not found", 3)
    return str(match)


def msvc_environment(repo_root: Path, environment: Mapping[str, str] | None = None) -> dict[str, str]:
    """Return the x64 native-tools environment without mutating the parent shell."""
    base = dict(environment or os.environ)
    if base.get("VSCMD_VER") and _existing_executable("cl.exe"):
        return base
    msbuild = Path(find_msbuild(repo_root, base)).resolve()
    installation = next(
        (parent for parent in msbuild.parents if (parent / "VC/Auxiliary/Build/vcvarsall.bat").is_file()),
        None,
    )
    if installation is None:
        raise BuildError("TOOL_VCVARS_NOT_FOUND", f"vcvarsall.bat was not found above {msbuild}", 3)
    vcvarsall = installation / "VC/Auxiliary/Build/vcvarsall.bat"
    temporary_root = repo_root / "build/components"
    temporary_root.mkdir(parents=True, exist_ok=True)
    handle, script_name = tempfile.mkstemp(prefix=".sakura-vcvars-", suffix=".cmd", dir=temporary_root)
    script_path = Path(script_name)
    try:
        with os.fdopen(handle, "w", encoding="utf-8", newline="\r\n") as stream:
            stream.write(f'@call "{vcvarsall}" x64 >nul\n')
            stream.write("@if errorlevel 1 exit /b %errorlevel%\n")
            stream.write("@set\n")
        command_line = f'"{os.environ.get("COMSPEC", "cmd.exe")}" /d /c ""{script_path}""'
        completed = subprocess.run(
            command_line,
            cwd=repo_root,
            env=base,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
    finally:
        script_path.unlink(missing_ok=True)
    if completed.returncode:
        detail = (completed.stderr or completed.stdout).strip().splitlines()
        suffix = f": {detail[-1]}" if detail else ""
        raise BuildError("TOOL_VCVARS_FAILED", f"vcvarsall.bat failed with exit code {completed.returncode}{suffix}", 3)
    result = dict(base)
    for line in completed.stdout.splitlines():
        if "=" not in line or line.startswith("="):
            continue
        key, value = line.split("=", 1)
        result[key] = value
    return result


def mingw_environment(environment: Mapping[str, str] | None = None) -> dict[str, str]:
    source = os.environ if environment is None else environment
    validated = native_selector_preflight("mingw", source)
    prefixes = [Path(r"C:\msys64\mingw64\bin"), Path(r"C:\msys64\usr\bin")]
    # The selector preflight intentionally returns only native contract
    # variables.  Keep the ambient tool search path when callers pass that
    # partial validated mapping, while still honoring an explicit PATH.
    existing = source.get("PATH", os.environ.get("PATH", "")).split(os.pathsep)
    normalized = {os.path.normcase(os.path.normpath(item)) for item in existing if item}
    additions = [str(path) for path in prefixes if path.is_dir() and os.path.normcase(str(path)) not in normalized]
    return {
        "PATH": os.pathsep.join(additions + existing),
        **validated,
    }


_ASSEMBLY_LISTINGS_TRUE = {"1", "true"}
_MSBUILD_PERFORMANCE_SUMMARY_TRUE = {"1", "true"}
_MSBUILD_PERFORMANCE_SUMMARY_FALSE = {"0", "false"}


def assembly_listings_enabled(env: Mapping[str, str]) -> bool:
    """Whether the environment requests the opt-in ``/FAsu`` listing mode."""
    return env.get("SAKURA_GENERATE_ASSEMBLY_LISTINGS", "").strip().lower() in _ASSEMBLY_LISTINGS_TRUE


def msbuild_binlog_arguments(env: Mapping[str, str]) -> list[str]:
    """``/bl:`` switch for ``SAKURA_MSBUILD_BINLOG``, a diagnostic-only escape hatch.

    Unset leaves the command unchanged. A set-but-empty value is rejected
    rather than silently treated as unset, since that is almost always a
    shell-quoting mistake, not an intentional choice.
    """
    value = env.get("SAKURA_MSBUILD_BINLOG")
    if value is None:
        return []
    path = value.strip()
    if not path:
        raise BuildError("MSBUILD_BINLOG_INVALID", "SAKURA_MSBUILD_BINLOG must not be empty when set", 2)
    return [f"/bl:{path}"]


def msbuild_performance_summary_arguments(env: Mapping[str, str]) -> list[str]:
    """``/clp:PerformanceSummary`` switch for ``SAKURA_MSBUILD_PERFORMANCE_SUMMARY``.

    Only the ``1``/``true`` and ``0``/``false`` spellings are accepted, matching
    ``SAKURA_GENERATE_ASSEMBLY_LISTINGS``. Any other value fails explicitly
    instead of being treated as falsy, so a typo cannot silently disable the
    diagnostic.
    """
    value = env.get("SAKURA_MSBUILD_PERFORMANCE_SUMMARY")
    if value is None:
        return []
    normalized = value.strip().lower()
    if normalized in _MSBUILD_PERFORMANCE_SUMMARY_TRUE:
        return ["/clp:PerformanceSummary"]
    if normalized in _MSBUILD_PERFORMANCE_SUMMARY_FALSE:
        return []
    raise BuildError(
        "MSBUILD_PERFORMANCE_SUMMARY_INVALID",
        f"SAKURA_MSBUILD_PERFORMANCE_SUMMARY must be 1/true or 0/false, got {value!r}",
        2,
    )


def msbuild_command(
    repo_root: Path,
    target: Path,
    platform: str,
    configuration: str,
    jobs: int,
    *,
    build_target: str = "Build",
    environment: Mapping[str, str] | None = None,
    assembly_listings: bool | None = None,
    project_parallelism: int | None = None,
    log_file: Path | None = None,
) -> list[str]:
    """Build the MSBuild argument vector for one phase.

    ``project_parallelism`` overrides ``/m:`` alone, leaving ``CL_MPCount`` at
    the full budget.  A phase that must build one project at a time still has
    no reason to compile that project's files one at a time; the two are
    separate MSBuild concerns and only the listing phase needs them to differ.
    """
    parallel = allocate_parallelism(jobs)
    projects = parallel.projects if project_parallelism is None else project_parallelism
    if projects < 1:
        raise BuildError("JOBS_INVALID", "project_parallelism must be at least 1", 2)
    env = dict(environment or os.environ)
    command = [
        find_msbuild(repo_root, env),
        str(target),
        f"/p:Platform={platform}",
        f"/p:Configuration={configuration}",
        f"/t:{build_target}",
        "/nr:false",
        f"/m:{projects}",
    ]
    command.extend(
        [
            "/p:MultiProcessorCompilation=true",
            f"/p:CL_MPCount={parallel.compiler_processes}",
        ]
    )
    if assembly_listings is not None:
        # Distribution runs with this environment set so packaging can collect
        # the final ASM archive.  Make an explicit phase override global: an
        # environment property alone would otherwise reach every project in
        # the solution, including tests1's product-object relink.
        command.append(f"/p:SAKURA_GENERATE_ASSEMBLY_LISTINGS={'true' if assembly_listings else 'false'}")
    if log_file is not None:
        command.extend(msbuild_file_logger_arguments(log_file))
    command.extend(msbuild_binlog_arguments(env))
    command.extend(msbuild_performance_summary_arguments(env))
    return command


def msbuild_log_path(repo_root: Path, platform: str, configuration: str) -> Path:
    """Where ``zipArtifacts.bat`` expects to find the MSBuild log."""
    return repo_root / "build" / "logs" / f"msbuild-{platform}-{configuration}.log"


def msbuild_file_logger_arguments(log_file: Path) -> list[str]:
    """File logger switches that write the log the packaging step requires.

    ``zipArtifacts.bat`` copies ``build/logs/msbuild-<platform>-<configuration>.log``
    as a *required* artifact, so a build that never writes it makes packaging
    fail after an otherwise successful compile.  Only the builds whose output is
    packaged ask for this log; the evidence collectors reuse ``msbuild_command``
    for verification rebuilds and must not overwrite the product build's log.
    MSBuild does not create the directory of ``LogFile``, hence the mkdir here.
    """
    log_file.parent.mkdir(parents=True, exist_ok=True)
    return ["/fileLogger", f"/fileLoggerParameters:LogFile={log_file};Verbosity=normal;Encoding=UTF-8"]


def cmake_commands(
    repo_root: Path,
    configuration: str,
    jobs: int,
    *,
    run_tests: bool,
    package_cmake_config: Path | None = None,
    environment: Mapping[str, str] | None = None,
) -> list[list[str]]:
    allocate_parallelism(jobs)
    validated = native_selector_preflight("mingw", environment)
    build_dir = repo_root / "build/MinGW"
    triplet = os.environ.get("VCPKG_TARGET_TRIPLET", "x64-mingw-static")
    toolchain = repo_root / "src/main/cmake/sakura-vcpkg-toolchain.cmake"
    if not toolchain.is_file():
        raise BuildError("PACKAGE_CMAKE_TOOLCHAIN_MISSING", f"explicit package toolchain is missing: {toolchain}", 4)
    active_config = package_cmake_config or (repo_root / "build/pkg/v/a" / f"{triplet}.cmake")
    if not active_config.is_absolute():
        active_config = repo_root / active_config
    cmake = find_cmake_tool("cmake")
    commands = [
        [
            cmake, "-S", str(repo_root), "-B", str(build_dir),
            f"-DCMAKE_BUILD_TYPE={configuration}", "-DBUILD_PLATFORM=MinGW",
            f"-DSAKURA_UTF16_BACKEND={validated['SAKURA_UTF16_BACKEND']}",
            f"-DSAKURA_OUTPUT_BACKEND={validated['SAKURA_OUTPUT_BACKEND']}",
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
            f"-DSAKURA_PACKAGE_CONFIG={active_config.as_posix()}",
            f"-DVCPKG_TARGET_TRIPLET={triplet}",
        ],
        # tests1 explicitly depends on sakura and both language DLLs. Submit
        # their graph once so Ninja can schedule independent work together.
        [cmake, "--build", str(build_dir), "--config", configuration, "--target", "tests1", "--parallel", str(jobs)],
    ]
    if run_tests:
        commands.append([find_cmake_tool("ctest"), "--test-dir", str(build_dir), "--build-config", configuration, "--parallel", str(jobs), "--output-on-failure"])
    return commands


def cmake_component_commands(
    repo_root: Path,
    component_id: str,
    context_id: str,
    configuration: str,
    toolchain: str,
    jobs: int,
    *,
    configure_if_needed: bool = True,
) -> list[list[str]]:
    """Configure and build one generated component root without root vcpkg state.

    ``configure_if_needed`` is disabled by the rebuild-closure rehearsal after
    its clean phase.  That keeps the no-op and mutation measurements honest:
    an existing native tree must be built as-is, while the normal component
    build path retains automatic configure/reconfigure behavior.
    """
    allocate_parallelism(jobs)
    source_dir = repo_root / f"src/main/modules/generated/cmake/projects/{context_id}/{component_id}"
    if not (source_dir / "CMakeLists.txt").is_file():
        raise BuildError("COMPONENT_CMAKE_PROJECT_MISSING", f"generated CMake project is missing: {source_dir}", 4)
    build_dir = cmake_component_build_dir(repo_root, component_id, context_id)
    component_build_root = (repo_root / "build/components").resolve()
    resolved_build_dir = build_dir.resolve()
    try:
        resolved_build_dir.relative_to(component_build_root)
    except ValueError as error:
        raise BuildError("COMPONENT_BUILD_PATH_ESCAPE", f"component build directory escapes build/components: {build_dir}", 2) from error
    build_dir.mkdir(parents=True, exist_ok=True)
    # CMake's Visual Studio compiler probe creates a temporary vcxproj below
    # the build directory.  Without these nearest sentinels MSBuild walks up to
    # the repository root and imports its global vcpkg manifest settings.
    # That would make the nominally package-free component configure non-hermetic.
    for sentinel_name in ("Directory.Build.props", "Directory.Build.targets"):
        sentinel = build_dir / sentinel_name
        text = "<Project />\n"
        try:
            current = sentinel.read_text(encoding="utf-8")
        except FileNotFoundError:
            current = None
        if current != text:
            sentinel.write_text(text, encoding="utf-8", newline="\n")
    cmake = find_cmake_tool("cmake")
    configure = [cmake, "-S", str(source_dir), "-B", str(build_dir)]
    if toolchain == "msvc":
        generator = "Ninja"
        configure.extend(["-G", generator, f"-DCMAKE_MAKE_PROGRAM={find_cmake_tool('ninja')}", f"-DCMAKE_BUILD_TYPE={configuration}"])
    elif toolchain == "mingw":
        generator = "MinGW Makefiles"
        configure.extend(["-G", generator, f"-DCMAKE_BUILD_TYPE={configuration}"])
    else:
        raise BuildError("COMPONENT_TOOLCHAIN_UNSUPPORTED", f"unsupported component CMake toolchain: {toolchain}", 2)
    build = [cmake, "--build", str(build_dir), "--config", configuration, "--target", component_id, "--parallel", str(jobs)]
    commands: list[list[str]] = []
    if configure_if_needed and _cmake_component_needs_configure(source_dir, build_dir, generator, configuration):
        commands.append(configure)
    commands.append(build)
    return commands


def _cmake_component_needs_configure(
    source_dir: Path,
    build_dir: Path,
    generator: str,
    configuration: str,
) -> bool:
    """Return whether an explicit configure is required for a component tree.

    Once a Ninja/Makefiles tree is valid, the native build graph owns automatic
    reconfigure when one of CMake's declared inputs changes.  Re-running an
    unconditional configure in the canonical no-op path adds a serial process
    without improving correctness.  A moved checkout/alias, generator change,
    configuration change, missing cache, or missing native build file still
    forces an explicit configure.
    """

    cache_path = build_dir / "CMakeCache.txt"
    native_build_file = build_dir / ("build.ninja" if generator == "Ninja" else "Makefile")
    if not cache_path.is_file() or not native_build_file.is_file():
        return True
    entries: dict[str, str] = {}
    try:
        for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
            if not line or line.startswith(("#", "//")) or "=" not in line:
                continue
            key_and_type, value = line.split("=", 1)
            key = key_and_type.split(":", 1)[0]
            entries[key] = value
    except OSError:
        return True
    cached_source = entries.get("CMAKE_HOME_DIRECTORY")
    if not cached_source:
        return True
    expected_source = os.path.normcase(os.path.abspath(source_dir))
    actual_source = os.path.normcase(os.path.abspath(cached_source))
    if (
        actual_source != expected_source
        or entries.get("CMAKE_GENERATOR") != generator
        or entries.get("CMAKE_BUILD_TYPE") != configuration
    ):
        return True
    if generator == "Ninja":
        # Existing trees may have been configured before the component
        # environment pinned VSLANG.  Reconfigure those trees so Ninja's
        # MSVC dependency scanner uses a prefix it can match deterministically
        # instead of silently recording zero header dependencies.
        compiler_files = sorted((build_dir / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"))
        if compiler_files:
            try:
                compiler_text = compiler_files[0].read_text(encoding="utf-8", errors="replace")
            except OSError:
                return True
            if f'CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "{MSVC_SHOWINCLUDES_PREFIX}' not in compiler_text:
                return True
    return False


def cmake_component_test_commands(
    repo_root: Path,
    component_id: str,
    context_id: str,
    configuration: str,
    jobs: int,
) -> list[list[str]]:
    allocate_parallelism(jobs)
    build_dir = cmake_component_build_dir(repo_root, component_id, context_id)
    return [[
        find_cmake_tool("ctest"),
        "--test-dir",
        str(build_dir),
        "--build-config",
        configuration,
        "--parallel",
        str(jobs),
        "--output-on-failure",
    ]]


def render_command(command: Sequence[str]) -> str:
    return subprocess.list2cmdline(list(command))


def _without_cmake_discovery_environment(environment: Mapping[str, str]) -> dict[str, str]:
    """Remove only ambient package/toolchain discovery inputs for components."""
    blocked = {name.upper() for name in _CMAKE_DISCOVERY_ENVIRONMENT_VARIABLES}
    return {key: value for key, value in environment.items() if key.upper() not in blocked}


def run_commands(
    commands: Iterable[Sequence[str]],
    repo_root: Path,
    *,
    dry_run: bool,
    events: EventWriter,
    environment: Mapping[str, str] | None = None,
    failure_exit_code: int = 6,
    isolate_cmake_environment: bool = False,
) -> int:
    env = dict(os.environ)
    if environment:
        env.update(environment)
    if isolate_cmake_environment:
        env = _without_cmake_discovery_environment(env)
        # CMake's Ninja/MSVC dependency scanner persists the compiler's
        # localized `/showIncludes` prefix in ``rules.ninja``.  A locale
        # dependent prefix can be decoded differently by CMake (for example
        # after a UTF-8 code-page change), leaving Ninja with zero recorded
        # header dependencies and making component-boundary evidence
        # incomplete.  Component builds are hermetic, so force the stable
        # English MSVC diagnostic prefix for both configure and build.
        env["VSLANG"] = "1033"
    env["MSBUILDDISABLENODEREUSE"] = "1"
    for command in commands:
        rendered = render_command(command)
        print(rendered)
        events.emit("command_started", argv=list(command), cwd=str(repo_root), dry_run=dry_run)
        if dry_run:
            events.emit("command_finished", argv=list(command), exit_code=0, dry_run=True)
            continue
        try:
            completed = subprocess.run(list(command), cwd=repo_root, env=env, check=False)
        except KeyboardInterrupt:
            events.emit("command_finished", argv=list(command), exit_code=130, interrupted=True)
            return 8
        events.emit("command_finished", argv=list(command), exit_code=completed.returncode)
        if completed.returncode:
            return failure_exit_code
    return 0


def product_listing_command(repo_root: Path, platform: str, configuration: str, jobs: int) -> list[str]:
    """Keep the distribution and isolated CI product phases on the same MSBuild contract."""
    return msbuild_command(
        repo_root,
        repo_root / "sakura_core" / "sakura.vcxproj",
        platform,
        configuration,
        jobs,
        assembly_listings=True,
        project_parallelism=1,
    )


def solution_commands(
    repo_root: Path,
    platform: str,
    configuration: str,
    jobs: int,
    *,
    log_file: Path | None = None,
    assembly_listings: bool = False,
) -> list[list[str]]:
    """Build a solution, isolating product listings from the tests1 relink.

    The tests1 link consumes a static archive of Sakura's ``/GL`` objects.  A
    ``/Fa`` destination recorded in a listing-enabled product object is replayed
    by that independent LTCG link, which makes it contend for the product ASM
    path even when solution-level parallelism is disabled.  Finish the full
    solution with listings explicitly off, then rebuild only the shipped product
    with listings on.  Normal solution builds retain their single MSBuild pass.

    The listing phase keeps ``/m:1`` because separating it from the tests1
    relink is the whole point, but it compiles at the full budget.  The
    listings that ship come from the LTCG code-generation pass, which the
    project serializes with ``/CGTHREADS:1``; cl.exe's per-object listings are
    provisional and deleted before Link.  Serializing the compile as well cost
    103.75 s of a 332.78 s pass and changed no output byte -- all 539 .asm
    files matched by SHA-256.  See issue #203.
    """
    solution = repo_root / "sakura.sln"
    if not assembly_listings:
        return [
            msbuild_command(
                repo_root,
                solution,
                platform,
                configuration,
                jobs,
                log_file=log_file,
            )
        ]
    return [
        msbuild_command(
            repo_root,
            solution,
            platform,
            configuration,
            jobs,
            assembly_listings=False,
            log_file=log_file,
        ),
        product_listing_command(repo_root, platform, configuration, jobs),
    ]


def distribution_commands(repo_root: Path, platform: str, configuration: str, jobs: int) -> list[list[str]]:
    commands = solution_commands(
        repo_root,
        platform,
        configuration,
        jobs,
        log_file=msbuild_log_path(repo_root, platform, configuration),
        assembly_listings=True,
    )
    for script, arguments in (
        ("build-chm.bat", []),
        ("build-installer.bat", [platform, configuration]),
        ("zipArtifacts.bat", [platform, configuration]),
    ):
        commands.append(["cmd.exe", "/d", "/c", str(repo_root / script), *arguments])
    return commands
