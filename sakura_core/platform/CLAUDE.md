# Platform services

Keep contracts independent of HWNDs, editor classes, shared memory and INI details.
Workbench and process composition depend on these contracts. Inject replaceable adapters.

- Validate unique service IDs and required dependencies before startup. Start in dependency
  order. Roll back or stop once in reverse order with an explicit result on every path.
- Use immutable profile IDs and canonical URIs. Preserve [durable comparison keys](../../docs/subsystems/platform.md#uri-comparison).
  Match the pinned Rust Unicode version, full lowercase mapping and Final_Sigma across
  MSVC and MinGW. Regenerate data and update tests together when the pin changes.
- Control alone writes durable profiles and storage. Declare scope, namespace, target
  and schema version. Use one owner or revision/CAS with replay protection. Editors
  require Hello and a complete generation-matched snapshot before exposing state.
  Never replace corrupt data with defaults or silently mint a new identity.
- [Requests](request/CLAUDE.md) share one monotonic deadline and cancellation across
  proxy resolution, credentials, transport and retries. Enforce streaming limits and
  TLS validation. Proxy Off skips lookup. Scope one-shot credentials to a typed 401/407.
- Use [BoundedProcessRunner](../../docs/subsystems/platform.md#bounded-child-processes)
  for captured tools. Limit stdio inheritance, allowlist sensitive child environments,
  verify every `gh.exe` with `VerifyGitHubCliTrust`, and zero sensitive buffers on exit.
  Kill remaining job members and join stdin on every terminal path, including root exit.

Keep contract tests deterministic, offline and UI-free. Run `sakura_uri_tests` on both
toolchains for identity changes. Exercise service rollback, idempotent migration, CAS
conflicts, replay, resnapshot and cancellation as applicable. Confirm child PIDs exit.
