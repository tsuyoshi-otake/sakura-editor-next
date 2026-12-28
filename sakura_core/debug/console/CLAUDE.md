# Debug Console model

- Keep transcript, history and evaluation state independent of DAP, threads,
  UI and timers. Require strict UTF-8, valid enums and the active generation.
- Replay a retained ID only for an identical generation, expression and deadline.
  Bound retention and expire on caller request. Never wrap sequence values.
  Saturate advisory drops and keep eviction and snapshot order deterministic.
- On exhaustion preserve prior state. If `DisposeSession` cannot retain a
  terminal result, leave the session and remaining requests available for retry.
- Dispatch outside the lock. Contain listener faults. Drain on external Stop
  and finalize reentrant Stop after delivery. Callbacks borrow the model.
  Destructor fallback clears listeners first. Use explicit Stop for terminal delivery.
- Run `DebugConsoleModel.*` for replay, eviction, retry and callback lifetime.
  Test [native interaction](../window/CLAUDE.md) separately.
