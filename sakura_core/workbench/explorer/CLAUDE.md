# Explorer View Guidance

## Scope

`CExplorerTool` is the native Files Explorer view (Win32 TreeView, worker-thread
enumeration, overlay scrollbar). `ExplorerContextMenuModel.h` is its HWND-free
context-menu row model. Command identity, surface bindings, and the wire payload
live in [`../commands/CLAUDE.md`](../commands/CLAUDE.md); this file owns the
Explorer surface's own behavior and its recorded divergences from VS Code.

## Context Menu

- `BuildExplorerContextMenuRows` owns the local menu and
  `BuildRemoteExplorerContextMenuRows` owns the Linux menu. Both follow
  upstream `MenuId.ExplorerContext` sorting —
  `navigation` first, remaining groups lexicographic, one separator between
  adjacent non-empty groups — restricted to the eight commands
  `RegisterExplorerCommands` implements. The native projection renders rows and
  resolves titles/keybinding hints from the command registry; it must not
  reorder, insert, or retitle items.
- The model emits command IDs only. Titles are the registry's facts; a second
  title table here would drift.
- A workspace root gets no rename/deletion rows (upstream negates them via
  `ExplorerRootContext`), and the trash/permanent-deletion split follows
  upstream's two separate menu items on `ExplorerResourceMoveableToTrash` —
  never one item reading a flag.

## Recorded Divergences (omit, don't fake)

Upstream shows more in this menu than this product implements. Unimplemented
items are **omitted entirely**, never rendered disabled or approximated with
legacy behavior:

- `navigation`: Open to Side (`explorer.openToSide`), Open With...
  (`explorer.openWith`).
- `2_workspace`: Add Folder to Workspace / Remove Folder from Workspace on
  roots (the Explorer follows workspace changes, these menu actions are absent).
- `3_compare`: Compare with Selected / Select for Compare / Compare Selected.
- `5_cutcopypaste`: Cut / Copy / Paste.
- `5b_importexport`: Download / Upload (web/remote-only upstream).
- Multi-select: the native Explorer has no multi-select, so no menu item acts
  on a resource list; the command payload contract rejects upstream's optional
  second (multi-select) argument rather than acting on its first element.

Each of these must appear in its upstream group/order when implemented; adding
one means extending the model and its tests, not patching the projection.

- **Writable precondition.** Upstream grays New File/New Folder/Rename/Paste
  through `ExplorerResourceWritableContext`. The local Win32 provider registers
  as writable. Remote rows require the corresponding provider callbacks and
  destructive actions require a versioned selection and confirmation. Server
  permission checks remain authoritative.

## File-Operation Executors (2026-08-13, #146)

The eight local commands' native executors live in `CEditWnd` (`ExecuteExplorer*` /
`CommitExplorerRename` / `CommitExplorerCreate`), writing through a
window-owned lazy `platform::filesystem::IFileService`. The confirmation
wording model is `ExplorerDeleteConfirmation.h` and the relative-label/name
validity model is `ExplorerResourcePath.h`; both are pure and header-only so
their tests transcribe upstream wording/rules instead of a native dialog.

Recorded divergences of this flow (omit, don't fake):

- **Delete confirmation has no "Do not ask me again" checkbox.** Upstream's
  checkbox writes `explorer.confirmDelete`; until that setting is read and
  written here, every delete asks. A checkbox that remembered nothing would be
  the faked capability.
- **Permanent-delete file detail reads "This action is irreversible!"** instead
  of upstream's file-only "You can restore this file using the Undo command.",
  because this product has no file-operation Undo. The folder wording is
  upstream's own.
- **Operation failures surface as a modal error dialog.** Upstream reports
  them through the notification center; this product's notification surface
  cannot carry these yet, so the report is modal rather than silently logged.
- **An invalid entered name is no commit.** Upstream's inline rename box shows
  a live validation message under the input; the native TreeView label editor
  has no message surface, so a name failing `IsValidExplorerEntryName` simply
  does not commit and the edit ends with the entry unchanged.

## View Title and Native Row Projection (2026-08-16, #178)

- Explorer is a View in the Primary Side Bar, not a separate Part. Its native
  30-DIP header uses the workspace folder's display label with the filesystem's
  original casing; it never uppercases a local path.
- The four header controls route through upstream's real `MenuId.ViewTitle`
  command IDs: `workbench.files.action.createFileFromExplorer`,
  `workbench.files.action.createFolderFromExplorer`,
  `workbench.files.action.refreshFilesExplorer`, and
  `workbench.files.action.collapseExplorerFolders`. They resolve the active
  TreeView selection/root in `CExplorerTool`; the command registry remains the
  execution authority.
- Tree rows are 22 DIP and keep the native disclosure hit regions. A transparent
  native image slot preserves the TreeView geometry. Explorer draws the row,
  including Seti file icons, over that geometry.
- **The icon-slot spacer needs a real mask, not a null one.** The image list is
  created with `ILC_COLOR32 | ILC_MASK`, and `ImageList_Add` with a `nullptr`
  mask on such a list does not mean "no mask": the entry keeps an all-zero,
  fully opaque mask, so the spacer's zeroed colour plane paints as a solid black
  square in every row's icon slot and the theme glyph lands on top of it. The
  spacer therefore ships a monochrome mask whose bits are all 1. Its 32-bit
  colour plane's zero alpha cannot stand in for that mask, because a masked
  image list resolves transparency from the mask and ignores the alpha channel.
  Verified 2026-08-19 on x64 Debug: 6,644 pure-black pixels in the icon column
  before the mask, 0 after.
- **A folder row draws itself so it does not reserve the icon slot (2026-08-20).**
  VS Code reserves no icon slot for a row its icon theme does not decorate, so with
  `vs-seti` a folder label sits against its twistie and folder names start one icon
  width left of file names. The item model cannot express that here: the control
  reserves the image width for every item as soon as it has an image list, and
  `I_IMAGENONE` does not opt one item out. Verified 2026-08-19 on x64 Debug, both
  when the value is applied at insertion time and when it is applied afterwards
  through `TVM_SETITEM`: folder and file labels stayed aligned. `PaintTreeRow`
  draws resource rows under `CDRF_SKIPDEFAULT`. Files keep the native text
  column and the icon slot. Folders reclaim the icon slot for their labels.
  - The label's left edge is the reserved slot's left edge (`text.left - side`),
    so a folder name lines up with the column a sibling file's icon starts in,
    exactly as upstream does.
  - The twistie is a `chevron-right`/`chevron-down` Codicon set back from the
    label by 4 DIP. Upstream's `.monaco-tl-twistie` is a 16-DIP box holding a
    chevron that inks about two thirds of it; without that setback the glyph
    touches the name it discloses. Measured against real VS Code on 2026-08-20,
    upstream leaves about 6 px between the chevron ink and the label and this
    leaves about 5 px.
  - Expansion still runs through the control's own button hit region, keyboard
    handling, and `TVN_ITEMEXPANDING`.
  - **List states span the full row (#470).** The resource row fill covers the
    twistie, icon, label, and decoration columns. Selection changes invalidate
    both involved rows, focus changes invalidate the selected row, and moving
    the pointer invalidates the previous and current hover rows. Hover covers
    the whole row while file activation still uses the native icon and label
    hit regions. Loading and provisional create labels keep native painting.
  - **Theme projection.** The row consumes `list.activeSelectionBackground`,
    `list.activeSelectionForeground`, `list.hoverBackground`, and
    `list.focusAndSelectionOutline`. The palette still lacks custom overrides
    for `list.inactiveSelectionBackground` and `list.activeSelectionIconForeground`
    in this projection. It uses VS Code's per-kind inactive selection defaults
    and the selected label foreground for the codicon. Windows High Contrast
    uses system colors and a visible outline in both focus states.
  - `ExplorerTool.ResourceRowsPaintFullWidthSelectionAndHover` samples the row
    fill on both sides of the text, checks the selected chevron, and exercises
    inactive selection, hover past the label, and native expansion geometry.
  - A file row is a leaf and carries no twistie, so this hand-drawn chevron is
    the only disclosure glyph in the view; no row is left without one.
  - **A folder's rename box follows the hand-drawn label (#205).** The control
    places its label edit at the item's text rectangle, which still starts
    after the icon slot the folder row does not paint. Left there, the box
    covered only the right part of the name and the hand-drawn name showed to
    its left, so the two read as one doubled name. `AlignDirectoryLabelEdit`
    subclasses the edit (`DirectoryLabelEditSubclassProc`) and shifts every
    move left by `IconSizeForDpi(dpi)`. The control moves the edit again each
    time the text grows, always to the same unshifted origin, so the shift is
    applied per move and never accumulates. File rows and the create row
    (lParam 0, painted by the control) keep the control's own placement.
    - Tried and not kept, because disabling each left the regression test
      green: clipping the edit out of the custom row painter, and
      `SWP_NOCOPYBITS` on the shifted move.
    - Scrolling never re-applies the shift. The control dismisses the box on
      `WM_VSCROLL` (the scrollbar and the wheel, which sends the same
      message) and keeps it on `TVGN_FIRSTVISIBLE` (the overlay scrollbar)
      without moving it horizontally, so no move arrives that the subclass
      could shift twice. Measured 2026-11-17 on x64 Debug. On that overlay
      path the box also stays at its old row vertically, for file rows as
      well; that is #424, not this shift.
    - Residual: the shift is the DPI at rename start. A DPI change while the
      box is up leaves it one icon-width difference off until the rename ends.
    - Tests: `ExplorerTool.FolderRenameBoxCoversThePaintedLabelLikeAFileRow`
      checks that the folder box's offset from the painted label equals a file
      row's, and that the tree's rendering over the box equals the box's own
      after the row repaints and after the text grows. It fails with the
      alignment disabled. The pixel check uses PrintWindow only, with a
      blank-frame guard and bounded retries: a unit test cannot take the
      foreground, so a screen capture would read whatever window is on top.
      `ExplorerTool.FolderRenameBoxKeepsItsColumnWhileTheTreeScrolls` covers
      the three scroll gestures above.
- **The top level follows the workspace snapshot (#452).** A single open
  folder uses the pane header and an item-less `Node` whose children occupy
  `TVI_ROOT`. For compatibility with the single-root behavior required by #452,
  this also applies to a saved workspace with one folder. VS Code's
  `ExplorerView.doSetTreeInput` (build 69047191fc) uses explicit root rows for
  all saved workspaces, including one-folder workspaces.
  - `SetWorkspaceFolders` projects multiple local folders in descriptor order,
    using each display name or its folder name. `ReconcileWorkspaceFolders`
    retains subtrees by path through reorder and rename, expands the first five
    roots initially and expands newly added roots as VS Code does. Removing a
    selected root clears its selection. A new generation cancels the previous
    inline edit and drops queued activations and obsolete enumeration results.
  - `workspaceRootNodeId` and `GetRoot()` identify a sole folder. With several
    roots, create-from-selection requires an explicit item and empty space has
    no implicit resource. Root rename/delete protection includes a nested
    workspace folder shown as a descendant of another. Relative labels use
    the longest matching root and its configured name.
  - One worker owns all folder watches. Directory notifications complete on
    that worker's alertable wait and coalesce into the existing refresh timer.
    Cancellation drains each pending completion before releasing its buffer.
    `ExplorerTool.Workspace*` exercises native row order, path selection,
    refresh, label editing and queued activation when a folder is removed.
  - `TVS_LINESATROOT` is on. It is what gives a *top-level* row its disclosure
    column, and carries no lines while `TVS_HASLINES` is off; without it the tree's
    new top level would have no room for a twistie. Verified 2026-08-20 on x64
    Debug: a top-level folder expands from a chevron click and enumerates lazily.
- **Remote Explorer (#318 G1).** `SetRemoteRoot` projects one Linux workspace
  into the same single-folder view. The connection supplies the epoch, display
  label, asynchronous `RemoteFiles::List` and cancellation callbacks, and a
  dedicated activation handler. `ClearRemoteRoot` restores the suspended
  local workspace and its watches. Supplying an unavailable projection keeps
  the remote pane visible on disconnect. The composition root clears or
  replaces that projection before destroying its file service.
  - Resource identity inside the projection is the exact Linux relative path
    within that connection. The root is the empty string. Windows lookup,
    case folding, decoration matching, URI conversion, edits, shell commands,
    and Windows filesystem watches cannot service these resources. A separate callback
    receives preview and pinned opens. Refresh restarts enumeration and
    restores disclosed folders and selection by exact path as pages arrive.
  - The Linux agent returns bounded pages with one-use cursors. Unlike VS
    Code's local directory enumeration, the view exposes a localized load-more
    row for the next page, keeping each operation bounded. Loading, empty,
    permission denied, and unavailable are distinct states. Non-Unicode names,
    overlong paths, links and unsupported types are reported and skipped. Only regular files
    with one link are opened. A status row has no resource id.
  - Explicit refresh, projection changes, and close detach the old callback
    target before cancelling its reads. UI-thread completions also check the
    request and connection epoch. `ExplorerTool.Remote*` covers late replies,
    cancellation, page selection and case-sensitive activation.
  - `RevealRemoteFile` follows the [default VS Code selection behavior](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/files/browser/files.contribution.ts#L463-L473)
    for a newly adopted Linux file. The projection owns the pending path
    and parent. Reuse a pending page, expand only the exact-case ancestors
    and select without activating. Navigation, failed pages and a different
    projection supersede the request. The Linux agent has no lookup by row
    index. Stop at the existing eight-page automatic limit per directory
    and leave further pages to Load More. This implements the default only.
    `explorer.autoReveal` overrides and exclusions are not supported here.
    Verify with `ExplorerTool.RemoteReveal*`.
  - The active files pane watches at most 128 listed Linux directories.
    Reconcile the actual expansion state after programmatic TVM_EXPAND as
    TVIS_EXPANDEDONCE can suppress the parent notification. A single pending
    poll at one-second intervals drains bounded inotify hints. Preserve the
    previous rows on failure. Oversized prefixes (over eight pages) and
    repeated overflow require manual refresh.
  - **Exclusive creation (#462).** The two Files title commands resolve the
    selected folder, a selected file's parent, or the sole root. In a remote
    tree the label edit records the node id and exact path. Directory replies
    wait until the provisional row is removed. A cancelled edit sends nothing.
    The host binds `ExplorerRemoteOperations::create` to `RemoteFiles::Mkdir`
    or `Write` with no expected version and empty bytes. Existing files cannot
    be overwritten. Only a matching acknowledgement can pin a new file or
    select a folder. A lost acknowledgement displays an unknown outcome and
    never retries automatically. Refresh reuses the bounded directory
    reconciliation even without a watch, retaining the old rows on failure.
    See `ExplorerTool.RemoteCreate*` for targeting, cancellation and failure.
  - **Remote changes (#462).** F2 invokes `renameFile` on the selected row.
    Shift+Delete invokes `deleteFile`. The remote context menu also offers
    these actions and the two create commands on directories. It uses the
    same registry titles. The selected Linux resource goes directly to
    `ExplorerRemoteOperations` because the local command argument parser
    only accepts Windows resources. Shell reveal and clipboard path commands
    have no remote executor here.
    - A menu, edit or confirmation can pump messages. Capture the row id,
      parent id, path, type and opaque version at entry. Reconcile returned
      directory pages before committing an edit. Recheck the projection and
      all captured fields after each modal boundary, including changes to
      an existing row's version. A replaced projection detaches its owner.
      The host checks for busy or open resources and confirms the exact
      remote URI. `RemoteFiles` checks the version against the session and
      path. Concurrent external changes can race the Linux version check.
    - Only one mutation can be pending. Successful operations reconcile the
      affected parent with the same eight-page limit as watch refreshes.
      Failure preserves the old rows. Unknown outcomes require an explicit
      refresh and never cause an automatic retry. Coverage lives in
      `ExplorerToolRemoteMutation.*` and `ExplorerTool.RemoteMenu*`.
  - **Divergence.** VS Code supports nested creation. Linux creation and
    rename accept one POSIX segment because there is no multi-directory
    transaction. The agent lacks trash, recursive deletion and undo. VS Code
    can map plain Delete to permanent removal without a trash provider. Here
    plain Delete does nothing to avoid irreversible loss. Removal requires
    Shift+Delete or the permanent menu item, confirmation and a regular file
    or empty folder. Rename also asks for confirmation because external
    replacement cannot be excluded atomically. Existing destinations are
    never overwritten.
- **The pane header is a real disclosure control (2026-08-20).** `PaintHeader`
  draws a `chevron-down`/`chevron-right` twistie at the header's left edge, using
  the same 6/12/22 DIP geometry as the Outline header `CViewContainerHost` draws
  directly below this pane, and a click anywhere in the header that an action
  button did not claim collapses the pane to its header alone. The collapse is
  real: `LayoutChildren` hides the tree, the overlay scrollbar follows the tree's
  own `WS_VISIBLE`, and the welcome content is suppressed too, so the twistie is
  never a glyph that promises something it does not do.
  - **Divergence:** the collapsed state is session-scoped. VS Code persists a
    pane's collapsed state per workspace; that would need this fork's Outline-style
    expansion callback and memento plumbing extended to the files pane, which is
    not built. In-session behavior matches upstream; the state resets on restart.
- With no root, the TreeView is hidden and the view projects the locally
  representable `EmptyView` variants from upstream's
  `explorerViewlet.ts`: `NoFolder` has the distinct `No Folder Opened` View
  title, then renders `You have not yet opened a folder.`, `Open Folder`
  (`workbench.action.files.openFolder`), `You can clone a repository locally.`,
  and `Clone Repository` (`git.clone`) in one ordered welcome model;
  `NoFolderWithEditors` adds the upstream explanation and `Add Folder`
  (`workbench.action.addRootFolder`); and an empty workspace renders
  `You have not yet added a folder to the workspace.` plus `Add Folder to
  Workspace` (`workbench.action.addRootFolder`). These are real registered
  commands, never disabled placeholders.
- The native `ViewWelcome` flow uses upstream's `views.css` geometry: 20-DIP
  horizontal inset, one-em top-flow gaps, a full-width wrapped paragraph, and
  only the action buttons capped at 300 DIP and centered. The content therefore
  starts at the top of the view body instead of being vertically centered.
- **That geometry is owned by `workbench/ViewsWelcomeMetrics.h`, not by this
  view (2026-08-20, #218).** Explorer and Source Control are two Views
  rendering one upstream `viewsWelcome` contribution, so they must produce
  identical boxes. They did not: this view hard-coded a 28-DIP button box while
  Source Control derived one from the label font. Both now read
  `views::WelcomeButtonHeight`, `WelcomeButtonCornerRadius`,
  `WelcomeHorizontalInset`, and `WelcomeButtonColumnWidth` from the shared
  header, whose values come from upstream's own CSS: `.monaco-text-button` is
  `box-sizing: border-box` with `line-height: 16px`, `padding: 4px 8px`, and a
  `1px` border, so the box is a font-independent 26 DIP. Do not reintroduce a
  local constant, and do not size the button from a measured text height --
  upstream's button fixes its own `font-size` and `line-height`, so its box
  does not grow with the label's font.
- **`Open Remote Repository` is intentionally not projected.** In VS Code it
  is contributed by a Remote Repositories provider and opens a virtual remote
  workspace without cloning. Sakura has neither that provider contract nor a
  remote/virtual filesystem, so presenting a button that clones locally or
  fails after a click would fake the capability. A future implementation must
  add the provider and virtual-workspace boundary first; only then may its
  conditional ViewWelcome contribution appear.
- A workspace whose folders cannot all be projected as local paths keeps the
  `WorkspaceWithFoldersUnsupported` boundary. Do not drop a remote descriptor
  or choose a different default root when a provider is unavailable.

### File icons are the real `vs-seti` theme (2026-08-19, #196)

VS Code selects the `vs-seti` icon theme when the user has chosen none, so this
product bundles the same artwork and the same association data as a first-party
built-in rather than approximating it. `sakura_core/workbench/icons/` owns the
payload, the generator, and the upstream pin; `SETI-ATTRIBUTION.md` there records
the commit, the hashes, and the MIT notice. Read that file before changing what
an Explorer row draws.

- `ResolveSetiFileIcon` is the only file-icon authority for a row, and it
  reproduces upstream's CSS-specificity order: whole file name, then the longest
  dotted extension suffix, then the theme default `file`. Do not add a local
  association, retitle a glyph, or re-colour one; the table is generated data.
- **Folder rows draw no icon, because the theme contributes none.** `vs-seti`
  has no `folder`, `folderExpanded`, `rootFolder`, or `rootFolderExpanded` key,
  so upstream leaves `hasFolderIcons` false and a folder row is its twistie and
  its name. Substituting a Codicon folder glyph here would look more finished
  and would not be VS Code's default theme.
- Seti icons are coloured, and the colour is the theme's, not the view's. The
  one exception is upstream's `_todo` definition, which carries no `fontColor`;
  those rows inherit the Explorer text colour through `kInheritColor`.
- The light colour set is used for exactly `ColorThemeKind.Light`. Upstream
  emits the theme's `light` section under the `.vs` body class alone and Seti
  contributes no `highContrast` section, so High Contrast **and** High Contrast
  Light both keep the base colours. The row reads
  `CThemeService::IsActiveColorThemeLightKind()`, which the composition root
  publishes from the loaded theme's own `ColorThemeKind`. It is not a palette
  colour and never the window's saved dark/light mode, so do not derive it from
  `ExplorerPalette` or from how bright a background looks.

Recorded divergence of this flow (omit, don't fake):

- **`workbench.iconTheme` is not a setting yet.** VS Code lets the user pick
  another file icon theme or `null` for none; this product has no icon-theme
  registry and no extension host to contribute one, so Seti is fixed. Add the
  setting when a second theme actually exists; a setting with one value would
  pretend at a choice.
- **The language layer is folded in at generation time.** Upstream's third
  association layer matches a `languageId` through its language registry, which
  this product does not have. The generator folds each Seti-known language into
  the extensions and file names that language claims in VS Code's own built-in
  extensions, weakest layer first, so a directly named key still wins. Without
  the fold the theme would not resolve `.cpp`, `.h`, `.md`, `.json`, or `.py` at
  all.
- **Codicons remain the fallback, and only as a fallback.** If the embedded
  `seti.ttf` fails to register, `PaintNodeIcon` uses the first-party Codicon
  association table in `ExplorerFileIcon.h` instead of drawing Seti code points
  in whatever face GDI substitutes. That path is a degraded picture, not the
  intended one; do not extend the Codicon table to close a gap in Seti.

## Git file decorations on a row (2026-08-20, #229)

The Explorer is a decorations *consumer*. It holds a
`decorations::FileDecorationTable` published to it by the composition root and
knows nothing about Git; see [`../scm/CLAUDE.md`](../scm/CLAUDE.md) for the
provider half.

- A file row asks `Resolve(path, false)`; a folder row asks with
  `includeChildren = true`, which is upstream's `getDecoration(uri, true)`. A
  folder therefore takes the bubble `\uEA71` (`circle-filled`) with the
  "Contains emphasized items" tooltip instead of a descendant's letter, and its
  own decoration still wins the color.
- The letter badge uses upstream `iconlabel.css` geometry: right inset 16 DIP,
  5 DIP gap from the label, `opacity: .75`, `font-size: 90%`, `font-weight: 600`.
  The bubble is 14 DIP at `opacity: .4` with a 14 DIP right inset. GDI has no
  alpha, so both opacities are composited against the row's actual fill by
  `BlendColor`; do not substitute a hand-picked dimmer color.
- A selected row in a focused list uses the selection foreground for both label
  and badge. This follows upstream's focused `.selected .monaco-icon-label` and
  `.monaco-decoration-badge-content` rules.
- `git.decorations.enabled`, `explorer.decorations.colors`, and
  `explorer.decorations.badges` are read by `CEditWnd`. Disabling colors or
  badges suppresses that half only; disabling the feature clears the table so no
  stale decoration survives.

Recorded divergences (omit, don't fake):

- **The badge can overlap a very long label.** Upstream shrinks the label
  element so the badge always has room; the native TreeView owns its own label
  width and will not yield it. The badge is drawn last, over the row, rather
  than the label being silently truncated by this view.
- **High Contrast uses the `highContrast` (hcDark) gitDecoration values in both
  contrast themes.** This product has one High Contrast palette and no
  hcDark/hcLight kind, and the Git extension registers no `highContrastLight`
  section for these colors anyway.
- **A folder's color comes from its lexicographically first propagating
  descendant**, because the table is a sorted path list rather than upstream's
  per-provider `TernarySearchTree` walk. With one provider the color set is the
  same; the choice among several differently-colored descendants can differ.
