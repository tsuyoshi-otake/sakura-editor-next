# Remote native editor (#318)

Keep one `CEditDoc`, file service and `RemoteEditor` across disconnects.
The document owns text, history, encoding and the exact `vscode-remote` URI.
The bridge owns project identity, POSIX path, version and original/submitted
bytes. Never assign a Windows path or use local file, macro or autosave routes.

## Open File within the connected workspace

Pin one regular single-link file to the current root, epoch, URI and version.
Guard modal reentry and newer edits. Require discard consent to reload dirty text.
Stage a [complete lossless read](../../../docs/subsystems/remote.md#open-and-reload)
before swapping. Restore history and binding on rejection. Reveal only an
accepted input in Explorer, preserving exact case and focus.

## Saving and reconnecting

Require fresh consent for every optimistic write. An acknowledgement advances
the baseline, leaving newer edits dirty. On uncertain commit, block save and
reload. After explicit reconnect, `Rebind` checks identity and compares fresh
pinned bytes with the original or submission. It never resends data.

## Save As within the connected workspace

Use exclusive creation or explicit overwrite of a pinned version. A failed
stat cannot establish absence. Keep the source and Undo history until commit
and adoption succeed. On rejected adoption preserve both files. Reconcile
[source and destination independently](../../../docs/subsystems/remote.md#save-as-and-lost-acknowledgements).

## Save before close

Veto pending, failed or stale saves. Only explicit discard can close dirty
text synchronously. Never discard an uncertain write. Consume the original
[close target](../../../docs/subsystems/remote.md#save-before-close) once after dispatch,
only for the same clean revision and binding. Never replay shutdown or group exit.

## Built-in Outline (#318 F11)

Reset the input after adoption even if the document pointer survives.
Use the decoded leaf and in-memory parsers only. Defer hidden work until expansion.

## Encrypted dirty recovery (#463)

Use [profile-bound DPAPI records](../../../docs/subsystems/remote.md#encrypted-recovery)
with exclusive leases. Poll even offline. When enabled, checkpoint before
dispatching a save. Restore only by consent into a blank unchanged editor.
Offline restore requires a saved identity and grants no write capability.
Recovered text stays dirty even after successful rebind.

Exercise `RemoteEditorTest.*`, both file dialogs and `RemoteEditLiveTest`
on disposable WSL and SSH fixtures.
