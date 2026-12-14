# SENP Subsystem Guidance

## Responsibilities

- `sakura_senp` owns the `.senp` archive schema, strict validation, trust
  policies, immutable installation, and profile enablement state.
- `CWin32SenpManagementService` owns profile-scoped discovery and invokes the
  package tool. It never loads or executes extension code.
- `CSenpRuntimeService` owns extension-host processes, bounded IPC, caching,
  cancellation, and the projection of enabled contributions. It consumes only
  paths already approved by the management service.
- `CExtensionsWorkbenchTool` is a View inside the Extensions ViewContainer in
  the Primary Side Bar. It owns HWND presentation and explicit user decisions,
  not package validation or extension execution.
- Editor painting consumes presentation-neutral decoration slots. It must never
  synchronously wait for extension code.

Dependencies point from UI and editor integration toward these stable service
interfaces. Package management and runtime execution remain separate even when
they are composed in the same editor process.

## Compatibility boundary

Use VS Code's stable workbench identifiers and ViewContainer/View lifetimes for
the Extensions surface. SENP itself is a deliberate product boundary, not an
implementation of VSIX, the VS Code Extension API, or OpenVSX. Do not accept a
`.vsix`, reinterpret an OpenVSX manifest, or expose an API merely because it can
make the surface look compatible.

Each editor process owns the runtime host for its visible document data. This
differs from a single cross-window shared host because Sakura Editor NEXT keeps
documents and native editor windows in separate editor processes; moving visible
text across the control process would broaden authority and add a shared failure
domain. Package state remains profile-scoped and content-addressed.

The current SENP artifact/resource pipeline is supported by the primary x64
MSBuild build. CMake/MinGW builds do not embed built-in SENP resources or publish
the Wasmtime sidecars yet; the management service therefore reports an explicit
unavailable state and executes nothing on those builds. Do not replace that
failure with a visual placeholder or an unrelated legacy plugin path.

## Package and runtime invariants

- Package parsing selects `schemaVersion` only after the entire JSON passes
  duplicate-member and trailing-input checks. Schema 1 retains its existing
  strict field/capability validation. Schema 2 requires its own
  `runtime` block naming `sakura:senp/extension@3.0.0` and `module/extension.wasm`
  before anything else is read: a v2 manifest that omits `runtime` is
  `InvalidManifest`, not a declarative extension carrying a newer number.
  Mismatched ABI/module pairs return `AbiMismatch`, unknown schemas return
  `UnsupportedSchema`. Pack, archive verification, and installed-content
  discovery use the same dispatch and must never fall back to v1 (#296, G01/R01).

- **The runtime ABI is owned by Rust and moves with the WIT (#299).** The
  schema-2 ABI string is `sakura:senp/extension@<WIT package version>`, defined
  once as `sakura_senp::ABI_V2` and `sakura_senp_host::effect_protocol::ABI`
  (plus the C++ wire `kAbi`, tied to the host through the shared protocol
  fixture). `sakura_senp_host/tests/wit_pin.rs` pins the WIT digest to its
  package version, so any WIT change fails the build until the version and
  every ABI string are bumped. The schema number is unrelated and stays 2. A
  record field added without a bump (9aaed7a9e `ahead`) once let an older
  installed GitHub Actions package pass every manifest check and then die in
  wasmtime as a generic "could not be activated".
- Pack, verification and install admit only the current ABI. Installed-content
  listing (`AbiAdmission::Installed`) also lists a schema-2 package naming
  another well-formed extension ABI and reports `compatible: false`; one such
  package must never abort the whole listing. C++ reads that `compatible` bool
  (required in the installed JSON) into `RuntimeContribution::compatible` and
  never compares ABI strings itself: activation reports Unsupported, the window
  composition refuses it and the package authority grants no tools.
- Startup refreshes every installed built-in whose archive differs from the
  embedded one, including offered (`installedByDefault == false`) built-ins the
  user installed; an offered built-in that is absent is still never installed
  on the user's behalf. Enablement and uninstall tombstones are preserved.
  `senp::StartupInstallsBuiltIn` is that decision, and `SenpBuiltInStartup.*`
  pins it for every embedded ID. No embedded built-in is offered today (#337).
  A same-ID developer or publisher copy of an installed-by-default built-in is
  a different trust class, so startup replaces it with the embedded package;
  give a locally developed build of one a distinct ID.

- The schema-2 admission gate is released. It was held closed only until the
  real application could accept a v2 package, run the GitHub tool, complete a
  command, read a text resource and persist state; those exist now, so
  `parse_manifest` admits v2 rather than returning a typed refusal. Do not
  reintroduce a version-wide refusal here: what the gate protected is the ABI
  pair, and that check is what remains.

- The v2 event/effect wire contract is `SenpEffectProtocol` and
  `sakura_senp_host::effect_protocol`, with separate WIT bindings under
  `rust/senp/wit/v2/`. All records require every named member; variants use
  `type`/`data` and reject unknown cases. Records and variants are JSON objects
  only -- serde's derive would also accept positional arrays and the
  `{"variant":null}` spelling of a unit variant, so the Rust decoder requires
  the input to equal the canonical re-serialization of the validated envelope
  (the second `Value` graph stays inside the same frame/node budget). The
  transport uses strict JSON, not
  configuration JSONC. Frames are at most 1 MiB and 65,536 JSON nodes; counters
  are exact nonnegative integers up to `INT64_MAX`, with positive sequence,
  session generation and owner generation. Account generation zero means no
  adopted account yet, not proof of a signed-out user. A batch rejects duplicate
  read IDs and command completions. Session replay, sequence ordering and ack
  ownership belong to the session state machine, not the stateless codec.
- Free text (labels, tooltips, messages, markdown, arguments) may carry an
  escaped U+0000: VS Code accepts any JS string and both codecs accept it.
  Every native consumer must stay length-aware rather than route such text
  through `c_str()`-terminated Win32 APIs. `TreeViewModel`'s `Text()` already
  rejects NUL and fails the whole page closed -- a documented divergence kept
  because Win32 TreeView text is NUL-terminated and accepting would silently
  truncate the row.
- Validate aggregate output budgets while traversing/serializing the typed
  graph. Do not first clone it or build an unbounded intermediate JSON tree.
  The shared accepted/rejected fixtures and bidirectional exchange procedure
  live in `rust/senp/fixtures/README.md`. G02 adds the contract; G03 dispatches it
  through the explicit low-level v2 host. Package publication remains gated on
  the native projection and capability-validation stages.

- G03a's `CSenpRuntimeSession` and Rust `effect_session::Session` own explicit
  invocation terminals, ordered sequences, bounded ack receipts and replay.
  The native owner mints monotonic `s<session>:o<ticket>` IDs independently of
  transport sequence, which is assigned only on send; dropping an unsent
  cancellation must leave no sequence gap. A returned effect batch completes
  a Wasm invocation, not its tool reads or user command. Pending plus undrained
  outcomes is bounded to 16. Revocation and protocol/transport failure also
  clear effects from already-completed outcomes waiting for their consumer.
  Consumers that already took a result still require the contribution-owner
  generation fence. See `docs/senp-v2-runtime.md` for the full contract.

- G03b's `CSenpEffectRuntime` owns one worker and one atomically assigned job;
  only that worker performs host I/O. Both pipe directions use OVERLAPPED I/O
  under one absolute frame deadline; cancellation drains kernel completion
  before freeing its buffers. The job enforces a 512 MiB process memory cap
  in addition to the Wasm Store limits, active-process limit 1 and kill-on-close,
  all through the shared `senp::ConfigureChildJob` below.
  Store limits are the aggregate `GuestLimits`
  (`rust/senp/sakura_senp_host/src/guest_limits.rs`, shared by the v1 and v2
  hosts): the SUM of all linear memories against 32 MiB, at most 4 memories,
  4 tables, a SUM of 1,048,576 table elements and 1 instance, each still
  honouring the declared type maximum. Shipped built-ins, the sample and the
  test fixture all carry exactly one core memory (17-18 min pages) and one
  table (36-106 elements, min == max); the headroom covers a WASI adapter
  memory. Approved charges are never refunded: the failure callbacks carry no
  size, and wasmtime 48.0.11 also calls them WITHOUT a preceding approval
  (`table_grow_failed` on an overflowing table size,
  `src/runtime/vm/table.rs:620-627`; `memory_grow_failed` only for 1-byte-page
  memories, `src/runtime/vm/memory.rs:643-648`), so a refund keyed to the last
  approval would hand back an earlier grant and could be repeated -
  over-counting after a post-approval OS failure is fail-closed. Denied growth
  keeps the
  `Ok(false)` mapping (`memory.grow` returns -1, the guest then traps into the
  existing GuestFailed path); `trap_on_grow_failure` stays off.
  Host-side lifting of guest `list<...>` results (e.g. `activate`/`on-event`
  returning `list<effect>`) cannot be bounded before `MAX_ITEMS`/`MAX_EFFECTS`
  in wasmtime 48.0.11 - bindgen lifts the whole list into a host Vec before any
  host code runs, and the `ResourceLimiter` trait has no lift hook. That lift
  amplification is bounded only by the 512 MiB job cap, which terminates that
  owner's host (`HostUnavailable`) without affecting other owners; a WIT-level
  chunked-return design is the fix if it ever becomes necessary.
  Do not reuse v1's synchronous writer for v2. Stop requests cancellation;
  Join serializes the sole thread join and also requests Stop. Process/worker
  exit observations are distinct from a requested stop. No automatic restart.
  `tools/verify-senp-runtime.py` owns the adversarial native peer and actual
  Wasm component fixtures; they must never enter the package/distribution catalog.

- G04's `CSenpContributionOwners` owns preparation, activation, replacement,
  revocation and retirement of at most four runtime instances, counting every
  preparing/retiring/failed-cleanup instance. It reserves one of 16 terminal
  transition receipts before starting a host. Preparation failure preserves the
  old owner. Revoke removes the owner from the current set, clears that exact
  publication's authority/content/subscribers, then requests host Stop.
- `ISenpOwnerPublication` is a mandatory native transaction, not a Wasm import.
  Preparation must validate every descriptor/page/command before Commit; false
  Commit leaves the previous publication unchanged. Revoke owns termination of
  higher-level tool/UI requests. An absent native adapter is Unsupported before
  any host launch. The G04 catalog/runtime tests do not enable package-derived
  pages: native pages, commands and broker grants are wired by U01/U06/T02.
- Poll performs at most 16 completion reads per instance, never waits or starts
  external work, and checks owner/workspace/account before Apply. The window-local
  `CSenpOwnerComposition` calls owner Poll first and publication Pump second on
  each bounded UI-thread tick; this ordering prevents provider follow-up admission
  from reentering the owner service. Hide/collapse is not revoke. Join is attempted
  only after worker exit; a failed attempt remains
  in an explicit cleanup-failed slot without an automatic retry loop. Close
  revokes/stops all instances before joining any, may retry a failed join once,
  and reports unconfirmed process exit instead of freeing capacity. Generations
  and digest/scope identity never authorize a retained result unless IsCurrent
  is still true at its publication boundary.
- `CSenpOwnerRequests` is the UI-thread bridge from one current owner to its
  native consumers. It increments the owner-wide request generation only after
  admission, gives derived tool completions a new operation ID under the same
  lineage, and bounds live lineages and queued terminals to 16. Publication
  `Apply` may only enqueue through `Publish`; consumers drain after owner `Poll`
  returns, then either derive more work or explicitly `Finish`. Cancelling a
  lineage suppresses already-queued delivery and cancels every live invocation.
  Close this broker before destroying its borrowed owner service.
  Admission reserves terminal capacity: `Submit` applies the same
  `invocations + completed < 16` reservation as `SubmitDerived`, so an admitted
  invocation can always be published, and `Publish` checks capacity before it
  mutates (#339). Both this broker and `CSenpContributionOwners` are bound to
  the thread that constructed them: any public entry called from another thread
  refuses with its existing typed refusal and mutates nothing; only teardown
  through the destructor bypasses the check.

- **Failure granularity, smallest first: invocation < owner < package < window
  snapshot (#355, #345, #339).** A non-activation invocation that ends
  `Cancelled`, `TimedOut` or guest `Rejected` is an invocation terminal: the
  consumer finalizes and shows it - tree pages get their existing Retry row,
  documents get `FailDocument`, commands get one status-line message, and a
  workspace event gets no UI (VS Code only logs event-listener errors to the
  extension host log). The owner is never revoked for these. An owner terminal
  revokes the owner with no automatic restart and lets declared Views show
  their existing Failed/Retry: it covers activation failure or timeout,
  `ProtocolError`, `HostUnavailable` (transport failure, process exit, job
  kill), an effect invalid for its request, and a terminal for a context the
  projection never admitted. `CSenpOwnerProjection` records the kind of every
  root event it admits - Command and Workspace, the kinds tree providers and
  the document maps do not already track - bounded by the lineage cap and
  erased when the coordinator releases the lineage, and dispatches these
  terminals from that record; derived tool completions keep their originating
  root's kind, matched by owner plus request generation like documents.
  Package and window-snapshot granularity are the composition's concern
  (#352), not this layer's. `CSenpEffectCoordinator::SubmitVisibility` was
  removed: it had no caller, so the `VisibilityChanged` wire event stays on
  the codec only.

- Built-in GitHub guests request only the fixed `github` / `repositoryRead`
  tool operation. The shared Rust `github_client` crate converts bounded DTOs;
  it is statically linked into each guest and owns no account, process, network,
  or cache state. Repository completions carry a JSON `body` plus a broker-
  validated `nextPage` number. Keep pagination even when extension-side filtering
  removes every row, and reject duplicate JSON members and malformed required
  fields before publishing a View page. A row degrades instead of failing its
  page for data github.com legitimately sends: labels past 32 (or without a
  usable name; a label may be a string or an object) are kept out and counted
  as `+N`, a null or absent `user` (deleted account) is shown as `ghost`, and an
  Actions job may omit `steps`, `labels` or `html_url`. Guests cut row
  `label`/`description` to 1,024 bytes and `tooltip`/field values to 4,096 on a
  character boundary, because the host rejects a whole effect batch for one
  over-limit field. These stay strict on purpose: `https://` URLs (link
  activation policy), required `draft`/`display_title`, the Actions
  `run_attempt` match (#296 requires rejecting another attempt's response), and
  GitHub Enterprise Server is out of scope for the first release.
- The repository read path owns one page-body bound (#349):
  `kMaximumRepositoryPageBodyBytes` in `GhRepositoryRead.h` equals the strict
  parser's `kMaximumInputBytes` (1 MiB), because there is no streaming parser.
  `CGhRepositoryReader` parses the 200 body in place; the parser itself refuses
  an over-limit body as `InputTooLarge` before building any DOM, and the reader
  maps every parser resource diagnostic (`InputTooLarge`,
  `MaximumDepth/Nodes/StringLength/KeyLengthExceeded`) to `OutputLimitExceeded`
  while syntax errors stay `InvalidJson`. (`MaximumStringLengthExceeded` cannot
  occur here: a string over 1 Mi UTF-16 units does not fit in a 1 MiB body. It
  is mapped so the switch stays exhaustive.) The `gh api --include` capture is
  bounded at body limit + a 64 KiB header allowance
  (`kMaximumRepositoryReadOutputBytes`, shared by the credential path and
  `CGhToolPolicy::ReadRepository`), and a
  process `OutputLimitExceeded` is typed through instead of degrading to
  `Failed`. The executor adds no second size check: a `Succeeded` body is
  already within the bound, so a resource-limit refusal inside
  `ProjectRepositoryPage` is unreachable and the projection keeps returning
  `std::optional<std::string>`. Each page is parsed exactly once (#364):
  the response carries the validating parse's DOM on `GhRepositoryResponse`,
  the executor's `Page` stores it next to the body, and `Publish` hands it
  to `ProjectRepositoryPageDocument` - the body `ProjectRepositoryPage`
  parses then lands on the same implementation, so output stays
  byte-identical and a second publish of one page (two reads sharing a
  cache key) is what reparses the kept body.
- Transient memory of that path, measured 2026-10-19 in Debug with a
  per-thread `_CrtSetAllocHook`
  (`GhPageProjection.OnePageProjectionPeaksUnderAMeasuredHeapCeiling`). The
  scheduler's 64 account lanes are queues, not threads: every `gh` read runs
  on the executor's single worker, and every projection runs under its state
  mutex when a completion is taken, so a Control process holds at most one
  read parse and one projection at a time. On a page just under 1 MiB, an
  `issues` list still peaks inside the one parse at 7,995,694 B (7.65x body);
  that DOM now travels with the response and the projection adds only
  1,995,287 B (1.91x) on top of it. An `issue` whose body string fills the
  page parses at 4,258,096 B and adds 3,791,188 B (3.63x) while serializing,
  because the consumed source DOM is released before the output grows. The
  test's ceilings fail a projection that reparses the body or keeps both
  trees. Worst case per Control process: the read's capture is freed before
  the projection runs, so the resident peak is the projection phase - envelope
  body 1,048,576 + live `issues` DOM 7,995,694 + added 1,995,287 = 11,039,557 B
  - plus the body-only page cache (`MaximumCachedPages()` 8 x 1,048,576
  = 8,388,608) = 19,428,165 B, about 18.5 MiB.
  The credential fake records the timeout and both capture bounds it is
  given, and `GhRepositoryRead.LaunchesTheReadAtThePageBodyPlusHeaderCaptureBound`
  pins the exact 1,114,112 B bound on the live reader path.
- A schema-2 tree page's `revision` is the provider's version of ONE parent's
  listing: the first page and every page appended through its cursors publish
  the same value, on success and on failure, and a later listing may keep or
  raise it. Guests publish a page-independent constant (never the page number
  or the workspace revision): invalidation already fences a stale page by
  ticket, and offset pages carry no data version. On append the host drops an
  item that repeats a retained direct child of the same parent (offset-shift
  duplicate, #351); in-page duplicates, ids retained under another parent and
  ancestor/cyclic ids still fail the page atomically.

- `README.md`, `senp.json`, `LICENSE`, and complete SHA-256 coverage are
  mandatory. `module/extension.wasm` is mandatory only when `runtime` is
  declared; declarative language/grammar and host-View packages contain no
  executable code.
- Built-ins are integrity-pinned; publisher trust is signature-based; unsigned
  developer packages start disabled.
- Verification and extraction consume one bounded in-memory archive snapshot;
  package bytes are never reopened after their digest and trust decision. An
  installed listing re-reads every allowed payload file, requires exact
  checksum coverage and directory shape, rejects reparse points, and recomputes
  each SHA-256 before publishing contributions. A window start may reuse the
  recorded output of such a listing while the store's files are unchanged by
  path, size and write time (see the installed listings cache below).
- Archive and package-store hygiene (#353, #342, #362): every ZIP entry is read
  through `declared + 1` bytes and must match its declared size exactly (zip
  5.1.1 does not bound Deflate output), so the declared-size expanded budget
  also bounds the bytes actually read. Exact duplicate entry names are caught by comparing the EOCD
  entry count with what the reader indexed (zip 5.1.1 folds them); ZIP64 is
  rejected. Windows device names (`CON`, `NUL`, `COM0-9`, `LPT0-9`, superscript
  digits, any extension) and trailing dot/space are rejected in entry path
  components, and device names also in package ids (`valid_package_id`; other
  identifiers keep `valid_identifier`). Temporary names carry a per-process
  counter next to the pid and clock.
- Mutators (install, built-in uninstall, set-enabled) serialize across
  processes on `<root>/.senp-root.lock` via `File::try_lock`, polling with
  backoff for at most 10 s and then failing with the typed `Busy` code; readers
  never take it. Under that lock an install whose existing `content/<sha>` fails
  verification renames it aside, publishes the staged verified content and
  removes the quarantine best-effort; a failed rename is `PublicationFailed`.
- `sakura-senp-tool list` emits JSON Lines: one complete JSON object per
  package, `kind:"installed"` or `kind:"invalid"`. A failure confined to
  one profile state entry becomes an invalid row carrying the `SenpError`
  code; root-level failures still fail the command. Each line stays within the
  C++ decoder per-document budget (1 MiB, 65,536 nodes; an over-budget row is
  emitted as invalid instead), and the whole stdout stays within
  `kMaximumToolOutputBytes` (4 MiB; the producer fails with `OutputTooLarge`
  rather than emitting a partial listing). C++ decodes each line independently:
  an invalid or undecodable line becomes a descriptor with `invalidCode` set
  (never enabled, no contributions, no runtime; `invalidCode`/
  `invalidMessage` are untranslated tool tokens -- the Extensions View
  localizes only the status label), and `ReadPipeBounded` records
  overflow so a truncated stream is a typed failure, never parsed.
  `README.md` stays mandatory, UTF-8, checksum-covered package validation but
  left the listing (#356): the future details editor reads it on demand.
- `Start()` reconciles every built-in once per call: one failing install no
  longer stops the loop, failures are collected into the snapshot diagnostic as
  `ReadyWithDiagnostics` naming the failed ids, and a later Start retries
  exactly those ids instead of answering `AlreadyReady` while they exist.
  `LoadBuiltInCatalog` stays all-or-nothing: an embedded package failing
  inspection is a build defect, not a per-package degradation.
- `Start()` is on every editor window's startup path, so its tool runs overlap
  (#413): the ten `inspect-builtin` runs go out together, and the `list` /
  `list-uninstalled` pair is read beside them (`ReadInstalledListings`) and
  adopted afterwards (`AdoptInstalledListings`). Results are still judged in
  table order and every run is joined before `Start()` returns. An injected
  `runTool` / `embeddedResource` hook is driven one call at a time in the old
  order. `CSenpLanguageService` loads grammars the same way and adopts them in
  declaration order. Serial, these cost about 300 ms + 90 ms per window.
- The built-in catalog is cached in `<installRoot>/builtin-catalog.cache` (owner
  decision, #413): an `inspect-builtin` result depends only on this executable,
  the tool and the embedded archives, so the record is keyed by the size and
  write time of `sakura.exe` and `sakura-senp-tool.exe` plus every embedded
  archive hash, and a start under the same key spawns no inspection. A record
  under another key, a cut record or one whose entry does not decode to the
  table id with the embedded archive digest is ignored and rewritten (temp file
  + rename). It carries the same trust as the rest of the install root: no
  defence against a same-user writer. Injected hooks never read or write it.
- The `list` / `list-uninstalled` output is cached in
  `<installRoot>/installed-listings.cache` (owner decision, #413). The key
  names the tool (size and write time), the install root, and the relative
  path, size and write time of every file and directory under `profiles/`,
  `uninstalled/` and `content/` (`detail::InstalledStoreStamp`). `Start()`
  replays the recorded output through the unchanged `AdoptInstalledListings`
  parser when the key matches; any install, enable, uninstall or hand edit of
  the store is another key and runs the tool. `ReloadInstalled()` always runs
  the tool and refreshes the record, and a record is written only when both
  runs completed and the key is the same before and after them. A store that
  holds a link, junction or anything else that is not a file or directory has
  no key, so the tool still refuses it itself. **What this gives up:** on a
  cache hit the per-window re-read that recomputes each payload SHA-256 does
  not run, so an in-place change that preserves a file's size and write time
  is not noticed by that start. The Wasm module is unaffected (the host
  re-checks its digest when it loads it); declarative payload files are
  covered by size and write time only until the next reload, store change or
  tool update. An injected `runTool` hook never reads or writes the record.
- Runtime descriptors carry the validated lowercase SHA-256 for
  `module/extension.wasm`. The host reads the module once into a bounded byte
  vector, compares that digest, and gives those same bytes to Wasmtime. A path
  checked by management is therefore not reopened directly by the runtime
  engine. The installed checksum document is integrity evidence, not a separate
  authenticated trust anchor against a same-user attacker who can rewrite both
  payload and metadata; do not claim stronger same-user tamper resistance until
  authenticated installed metadata or filesystem ACL ownership is defined.
- `kBuiltInResources` declares whether each embedded package is installed by
  default. Startup reconciles missing or outdated default packages, and
  outdated installed offered packages, before the runtime starts. Reinstallation preserves a user's disabled state for the same
  trust class; a product update must never silently re-enable that extension.
  An explicit built-in uninstall publishes a profile tombstone before removing
  the active profile state. Startup must honor that tombstone across product
  updates, while explicit reinstall clears it. Embedded package resources and
  immutable content cache remain available for an offline reinstall.
  Only an explicit `install-builtin` clears the tombstone: a developer or
  publisher install of a tombstoned id leaves it in place (#362). Non-built-in
  installed packages and `kind:"invalid"` listing rows are removed with
  `uninstall <root> <state-name.json>`: the identity is the `profiles/` state
  file name (`<id>.json` installed, the row's `state` field when invalid),
  never an unprovable manifest id. It writes no tombstone — tombstones exist
  only to block built-in auto-install — and content cache GC stays a separate
  concern. Non-built-in enable/disable goes through `set-enabled`, and startup
  only treats a built-in as current when the installed copy also carries
  built-in trust.
- The package authority grants `tools.github.repository.read` only to an
  installed, enabled, valid, schema-2, compatible package — trust class does
  not matter (#362 KEEP decision): an enabled developer package is the
  development path for GitHub-reading extensions, matching VS Code where any
  installed extension may request GitHub access. A disabled, invalid,
  incompatible, or not-installed package receives nothing; a window's
  composition exclusion is separate from grants and still blocks activation.
- Because a missing default package is installed whenever the profile lacks it,
  flipping a built-in to installed-by-default reaches existing profiles on
  their first window after the update, not only fresh profiles. The GitHub
  Pull Requests and GitHub Actions packages were offered until 2026-10-17 and
  are installed by default since, on the owner's decision (#337). A profile
  where the user uninstalled one keeps it uninstalled through its tombstone.
  **Recorded divergence:** VS Code bundles neither extension; a user installs
  both from the Marketplace. SENP has no gallery, so default installation
  replaces that step. The divergence is the default only: the Views, command
  IDs and upstream View identifiers are unchanged. A profile without a GitHub
  connection sees the failed read as a Retry row whose executor token
  (`tool-unavailable`, ...) is localized by the tree view's exact-match token
  table while the wire token itself is unchanged, never placeholder data.
- Declarative `languages` and `grammars` use the VS Code contribution shape and
  are loaded in-process by `ISenpLanguageService`. Package management chooses
  enabled assets; the language service selects a grammar; the TextMate engine
  tokenizes; the Editor and theme service own final presentation. Language
  association follows VS Code `getAssociationByPath`: the tiers are
  `filenames` > `filenamePatterns` > `extensions` > `firstLine`, `firstLine`
  applies only when no path tier matched, and within a tier the longest match
  wins. A `filenamePatterns` entry containing `/` is matched against the
  `/`-normalised full path; any other pattern sees only the basename. In the
  glob, `*` stays inside one segment, `?` matches one non-`/` character, and
  `**` is special only as a whole segment (leading `**/` also matches zero
  segments, trailing `/**` also matches the bare prefix). **Recorded
  divergence:** VS Code's glob expands `{a,b}` and `[...]`; this matcher has no
  brace or class syntax and treats `{` and `[` as literal characters. Manifest
  validation admits them and no built-in pattern uses them, so such a pattern
  never matches the files VS Code would match and the file falls through to the
  extension tier. **Recorded divergence:** equal scores resolve by the sorted
  (language id, extension id) registration order; VS Code's
  last-registered-wins has no equivalent across separately installed packages.
- Declarative `viewsContainers.activitybar` and `views` entries may select only
  product-owned host providers from integrity-pinned built-ins. The package owns
  the stable ViewContainer/View existence and metadata; the host retains Git,
  workspace activation, HWND drawing, focus, and accessibility authority.
  The current native page pool accepts this batch only during window startup,
  so enable/uninstall changes apply to the next window.
- An Activity Bar ViewContainer icon is either a bounded `$(codicon-name)`
  ThemeIcon or, as in VS Code, a package-relative image path (`.svg`/`.png`,
  at most 260 bytes of `[A-Za-z0-9._-]` segments, no empty, `.` or `..`
  segment, so no absolute, drive, URL or traversal form). Rust manifest
  validation and `WorkbenchContributionRegistry::ContainerIconName` apply the
  same rule; the path reaches the Activity Bar verbatim.
- Recorded SENP divergence: the host never reads that image from the package.
  The native Activity Bar has no safe SVG extension-asset renderer, so a path
  draws only when it names an entry of the compiled-in vocabulary (today the
  GitHub Actions `resources/icons/light/explorer.svg`, see
  `../workbench/icons/CLAUDE.md`), as the single-colour mask VS Code paints in
  the Activity Bar foreground. Any other path draws the label's initial tile,
  the fallback of an unknown codicon, rather than a substituted glyph.
- Tree item icons follow the same boundary. `TreeItem.icon` may name an
  upstream-relative image path, but only a path in the host's compiled-in
  vocabulary draws (today the GitHub Actions status icons, see
  `../workbench/tree/CLAUDE.md`); the package's own files are never read and an
  unknown path draws nothing.
- ZIP paths, counts, sizes, compression ratio, UTF-8, JSON members, ABI,
  capabilities, activation events, and contribution identifiers fail closed.
- No WASI linker is attached in ABI v1. Runtime memory, fuel, elapsed time, IPC
  frames, queue depth, and cached results remain bounded.
- Every host and helper process inherits only its declared standard-stream
  handles and is assigned atomically at creation to a kill-on-close job. Each
  has explicit timeout and cleanup ownership. Paint and input paths never wait
  for the host.
- All three launchers configure that job through one helper,
  `senp::ConfigureChildJob` (`SenpChildJob.h` / `SenpChildJob.cpp`), which sets
  and then reads back every limit: kill-on-close, active-process 1,
  die-on-unhandled-exception and the full basic UI restriction set (the
  children are console helpers created with `CREATE_NO_WINDOW`; none needs a
  desktop, USER32 handles, global atoms, the clipboard or display settings).
  Any API failure or read-back mismatch is a launch failure, so no unbounded
  child may run. The memory cap differs per child: both host protocols get
  `kExtensionHostJobLimits` = 512 MiB (#340 parity), and `RunToolImpl` gets
  `kPackageToolJobLimits` = 256 MiB, sized from the tool's bounded worst
  case: install holds the 64 MiB archive snapshot, its 64 MiB of verified
  entries and the re-read of the staged copy at once. With a 62 MiB
  incompressible package (the largest the limits admit) install and
  same-digest repair peaked at 187 MiB committed, verify at 125 MiB and list
  at 63 MiB (measured 2026-10-18 under a real 256 MiB job). Raising an archive
  or expansion limit requires re-measuring this cap. A job memory kill is a
  host failure like any other: a v2 host's owner terminal has no automatic
  restart, while a v1 host follows the crash policy below - restarted until
  the third crash inside five minutes retires it
  (`SenpRuntimeProcess.V1HostOverJobMemoryCapIsRetiredWithDiagnostic` drives
  all three job kills).
- All three launchers (v1 `HostProcess::Open`, v2 `HostConnection::Open`,
  `RunToolImpl`) share one launch-environment contract through
  `senp::detail::BuildSenpChildLaunchConfig` in `SenpChildJob.cpp`: the child's
  working directory is the executable's own directory (never the editor's cwd,
  which can be a UNC path), and its environment is the explicit
  `kSenpChildEnvironmentNames` allowlist -- `SystemRoot` and `windir` only --
  built by `platform::process::BuildAllowlistedEnvironmentBlock` and passed
  with `CREATE_UNICODE_ENVIRONMENT`. Neither executable reads any other
  variable; `GH_TOKEN`, `AWS_*` and the rest of the editor environment never
  reach the child. Verified empirically 2026-10-18: the real host and tool
  start and answer correctly under this two-name environment
  (`tools/verify-senp-runtime.py --offline` passes, also with
  `GH_TOKEN=dummy-marker` exported). Adding a name to the allowlist requires a
  recorded startup failure that proves the need.
- The v1 host handshake and decorations reply are strict JSON decoded by
  `senp::detail::AcceptExtensionHello` (exactly `type=="hello"`,
  `protocol==1`, `abi=="sakura:senp/extension@1.0.0"`) and
  `senp::detail::ParseDecorationSlots` in `SenpRuntimeService.cpp`; a
  rejected reply takes the same `false` path a missing reply takes. v1 reads
  through `ReadExactTimed`, a bounded `PeekNamedPipe` poll: its anonymous
  `CreatePipe` pipes do not support overlapped I/O, the loop is capped by
  `kProtocolTimeoutMilliseconds`, runs only on the v1 worker thread, and
  checks host exit every iteration.
- The v1 decoration worker (#347/#348/#350/#364) keeps explicit bounds and
  terminals rather than count-only buckets:
  - **VS Code's crash policy, per extension identity.** A host whose
    `Open` or `Decorate` exchange fails is counted as a crash against its
    `(id, modulePath, moduleSha256)` identity under the injected
    `SenpRuntimeHooks::clock`, closed, and the cache invalidated like a
    host-set diff. Fewer than three crashes inside
    `kExtensionHostCrashWindow` (5 minutes, pruned by age like VS Code's
    `ExtensionHostCrashTracker`) leaves the identity restartable: the
    worker wakes on `m_retryPending` and reopens it at a later boundary,
    never in a tight loop inside one pass. The third crash retires the
    identity: it stays closed while still desired, and the snapshot
    diagnostic names it with VS Code's message shape ("terminated
    unexpectedly 3 times within the last 5 minutes"). Removing or
    changing the package identity erases its crash history, retirement
    record, and diagnostic. The one recorded difference from VS Code is
    scope: VS Code tracks one host serving many extensions, while a v1
    host here is one extension's process, so the window and limit apply
    per identity.
  - **Rejections are results, not crashes.** `Decorate` returns the
    tri-state `EDecorateResult`: only `Failed` (transport loss or a reply
    outside the protocol) enters the crash policy. `ClassifyDecorationReply`
    returns `Rejected` for a typed `extensionRejected` error and for a
    `decorations` payload that fails validation (over `kMaximumReplySlots`,
    a `line` index outside the request, or a slot field out of range); a
    rejected request simply contributes no slots and its lines still
    complete from the surviving hosts. `extensionTrap` and any other
    error code stay `Failed`. The bundled indent extension's refusal of
    more than 10000 slots per request therefore drops that request's
    decorations without retiring the extension.
  - **Every admission reaches a terminal.** A pending-queue offer that
    would exceed `kMaximumPendingBytes` is answered with an explicit
    empty result - the same terminal an invalid line gets - because
    `nullopt` would promise a repaint nothing was queued to deliver.
  - **Byte-bounded LRU.** Pending queue 4 MiB (`kMaximumPendingBytes`),
    decoration cache 16 MiB (`kMaximumCacheBytes`). Both charge each key
    twice, because each structure holds two copies (queue + dedupe set,
    map + LRU list), plus the entry size and, for the cache, the
    decoration vector's capacity. Cache overflow evicts
    least-recently-used entries one by one; nothing is `clear()`ed on
    overflow. The entry just stored is never evicted by its own insertion,
    even when it alone exceeds the cap (many hosts each contributing a
    full reply), so its repaint always finds a value. Keys keep exact
    text (no hashing - a collision would paint another line's
    decorations), and the pending entry stores only the key: the worker
    re-derives the UTF-16 text from its recorded text offset, so the line
    text lives in one structure. A line whose UTF-8 encoding cannot
    round-trip (an unpaired surrogate or any other lossy conversion) is
    answered with an empty result at admission and never queued. A
    `static_assert` proves the longest admitted line (64 Ki UTF-16 units,
    at most 3 UTF-8 bytes each, plus the key prefix, charged twice) fits
    an empty pending queue.
  - **Batched frames, revision polling.** The worker polls
    `ISenpManagementService::Revision()` and takes `Snapshot()` only when
    it changed. Each pass drains the pending queue's front `tabSize`
    group FIFO into one `decorate` frame per live host: at most
    `kMaximumBatchLines` (64) lines, and past the first line at most
    `kMaximumBatchUnits` (10000) UTF-16 units. 10000 is also the reply
    slot bound (`kMaximumReplySlots`), so an extension emitting at most
    one slot per unit - the indent extension emits one per indent level -
    never overflows a reply because lines were grouped; a longer first
    line travels alone, exactly as it would unbatched. `static_assert`s
    prove that both a lone longest line and a full batch fit the 4 MiB
    transport frame even when every character is a control character
    escaped to six bytes, so the native side never builds a frame it
    must refuse (which would wrongly retire the host). Reply slots map
    back through the caller-assigned `line` index. Other tabSizes wait
    for the next pass.
  - **Revision-diff reconcile.** A management revision diffs the enabled
    `contributesIndentDecorations` set by identity: removed/changed
    hosts close, added/changed open, the rest keep their process. The
    cache is invalidated only when that effective set changed. The
    snapshot's `diagnostic` carries the repeated-crash reason, which the
    Extensions View folds into its diagnostic strip through the tool's
    runtime diagnostic query; the window's 500 ms timer refreshes the
    view when the diagnostic changes. Recorded divergence from VS Code:
    VS Code raises a localized notification with a "Restart Extension
    Host" action. This repository has no notification surface for the
    v1 runtime and no per-identity restart command, so the text appears
    only in that strip, in English like the neighbouring management
    diagnostics, and only one retired identity is named. A retired
    identity comes back when its package changes or the editor restarts.
  - The worker's OS dependencies sit behind constructor-injected
    `detail::SenpRuntimeHooks` (host factory, repaint callback, the crash
    clock, and the host executable path - empty means the
    `sakura-senp-host.exe` beside this executable), never a global hook.
    Fixture-gated tests launch the `test-fixtures` peer through it.
- Every SENP child goes through one launch site,
  `senp::detail::LaunchSenpChildProcess` in `SenpChildJob`: it computes the
  shared `BuildSenpChildLaunchConfig` itself (executable-directory working
  directory, `kSenpChildEnvironmentNames` allowlist block,
  `CREATE_UNICODE_ENVIRONMENT`), hands the child exactly the declared
  stdin/stdout/stderr handles through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`,
  joins the caller's job at creation through `PROC_THREAD_ATTRIBUTE_JOB_LIST`,
  and ORs the caller's own flags (CREATE_NO_WINDOW; CREATE_SUSPENDED when a
  caller must finish setup before resuming) with
  `EXTENDED_STARTUPINFO_PRESENT` whenever an attribute list exists.
  `SenpChildJob.LaunchedChildInheritsOnlyTheAllowlistedEnvironment` launches
  a real cmd.exe child through it and asserts the captured `set` output
  contains SystemRoot/windir but neither GH_TOKEN nor a unique marker. The
  child-side handles are still created NON-inheritable in all three
  launchers; the launch function sets `HANDLE_FLAG_INHERIT` only for the
  duration of the call (restoring the exact prior flag state afterwards) and
  the launcher closes the child-side handles immediately after it returns,
  on success and failure. The former list-less `bInheritHandles=TRUE` callers in the same
  process are closed too: `CPropComPlugin.cpp` needs no child handles and now
  passes `bInheritHandles=FALSE` (clearing `STARTF_USESTDHANDLES` from the
  inherited STARTUPINFO), while `CEditView_ExecCmd.cpp` and
  `CViewCommander_TagJump.cpp` launch through
  `platform::process::InheritedHandleList`, which hands the child exactly the
  declared std handles through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`. A
  concurrent CreateProcessW inside the brief inheritable window therefore no
  longer picks the SENP handles up (#344, #364). Residual risk: any *future*
  list-less `bInheritHandles=TRUE` caller in the process would reopen the
  same race; the helper exists so new launchers have no reason to add one.
  `SenpChildJob.ChildHandlesReportNoInheritFlagUntilEnabledForLaunch` pins
  only the helper half (flag absent, then set). No test observes the
  `SECURITY_ATTRIBUTES` each launcher creates its handles with; that half is
  review-only, so a launcher that went back to inheritable creation would
  not fail a test.


## Bounded text resource storage (U05, #296)

`SenpTextResourceStore` is a single broker-thread, memory-only owner. Its exact
scope is profile, extension ID, package digest, grant, owner/workspace/account
generation and immutable resource revision. The broker must also prove that the
grant is currently live before every call. Opaque handles are identities, not
bearer credentials; a Wasm label must never reconstruct authorization.

`CSenpToolGrants` is the Control-owned authorization gate behind that live-grant
check. Issuance starts from an OS-observed IPC session ID and peer PID and asks a
trusted package authority for the enabled extension digest, management revision,
and approved capabilities. It never promotes Editor-supplied owner fields into
authority. Every use rechecks the connection, complete owner scope, expiry, and
current trusted authority. Session loss, owner replacement, profile shutdown,
and broker shutdown have explicit revocation paths. The 256-record registry
limit, the 16-record per-connection quota (`MaximumGrantsPerConnection()`, sized
at the four runtime owners a window composes times the capabilities one owner
can hold, so no single editor can starve every other), and the five-minute
lifetime bound abandoned grants.

The broker session tracks grant lifecycle, not only live grants. A grant id the
session minted but the registry no longer holds (pruned after expiry, or
revoked) must answer `Expired` so the editor re-issues; an id it never minted
stays `Unauthorized`. The minted-id history is bounded to the most recent
`4 * MaximumTrackedGrants()` ids; an evicted id falls back to `Unauthorized`, which the
editor treats exactly like `Expired` (forget + re-issue). The session keeps only
live records and drops expired ones before the tracked-grant cap check, so one
connection can renew indefinitely while `MaximumGrantsPerConnection()`
concurrently live grants still answer `ResourceExhausted` for that connection
only. Destruction cancels by connection, not
by remembered scope: one `CancelConnection` tears down every executor scope the
connection ever created, because an owner identity is reissued on every
workspace-revision or account change and remembering each would grow without
bound. On the executor side the global `MaximumScopes()` cap likewise bounds
live scopes only: a scope state holding no reads, pending completions,
resources or logs is idle and is reclaimed before a new scope is refused.
That reclaim is only a backstop. The explicit release is `RetireOwner`
(operation 9): when the editor retires an owner identity it sends one
grant-free request whose authority is the connection itself - the broker
builds the scope only from the OS-observed session and peer PID plus the
request's profile and owner, so a peer can only ever release its own
connection's scope. The broker then drops the session's records for that
scope (keeping the minted-id history, so a late request still answers
`Expired`), revokes that owner's grants for that connection only through
`CSenpToolGrantSession::RevokeOwner` - never the registry-wide
`CSenpToolGrants::RevokeOwner`, which would take another window's identical
owner identity with it - and calls `ISenpToolExecutor::ReleaseScope`, which
terminates the scope's reads, pending completions, resources, log reads and
queued/running log jobs before erasing it. The operation is idempotent. On a
mixed build an older Control refuses the unknown operation with a
session-preserving Error frame, so the editor keeps the connection and the
scope is released at connection close, exactly as before `RetireOwner`
existed (#354).
Issue, validate, and remaining-lifetime reads all share one injectable clock so
tests drive expiry without sleeping. T03 adds the provider policy; this
registry alone cannot construct an executable, argv, environment, or network
request.

`CGhToolPolicy` is the next closed boundary. It discovers `gh.exe` first from
the per-machine install location (`SHGetKnownFolderPath(FOLDERID_ProgramFiles)`
+ `GitHub CLI\gh.exe` — the `ProgramFiles` environment variable is never
trusted) and then through absolute PATH entries, and the probe reports which
source won (`GhToolDiscovery`). Before the version probe runs, the resolved
file must carry a valid embedded Authenticode signature whose leaf signer
subject organization is exactly `GitHub, Inc.`: `WinVerifyTrust` runs with
`WTD_UI_NONE`, `WTD_REVOKE_NONE` and `WTD_CACHE_ONLY_URL_RETRIEVAL` so
verification cannot hang offline, through the
`platform::security::VerifiedSignerOrganization` primitive behind the
`IGhToolPlatform::VerifyExecutableTrust` seam. A self-built or
third-party-repackaged unsigned `gh` (Scoop and Chocolatey shims included;
the user docs say so), and a binary signed by any other
publisher, is refused as `UntrustedExecutable` and surfaces like the other
unavailable states — this is the credential-forwarding boundary, so the
rejected binary receives no invocation at all, version probe included. The
trust decision is bound to the canonical resolved path recorded in the probe
and holds for every later call that consumes that probe. The organization
match is case-sensitive. The file is read once, at probe time; replacing it
at the same path afterwards is not re-verified. A Program Files install needs
administrator rights to replace. A PATH-discovered copy in a user-writable
directory does not, and that window is accepted residual risk, because a
process that can write there already runs as the user. The editor-side
`workbench/account/GhCommandRunner` applies the same publisher gate through
the shared `platform::security::VerifyGitHubCliTrust` primitive behind its
injected `detail::GhExecutableGate` seam: a resolved gh.exe that fails the
signature or organization check is refused as `Unavailable` and receives no
invocation at all, even though the fixed `gh auth status --json hosts` query
forwards no token. Accounts does not check the CLI version.
`CGhToolPolicy` accepts GitHub CLI 2.93.0 or later. New versions must still pass
the same publisher, identity and response checks.
It constructs either `--version` or one fixed `gh api --method GET --include`
invocation. Repository identity and path segments are validated separately;
extensions never provide flags, cwd, stdin, headers, executable paths, or
environment values. `GhAmbientEnvironmentRemovals()` in `GhToolPolicy` is the
single owner of the ambient-name scrub list every gh child applies: GitHub
tokens, host/repository selectors, debug, pager, browser, editor, forced-TTY,
socket, config-directory and colour routing, plus inherited git configuration
(`GIT_DIR`, `GIT_CONFIG*` and friends; removing `GIT_CONFIG_COUNT` neutralizes
the `GIT_CONFIG_KEY/VALUE_<n>` pairs git reads only under it). The
policy/read, connection-lifecycle and login-session invocation builders all
use it, subtracting the names each invocation overrides itself via
`GhAmbientEnvironmentRemovalsExcept`, because the bounded runner rejects a
request that both overrides and removes one name. A repository read whose
request hostname is not the authenticated account's own host (ordinal
case-insensitive, after remote parsing lowercases it) is refused as
`InvalidRequest`: `CSenpGitHubToolExecutor::StartRead` fails fast so the guest
sees the refusal synchronously, and `CGhRepositoryReader::Read` enforces the
same comparison before `PrepareRepositoryRead`, the boundary that actually
launches gh — matching the check the job-log path already made. The shared
ordinal comparison lives in `GhText.h` (`EqualsInsensitive`); do not add
file-local copies again. `CGhConnectionLifecycle` owns the
T04 account candidate. An initial snapshot stays Unknown until a complete
`gh auth status --json hosts` check proves authentication is absent. The
selected account is pinned to an explicit profile config directory; its token
travels only through native private pipes and a scrubbed child environment.
The `gh auth token` invocation marks its standard output sensitive, so the
bounded runner captures it into one preallocated buffer, zeroes every buffer
that held the bytes (including the result's on destruction), and
`CWindowsGhToolPlatform::Run` moves the buffer into the outcome instead of
copying it. The lifecycle takes that buffer under a guard before it checks
the run's status, so a timed-out or truncated run scrubs its partial output
too, and `ParseToken` scrubs the buffer it is handed. The child
environment block itself is built in a single final-size allocation so no
reallocation frees an unscrubbed buffer that already holds `GH_TOKEN`.
The candidate becomes Connected only after the fixed `user` endpoint reports
the same login. Timeout, malformed output, and candidate failure preserve an
existing usable account. Replacement, confirmed reauthentication, disconnect,
and close revoke retained credential leases and every profile grant. A late
candidate cannot cross the connection epoch. A successful re-check of the same
login is still a revocation: it replaces the credential and bumps the account
generation, so grants and executor work admitted under the old generation must
not survive it any more than an account swap's would
(`GhConnectionLifecycle.ASuccessfulRecheckOfTheSameLoginStillRevokesTheOldAccount`).
Every revocation path also reports the profile and the now-current account
generation (zero once no account remains) to an `IGhAccountRevocationSink`
after the lifecycle mutex is released; the control composition binds that sink
to the executor's `RevokeAccount`, which releases exactly the scopes of the
superseded generations so no queued or running `gh` work keeps using a revoked
lease. Because the call is made outside the mutex, a revocation that loses a
race with a newer adoption, or two revocations delivered out of order, can also
release scopes of the generation that is current by then. That error is
fail-closed and matches the grant layer, whose `RevokeProfile` already drops
every grant of the profile whatever its generation: the editor re-issues, and
work of a superseded generation is never kept. T06 adds bounded query and
HTTP-envelope parsing. Do not widen either policy into a generic command
runner.

`CGhLoginSession` owns T05's UI-neutral web-login model. It launches only the
measured `gh auth login --hostname <host> --web --skip-ssh-key` shape with an
explicit profile configuration directory, closed stdin, a five-minute deadline,
bounded output, and the process runner's kill-on-close job. The bounded output
observer publishes device-code and URL text while the process is active; control
bytes or observer failure terminate as UnsupportedInteractiveFlow. Exit zero is
only a candidate: T04 must still re-enumerate and verify the account identity
before the session reports success. Cancel, timeout, UI close, disconnect and
every process failure publish explicit terminals. Disconnect revokes Sakura's
credential lease and grants but never runs `gh auth logout`; the presentation
must disclose that shared gh authentication remains and show the CLI-reported
credential storage source. The session is not composed in production yet;
whoever composes it must call its `Disconnect`/`Close` from the lifecycle's
Disconnect/Close so a running `gh auth login` cannot outlive the account state
it answers for.

`CGhRepositoryReader` owns T06's one-page response boundary. Query names come
from a closed allowlist, values are percent-encoded, numeric page controls are
bounded, and conditional requests accept only a validated entity tag. The
reader executes the policy-built argv only through a T04 authenticated lease.
It parses the bounded `gh api --include` output as one HTTP envelope, never
follows a Link URL, and exposes only a validated next-page number. A 200 body
must have GitHub JSON content type, strict UTF-8 JSON, and an object or array
root. 304, 401, 403 and 404 remain distinct even when gh exits nonzero; malformed
headers, duplicate relevant headers, scalar JSON, and process terminals fail
closed without publishing a body. Retry-After accepts delta-seconds (bounded at
one day) or an RFC 9110 IMF-fixdate, which is stored as an absolute instant via
the shared `platform::request::ParseHttpDate` and cooled down exactly like an
X-RateLimit-Reset timestamp; any other value still invalidates the envelope.
The completion envelope publishes the validated entity tag verbatim as an
escaped JSON string (no character dropping, no truncation), so the guest can
send the same value back as the `etag` argument. Endpoint-specific DTO fields
remain owned by the extension SDK stages after T06.

`CGhReadScheduler` owns T07's Control-wide read admission. Its resource key
includes profile, account generation, host, repository identity, endpoint and
canonical query, while excluding the conditional ETag from single-flight
identity. It permits one running read per account lane, admits at most 64 live
resources and 256 subscriptions, and chooses the oldest eligible queue entry.
Hidden subscribers never create polling work. Visible list and active leases
poll no faster than 60 and 15 seconds respectively. A typed 429 or rate-limited
403 installs the bounded host/account cooldown; an ordinary 403 does not.
Removing the last visible subscriber signals the shared stop event, but the
dispatch remains the broker's cleanup responsibility until `Complete`. Close
has the same contract. Never publish a delayed completion from a cancelled
cycle or use profile/account/repository results across another scope.

`CGhLogResource` owns T08's selected-job transfer. It creates only the closed
`gh api --hostname <host> --method GET` job-log request and executes it through
the verified account credential. The token remains in that credential, while
the CLI-internal short-lived redirect URL never enters the resource, result or
diagnostics. Stream stdout into `SenpTextResourceStore` with a 120-second,
32-MiB stdout and 64-KiB stderr bound. Complete, partial failure, cancellation,
timeout and limit exhaustion are distinct terminals. An RAII completion guard
must finish every created resource on all returns and exceptions. Do not infer
whether a 404 means pending generation, missing permission or deletion; expose
the ambiguous `UnavailableOrNotFound` terminal.

`CGhRepositorySelection` owns E01's workspace-to-GitHub repository snapshot.
It consumes the immutable workspace context rather than SCM HWND or refresh
state and performs only fixed passive `rev-parse` and `remote --verbose` Git
reads. File roots and repository roots are canonicalized independently;
duplicate workspace roots inside one repository retain their root identities
but share one repository candidate. Fork and upstream remotes remain separate
choices, and neither `origin` nor `upstream` has implicit priority. Only a
literal GitHub SSH hostname is resolved: an SSH alias remains a typed choice
that requires explicit host resolution. Empty workspaces, unsupported roots,
no repository, multiple roots, remote removal, and stale workspace generations
must remain observable rather than becoming an empty GitHub view.

The built-in GitHub Issues guest owns E03's endpoint-specific issue and comment
DTOs. An Issue row keeps the database ID and repository Issue number as separate
identity fields. Selection opens `github-issue:<number>` and reads only
`issues/{number}`; expansion pages `issues/{number}/comments`; a comment document
uses its database ID with `issues/comments/{id}`. The guest never embeds a body
in command arguments. It validates the 256-KiB SENP completion envelope, 240-KiB
body bound, required HTTPS URLs and timestamps before publishing. Null Issue
bodies, empty comments, empty pages, partial pages and failed reads are distinct
terminal presentations.

The same guest owns E04's separate pull-request DTOs and `pr:github` tree.
Pull-request identities use `pull:<database-id>:<number>` and must never collide
with Issue identities. List and detail reads use only `pulls` and
`pulls/{number}` in the repository selected by the native broker; ordinary
conversation comments use that repository's `issues/{number}/comments` path.
Base and head repository, branch, and commit values are bounded display metadata.
A head in another fork never changes the selected repository or authorizes an
implicit read from that fork. Draft, closed-unmerged, and merged states remain
distinct in tree and document publication.

The separate Actions guest owns Workflow, Run and Attempt identities. Wrapped
list responses contain `body.workflows` or `body.workflow_runs`, not a bare
array. A run retains its workflow ID, database ID and attempt number. The run
row's ID includes the attempt it was read at, so its jobs and its "Previous
attempts" never silently switch to a later rerun. Current Branch requires a single verified repository branch;
detached, unavailable and ambiguous selections are explicit terminal states.
No run status or null conclusion may be promoted to success. The upstream
`github-actions.workflow.run.open` command deliberately opens a native read-only
attempt document here, as requested for this platform's in-app Actions reading
workflow; upstream opens the browser. The command and View identifiers remain
upstream identifiers. Production workspace events and packaging are R01 gates.

Push detection (#297). `workspaceChanged` carries each repository's `ahead`
(WIT `u32`, both codecs reject larger values). `CEditWnd` publishes it from the
SCM model's `HEAD` ahead count, 0 without an upstream, and a changed count is a
new snapshot. Upstream's Actions extension refreshes CURRENT BRANCH when the
HEAD name changes or when `HEAD.ahead` falls below its recorded value. It
records that value only when it refreshes, so the ordinary
commit-then-push sequence (0, 1, 0) never compares lower and the push is
missed, although its code comment says a changed ahead count "indicates a push".
**Documented divergence:** the guest records `ahead` on every observation, so
any drop invalidates CURRENT BRANCH only; a rise, like a commit upstream, does
nothing. A branch change that also lowers the count is one invalidation, and a
new scope forgets the count. This is the upstream rule applied as its comment
describes, not an extra trigger.

E06 job and step projection uses the database Job ID and each Step's job-scoped
number. A matrix display name is never an identity. The selected Run/Attempt
pair is embedded in the job resource and checked on every list/detail/step
completion. Null runner assignments, absent timestamps, empty steps, unknown
states and absent conclusions remain distinct from success. GitHub can return
skipped jobs without runners or steps; do not reject those valid responses.
The platform-only `sakura.githubActions.openJobDetails` command opens the native
summary and Step table; upstream has no corresponding native summary command,
and the upstream log command must retain its separate log meaning. That command
is upstream's own `github-actions.workflow.logs`, "View job logs", an inline
`view/item/context` action on a job row whose contextValue contains `job` and
`completed` (#297). It receives the job row's ID in place of the job node and
opens the log as a native text document; there is no Log row. Upstream's
`github-actions.step.logs` is omitted: it opens the same job log scrolled to a
step, and a text document has no step-anchored reveal contract here, so a step
row carries no action rather than a look-alike that ignores the step. The log
reads through the `jobLog` tool operation, not through
a repository path, and the extension never holds the bytes: the tool writes them
into the Control text resource store and answers `{"resource","bytes","log"}`,
which the extension turns into a text-resource section. A tree item naming a
command the View did not register rejects the whole page, so a new command must
reach `senp.json` before any item may carry it. The section is published only
once a real handle exists, because the reader starts reading a text section
immediately and does not wait on its status.

Append accepts the next byte offset and at most 64 KiB. Fixed 64 KiB pages bound
one resource to 32 MiB and the Control store to 64 MiB of allocated payload pages,
including unused tails, with at most 64 resource slots. Each owner
(`profileId` + `extensionId`) may additionally hold at most 16 live resources
and 32 MiB allocated; exceeding the owner quota returns LimitReached for that
owner only and finishes the entry LimitExceeded exactly like the global path.
An entry counts toward the owner's 16 until Release/Close - Expired tombstones
still count, matching `kResources`; production never calls Expire, and
`CSenpGitHubToolExecutor::Release(ScopeState&)` releases every handle of a
revoked scope, so a restarted generation is not starved. Bytes are refunded in
`Clear` (which Expire already calls), and an owner's map node is erased once
both counters return to zero. Pages and their index grow amortized O(B);
byte-sized appends do not allocate per-chunk metadata. Every allocation
(including the owner map node) is prepared before committing bytes/counters.
Allocation exceptions leave the previous prefix intact and require the caller
to Finish and stop its producer. Every limit/failure/cancel/expiry requires
physical producer cleanup by the broker; the store never owns or retries a
process, download or timer.

Loading, Complete, Partial, Failed and Expired are separate states. A resource
limit retains its accepted prefix with LimitExceeded, without evicting another
reader. Finish is terminal; Expire erases all pages and leaves a tombstone until
Release. Close reclaims every slot and rejects all work. Owners must release
expired handles so tombstones cannot exhaust the bounded registration pool.

`SenpTextResourceDecoder` performs strict incremental UTF-8 decoding in O(B),
retaining at most three bytes. It normalizes CR/LF across chunk boundaries and
makes control, ANSI/OSC and bidi-format input inert: C1 controls, LRM/RLM,
bidi embeddings/overrides/isolates, U+061C (ARABIC LETTER MARK) and
U+2028/U+2029 are replaced with U+FFFD - the log view is a Rich Edit control
that breaks paragraphs on the two separators, so a guest could forge visible
lines otherwise (VS Code likewise treats them as unusual line terminators).
U+FEFF, zero-width characters, tag characters and U+FFFE are deliberately left
unchanged: they neither reorder nor forge lines, and rewriting them would only
corrupt legitimate text. A malformed or truncated scalar rejects the current
chunk and closes the decoder. The consumer owns text storage and indexing;
neither decoder nor store reparses earlier content.

Verify `SenpTextResource.*`, including actual 32/64 MiB allocations and every
authorization dimension. U06 owns native publication; T02/T08 still own live
grant, download and release wiring. This store alone enables no network access.

GitHub pull-request list responses can omit the conversation comment count.
Preserve that count as unknown and allow expansion; only an explicit zero is a
leaf. Detail responses require a count. Draft is independent from open/closed
state, and merged status comes from merged_at; a closed draft must remain closed.

The package preflight validates schema-2 Tree activation, capabilities and
command declarations as part of admission. Its identifier
grammar preserves upstream colon IDs without widening schema 1. Commands are
bounded package declarations, not authorization supplied by a Tree item.
Native package-authority decoding retains schema/ABI, activation, capability and
command metadata in RuntimeContribution for later window composition. Decoding
does not enable a package, publish an owner, or issue a tool grant. Both installed
and available built-in records use the same runtime-metadata decoder.

Schema 2 accepts the VS Code `contributes.menus` shape for two menus only,
`view/title` and `view/item/context`, and only the subset a native View can
present (#297). A command may carry a `$(codicon)` `icon` or a package-relative
path naming a bundled icon; a `view/title` item must
name a declared command that has one, use `group: "navigation"` (the inline
title bar; overflow `...` menus do not exist here), and place itself with
`when` clauses of the form `view == <id>` joined by `||`. Any other context-key
expression is refused rather than evaluated in part. Each View has at most
eight actions and a (command, View) pair appears once. Rust `validate_manifest`
and the native decoder apply the same rule; a menu item's command icon must be
a lower-case `$(codicon)` (`[a-z0-9-]`, the bundled glyph vocabulary) — Rust
refuses an upper-case ThemeIcon at pack/install so a package no window could
compose is never installed (#352) — and the window composition additionally
requires the named View to be declared.
Recorded divergences: upstream GitHub Actions names its refresh icon by a
package-relative `refresh.svg` pair, while the built-in package uses the
equivalent `$(refresh)` codicon because the host never reads package images.
Upstream also activates on `onCommand:` for a title click; SENP activation is
`onView:` only, so a title action reaches only the currently bound runtime and a
click before activation returns false instead of starting the extension. The
refresh action is the sanctioned trigger for the no-polling Tree rule.

A `view/item/context` item is drawn on the row, so only `group: "inline"` is
accepted (a row context menu does not exist here). Its `when` is one View clause
or none, joined by `&&` to `viewItem =~ /token/` and `viewItem == value` terms;
a row shows the action when its contextValue contains every regex token and
equals every value. Any other expression is refused. The icon may be a codicon or
a path, and the path must name an entry of the bundled vocabulary; `view/title`
still requires a codicon. Both menus apply the lower-case codicon rule at
pack/install (`valid_codicon`), and the native decoder enforces it again when
the window composes the package.
The action runs with the row's ID as its only argument. Item actions belong to
the runtime generation, not to the structural View declaration.

GitHub Actions tree divergences (#297). As upstream, a run lists its latest
attempt's jobs followed, for a rerun, by "Previous attempts", which lists every
earlier attempt oldest first. The run row's ID carries the attempt it was read
at, so a rerun arrives as a new row instead of re-pointing the old row's
children. An attempt row shows the `history` codicon rather than its own status
icon, which would cost one read per attempt before the list could show. The
run and workflow contextValues keep only the kind and `completed`: upstream's
rerun/cancel permission and pin tokens serve menus this extension does not
contribute, and inventing them would advertise actions that do not exist.

Native publication targets that retain an owner must be constructed through
the CSenpOwnerComposition publication factory. Contribution ownership allocates
the generation before invoking that synchronous factory; the caller's launch
generation is not authoritative. The factory receives the same identity as the
runtime and accepted receipt. Empty/rejected/throwing factories start no host,
and reentrant activation/close cannot interrupt the outer preparation.

- `CSenpExtensionActivation` consumes bounded authority snapshots without host
  work until a declared View requests its matching `onView:` activation. Native
  catalog/page preparations are serialized: queued admission starts at most one
  candidate per call after the current preparation finishes. Runtime Busy,
  Unsupported and Failed outcomes remain terminal until an explicit retry or
  relevant metadata/scope change; polling and repeated visibility do not retry.
  Disable/removal revokes publication; scope changes allocate a fresh owner.
  Repeated Close retains responsibility for unconfirmed process exit. This is
  window lifecycle infrastructure; declaration shells and CEditWnd scheduling
  still need their own integration before enabling schema-v2 packages.
