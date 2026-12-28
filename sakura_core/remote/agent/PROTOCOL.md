# Linux workspace agent protocol v1 (#318)

The packaged `sakura_remote.py` runs on the selected Linux system. It owns
one connection, one workspace and the handles created through that connection.
The Windows remote session owns the authenticated transport, request deadlines,
generations, cancellation and UI state. This is a protocol and filesystem
fixture for G0/G1. A passing fixture alone does not establish WSL or SSH
product support.

## Bootstrap and handshake

The Windows adapter starts `/usr/bin/python3 -I -u -c` with a fixed loader
and no protocol PTY. It sends the ASCII decimal byte length and LF, followed
by exactly that many bytes of the trusted embedded agent (at most 1 MiB).
The loader executes that package as `__main__`. It and the agent must share
`sys.stdin.buffer` to preserve any prefetched bytes. No agent installation,
network listener, package manager, shell interpolation of paths, or automatic
privilege change is required. A workspace cannot supply bootstrap code.

The intended initial target is Linux x86-64 with UTF-8 filesystem encoding,
CPython 3.8+ including `ctypes`, `/proc/self/fd`, glibc with `renameat2`
and a case-sensitive local Linux filesystem with stable inode numbers,
nanosecond stat data, extended-attribute queries, directory fsync and
`RENAME_NOREPLACE`. This is a candidate matrix. WSL1, DrvFS, network
filesystems, musl, other architectures and mount-specific guarantees require
their own evidence. Protocol v1 requires neither systemd nor a daemon.

Each UTF-8 JSON object occupies one line of at most 1,048,576 bytes including
the LF. Send a positive integer ID (1 through 2^63−1), a method name and an
object of parameters. Avoid reused IDs. Requests execute serially with
one response per request and no unsolicited output. Protocol bytes are
separate from stderr. Duplicate JSON fields and floating point numbers are
invalid. An undecodable envelope uses response ID 0. An oversized or unterminated
frame ends the connection after the error if the pipe is still writable.

```json
{"v":1,"id":1,"method":"hello","params":{}}
{"v":1,"id":2,"method":"openFolder","params":{"path":"/home/dev/project"}}
{"v":1,"id":3,"method":"list","params":{"path":"","limit":128}}
{"v":1,"id":3,"ok":true,"result":{"entries":[],"nextCursor":null,"unsupportedNames":0}}
{"v":1,"id":4,"ok":false,"error":{"code":"conflict","message":"File version changed"}}
```

1. `hello {}` returns `agentVersion` (1), `protocolMinor` (0), `os`, `arch`,
   `kernel`, `libc`, `python`, `distribution`, `hostname`, `user`, `uid`, `home`,
   `machineId`, `sessionId`, `capabilities` (method names), `maxChunkBytes`
   (393216), `maxFileBytes` (268435456) and `conditionalAtomicReplace` (false).
   The session ID is random per process. The machine ID is an application-scoped
   digest of a valid Linux machine ID, or the empty string when unavailable.
   Missing identity prevents automatic reuse of a saved binding. A machine ID
   alone cannot authenticate a host, distinguish cloned systems, or authorize
   workspace code. Host-key policy and actual user and folder identity also
   matter. Validate capabilities and versions before use.
2. The explicit folder chooser can issue `browse {}` to enable only `list`,
   relative to `/`, before selection. The reply describes `/` using the
   `openFolder` schema. Ordinary connections skip this step. A failed path
   selection may be corrected without rebinding a ready workspace.
3. `openFolder {path}` selects a single absolute Linux directory. The result
   has `path`, `version`, `device` and `inode`. Device and inode use integers
   except for values above 2^63−1, represented by decimal strings. Selection
   closes browse cursors and activates the workspace services. Changing to
   another workspace needs a separate connection. The transport assigns a
   new epoch and discards callbacks from obsolete connections.

## Paths, listing and bytes

Paths after selection are relative to the workspace. The empty string denotes
the root for `list` and `stat` only. A path has at most 4095 UTF-8 bytes
(excluding the opening slash of an absolute selection) and at most 255 bytes
per component. Preserve case, spaces, backslashes and Unicode without
normalization. Slash is the sole separator. NUL, empty components, trailing
slashes except for `/`, dot, dot-dot, and the internal
`.sakura-write-<32 lowercase hex digits>.tmp` namespace are rejected.
The Windows URI consumer can have additional representability constraints.

Directory traversal uses directory descriptors and `O_NOFOLLOW` at every
step. Directory paths are checked against `/proc/self/fd` when used. Only
metadata is available for symlinks, multiply linked files, devices, sockets
and FIFOs. There is no symlink traversal, including internal links. These
checks are guardrails for an authorized user. They cannot sandbox a hostile
same-user process, concurrent directory moves, bind mounts or privileged
filesystem changes.

| Method | Parameters | Result |
|---|---|---|
| `stat` | `path` | Entry with `name`, `type`, `size` in bytes, `mtimeNs`, `mode` permission bits, `links` and `version`. Types are `file`, `directory`, `symlink` and `other`. |
| `list` | `path`, optional `limit` (1–512, default 128), optional `cursor` | `entries`, `nextCursor` or null, `unsupportedNames` count for this page. |
| `read` | `path`, `offset` in bytes, `length` (1–393216), `version` required after offset zero | `data` in standard base64, requested `offset`, `size`, `version` and `eof`. |
| `writeBegin` | `path`, explicit `version` or null, total `size` | `writeId`. Null means create exclusively. |
| `writeChunk` | `writeId`, exact next `offset`, `data` in canonical base64 | `offset` of the next byte. Empty chunks are invalid. |
| `writeCommit` | `writeId` | Published entry. |
| `writeAbort` | `writeId` | Empty object after disposal. |
| `mkdir` | `path` | Created directory entry. Missing parents are not created. |
| `rename` | `path`, `newPath`, `version` | Moved entry, without overwriting an existing target. |
| `delete` | `path`, `version` | Empty object. Explicit permanent removal of a file or empty directory only. Never use as a trash fallback. |

Enumeration is one unsorted pass. It examines at most the page limit of
entries plus one lookahead. Non-UTF-8 names and names exceeding the relative
path limit are counted and skipped without creating lossy aliases. Show the
count to the user. Reserved staging names
are omitted. Even an empty page can have a continuation. Cursors are opaque,
single-use and bound to their directory. At most eight are retained, with the
oldest evicted first. A changed listing may return `conflict`, `not_found`
or `invalid_cursor`. Discard partial pages before restarting a listing.

Read and write bytes are opaque, including encoding markers, NULs and line
endings. The Windows editor owns encoding and newline choices. A file is
limited to 256 MiB, with four active uploads per connection. Send one chunk
at a time and await its reply. A zero-length upload commits directly after
`writeBegin`. Pin the first observed file version on every subsequent read.
A version is a connection-secret HMAC over exact path, device, inode, size,
mode, link count, modification and change times. It expires across sessions
and is a metadata observation, not a content hash.

## Publication and failure

Writes stage an exclusive sibling file initially limited to owner access.
A failed chunk with a valid handle cancels that transfer. Commit and abort
consume their handles on success or failure. An incomplete upload cannot
publish. The agent closes handles and attempts to remove its own pending
files on EOF, broken pipe, SIGHUP or SIGTERM. Hard termination or host loss
can leave staging files. It never sweeps unrelated files or other sessions.
There is no reconnection lease, durable receipt database or mutation replay.

New files respect `0666 & ~umask`. Replacement requires an owner-writable
regular file with matching group and preserves ordinary permission and
executable bits. Hard links, special permission bits and visible extended
attributes including ACLs are rejected for replacement. Unobservable
privileged metadata cannot be guaranteed. Exclusive creation and rename
use Linux `renameat2(RENAME_NOREPLACE)`. Cross-device moves fail. No
copy-and-delete fallback occurs.

**Existing-file replacement has an optimistic check only.** The agent
rechecks the captured version immediately before a same-directory replace.
Another writer can still change the path between the check and the syscall.
Rename and deletion have the same version-check limitation. Do not advertise
the existing `ConditionalAtomicReplace` capability on this backend. A UI
requiring that guarantee must return unsupported. Staged file fsync precedes
publication and directory fsync follows each mutation. This sequence alone
does not prove power-loss durability on every filesystem.

Error codes include `invalid_frame`, `invalid_request`, `unsupported_version`,
`invalid_params`, `not_ready`, `already_open`, `unsupported`, `outside_root`,
`not_directory`, `not_file`, `not_found`, `exists`, `not_empty`, `conflict`,
`invalid_cursor`, `unknown_write`, `busy`, `too_large`, `permission_denied`,
`read_only`, `no_space`, `cross_device`, `io_error`, `internal`, `cleanup_failed`
and `outcome_unknown`. Error messages are diagnostic text. Branch on the code.

A post-publication failure or loss of the mutation reply can mean the
operation already took effect. Retain the pending document bytes, captured
edit generation, binding, connection epoch, request ID, path and intended
change on Windows. Report an unconfirmed outcome. Reconnect only to the same
binding, then inspect fresh metadata and bytes before any new user decision.
Never automatically repeat an unacknowledged mutation, infer failure from
transport loss, or mark newer edits clean. Cancellation before commit should
abort the handle and wait for confirmation. Connection teardown is the
fallback when no reply is attainable. Physical cleanup may remain unconfirmed.

## Explorer directory hints (#463)

The default workspace service offers `watchDirectories` and `pollChanges`.
Both require a selected folder. Browsing, opening the workspace and calling
`list` alone do not create a watcher. Each connection owns its own set.
A watch is a hint to refresh an existing Explorer listing. It does not serve
as a file version, a reliable edit log or automatic save authorization.

1. List the visible directories. `watchDirectories {paths}` replaces the
   intended set with up to 128 distinct workspace-relative directory paths.
   Use `""` for the root and `[]` to release the queue. The reply is
   `{count}`. Only directories listed by this workspace session are eligible.
   The agent remembers identities for the last 256 listed directories and
   the active watches. It rejects an unlisted path with `not_listed`,
   a changed identity with `conflict` and kernel resource exhaustion with
   `watch_limit`. No parent discovery, symlink following or recursive walk
   occurs. The old registration remains active if a replacement cannot be
   installed. Repeating the same registration preserves its queue.
2. Verify newly watched directories with one more bounded listing to cover
   changes between listing and subscription. Updating an existing child's
   contents need not change its directory's version. Adding or removing
   watches preserves queued hints for retained directories. If an old queue
   overflows during this transition all retained listings are marked dirty.
3. `pollChanges {}` is nonblocking and returns `{paths,overflow}`. Paths are
   unique watched **directory** names whose immediate entries may have
   changed. Relist those directories, retaining the connection generation
   and discarding obsolete callbacks. Coalesce refreshes and allow only one
   outstanding poll. Stop polling when the set is empty or disconnected.
   The agent owns no polling thread or retry loop.
4. On `overflow=true`, `paths` is empty and the agent has dropped all
   registrations. A further poll returns empty with `overflow=false`.
   Take one bounded resnapshot of the affected visible directories and
   register those that still exist. Bound retries and surface persistent
   failure. A reconnect also needs fresh listings and registration.

The Linux implementation opens a nonblocking close-on-exec inotify instance
on demand. Replacement temporarily uses a second queue while installing the
new set. It observes create, remove, rename, modify, close-after-write and attribute
events. Reading directory contents does not trigger refreshes. Internal
staging filenames are omitted. Each poll reads at most 64 KiB of events.
Unconsumed backlog, kernel overflow, invalidation, watched-directory moves,
unmounts and unexpected event framing cause coarse invalidation. Network
mount notifications, mmap writes and changes through other mounts can be
missed. Explicit refresh remains necessary on such filesystems. No fallback
to Windows filesystem watchers or periodic tree scans is performed.

## Search and Git (G2)

The default `DevelopmentService` adds three negotiated methods after
`openFolder`. None are available while browsing. Only an explicit request
starts a scan. There is no background status polling. Each request has an
agent-side 10-second budget, checked between operations, and caps of 16,384
visited entries, 64 nested levels and 64 MiB of input bytes. Blocking kernel
I/O still needs the transport deadline. Each file is checked before and after
reading. Changes across files are not an atomic repository snapshot.

### Literal search and whole-word candidates

`search {query,caseSensitive,limit?,words?,foldPairs?}` reads strict UTF-8
with an optional BOM or UTF-16 LE/BE with a required BOM. Supply one
nonempty line of up to 128 UTF-16 code units and a boolean case flag. The
candidate limit is 1–256, default 128. Without `words`, matches are literal
and nonoverlapping. Case-insensitive literals use Python Unicode simple matching.

For whole words the host splits the query with `CSearchAgent`. `words`
contains 1–128 nonempty, nonoverlapping substrings in query order. In
case-insensitive mode `foldPairs` can supply up to 1024 BMP source/target
pairs from the host's UTF-16 case mapping. Only literal data is accepted.
The scanner checks candidate starts including overlaps and omits obvious
identifier continuations. The host applies its native word rules to the
preview and rechecks each selected line against the original bytes before
replacement. Ambiguous candidates consume the limit even if discarded.
Any truncation blocks replacement. The RPC excludes regular expressions,
writes, unsaved changes and ignore-file semantics.

The reply is `{matches,skipped,truncated}`. Each match carries `path`,
`version`, 1-based `line` and `column`, `length`, `preview` and `previewOffset`.
Columns and lengths count UTF-16 units. The offset is the 0-based match
start **inside** the preview, which has at most 250 UTF-16 units. CR, LF
and CRLF are line boundaries. Treat a changed version as stale.

Traversal omits `.git` and staging entries. `skipped` counts unsupported or
unreadable inputs, including symlinks, multiply linked and special files,
files over 2 MiB, decoding errors and NUL-containing data. Hitting a scan,
result or frame size cap returns partial results with `truncated=true`.
A timeout or unresolved version conflict is an error.

### Version-pinned candidates for Windows search

The alternative `search` request has exactly these flat fields.

| Field | Value |
| --- | --- |
| `mode` | `nativeCandidates` |
| `folder` | A root-relative Linux directory, empty for the root. No `.git` component. |
| `recursive` | Whether to descend below that directory. |
| `include`, `exclude`, `excludeFolders` | Empty string or up to 32 LF-separated basename masks per field. Each mask has 1–255 UTF-16 units. No slash, backslash, NUL or line break. Case-sensitive `*` and `?` are the only wildcards. |
| `encoding` | `auto`, `utf8`, `utf16le`, `utf16be` or explicit `cp932`. |

The reply is `{files,skipped,truncated}`. Each entry contains only `path`,
`size` and `version`. The same safe walk, 10-second scan deadline, 16,384
entry limit, 64 MiB cumulative scan budget, 2 MiB per file and frame cap
apply. UTF-16 requires a BOM. Auto never guesses a legacy code page. The
CP932 mode excludes BOM-marked Unicode and NUL-containing files. Windows
checks lossless round trips before accepting any decoded text.

The client validates the scope, versions, sizes and uniqueness. It then
reads one candidate at a time using the pinned read API. Windows runs the
native expression and replacement engine on the decoded input. Neither
the expression nor replacement text travels in this request. No result
from a partial scan or a search over 256 hits can authorize publication.
The write path independently reads the same version and replays the exact
ordered selection before staging. Cancellation never retries a submitted save.

### Isolated Git operations

| Method | Parameters | Result |
|---|---|---|
| `gitStatus` | Empty object | `porcelain` as UTF-8 porcelain v2 with NUL delimiters, `truncated=false`. Branch headers, all untracked files, no rename detection, ignored submodules. |
| `gitDiff` | `path`, `staged` boolean | `patch` as a UTF-8 unified diff of the selected literal path. False compares index to worktree, true compares HEAD to index. |

Open the repository root explicitly. A parent repository is never discovered.
The service invokes only `/usr/bin/git` using fixed arguments, no shell, a
minimal environment, closed stdin, disabled network protocols, optional
locks, hooks, lazy fetch, external diff, text conversion and user/system
configuration. It does not execute Git on the original repository. A fresh
private snapshot is constructed on Linux under `~/tmp` using no-follow
descriptors. The temporary parent must be owned by the current user with
no group or world write access and must not be inside the workspace.
The agent can create the parent with mode 0700 if absent.

The snapshot includes regular working files, HEAD and the selected branch
tip, a validated SHA-1 index v2/v3 without optional caches, loose and packed
objects, and `.git/info/exclude` when present. Repository configuration,
tracking/upstream configuration, hooks, credential helpers and user filters
are deliberately absent. Git uses neutral defaults. This can differ from
a trusted local status or diff, including file-mode, line-ending, filter,
ignore and branch-tracking behavior. Linked worktrees, submodules, partial
or shared object stores, special files, symlinks, hard links, nested
repositories and unsupported indexes fail closed. No checkout, stage,
commit, remote action or user-defined command is permitted.

Individual Git inputs have a 32 MiB maximum, the index 8 MiB. Git receives
at most five CPU seconds, 512 MiB of address space and 128 KiB of output.
Oversized output fails in full. A missing executable returns `git_unavailable`,
a missing root repository `not_repository`, an unsuccessful Git command
`git_failed`. Limits can produce `too_large` or `timeout`. The snapshot is
removed when the operation exits, including on exceptions. Forced termination
or host loss can strand private scratch files. The service neither persists
a cache nor transfers repository contents to Windows for scanning.

### Explicit native Git authorization (#318 F06, #464)

Connecting, browsing, opening a folder, trusting an extension and authenticating
to SSH do not authorize Linux Git to load code from the workspace. The passive
methods above remain isolated even after authorization. The client must obtain
explicit user consent for **this session and this repository** before requesting
`gitAuthorize`. It must wait for a successful acknowledgement before sending any
native command. Never persist or forward this grant to another connection.

| Method | Exact parameters | Result |
|---|---|---|
| `gitAuthorize` | `sessionId` from hello, `path`, `device`, `inode` from openFolder with their original JSON types | `{"authorized":true}` after checking the selected root and its local `.git` directory. No Git child starts. |
| `gitStatus` | `native:true` | Same porcelain v2 shape as the passive method, using actual Linux Git configuration. |
| `gitDiff` | `native:true`, `path`, `staged` | Same UTF-8 patch shape. External diff and text conversion remain disabled. |
| `gitStage`, `gitUnstage` | One literal workspace-relative file `path` | Stage the file or reset that index path. A tracked deletion is allowed. No recursive stage or discard. |
| `gitApplyPatch` | `path`, `patch`, `reverse` boolean | Stage or unstage complete text hunks in the index only. |
| `gitCommit` | Nonblank `message` up to 8192 UTF-8 bytes | Commit the current index. Message input uses stdin. No amend or automatic stage. |
| `gitHistory` | Optional `limit`, 1–100, default 50 | `text` with commit abbreviation, date and subject. |
| `gitRevision` | Literal relative `path` and string `ref` | UTF-8 `text` and resolved `ref` of one regular Git blob. Empty text is valid. |
| `gitCompare` | Two literal relative paths `originalPath` and `modifiedPath`. Include at least one of `originalRef` and `modifiedRef` | Both UTF-8 strings `original` and `modified` and exactly the requested ref keys, containing resolved refs. |
| `gitBranches` | Empty object | `text` listing local branches and the current branch indicator. |
| `gitBranch` | `name` up to 255 UTF-8 bytes, `create` boolean | Switch to a local branch or create and switch. No forced switch, deletion or remote guessing. |
| `gitStashList` | Empty object | `text` listing stash entries. |
| `gitStash` | `action:"push"` with optional `message` up to 8192 UTF-8 bytes, or `action:"apply"` / `action:"pop"` with `index` 0–9999 | Tracked files only for push. Apply or pop the selected entry. No implicit drop, clear or retry. |
| `gitFetch`, `gitPull`, `gitPush` | Empty object | Fetch without pruning, fast-forward-only pull without rebase or autostash, or a non-forced push of HEAD to the configured upstream branch. |
| `gitPull`, `gitSync` | `branch` (local short name), `upstream` (tracking short name), `rebase` and `autoStash` (booleans). All four required for sync and any nonempty pull. | Fast-forward only unless rebase was explicitly selected. Sync can also push the resulting commit. |
| `gitSubmodules`, `gitWorktrees` | Empty object | `text` from cached submodule status or porcelain worktree listing. No initialization, move, update or removal. |

`gitRevision` is a privileged read. Its ref is at most 128 characters.
Use `HEAD` or a 4–64 digit hexadecimal object name, optionally followed by
parent or ancestor suffixes (`^` or `~` and optional digits). The empty ref
selects the index. `~0` through `~3` and `:0` through `:3` select index stages.
For `~`, return the empty ref when the path has a staged change, otherwise
`HEAD`. No other returned ref may differ from the request. Resolve the
commit and check an exact, regular-file entry with `ls-tree` or `ls-files`
before `cat-file blob`. Never consult the working file for missing content.
The 128 KiB output cap, UTF-8 requirement and rejection of NUL apply even to
previously deleted paths. No textconv, diff patch or checkout is involved.

`gitCompare` shares the same authorization, deadline and ref rules for both
sides. An omitted ref selects a workspace file. An empty ref selects the
index. Read the working side through the version-checked workspace reader.
Reject symlinks, NUL, invalid UTF-8 and more than 128 KiB on either side.
A failure returns no comparison. This is a bounded pair of reads, without
a repository lock across external writers. When the editor has the working
side open, the client supplies that text locally and requests only the
opposite blob via `gitRevision`. No unsaved text goes on the wire.

The interactive client confirms the folder, branch, upstream and effective
`git.autoStash` value. Sync requires consent to transmit commits. The agent
matches both names against the active Linux branch and its configured
upstream. Git 2.27+ owns `--autostash` for tracked edits. No editor-managed
stash pop or drop is involved. A rebase interruption (`git_rebase_conflict`)
needs manual resolution or abort. A conflicting restore
(`git_autostash_conflict`) can accompany a successful Git exit. Inspect
`git status` and `git stash list` before applying anything. Neither conflict
proceeds to push.

Sync requires a single push URL and rechecks that destination and the
tracking tuple after pull. Only an ahead, non-diverged result may push,
with an explicit commit and upstream ref, without force, mirrors or extra
tags. URLs stay on Linux. Pull and push share one deadline. They are separate
Git operations and changes can survive failure. `git_sync_push_failed` means
the pull succeeded and the push failed. More specific authentication, hook,
signing and unknown-outcome errors retain their original codes. Never replay
an uncertain operation automatically.

Successful mutations return an empty object. The agent rechecks the open Linux
root path and the device/inode pairs of both root and `.git` before and after
each child. Parent repository discovery and starting from a `.git` pointer
file or redirected common directory are unsupported. Path operations validate
relative components without following symlinks, reject reserved metadata and
non-regular files, and pass one literal path after `--`. A hunk request is
bounded to 128 KiB. The file header must match the current native diff exactly,
and the hunks must be a nonempty ordered subset of its unmodified text hunks.
New-file, deletion, mode, rename and binary patches are unsupported. This check
rejects stale selections. It cannot provide compare-and-swap against external
writers racing Git between the check and index publication.

The fixed executable is `/usr/bin/git`. RPCs do not accept command strings,
custom Git arguments, remote URLs or executable paths. **This authorization
permits execution of trusted Linux Git configuration, hooks, filters, signing
programs and credential helpers as the Linux user.** Such programs have the
user's permissions, including access outside the selected folder. This mode
is not a sandbox. Git receives a minimal Linux environment, no terminal or
interactive editor, disabled terminal prompts and askpass, and batch SSH with
strict host keys. A configured helper or hook can still perform its own I/O.
The agent never copies Windows credentials or falls back to Windows Git.

One operation has a 20 second budget covering all its children. Each child has
15 CPU seconds, 1 GiB address space, 1 GiB maximum file size, no core dumps and
128 KiB per output stream. Diagnostics classify failures without returning raw
stderr. Possible outcomes include `authorization_required`, `stale_session`,
`not_repository`, `git_unavailable`, `git_authentication`, `git_signing`,
`git_hook`, `git_failed`, `no_upstream`, `conflict`, `too_large` and `timeout`.
Silent hook failures can be indistinguishable from other Git failures.
Interrupted publications, changed scope after mutation, duplicate mutation
request IDs and missing acknowledgements require `outcome_unknown` handling.
Do not replay. Reconcile index, refs, stash and remote state before another
user decision. A nonzero Git exit does not guarantee a rollback of hooks,
fetched refs, conflicts or external effects. Cleanup targets the child process
group. It cannot prove exit of a daemon that left that group.

## Extension and verification

Trusted service classes may be supplied as the third argument to `serve`.
Each exposes a class-level `METHODS` map from capability name to unbound
`method(self, params)`, a constructor accepting the selected `Workspace`,
and `close()`. Methods return an object or raise `Failure(code, message)`.
Reject duplicate names. Services are created only after selection and
closed in reverse order before the workspace. They must bound work, own
their resource lifetimes and use validated workspace operations. Never load
code selected by a request. The default workspace channel has no PTY,
arbitrary execution, persistent attach or upload-to-Windows service.
Future services need explicit capabilities, policy and bounded polling or a
separately negotiated channel for asynchronous data.

Run in a disposable Linux checkout or a trusted Linux test environment.
The tests use isolated directories under `~/tmp` and no network target.

```sh
python3 -I -B -m unittest discover -s src/test/python/remote -p 'test*.py' -v
```

| Verify | Expect |
|---|---|
| Bootstrap, invalid frame, scope and service tests | In-memory source starts in isolation, no extra stdout, limits and session state enforced, EOF cleans up. |
| Pagination, link, special-file and rename tests | Native names preserved, invalid names reported, no traversal or accidental overwrite, nonempty deletion fails. |
| Transfer, version and fault tests | Raw bytes round-trip, stale tokens and incomplete writes cannot publish, failure before publication preserves the target, failure afterwards reports an unconfirmed outcome. |
| Directory watch tests | Only listed, subscribed directories yield hints. Set changes retain hints, overflow drops the queue once, and closing reclaims its descriptor. |
| Search and Git tests | UTF-16 highlights stay inside clipped previews. Git uses the selected root and literal path, preserves the index and ignores hostile config. Git fixtures require `/usr/bin/git`. |
| Git revision tests (`test_git_revision_*`) | Compare distinct committed, indexed and working bytes, a deleted path, case, literal metacharacters and empty text. Reject missing versions, directories, links, binary and oversized data. |
| Native Git tests (`test_git_live_*`) | Explicit authorization and matching root/session required. Real hooks, stage, reset, hunk selection, commit, branch, stash, history and synchronization use isolated local fixtures. No network remote is contacted. Duplicate mutation IDs never launch Git twice. |

These fixtures exercise the Linux process and protocol only. The Windows
transport, native UI, real WSL and SSH sessions, lost ACK reconciliation,
large-tree performance and power-loss behavior require separate acceptance
evidence under #318.
