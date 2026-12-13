# Remote Development decisions and acceptance evidence (#318)

This is a partial implementation. The release gates in #318 remain open.
The [user guide](../../docs/remote-development.md) describes how to exercise it.

## Window and transport (#461)

The existing editor process owns the remote window. The sole entry points are
`status.host` and `workbench.action.remote.showMenu` through the command
registry. `window/CEditWnd_Remote.cpp` binds the window to the session.
The picker owns a disposable candidate. A browse scope permits read-only
directory selection and a single transition into a rooted workspace.
Do not replace a dirty editor, an existing local folder or a different live
binding with an asynchronous candidate. The current window implementation
requires an empty starting window. The UI does not yet support arbitrary
in-place authority replacement, multi-root remote configuration or simultaneous
local and Linux native files.

The [session](session/CLAUDE.md) owns epochs, transport lifetime, bounded
requests and terminal callbacks. WSL uses an explicit distribution. OpenSSH
uses a local trusted alias, batch authentication, strict host keys and a
non-PTY connection. No discovery runs at local startup. The app embeds
versioned Python source as RCDATA and sends it to isolated Python via stdin.
The installed Windows binary is therefore the distribution trust boundary.
No separate downloader, Linux installation, update race or remote cache is
needed. Agent execution has the privileges of the connecting Linux user.
Connecting to a server does not authorize tasks, hooks, extension code or
Github credentials. Do not install dependencies, open a remote listener or
trust a new host key as part of error handling.

Use [protocol v1](agent/PROTOCOL.md) and the opt-in fixtures in
`src/test/cpp/tests1/remote`. Never derive a local path from a Linux URI.
The canonical URI is case-sensitive. The alias alone does not identify a
user or folder. `identity/RemoteIdentity.cpp` checks an application-specific
machine digest, UID, user, device, inode, transport, target and exact path.
Clones preserving every field are indistinguishable. This evidence does
not transfer trust. Reconnect is an explicit single attempt. Do not replay
mutations or shell input. Session loss releases Windows leases and makes
remote views unavailable. It cannot prove exit of remote descendants.

## Data and UI boundaries (#462, #463)

The [file service](files/CLAUDE.md) owns cursor consumption, bounded reads,
file versions, staging and cancellation. The [native editor](editor/CLAUDE.md)
adopts only complete content and owns the captured revision for each save.
The agent advertises `conditionalAtomicReplace=false`. Checking a version
and then renaming cannot exclude a concurrent external writer. The editor
requires explicit confirmation for each optimistic save. Never route it
through the stronger Windows conditional-replace API or an implicit close
save. Flush/directory sync and conditional replacement are distinct guarantees.
On lost acknowledgement, retain the dirty buffer and reconcile after a
fresh read. A mismatch does not authorize automatic retry.

Projects record only a confirmed remote identity, in stable registration
order. Recently Opened records usage order independently. No passive page
render may connect, run Git or prune offline records. Both stores preserve
their local-only version 1 format. Remote records require version 2 and are
incompatible with a version 1 reader. The native window currently displays
the connected folder through its remote projections. Full integration of
configuration, workspace trust and local-to-remote window transitions into
the shared workspace service remains outstanding.

## Functional matrix and verification (#464, #458)

Evidence as of 2026-12-13 uses x64 Debug and an isolated x86-64 Ubuntu 24.04
WSL 2 instance. The SSH tests reach that same Linux machine with an independent
OpenSSH channel and isolated pinned host key. Tests of remote WAN conditions,
proxy jumps, additional machines, ARM64, WSL 1, network mounts and DrvFS are
outstanding. The test-only SSH configuration path is never read by the app.

| #318 row | Evidence and remaining work |
|---|---|
| F01 | Native document editing and Undo state contract. WSL single-file edit exercised. IME, multi-selection, printing and localization matrix pending. |
| F02 | Native WSL [Open File](editor/CLAUDE.md#open-file-within-the-connected-workspace) via Ctrl+O, menu command and palette, cancellation, dirty buffer protection and refusal after an external edit. WSL and SSH selected case-distinct and Unicode files in the native picker and verified their pinned bytes. Save, [Save As](editor/CLAUDE.md#save-as-within-the-connected-workspace), stale overwrite refusal, exhausted storage, permission denial, read-only mount and explicit retry exercised. WSL and SSH both verified case-sensitive destinations, pinned overwrite and a dropped commit reply without replay. Native WSL [save before close](editor/CLAUDE.md#save-before-close) checked tab and frame disposition, both last-tab settings, cancellation, discard, a competing writer and late input. No automatic save or Windows export. Optimistic writes cannot provide arbitrary external-writer CAS. |
| F03 | DPAPI checkpoints in the Windows profile. Forced exit and explicit restore from Projects, and offline restore after a Recent entry failed with EACCES, were exercised over WSL. Reconnect left the file unchanged until Save and then retired the draft. Scripted restart preserves distinct source and Save As evidence. Full workspace resume pending. See [checkpoint semantics](editor/CLAUDE.md). |
| F04 | Exact-case selection follows a nested Open and Save As on WSL. User navigation, replacement sessions and the automatic page limit stop a pending reveal. Explorer pages, exact spelling, refresh, stale callbacks, inotify on expanded directories and exclusive file and folder creation. WSL directory updates changed the native tree count. Explorer created both a Unicode file and a directory verified on Linux. Native WSL F2 changed Check.txt to check.txt. Plain Delete preserved it and confirmed Shift+Delete removed it. Live WSL and SSH checked case-only rename, collisions, stale versions, cross-session changes and nonrecursive deletion. No trash or recursive removal. |
| F05 | Single-line literal and native whole-word search, result limits and pinned navigation. [Replace and Replace All](../workbench/search/CLAUDE.md#version-pinned-remote-replace-318-f05-464) check UTF-16 positions against pinned UTF-8 or BOM-marked UTF-16 LE/BE bytes. Both transports compare Japanese and English word positions and replaced bytes with local search. WSL and SSH readback covered Preserve Case, BOM, CRLF, LF, a supplementary character, a stale second file and cancellation after the first save. Native WSL consent, success, concurrent edit and dirty-document exclusion exercised. Regex, multiline matches, legacy encodings and legacy Grep remain outside this path. |
| F06 | Passive Git status/diff by default. Per-connection authorization enables [native Linux Git](agent/PROTOCOL.md). Both transports exercised file and hunk staging and reversal, history, branches, stash list, worktrees and submodule status. Agent tests exercise local bare remotes and hook/signing failures. Native WSL approval, staging, unstaging, retained commit draft and a read-only patch exercised. Both transports read standalone HEAD, commit and index content and compared Git blobs, working files and in-memory edits. The WSL menu opened both revisions and separate staged and working comparisons above a dirty document. WSL and SSH exercised fast-forward pull, sync with rebase and auto-stash, and a conflicting restore with no push. No interactive credential UI, arbitrary line staging, topology changes or linked-worktree roots. |
| F07 | T1 uses the verified Linux cwd and Bash. T2 exercises real PTY resize, interrupt and exit over WSL and SSH. T3 has no retention or reconnect. See [terminal ownership](terminal/CLAUDE.md). |
| F08 | Windows capture and panel tests cover PNG/DIB, drops, cancellation and confirmation. Both live PTYs passed Bash-to-Python readback for quoted filenames, PNG SHA-256, dimensions, transparent and translucent pixels, and file modes. See [retention and receiver limits](terminal/CLAUDE.md). Real desktop clipboard through to another interactive CLI and Harness remains unverified. |
| F09 | T5 excludes persistent tmux sessions, Harness and remote CLI requests. No local session may be attached to this root. |
| F10 | [Linux task execution and observation](../workbench/tasks/CLAUDE.md) are scoped to one verified connection. WSL and SSH exercised the default process build, Bash test, typed launch rejection, case-sensitive diagnostics, nonzero exit and interruption. On WSL the native picker, Ctrl+Shift+B, declined prompt, changed file rejection, task tabs and output log were exercised. Sending Ctrl+C to the running fixture ended the task with code 130. Double-clicking the diagnostic opened source/Case.c at line 2, column 3. No automatic execution, custom shell or arbitrary matcher support. |
| F11 | Native WSL Save As from .txt to .cpp and back changed keyword and comment coloring while preserving bytes. An expanded [Outline](editor/CLAUDE.md#built-in-outline-318-f11) followed new inputs, unsaved C++ functions and Markdown edits on WSL. Reopening the hidden view showed only the current document. Both transports verified saved and unsaved Markdown headings with Linux readback. TextMate, external tags and project symbols require separate acceptance. |
| F12 | Read-only unified patches, [side-by-side comparisons and Git revisions](../workbench/scm/CLAUDE.md#explicit-linux-git-authorization-318-f06-464), Markdown and [TeX](../tex/CLAUDE.md) previews. [Markdown](../markdown/CLAUDE.md) resolves relative images and links within the current authority. WSL and SSH verified case-distinct SVGs, linked document bytes, denied symlink traversal, disconnect and cancellation. WSL also exercised opening a Unicode link and unsaved edits in the native preview. The workspace-features runner checks inline and display math from Linux and verifies the two-page TeX PDF by digest and rendered ink on both transports. A separate opt-in test compares one-page samples with Windows. External link launch and a second EditorGroup remain unavailable. |
| F13 | No Linux SENP runtime or implicit publisher trust. Remote decorations, trees, commands and storage require separate verification. |
| F14 | Linux GitHub and gh integration unavailable. Do not repurpose Windows credentials. |
| F15 | Projects and MRU reopen exercised. [Nine display settings and `git.autoStash`](config/CLAUDE.md) are scoped to one verified binding. Live WSL and SSH checks include disconnect, and Explorer refresh updated the WSL minimap. Explicit commands reload folder tasks as described under F10. Other settings, launch configuration and saved workspace loading pending. |
| F16 | No translation of Linux paths into Win32 paths. Legacy macro, shell, plugin and DLL auditing pending. |
| F17 | Live WSL and SSH loopback tests exercise binding, collision, HTTP, disconnect, stop and reconnect. On WSL, the native panel forwarded a Linux HTTP server to a distinct Windows loopback port, Chrome displayed the expected fixture text and the forward stopped accepting connections after Stop. No auto-forwarding. |
| F18 | Additional LSP, DAP, extension hosts and architectures remain outside this transport slice. |

The 2026-12-13 x64 Debug runner passed 163 distinct cases per transport.
Thirteen reached Linux in each run. The remaining 150 are shared Windows
contract and control checks. All 23 parent scenarios are partial, including
packaging. Both executables contain identical core and PTY payloads and
a simulated incompatible protocol leaves the incumbent connected.
These checks do not establish installer, signed release, rollback or
offline compatibility across actual builds.

Run the [bounded remote regression runner](../../tools/verify-remote-development.md) once per transport. It distinguishes partial coverage, missing evidence and failures for each #318 scenario.
Verify the agent with `python3 -I -B -m unittest discover -s src/test/python/remote`
on Linux. Exercise both opted-in channels with the live fixtures described in
the session and [ports](../workbench/ports/CLAUDE.md) guides. A missing
fixture, dormant tab or passing mock never counts as live acceptance.
