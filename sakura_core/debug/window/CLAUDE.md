# Native debug views (#456, #457)

The workspace window owns one `LocalDebugService`. Poll it on the UI thread
while a session is live, including while the Panel and Primary Side Bar are
hidden. Refresh both projections when it reports a change. Closing a view
destroys only that HWND tree. Shut down the service at workspace teardown.

`DebugWorkbenchTool` receives a surface kind at construction. The primary
`workbench.view.debug` container exposes Variables, Call Stack and Breakpoints
through the stable IDs in `WorkbenchIds.h`. The Panel's
`workbench.panel.repl` exposes `workbench.panel.repl.view`. The session selector
uses session IDs from the displayed snapshot. Never use the configuration name
as session identity. Hide/show or a console switch cannot start a new adapter.

The window supplies a folder-scoped launch source and an editor-location
callback. Paths are local and lines are one-based. Reacquire the source before
launch and reject a changed folder or removed selection. F5 may call
`StartSelected` before creating the sidebar. A breakpoint is held by the
service even if that file's editor has closed. Delete removes the selected
breakpoint. Enter opens its source. Selecting a stack frame requests its scopes.

The native console currently uses a single-line EDIT for evaluation, with
Enter to submit and Up/Down to navigate the active session's history. The DAP
service currently evaluates against a paused frame. Without a language service
or full code editor in the input, multiline editing and completion have no
native contribution. Omit Watch and Loaded Scripts until the corresponding
runtime queries and views exist. Native view regressions are in
`src/test/cpp/tests1/debug/DebugWorkbenchWindowTest.cpp`. Their injected
adapter tests UI ownership separately from actual debugpy integration.
