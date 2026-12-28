# Profile authority and selection

## Identity

| Consumer | Validator | Accepted identity |
| --- | --- | --- |
| Control endpoint, storage and Vault | `IsCanonicalProfileAuthorityId` | Exactly 32 lowercase hex characters |
| Selected profile, including [network policy](../../config/CLAUDE.md) | `IsOpaqueUserDataProfileId` | 1–128 characters in `[A-Za-z0-9_-]`, including `default` |

Never derive identity from a path, display name, PID or legacy `-PROF` alias.
Use the shared predicates. Requiring a hex ID for the Default profile rejects it.

## Control and durable state

- Control alone owns the resolved legacy directory's authority. Protect the
  record and exclusive lifetime lock with current-user-only, non-inheriting ACLs.
  Check dependent stores under lock before committing a nonzero generation.
  Inject flush and replace failures to prove uncommitted generations stay private.
- Reject corrupt, duplicate, stale, exhausted or unsupported metadata. A surviving
  store with missing authority needs explicit recovery. Never silently mint an ID.
- `ControlUserDataProfileRegistry` loads before publication and saves before
  storage closes. Validate one bounded, versioned UTF-8 machine-state value
  atomically. Preserve invalid data. Exclude secrets and profile resource contents.
- Preserve operation IDs and global storage CAS through [Profile RPC](../../../docs/subsystems/platform.md#profile-selection).
  Roll back uncommitted mutations. Export no transient profiles or associations.
  Reject ID, name and association collisions on portable import.

## Editor selection

- Editors never open either store. After authenticated Hello, resolve one immutable
  snapshot in explicit, workspace, empty-window, Default order. Validate authority,
  registry, selector and every resource URI. Accept workspace URIs only.
- Use `empty-window:default-window` until Control provides durable window keys.
  Never expose secret URIs. Derive roots from opaque IDs. Only Default may use
  the legacy root. Removing that bridge needs a crash-safe migration marker.
