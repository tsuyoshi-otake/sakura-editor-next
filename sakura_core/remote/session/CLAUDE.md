# Linux remote session (#318)

`RemoteSession` is the window's UI-thread connection owner. Creating one does
no discovery or host I/O. Only explicit `Connect` or `BeginBrowse` creates a
worker and an independent Windows job. Each attempt receives a new process-wide
epoch, including a picker candidate created while another workspace is open.
Never infer identity from an alias, path, epoch or connection alone. Durable
project binding and explicit reconnect checks belong to `remote/identity`.

## Lifetime

- Poll on the owning thread through Connecting and Bootstrapping. The worker
  reads the versioned hello first. A direct connection becomes Ready only when
  openFolder confirms the exact selected absolute Linux path. A Ready browser
  has `browsing == true` and `IsConnected() == false`. It allows only list,
  then one explicit `OpenBrowsedFolder` with no outstanding list request.
- `CanSend` checks scope and capabilities. `Send` also enforces queue bounds.
  False retains no callback. A successful enqueue owns one callback, delivered
  by Poll or explicit Disconnect on the caller thread. Stop consumers before
  destroying callback targets. Disconnect before destroying a session if
  outstanding outcomes matter.
- Closing immediately prevents requests. Continue polling through Disconnected
  or Failed. The kill-on-close job owns the Windows client tree only.
  `localCleanupConfirmed` reports the job accounting result. Neither EOF nor
  job exit proves Linux process exit. A lost acknowledgement of an in-flight
  filesystem publication yields `outcome_unknown`. Reconcile before another
  user decision. There is no automatic reconnect, reattachment or replay.

## Transport and bounds

The [wire contract](../agent/PROTOCOL.md) uses strict UTF-8 JSON lines with a
1 MiB bound including LF. One worker serializes requests, with up to 16
outstanding and 4 MiB of request frames, plus one reply awaiting dispatch.
Startup including negotiation has a 30 second deadline. A request has 30
seconds from admission including queue time. A timeout after transmission,
malformed frame, unexpected id, or unsolicited stdout ends the connection.
Stderr stays separate and only a bounded prefix is classified. Never echo raw
SSH diagnostics, agent bodies or request payloads.

`RemoteProcess` starts the system-directory WSL client or Windows OpenSSH
client directly with explicit stdio handles and job assignment at creation.
No local shell, PATH search, workspace environment or workspace option is
involved. WSL uses an explicit distribution. SSH uses a validated alias,
strict host keys, batch authentication and no agent, X11 or port forwarding.
The user's own OpenSSH configuration remains trusted local code, including
ProxyCommand and Match exec. Key enrollment and interactive authentication
must happen outside this channel. An alias is never parsed as an SSH command.

The executable embeds the agent as RCDATA. The fixed bootstrap on Linux
uses `/usr/bin/python3 -I -u`, reads an ASCII length and exactly that many
script bytes from stdin, then runs the module in memory. No remote package
is installed. The dedicated PTY transport adds a second embedded service
entry point on its own process and protocol stream. It reuses RemoteHandshake
and RemoteExchange, and must check binding and capabilities before terminalOpen.

## Linux Git and Search (#464)

[`RemoteDevelopment`](../development/RemoteDevelopment.h) projects negotiated
Linux responses into existing workbench models. Git status uses the counted
porcelain v2 NUL stream and `ParsePorcelainV2`. A malformed or failed result
cannot publish a clean repository. A row can request a unified staged or
unstaged patch. The default isolated Git snapshot excludes user configuration,
filters and hooks, so it can differ from interactive Git. Never invoke Windows
Git for remote paths.

### Explicit native Git authorization

1. Capture `RemoteSessionSnapshot` by value before prompting for permission
   to run Linux Git with the target user's settings, filters and repository
   hooks. Authentication, opening a folder and restoring a project do not
   confer this permission.
2. Pass that capture and the explicit decision to `GitAuthorize`. It verifies
   the current epoch, session ID and full project binding including machine,
   user, device and inode. The agent receives the exact session ID, selected
   path and root identity. Only a positive, well-formed acknowledgement for
   this generation enables native access. The grant belongs to the live
   `RemoteDevelopment` instance. Never serialize or reuse it on reconnect.
3. `GitStatus` and `GitDiff` use `native=true` only while authorized. A lost
   or cancelled authorization reply cannot silently switch subsequent reads.
   Other Git actions require a fresh explicit `GitCommand` with the epoch
   captured when the user chose it. `CanSend` checks negotiation. Generic
   `RemoteSession::Send` cannot send privileged Git methods or enable native
   access. Only the typed service can use the private transport entry point.

`RemoteGitRequest` has a closed set of actions. Stage and unstage accept a
single relative path. ApplyPatch uses an exact subset of hunks from a fresh
native diff, retaining its headers and line endings, up to 128 KiB. Set
`reverse` only for the staged side. Commit and stash messages have an 8192
UTF-8 byte limit. The Linux agent validates branch names and stash indexes.
`gitSync` is one authorized mutation, even if the agent only pulls. Both sync
modes and the explicit rebase pull require a captured branch, upstream and
auto-stash setting. A missing tuple is valid only for the original
fast-forward `gitPull` shape among these commands. The generic session sender
rejects all of them. See [the protocol](../agent/PROTOCOL.md) for partial
outcomes after pull and the non-replay rule.
History, branches, stashes, submodules and worktrees return display text only.
No method accepts shell commands, executable paths or arbitrary Git options.

Only one authorization or explicit command can be pending. `GitBusy` excludes
status/diff reads. Cancellation withdraws read delivery, including pending
authorization. It cannot recall an accepted mutation. Session disconnect
distinguishes requests never sent, a completed acknowledgement and an
in-flight change whose result is unknown. Transport loss, an invalid mutation
acknowledgement or service teardown before confirmation must surface
`outcome_unknown` with the original epoch and connection options. A live
service then returns to passive snapshots. Check actual repository state and
obtain a new decision. Never replay a Git mutation automatically.

Search accepts one line up to 128 UTF-16 units and at most 256 candidates.
Only `search.words` and `watchDirectories.paths` admit arrays of strings.
Word terms share the query's length budget. The [agent contract](../agent/PROTOCOL.md#literal-search-and-whole-word-candidates)
defines the optional native case map. Regex and replacement text are rejected
by the search RPC. Each result uses a remote URI and parallel path/version vectors for
an exact, pinned RemoteFiles read. Do not hand a result to a Win32 search,
replace or file-open path. `RemoteReplace` validates a complete original
snapshot and rechecks the exact UTF-16 ranges and preview text against
strict UTF-8 or BOM-marked UTF-16 bytes before a confirmed optimistic upload.
Cancellation of a search revokes the callback once. The bounded
read-only operation can still finish on the wire, where its reply is discarded.

## Tests

Use `RemoteSessionTest.*`, `RemoteDevelopmentTest.*`, `RemoteGitTest.*` and
`RemoteReplaceTest.*` for scripted transports.
Live tests skip without an explicit disposable Linux fixture. Set
`SAKURA_REMOTE_TEST_FOLDER` and either `SAKURA_REMOTE_TEST_WSL_DISTRO` or both
`SAKURA_REMOTE_TEST_SSH_HOST` and `SAKURA_REMOTE_TEST_SSH_CONFIG`. Only the
test factory uses a caller-supplied, trusted local OpenSSH configuration
file. `RemoteSessionLiveTest.*` connects, lists and disconnects.
`RemoteDevelopmentLiveTest.*` additionally requires
`SAKURA_REMOTE_TEST_GIT_FILE` and `SAKURA_REMOTE_TEST_QUERY`. The named tracked
file must have an unstaged modification containing the literal. Both suites
leave fixture creation and removal to the test owner.
