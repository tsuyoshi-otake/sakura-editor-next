# Command Dispatch Guidance

## Command Definitions

- `EFunctionCode` is generated from `../Funccode_x.hsrc`. Edit the `.hsrc` source; never edit generated `Funccode_define.h` or `Funccode_enum.h` files.
- Treat the ranges and parameter notes in `Funccode_x.hsrc` as authoritative. Do not duplicate a range table here because additions can make it stale.
- Callers can encode source flags in the high 16 bits of a command value. Preserve those flags when decoding, forwarding, or redispatching a command.

## Dispatcher Lifecycle

- `CViewCommander::HandleCommand()` is the central view-command dispatcher. Put implementations in the matching `CViewCommander_*.cpp` category and keep declarations in sync.
- Preserve the dispatch lifecycle: preprocessing happens before an operation block is prepared; once undo/operation state is acquired, every return, error, skip, or delegated branch must retain its finalization contract.
- Do not introduce an early return that bypasses undo ownership, post-command notification, redraw/update work, or caller-visible completion.
- Commands that modify document state should enter through the document/editor abstractions described in `../doc/CLAUDE.md`; avoid direct storage mutation from UI dispatch code.

## P1 Workbench Command Adapter

- New/Open/Show/Save/Revert/Close/Focus and part toggles have stable workbench
  command IDs as the target contract. A native function code becomes an adapter
  only after its complete parameter and terminal-result behavior is routed; an
  aspirational ID is not evidence that the legacy implementation has migrated.
- Menus, accelerators, Activity Bar, Empty Group watermark, and Command Palette
  execute the same registered command and observe the same terminal result.
- Enablement and visibility come from Context Keys. With no active editor,
  text-editor-only commands return `NotApplicable`; general workbench commands
  remain available when their own context permits.
- Command completion updates model, context, focus, and extension deltas in the
  documented order. Do not publish success before the owning operation commits.

### Landed file-command seam

- For `F_FILEOPEN`, the legacy dispatch `BOOL` preserves macro behavior.
  Workbench callers pass an explicit `FileOpenResult` output to
  `CViewCommander::HandleCommand`. A cancelled picker, an intercepted command
  and a failed load are distinct outcomes. `FileLoad` reports local completion.
  Successful activation (`SLoadInfo::bOpened`) and a new editor accepting
  the launch (`bDelegated`) each interrupt that local load. The latter reports
  process hand-off only. The child owns its subsequent file read.
- After undo/operation-block preparation and before the legacy switch,
  `CViewCommander::HandleCommand` offers the complete command to
  `CEditWnd::TryExecuteWorkingCopyFileCommand`. Preserve `originalCommand`,
  redraw, and all four `lparam` values; the high 16-bit source flags and Save As
  target/encoding/EOL intent must survive translation.
- Once the seam marks Save, Quiet Save, Save As, Save-and-Close, or File Close
  as handled, every terminal result remains handled. Cancellation, conflict,
  failure, and unsupported capability must not fall through to a second,
  destructive legacy implementation. Common post-dispatch finalization still
  runs.
- Workbench `workbench.action.files.saveAll` (including the `F_FILESAVEALL`
  menu alias) snapshots the current merged tab group. Independent windows
  save only their own document. A receiver checks the target process and
  group again after any modal dialog. Clean inputs are skipped, dirty
  Untitled inputs use Save As, and the first cancellation or failure stops
  further saves. Previously completed writes are retained. The direct
  legacy macro and tray operations keep their historical quiet overwrite
  semantics. See `WorkbenchSaveAll.*` and `EditorWorkingCopyCoordinator.*`.
- The backing document can become modified before Editor Core observes the
  change. Publish that transition before Save's clean-document check, using
  the current model revision. A retained writable input behind a readonly
  SENP tab must never be saved using the readonly input's identity.
- `F_FILE_REOPEN*` keeps the decoder selected by the command and the macro's
  no-confirm flag. Confirm a dirty reload in the commander before staging.
  `CAutoReloadAgent` owns its own update prompt. Both enter the same typed
  Revert transaction via `ReloadCurrentFile` and `ReopenWorkingCopy` (#451).
  Legacy open hooks are specific to reopen. The palette's Revert File command
  uses the loaded encoding and needs no legacy function code or prompt.

## Adding or Changing Commands

- Update `Funccode_x.hsrc`, the appropriate commander implementation, and any resource/menu/keybinding tables that expose the command.
- Add focused tests for the command behavior and for any generated code mapping it changes.
- If a new implementation file is added, update `sakura.vcxproj` and `sakura.vcxproj.filters` as required by the parent guidance.
