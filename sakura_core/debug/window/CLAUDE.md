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

## Run and Debug startup and paint (#470)

The startup projection follows the VS Code
[Welcome View](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/debug/browser/welcomeView.ts)
and its [debug view context gates](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/debug/browser/debug.contribution.ts).
Without a launch configuration or session, the sidebar leads with wrapped
workspace or launch guidance and omits the session controls, Variables and
Call Stack. The local backend requires an existing supported `launch.json`
configuration. The guidance is text because this backend does not provide
VS Code's interactive debugger selection or configuration scaffolding.
Sakura keeps Breakpoints available in this state for the existing cursor
breakpoint command. That action belongs to the pane body and collapses with
its list. A catalog or live session reveals the debugging panes. F5 and view
activation reacquire the current launch source.

Use shared ViewPane header geometry and painting. Measure diagnostic text
with the same font and wrapping flags used to paint it. Batch child bounds
and visibility, then invalidate the whole native projection once. Verify
the guidance at 218, 280 and 400 DIP and exercise collapse and switching on
the actual screen in both themes. The owner-drawn focus ring follows the
focused HWND and Windows' keyboard cue state.
