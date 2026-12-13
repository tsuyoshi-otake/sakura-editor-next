# P3 Debug Backend Guidance

This directory owns diagnostics utilities and, for Issue #6 P3, the Debug
Adapter Protocol/session backend. Keep startup tracing independent from DAP.

Debug sessions own adapter process/RPC lifetime, breakpoints, stack/variables,
evaluation, cancellation, and teardown. DEBUG CONSOLE is a view over the
session REPL and does not own the adapter. Every request and session transition
has one terminal result; stale session generations cannot update a newer
session. Launch configuration comes through the configuration/workspace
service, including variable resolution.

## Scoped Phase 6 Guidance

- Launch catalog ownership and last-good source fencing:
  [`launch/CLAUDE.md`](launch/CLAUDE.md)
- Strict DAP framing and pure session ownership:
  [`dap/CLAUDE.md`](dap/CLAUDE.md)
- Debug Console session/transcript/evaluation state:
  [`console/CLAUDE.md`](console/CLAUDE.md)

## Local debugging (#456 and #457)

`runtime/LocalDebugLaunch.cpp` resolves the supported local Python launch
settings. `dap/DebugAdapterProcess.cpp` runs the selected Python interpreter
with `-I -m debugpy.adapter`. The interpreter must already contain debugpy.
The editor never installs adapters. `runtime/LocalDebugSession.cpp` owns DAP
ordering and deadlines. `runtime/LocalDebugService.cpp` owns up to eight
sessions, their selection and source breakpoints. F5 starts or continues,
F9 toggles the current source breakpoint. See the [native view guide](window/CLAUDE.md).

The current scope is local launch with an internal console. Do not expose
attach, remote debugging, arbitrary extension-contributed adapters or external
terminals through this path. The live tests use an explicitly selected
`SAKURA_DEBUGPY_TEST_PYTHON` and the native process boundary. Cover binding
and late replies in `LocalDebugServiceTest.cpp` and panel disposal in
`DebugWorkbenchWindowTest.cpp`.
