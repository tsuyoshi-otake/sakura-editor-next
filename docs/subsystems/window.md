# Native window behavior and failure cases

[Window adapter rules](../../sakura_core/window/CLAUDE.md)

## Projection and lifetime

- Cancel native drags before consuming a posted layout change. Re-read the latest
  revision on the UI thread and ignore notifications after subscription reset.
  Projection setters must never call the user-request callbacks they mirror.
- Both side bars share `CViewContainerPages`. Release the old host before showing
  the page elsewhere. Apply Outline expansion only to the host displaying Explorer.
  Compare the active container for icon clicks even when a nested View has focus.
- A hidden Side Bar has no native drop surface. Sakura accepts a 48 DIP edge strip
  scaled by DPI. A successful drop reveals the destination and removes a moved
  secondary container's Activity Bar icon. Preserve hidden items on reorder.
- Create `CSenpWindowExtensions` after the page pool and readonly editor controller
  exist, before initial layout. A failed synchronization retires the composition.
  Polling cannot restart it. Retain failed physical cleanup for explicit close.
  Never reuse surface IDs. Account generation zero grants no GitHub read access.
- Close the update notification gate and join its worker even during download,
  before destroying registry executors. Release executors before their hosts.

## Activation and command routing

- Recovery expects exactly one inactive Core input with matching `restoredInputId`
  and `effectiveActiveInputId`. Distinguish `CoreActivationFailed` from
  `NativeProjectionFailed`. On failed load projection, `OnFinalLoad` fails the
  active input closed. Neither path can promise rollback of native objects.
- For retained merged tabs, `MYWM_CLOSE` on the last input uses `CloseActiveEditor`
  with `disposeWindow=false`. Check one `PP_DOCUMENT_CLOSE`, the same PID and
  success for an already empty window. A veto must abort the close-all loop.
- `DispatchEditorFunction` drops codes 31001..31099 without an input. Exercise
  workbench commands in an empty window. Compare aliases by base 16 bits while
  preserving source flags. A `ChannelShown` notification must reveal Output
  without toggling it off and honor `preserveFocus`.
- Single-folder windows use the folder itself as workspace identity. Pairing a
  folder URI with an empty workspace URI returns `InvalidScope` and can look
  like an unset setting. Change a value and check the live window.
- Route wheel input to hovered descendants on this thread and frame, skipping
  transparent overlays. Retain editor zoom, split and print-preview dispatch.

## Frame and Panel geometry

- In `WM_NCCALCSIZE`, preserve a nonzero `DefWindowProc` result. Otherwise restore
  only the original top, adding `SM_CYFRAME + SM_CXPADDEDBORDER` when maximized.
  Compare `DWMWA_EXTENDED_FRAME_BOUNDS` with the window rectangle. Only the top
  resize target needs an input overlay. Suppress resize hits when maximized.
- DWM owns rounded corners. Sakura deliberately uses the palette border to match
  internal seams. Check it on screen after `WM_SHOWWINDOW`, since a creation-time
  color can be lost. Keep native split boxes as a Sakura feature with a themed grip.
- Follow [VS Code's Panel restore behavior](https://github.com/microsoft/vscode/blob/3631ace551296b218609f2eadc53a3606e30244e/src/vs/workbench/browser/layout.ts#L359).
  Compare both input ID and document key because a legacy load can reuse the ID.
  Edits alone must preserve maximization. Hide split boxes explicitly even when
  the splitter is zero-height. Keep the minimap against the editor half of a split.
- With a first document open, check breadcrumbs against the Panel. Measuring at
  `TabPosition_None` omits their height. Reproduce with
  [panel-editor-order.ps1](../../src/test/integration/panel-editor-order.ps1).

## Repaint diagnostics

- Child moves copy potentially stale bits. Keep the immediate `RDW_UPDATENOW`
  commit for `OnSize2` and sash release even when cached bounds compare equal.
  Exclude startup suppression and its own commit. Check for a bare title during
  the gesture, including the frame before the final repaint.
- Compare adjacent runs by editor and Control CPU across a gesture drained to
  idle. Timing a synchronous send alone rewards moving paint into the queue.
- For paint starvation (#226), count `WM_PAINT` by target class and check
  `GetUpdateRect` **after** `EndPaint`. An empty region inside the paint block
  proves nothing. The status bar already buffers itself. Preserve non-client
  subclass dispatch. Check REC and adjacent text against the Light line number.

## Menus and accessibility

- Place the Update indicator before Layout. Its localized label determines
  width and accessible name. Only actionable states with `update.titleBar`
  enabled reserve space. Hiding it must leave the fixed controls in place.
  Use [button roles](theme.md#surface-colors). Copy `LS` strings immediately
  because its four buffers rotate.
- Reserve the 38 DIP overflow slot before compact controls. Collapse to a single
  hamburger at `4 * (shown - 1) <= count`. Expose only rendered slots to UIA.
  Test narrow widths, DPI changes, Alt/F10 and mnemonics for hidden rows.
- Initialize borrowed submenus by real index and detach before destruction.
  `TrackPopupMenuEx` lacks initial selection, so hidden mnemonics use queued
  Down keys followed by Right or Enter in the native menu loop.
- Open Recent lists workspaces before files. Remove a duplicate legacy folder
  submenu only when the combined list exists and the old node is unchanged.
  Keep customized items and Sakura's file mnemonics and encoding suffixes.
  Confirm clearing both stores, including when empty. The MRU cannot restore
  closed editor state. A full list needs no duplicate unfiltered More entry.

## Status entries

- Persist hidden IDs in profile User scope under `workbench.statusbar.hidden`.
  Keep `status.host` leftmost and `status.notifications` rightmost. Expiring a
  toast must preserve its notification. Retain offline authority on disconnect.
- VS Code lacks Sakura's character, recording and repository visibility entries.
  Use `sakura.status.editor.characterCode`, `sakura.status.macroRecording` and
  `sakura.status.scm.repository`. For a github.com origin, a failed trusted
  CLI probe leaves the name alone. Cancel obsolete roots, reject stale results
  and suppress same-root refreshes for 120 seconds. Never retry automatically.
- Problems and Search use `OpenDocumentAtMarkerPosition` to map zero-based
  UTF-16 positions against real text. Reset navigation when the input changes,
  or the next index when the caret leaves the marker. Carry command arguments
  through hit testing and rebuild tooltip tools only for changed bounds or text.
