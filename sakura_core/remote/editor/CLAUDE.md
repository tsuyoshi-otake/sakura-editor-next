# Remote native editor (#318, G1)

`RemoteEditor` binds one existing `CEditDoc` to a verified Linux file.
Keep the same document, file service and editor bridge across disconnects.
The document owns its logical lines, layout, history, encoding and exact
`vscode-remote` URI. Never put a remote resource into `CFilePath`. The
bridge retains the project identity, relative POSIX path, session-scoped
version, original bytes and any unacknowledged submission in memory.

## Open File within the connected workspace

The [VS Code Open File action](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/browser/actions/workspaceActions.ts#L26-L47)
routes `workbench.action.files.openFile` (Ctrl+O) to the current provider.
`CEditWnd::PickRemoteFile` uses `RemoteFileDialog::Open` in
`remote/window/RemoteSaveAsDialog.cpp`. It starts at the root or beside
the active file. The same native controls serve Save As. Open requires
a regular, single-link file and returns an immutable path and version.
Folder navigation, bounded pages and off-page Stat stay on the same
connection. Resolve typed relative paths against the displayed directory
and absolute paths against the workspace boundary. A trailing slash
requires a directory. Missing and denied files never reach a write prompt.

Unlike the [VS Code simple file dialog](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/services/dialogs/browser/simpleFileDialog.ts#L321-L361),
the native provider hosts one writable document under one Linux root.
There is no multi-select or local fallback in this picker. The host guards
modal reentry, rechecks the active input and revision and starts a pinned
read. A stale selection, newer document or connection change cannot replace
the active text. After adoption, notify Explorer with the exact Linux path
and epoch. Do not move focus or start a second read. Cover scripted failures
with `RemoteOpenFileDialogTest.*` and actual bytes with `RemoteOpenFileLiveTest.*`.

## Opening and reloading

Pass the completed bounded `RemoteFiles::Read` result and its intended URI
to `Open`. The session, path, URI and version must all match. A named local
file must first go through its own close transaction. A dirty editor cannot
be implicitly replaced. Prepare the detached lines and layout before
swapping. The adoption callback must publish the resource through the
legacy editor backend and Editor Core. Rejection restores the previous
document, history and binding. Publish caret, selection and view changes
only after acceptance. Reload requires explicit discard of dirty data.
Even with that permission, an edit made during the read rejects the swap.

The native whole-document staging path currently bounds input to 16 MiB
and 250,000 logical lines to limit memory while preserving the old document
for rollback. It uses Sakura's charset detection and converters, checks
lossless round trips, preserves the BOM and each logical line's delimiter,
and rejects embedded NUL or invalid UTF-16. It does not run local load
macros, change the Windows process directory or mirror files to disk.

## Saving and reconnecting

The installed VS Code workbench guards save completion by content version
and checks the previous file version for conflicting writes. Here the
simultaneous-edit guard covers native text revision and file metadata.
The Linux agent's optimistic version check cannot provide the stronger
`ConditionalAtomicReplace` contract against arbitrary external writers.
Require a fresh affirmative user decision before every ordinary write.
The synchronous Win32 Save, Save As and autosave paths cannot perform that
transaction and must never turn the empty Windows path into a local save.
Close is vetoed during a pending write.

An acknowledgement advances the remote baseline. A concurrent edit keeps
the document dirty and invalidates the old undo clean point without losing
history. An unknown commit outcome fences further saves. After explicit
reconnection, `Rebind` checks the machine, user and root, obtains a fresh
stat and pinned read and compares the actual bytes with the previous file
or unconfirmed submission. It never resends data. A conflict retains local
edits. An explicit reload can replace those edits only with discard consent.
Session versions are process-local.

## Save before close

Like [VS Code EditorGroupView](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/browser/parts/editor/editorGroupView.ts#L1961-L1972),
veto close if saving leaves newer edits. `CEditDoc::OnFileClose` delegates
a dirty Linux buffer to `CEditWnd::ConfirmRemoteClose`. Only explicit
discard may finish the current close synchronously. Save consent covers
the optimistic-write warning in the same prompt. Never discard an
unconfirmed write. `F_FILESAVECLOSE` separately asks before writing and
declining that command leaves the document open.

The stack-scoped close target distinguishes a logical editor, native
frame, and merged-tab window. `SaveRemote` records the original intent
only on success. Its private window message carries no file or command
arguments. `TakeRemoteCloseTarget` consumes the receipt once, fences the
input and read generation, and asks `RemoteEditor::CanResumeClose` to
check the exact clean revision, URI, epoch and binding. Re-enter the
normal close coordinator only after session dispatch has unwound.
A failed or stale response never replays an earlier request.

OS shutdown, group exit and workspace replacement use synchronous
preflight contracts. Veto them while a save is outstanding and never
replay the whole operation from an isolated editor process. Verify with
`RemoteEditorTest.SaveBeforeClose*`, `SaveRequiresConsent*`,
`LostCommitAck*` and native WSL close commands.

## Save As within the connected workspace

The Windows host routes `workbench.action.files.saveAs` (Ctrl+Shift+S)
to `RemoteFileDialog::SaveAs`. Like VS Code's
[simple file dialog](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/services/dialogs/browser/simpleFileDialog.ts)
and [text file service](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/services/textfile/browser/textFileService.ts),
the picker operates on the selected provider and checks existing destinations.
The Linux agent is confined to a single open workspace and cannot mediate
an untitled Windows document, cross-host copy, local export or implicit
directory creation. Keep these paths unavailable. The picker validates
one leaf, exact spelling, folder, connection epoch and pinned destination
version. Never turn failed enumeration or stat into a confirmed absence.

`RemoteEditor::SaveAs` submits the current snapshot. A missing expectation
means exclusive creation. Overwriting requires explicit consent and the
selected version. The original name also requires the original version.
Keep the old binding until the write is confirmed and the workbench accepts
the new identity. Switch URI and path without replacing lines or Undo history.
A rejected adoption reports `published_not_adopted` and keeps the original
document. Never delete or silently overwrite the published file. Derive
the document type from the decoded Linux leaf, respecting the type lock.
Do not run local load macros or acquire a Win32 lock for a remote document.

On missing acknowledgement, block save and reload. Reconnect and use
`Rebind` to compare a fresh pinned read of the destination with the
submitted bytes. Preserve newer edits. If the user explicitly chooses
`KeepOriginal`, compare the source against its own pre-save bytes before
clearing the pending destination. Neither path performs a write. For
checkpoint tag 2 the encrypted record includes the validated, distinct
`saveAsPath` with the submitted bytes. They must never authorize adopting a
changed source. Ordinary records retain tags 0 and 1. Earlier readers reject
the unknown tag.

## Built-in Outline (#318 F11)

An open, accepted reload, recovery or Save As can replace the input while
retaining the same native document pointer. The Windows host signals
`CDlgFuncList::ResetWorkbenchInput` after adoption. Stop its worker, retire
the prior version and item handles, and recreate the parser-specific child
only for an expanded Outline in Explorer. A hidden view waits for expansion.
Keep the Explorer container in its current Part and leave focus in the editor.
This follows the active-editor and visibility contract in the
[VS Code Outline pane](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/outline/browser/outlinePane.ts#L142).

`CDocType::LanguageFileName` supplies the decoded Linux leaf only for
language rules. Never publish it as a Windows path. `ResolveOutlineType`
keeps C and C++ distinct even within a shared document type. Restrict remote
outlines to built-in, in-memory parsers. A configured rule file, file tree,
plugin or unrecognized provider is unavailable. Even the default text
parser bypasses the local plugin lookup. C, C++ and Java use the versioned
snapshot worker. Other built-ins, including Markdown, use the live layout
on the UI thread after a quiet period only while the view is visible.
Opening or refreshing a remote input must not persist a docked Outline preference to the Windows profile. The generic tree follows actual ancestors, so a Markdown heading that skips a level cannot reuse the previous chapter’s parent handle.
External project tags and TextMate grammars require separate verification.

Exercise `RemoteEditorTest.RemoteOutline*`, the Outline scheduler and worker
tests, then `RemoteEditLiveTest` on the two disposable targets. The live test
checks the in-memory heading parser and remote file bytes. Separately verify
the actual native tree after a file switch, edit and collapse/expand.

## Encrypted dirty recovery (#463)

The Win32 Hot Exit adapter has no Linux root binding, uses a different
content format and rejects remote documents on both capture and restore.
After selecting a profile, the owner can explicitly enable
`RemoteEditor::EnableRecovery` once for this bridge. Keep polling
`PollRecovery` on the UI thread while connected, disconnected and
during an explicit save. An asynchronous checkpoint failure is reported
once for that revision. A later edit or explicit save can try again.

`RemoteRecovery` stores only user-scoped Windows DPAPI ciphertext
under the chosen profile's `RemoteRecovery` directory, outside
workbench mementos. Its digest directory and encrypted scope bind the
profile path, provider, target, workspace, exact resource root URI, user,
UID, machine ID, device and inode. Each encrypted record contains the
relative file name, original bytes, any pending or unconfirmed submitted
bytes, the edited UTF-16 text and native encoding, BOM and new-line type.
No password, trust decision, version capability or session ID is stored.
DPAPI does not protect against another process running as the same user.
The filename and directory disclose neither the Linux path nor plain text
but file sizes, dates and record counts remain visible.

The UI captures one changed revision at most every 750 ms during ongoing
edits. A serialized thread-pool worker protects and flushes the entire
ciphertext before same-directory replacement. Per-slot exclusive leases
protect active drafts against other editor processes. Up to 64 slots per
binding and three queued operations per bridge are supported. When enabled,
an explicit save waits for its own checkpoint before dispatch. Failure
ends the save without sending it. A confirmed save of the current revision,
explicit discard or accepted reload retires its slot. Newer edits survive
a save acknowledgement. Shutdown queues the last changed revision and
waits at most 1500 ms for local I/O. A crash or timed-out shutdown may
lose edits since the last successful checkpoint and leave an encrypted
temporary file. Only published records can be offered.

After explicit connection, `ProbeRecovery` offers the newest
unclaimed matching record to a blank, unchanged editor. Declining releases
the lease and retains the record. Consent starts a fresh stat and pinned
read. A different session, dirty or replaced editor, invalid record or
remote bytes matching neither the original nor the submitted version
prevents restoration. Rebuild the URI from the active workspace and the
validated relative name. The restored editor is dirty even if submitted
bytes were found on the server. This explicit check grants no permission
for an upload or automatic retry.

### Offline recovery for saved projects (#318 F03)

After a failed or disconnected session, use `ProbeOfflineRecovery` only
with a validated saved project identity. A URI alone cannot locate a
draft. The same per-profile binding checks, lease and native rollback
apply. A new session or native edit invalidates the offer. Live and
offline consents are separate. Explicit `RestoreOfflineRecovery` opens
the local draft as dirty without any stat, read or upload. Keep polling
while disconnected so newer edits are also checkpointed.

Offline recovery preserves the original and unacknowledged submitted
bytes but creates an empty `RemoteVersion`. A nonzero completion receipt
indicates that local adoption succeeded. It carries no authority. The
editor cannot save or reload until `Rebind` confirms the machine,
account, workspace and file contents after explicit reconnection. A
different host behind the same alias, or different file contents, leaves
the buffer dirty and the record intact. Even a successful rebind never
replays a write or treats recovered text as saved.

## Test entry

`src/test/cpp/tests1/remote/RemoteEditorTest.cpp` uses the native editor and
the real asynchronous session and file adapters with a scripted transport.
`RemoteSaveAsDialogTest` covers navigation, versions and cancellation.
`RemoteEditLiveTest` in `RemoteDevelopmentTest.cpp` exercises real agent
writes, drops one successful commit acknowledgement at the test transport,
and checks reconnection without replay on both disposable fixtures.
