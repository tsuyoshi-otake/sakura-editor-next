# Local debugging

- Keep startup tracing separate from DAP. `LocalDebugService` owns up to eight
  sessions, selection and source breakpoints. Each `LocalDebugSession` owns
  protocol ordering, deadlines and its [console model](console/CLAUDE.md).
  Reject stale generations and finalize every request once.
- `LocalDebugLaunch` resolves the selected folder's [launch configuration](launch/CLAUDE.md).
  Support local Python launch with an internal console. No attach, remote
  debugging, third-party adapters or external terminals.
- `DebugAdapterProcess` runs the selected Python with `-I -m debugpy.adapter`.
  Never install adapters. Keep process and pipe handling outside the
  [codec and session](dap/CLAUDE.md). Closing a [view](window/CLAUDE.md)
  cannot stop the adapter.
- Test binding and late replies in `LocalDebugServiceTest` and panel disposal
  in `DebugWorkbenchWindowTest`. Live tests require `SAKURA_DEBUGPY_TEST_PYTHON`.
  Keep the [user example](../../docs/user/python-debug.md) in sync.
