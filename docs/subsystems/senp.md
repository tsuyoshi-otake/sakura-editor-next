# SENP trust boundaries and compatibility

[Package format and signing](../senp-package-format.md) · [Runtime protocol and native projection](../senp-v2-runtime.md) · [Implementation rules](../../sakura_core/senp/CLAUDE.md)

## Compatibility boundary

SENP has no VSIX, OpenVSX or Marketplace compatibility. The x64 MSBuild product
supplies built-ins and Wasmtime sidecars. A build missing those assets cannot
activate packages. Document text stays inside each editor's trust boundary by
using a host in that editor's process tree. Control brokers privileged reads.
Built-in GitHub packages install by default because there is no gallery.

Language lookup ranks filenames, filename patterns, extensions and finally the
first line. The longest match wins within a tier. The matcher treats braces and
character classes literally. Equal scores follow sorted language and extension
IDs because separately installed packages have no common registration order.

## Archive and installation

- Compare the ZIP end record's entry count with the indexed count. The reader
  can fold duplicate names. Reject ZIP64. Read up to declared size plus one byte
  to catch expanded data exceeding the claimed size. Reject Windows device names
  even with extensions, superscript digits and trailing dots or spaces.
- Schema 2 dispatch distinguishes missing runtime (`InvalidManifest`), mismatched
  ABI/module (`AbiMismatch`) and unknown schema (`UnsupportedSchema`).
  `wit_pin.rs` ties the WIT digest to its version. The C++ wire constant follows
  Rust through [shared fixtures](../../rust/senp/fixtures/README.md).
  The installed listing alone preserves foreign, well-formed ABI rows as incompatible.
- A writer holds `.senp-root.lock` for publication, waiting at most ten seconds
  to acquire it. A corrupt same-digest directory moves to quarantine before
  replacement. A failed rename is `PublicationFailed`. Readers take no lock.
- An invalid profile row produces a disabled diagnostic. A truncated listing
  fails as a whole. JSON Lines uses a 1 MiB / 65,536-node budget per row and
  a 4 MiB total. A damaged embedded catalog fails inspection as a unit.
  A built-in install failure instead leaves other entries available and
  `ReadyWithDiagnostics` allows the next Start to retry failed IDs.

`installed-listings.cache` trusts store paths, sizes and write times. A hit can
miss a same-size edit with preserved timestamps until `ReloadInstalled()`.
The host hashes the actual Wasm bytes again and runs those same bytes. Installed
checksums cannot authenticate metadata writable by the same user. Only publish
a cached listing when the pre/post store stamps agree and both tool runs succeed.
Links and junctions invalidate cache eligibility. Injected tool hooks bypass it.

## Host isolation

`ConfigureChildJob` checks the effective limits before launch. One process,
full UI restrictions and job memory limits (512 MiB per host, 256 MiB per tool)
bound failures beyond guest memory and fuel. A lifted Wasm result list can
allocate on the host before the effect count is available. Raising archive limits
also requires measuring peak tool memory during install and repair.

The launch helper enables handle inheritance only across process creation and
restores prior flags. Concurrent launchers must specify an explicit handle list
or disable inheritance. Check `SenpChildJob.LaunchedChildInheritsOnlyTheAllowlistedEnvironment`
and exercise the offline runtime with a harmless dummy environment marker.

V1 counts crashes per extension ID, module path and digest because hosts serve
one extension each. A guest rejection or invalid decoration payload contributes
no slots. A trap, malformed exchange or transport loss counts as a crash.
An unrepresentable line or full queue gets an empty result immediately. A pending
repaint is valid only if the worker actually accepted the request.

## Native publication

The publication factory receives the generation allocated by the owner service.
A missing or throwing factory cannot launch a host. Four owner slots include
preparations, retirements and failed cleanups. A failed join retains capacity
until confirmed exit. A v2 effect batch ends one invocation. Its command or
derived reads retain their lineage until the consumer calls `Finish` or cancels.

Host-provided pages come from pinned built-ins and register at window startup.
The native renderer has no safe decoder for arbitrary package SVGs. Icon paths
select compiled masks only. An unknown container icon shows an initial tile,
while an unknown tree icon is omitted. NUL in a native tree label rejects its
page because Win32 would silently truncate it.

Title actions use navigation codicons such as `$(refresh)`. A click before
`onView:` activation fails because SENP lacks command activation. Item actions
are inline and receive the row ID alone. A command outside the declared set
invalidates the page. Unsupported context expressions fail as a whole.

## Tool grants

An enabled, valid, compatible schema-2 package can request declared GitHub
read capability even under developer trust. Control verifies the package against
the live management revision. A grant lasts at most five minutes, with 16 per
connection and 256 in the registry. Exercise expiry with the injected clock.
A retained ID minted here but no longer live yields Expired. Unknown or evicted
IDs yield Unauthorized. [Owner retirement](platform.md#capability-revocation)
reclaims subscriptions and resources without disturbing another window.

## GitHub CLI policy

Probe the Windows Program Files known folder before absolute PATH entries.
Verify the embedded publisher before even querying the version. Repository
operations require GitHub CLI 2.93.0 or later. Account discovery alone can
succeed with an older client. Keep the account's config directory explicit.
Only a complete status result can establish absence. Adoption also requires
the fixed user endpoint to confirm the same login. Timeout or malformed output
preserves a usable account. Successful reauthentication, even of the same login,
invalidates old grants, leases and executor work after releasing the account lock.

The broker chooses the repository from verified workspace roots. An SSH alias
requires explicit resolution. Fork and upstream remain distinct. A PR's head
repository grants no additional access. The native reader validates one HTTP
envelope, bounds headers to 64 KiB and the body to 1 MiB, and hands the parsed
document to projection. Pagination passes only a validated page number, never
a Link URL. Keep 304, 401, 403 and 404 distinct even on nonzero CLI exit.

## Read scheduling

`CGhReadScheduler` keys work by profile, account generation, host, repository,
endpoint and canonical query. ETag does not split a request. One read runs per
account lane with at most 64 live resources and 256 subscriptions. Minimum
intervals are 60 seconds for visible lists and 15 seconds for active leases.
A 429 or rate-limited 403 cools the host/account lane. Honor Retry-After seconds
or HTTP date and rate-limit reset. An ordinary 403 alone sets no cooldown.
Removing the last visible subscriber cancels work. The broker still owns
completion and rejects late delivery.

Job logs stream into Control's text store without passing log bytes or temporary
redirect URLs to the guest. Bound a transfer to 120 seconds, 32 MiB stdout and
64 KiB stderr. Finish on exceptions too. A 404 remains `UnavailableOrNotFound`.

## GitHub View differences

- A run row pins its attempt. Older attempts use the history icon to avoid a
  read per row. Missing runner, steps or conclusion on skipped jobs is valid.
  A drop in observed HEAD ahead count refreshes Current Branch. Recording each
  observation detects a commit followed by a push (0 → 1 → 0).
- `github-actions.workflow.run.open` opens an in-app read-only attempt document.
  `sakura.githubActions.openJobDetails` opens the native step summary.
  `github-actions.workflow.logs` opens job logs. Step logs are absent because
  the text viewer cannot reveal a specific step.
- Issues and pull requests use distinct IDs. A missing PR list comment count
  permits expansion. Only an explicit zero proves a leaf. `merged_at` determines
  merged status independently of the draft flag.
