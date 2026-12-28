# Control IPC

Keep the versioned editor–Control protocol UI-independent. The public
`sakura_controlipc_protocol` leaf owns framing. Transport, discovery, security
and RPC stay private. Inject handlers for extension services.

## Trust and compatibility

- Use local pipes and protected, non-inheriting current-user ACLs. Check endpoint
  name, ABI, lifecycle, PID, immutable profile and generation. Verify the impersonated
  peer SID and call `RevertToSelf` before dispatch. Never trust a payload PID.
- Validate bounds, versions, kind, direction, flags, IDs, field counts and UTF-8
  before allocation or dispatch. Malformed frames keep the decoder failed until reset.
- Pin identity through Hello. Bind [vault grants](../../../docs/subsystems/platform.md#capability-revocation)
  to the observed peer and active session. Revoke before lease release, including
  failed startup. Keep secrets and capabilities out of snapshots, logs and events.
- Create one lazy [SENP session](../../../docs/subsystems/platform.md#wire-compatibility)
  per authenticated connection. Refuse unsupported peers without downgrade or retry.
  Dispatch only admits or polls work. Revoke and release scopes on their own connection.

## Completion and persistence

- Bound frames, queues, sessions, requests, retries and waits. Each accepted request
  gets one terminal outcome, including cancellation, overload, deadline and disconnect.
- Separate transport `requestId` from durable `operationId`. Use [global storage revision](../../../docs/subsystems/platform.md#durable-writes)
  CAS. Only ambiguous post-dispatch loss permits bounded replay with the same ID.
  Preserve conflicts. Route [profile commands](../../../docs/subsystems/platform.md#profile-selection)
  to the Control registry through `ExecuteProfile`.
- One editor retry worker owns reconnect and resnapshot with backoff and jitter.
  Fence stale attempts. Require a full matching snapshot before Ready. Reads and
  Apply must never initiate hidden bootstrap or poll for changes.
- Close admission, drain dispatch, cancel I/O, resolve pending work, join workers and
  withdraw the endpoint before closing storage. Callback stops only signal cancellation.
  Only the runtime opens and closes the borrowed storage authority.

Run `sakura_controlipc_protocol_tests` for the [v1 golden bytes](../../../docs/subsystems/platform.md#wire-compatibility).
Require a versioned migration plan for wire, identity or persistence changes.
Exercise peer rejection, conflict, replay, generation changes and shutdown races.
