# Process authority and Control IPC

[Process startup](../../sakura_core/_main/CLAUDE.md) · [Platform contracts](../../sakura_core/platform/CLAUDE.md) · [IPC rules](../../sakura_core/platform/controlipc/CLAUDE.md)

## Control startup

A previous editor can hold the profile mapping after the Control mutex is free.
Attaching to that mapping skips creation of Control's type settings and can expose
another session's writes. `CShareData::CreatedSharedMemory()` distinguishes the
cases. Exit `0x2009` triggers launcher delays of 250, 500 and 1,000 ms with up to
50% jitter. `WinMainFuncTest.CreateControlProcess104` exercises the old mapping.
The child reports an exit code when the launcher owns the ready event. Timeout,
wait failure, child exit and readiness are separate outcomes.

`ProfileAuthorityStore` prepares a generation under exclusive lock. Storage open
is its precommit check. Endpoint ABI v2 carries the immutable profile, generation,
pipe name, lifecycle and Control PID in a fixed seqlock payload. The host derives
the name from the profile hash and publishes Accepting only after a successful
bind. A failed bind unwinds the service host without publishing launcher readiness.

## Profile selection

The endpoint pins Control's identity for storage and Vault. The editor's
`WorkbenchBootstrapContext` also holds the selected user-data profile for Settings.
The selection comes from a single immutable registry snapshot and the resolved
workspace URI or the shared `empty-window:default-window` selector. The default
profile bridges the legacy directory. A process-local window ID cannot distinguish
durable empty-window associations.

`ExecuteProfile` uses a fresh authenticated channel and one version-1
`ProfilePayload` field. The server takes authority from Hello. Only
`ControlUserDataProfileRegistry` mutates the registry and it rolls back memory
on failed persistence. A malformed or mismatched snapshot blocks editor creation.
An unreadable workspace document retains Workspace identity and a typed diagnostic.

## Durable writes

`StorageCacheCoordinates()` publishes the profile, generation and **global** revision
only while Ready. `WaitForStorageCacheReady()` observes scheduled work under a
monotonic deadline and wakes on stop. The editor serializes storage and Profile calls.

| Observed outcome | Owner and next state |
| --- | --- |
| Commit with contiguous revision | The client publishes storage changes. Profile results stay separate. |
| Conflict or gap after commit | The caller receives the result. One retry worker fences the old cache and requests a full same-generation snapshot. |
| Lost response after dispatch | The caller retains the operation ID for explicit replay. A layout save permits one replay. |
| Changed authority generation | The old attempt cannot publish Ready or write through the new endpoint. |
| Shutdown | Stop closes the active channel and drains calls before releasing storage. A callback requests stop and an outside owner joins. |

## Working-copy recovery

Composition reads the profile-scoped Machine key `workbench.layout` before creating
the window. Only Loaded restores it. Invalid bytes survive startup. The last
successful nonconflicting orderly closer supplies the shared layout.
Working copies instead use a canonical workspace identity or absent scope for
empty workspaces. `CEditWnd` borrows the lifecycle bridge. After native recovery
the caller refreshes layout outside the persistence adapter. Capture completion
tokens before native save or close so a later edit survives a delayed acknowledgement.

## Wire compatibility

The [v1 fixture](../../tools/build/fixtures/controlipc/protocol-v1.json) pins Hello
and CancelAck bytes. Exercise fragmentation, coalescing, compatible minor fields,
wrong direction, malformed UTF-8 and sticky failure followed by explicit reset.
The editor connects with `SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION`.
After a bounded read the server can authenticate the client and revert before dispatch.

SENP kinds 20 and 21 preserve the header and use a separate payload version.
A missing handler returns `UnsupportedVersion` while storage remains available.
Factory refusal, exception or malformed reply closes the session and pipe.
`ControlIpcProtocol.SenpEnvelopeAddsFixedKindsWithoutChangingVersionOneHeader`
pins the added bytes and direction.

## Capability revocation

Vault RPC binds the peer to the live host-session grant. Rejecting a handshake,
migration or inventory leaves no grant. `SecretStorage.keys()` has no wire method.
Each Vault operation authenticates a fresh channel. Only ambiguous Apply loss
permits reuse of the original operation ID.

SENP `RetireOwner` derives authority from the connection, so it works after grant
expiry. It releases only that connection's owner and executor scope. An older v4
peer can return `InvalidRequest`, deferring release until connection close.
Control signals its stop event before joining refresh work. Account revocation
holds a weak executor reference to break the executor–profile–sink ownership cycle.
See [tool grant lifetime](senp.md#tool-grants).

## URI comparison

[VS Code](https://github.com/microsoft/vscode/blob/733a99842b0e/src/vs/base/common/resources.ts#L162-L167)
folds the host, preserving userinfo through the first decoded `@`, query and fragment.
Drive letters fold except for HTTP(S). Whole-path folding follows provider sensitivity.
Sakura retains framed bytes for durable keys, canonical lowercase schemes for provider
lookup and one key for local file authorities (absent, empty or localhost). Its sole
Win32 file provider is case-insensitive. `nonFilePolicy` affects only non-file paths.
`tools/generate-unicode-lowercase-table.py` pins full lowercase across CRTs.

## Bounded child processes

One-shot stdin closes after writing. A request/reply tool can borrow a manual-reset
event via `SetStandardInputCloseEvent` to delay EOF until reply or termination.
`InheritedHandleList` disables inheritance for an empty list. Secret-bearing environment
blocks and sensitive stdout require one final-size allocation so growth cannot free
uncleared bytes. Transfer stdout via `TakeStandardOutput()` and wipe partial output too.
Offline Authenticode checks gate GitHub CLI on the exact signer `GitHub, Inc.`.
