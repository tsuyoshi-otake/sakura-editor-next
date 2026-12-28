# Workbench tests

Start with the pure model. Add native integration coverage for HWND, UI-thread delivery,
focus, routing and rendering. Run the relevant cases under the [test runner rules](../../../CLAUDE.md).

## Editor and persistence

- Keep a group with zero inputs and no active editor. Exercise New/Open, Show, Dirty,
  Save/Cancel, Close and return to empty. Inject resolve/save failure and stale completions.
  Assert one terminal result and preservation of the last stable state on failure.
- [Working copies](../../../../../docs/subsystems/tests.md#workbench-persistence) require exact identity/version checks,
  backup before session reference, session removal before backup deletion and rollback of rejected adoptions. Cover replay, conflicting
  saves, shutdown flush and native load finalization independently of test order.
- Restore layout before window creation. Preserve invalid data. Assert zero writes on mutation,
  one changed save after window teardown before runtime stop, and no overwrite on conflict.
  Retry an ambiguous save at most once with the identical operation ID.

## Layout and commands

- Exercise stable IDs, toggle, move, restore, narrow clients and supported DPI values.
  Check the physical Auxiliary Bar and the Outline View separately. Start with only
  the Primary Side Bar visible among the side bars and Panel.
- [Native projections](../../../../../docs/subsystems/tests.md#workbench-interactions) must reject malformed batches
  atomically. Assert model-first requests, rollback on veto,
  callback-free projection, ordered notifications and explicit focus independent of activation.
- Isolate selected user data from Control. Verify shared command IDs across entry points,
  preserved source flags, exact owner disposal and no legacy fallback after handled failures.

## Services and shutdown

- [Problems, Output and Tasks](../../../../../docs/subsystems/tests.md#tasks-and-panel-services)
  need bounded payloads, exact replay, stale-generation rejection, listener fault handling,
  per-folder fallback and explicit unsupported cases. Test matcher parsing and runtime wiring separately.
- Use fake sessions for lifecycle races and a real nonzero ConPTY exit for the adapter.
  Hiding the panel must leave tasks running. Defer callback-originated stop and verify
  external drain before final shutdown. Keep observations independent of destroyed backends.
