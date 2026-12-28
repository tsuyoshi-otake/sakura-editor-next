# Remote workspace contracts (#318)

[User guide](../remote-development.md) ·
[Protocol v1](../../sakura_core/remote/agent/PROTOCOL.md) ·
[Window and session ownership](../../sakura_core/remote/CLAUDE.md)

## Open and reload

The native bridge stages one writable document, up to 16 MiB and 250,000
logical lines. Require lossless conversion, preserve BOM and each line
delimiter, and reject embedded NUL or invalid UTF-16. Prepare detached lines
and layout before publishing to both the legacy backend and Editor Core.
A revision change during the read invalidates even an approved reload.

A switch can reuse the same `CEditDoc` pointer. After adoption reset Outline's
input generation and retire stale parser results. Resolve language from the
decoded Linux leaf while keeping the Windows path empty. Test a text-to-C++
switch, an unsaved edit and a hidden Outline reopened after the switch.

## Save As and lost acknowledgements

The Linux [publication protocol](../../sakura_core/remote/agent/PROTOCOL.md#publication-and-failure)
cannot exclude another writer between version check and rename. Distinguish
publication, durability and adoption. A successful commit with rejected
adoption returns `published_not_adopted`. Preserve the published destination
and the original binding.

After an unknown outcome, `Rebind` compares pinned destination bytes with the
submission. `KeepOriginal` checks the source against its own pre-save bytes.
Neither decision permits a retry. Preserve edits made after submission.
In `RemoteEditLiveTest`, drop one successful commit reply and check both
actual Linux bytes and the write count after reconnect.

## Save before close

`ConfirmRemoteClose` distinguishes the editor, frame and merged-tab target.
Queue the successful receipt without file or command arguments. After
dispatch unwinds, `TakeRemoteCloseTarget` consumes the receipt once and
`CanResumeClose` verifies the input, read generation, clean revision, URI,
epoch and binding. Check both last-tab settings and an edit while awaiting
the acknowledgement with `RemoteEditorTest.SaveBeforeClose*`.

## Encrypted recovery

Keep remote drafts out of the local Hot Exit adapter. Bind each DPAPI
record to profile, provider, target, workspace, exact root URI, machine,
user, UID, device and inode. Include original bytes, edited text and encoding,
plus any unconfirmed submission. Tag 2 records a distinct Save As destination.
Never persist credentials, trust, live versions or session capabilities.
Same-user processes remain outside the protection DPAPI provides.

- Capture a changed revision at most every 750 ms during editing. Serialize
  ciphertext flush and same-directory replacement. Lease up to 64 slots per
  binding with three queued operations per bridge. Only published records
  are recoverable. Shutdown waits at most 1500 ms.
- A failed required checkpoint ends a save before dispatch. Report failure
  once per revision. Retire a slot only after acknowledged current text,
  accepted reload or explicit discard. Declining recovery releases the lease.
- Online consent requires a fresh stat and pinned read matching the original
  or submitted bytes. Offline consent is separate and requires a saved project
  identity. Restore with an empty `RemoteVersion`. No save or reload until
  explicit reconnection verifies both identity and content.

## Linux PTY lifetime

The dedicated worker handles one request at a time. `terminalIo` allows
16 KiB of input, 64 KiB of output and 150 ms of wait. A zero-byte acknowledgement
means wait on the same connection. Never carry queued input into another one.

Keep the 30-second lease alive even when rendering stalls. On expiry, EOF
or close, signal the Linux session with HUP and CONT, escalate after 200 ms
and wait up to another 450 ms. A separate session can escape supervision.
Record the shell exit or signal independently from PTY EOF and Windows cleanup.

### File transfer

`RemoteTransfer` ties pane generation and consent to a single batch.
`PtyService` reserves its declared size under a per-user directory lock.
Allow 16 files / 64 MiB per batch and 128 files / 256 MiB across the user
and temporary root. Verify offsets and repeated chunks byte for byte.
Use 0700 directories, 0600 files and `RENAME_NOREPLACE` for publication.

Unfinished reservations expire after 300 seconds. Protect published data
for 3600 seconds and renew before paste. Recheck original Bash, foreground
group, executable, UID, namespaces, root and file identities. Send at most
4095 quoted bytes. A partial write is `InputOutcomeUnknown`. Both unknown
and accepted outcomes retain the files. Reclaim expired entries only when
ownership metadata and inode match. Acceptance cannot prove CLI consumption.

### Task PTYs

The first launch fixes the connection's role even on failure. Open cwd
from the root descriptor without following links and recheck after `fchdir`.
Reject `SAKURA_*`, `HARNESS_*`, `WSLENV` and `WSL_INTEROP`. Require a path
when PATH is absent or empty. Process tasks use `execvpe`. Shell tasks
supply a quoted command to `/bin/bash -c`. These constraints do not isolate
an authorized task from other files accessible to the Linux account.

## Functional matrix and verification (#464, #458)

Use the [fixture and runner instructions](../../tools/verify-remote-development.md)
for each transport. Record actual coverage per scenario in `result.json`.
Exit 2 denotes partial or missing coverage. Exit 1 denotes failure.
A Windows-only case cannot establish Linux behavior.

| Scenarios | Independent observations |
| --- | --- |
| F01–F04 | Compare native Undo, exact-case selection, saved bytes and revisions. Force a disconnect or crash and inspect the recovered draft before any new write. |
| F05–F06 | Check preserved bytes and versions after cancelling replacement. Compare HEAD, index, working tree and unsaved text. A conflicting stash restore must prevent push. |
| F07–F10 | Observe PTY resize, foreground interrupt, exit, transfer hashes and permission bits. Check task diagnostics against exact Linux paths. Persistent tmux and Harness are unavailable. |
| F11–F12 | Check unsaved Outline changes, authority-bound relative links, symlink denial, distinct image bytes and PDF ink. |
| F13–F18 | Exercise setting isolation, Projects, Recent and loopback teardown. Do not infer Linux SENP, GitHub credentials, legacy plugin support, LSP or DAP coverage. |

Packaged payload equality and protocol rejection do not establish signed
installation, cross-version rollback or offline deployment compatibility.
