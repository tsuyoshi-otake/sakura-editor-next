# Native ViewContainer and View projection

- `IViewContainerPage`/`ViewContainerPagePool` owns the one-page-per-container
  mounting contract. A physical Part hosts a page; it is never a View identity.
- Dynamic page publication uses `ViewContainerPageRegistry::PrepareBatch` and
  `Commit`. Preparation owns every allocation and captures the registry revision;
  commit is one non-throwing swap and rejects stale, foreign, or reused batches.
  This is the native half of a larger catalog/page publication transaction.
- `CViewContainerPages::PrepareContributedPages` applies the same fence to its
  canonical contribution and page-id sets. Before `Create` it stages startup
  factories without advertising pages; afterward it appends the live registry
  and all Part-facing IDs in one allocation-free commit.
- `ProjectHostViewPages` groups Views only when their product-owned provider
  supplies `factoryForContainer`. It calls that factory once per container and
  publishes one page descriptor. A singleton `factory` still rejects a second
  View, and mixed providers in one container fail closed. This distinction keeps
  the ViewContainer/View layers intact instead of fabricating one page per View.
- `CSenpViewContainers` prepares one generation of native containers and Views
  hidden before publication. Every View requires a real native body factory;
  missing providers, malformed batches and unsupported destinations fail closed.
  Packages never receive factories, callbacks, HWNDs or UI Automation providers.
- A View retains its body, collapse and preferred size when hidden or moved
  between supported containers. Closing an old container cannot destroy a View
  moved elsewhere. Owner Close revokes callbacks before destroying all bodies;
  retained factories and focus tokens cannot recreate that generation.
- `ApplyLayout` consumes committed placement/visibility snapshots. It validates
  every owned View before native movement and compensates changed parents on
  failure. Failed compensation closes the generation. A missing native body or
  unexpected window destruction makes the whole projection unusable.
- The body owns its descendants and discards `interactionChanged` on Close.
  Report descendant focus and mouse entry/exit changes so the projection can
  coalesce one posted refresh. There are no polling timers or host I/O here.
- A fatal native body failure calls `projectionFailed`; this marks the cohort
  unusable without deleting the body during its own callback. Discard this
  callback on Close too. A provider's ordinary loading/error state is not a
  native projection failure.
- `ViewPaneLayout` bounds the stack to 64 panes; layout distributes surplus in
  O(N), preserves minimum extents, and scrolls the container when they exceed
  available height. Even a viewport shorter than a header must have valid scroll
  bounds. Collapse, visibility, native focus and owner revocation remain distinct.
- `ViewPaneChrome` is shared with SCM. The verified VS Code header is 22 DIP,
  with a 16-DIP twistie and 2-DIP side margins, 11-DIP uppercase title, and
  2-DIP action padding / 4-DIP gap / 8-DIP trailing margin. CJK thread UI
  languages use normal weight; other languages use bold. Do not revive SCM's
  previous 30-DIP header as a second standard.
- A native header owns its accessibility lifetime. Invalidate it and call
  `UiaReturnRawElementProvider(hwnd, 0, 0, nullptr)` at WM_DESTROY; reject
  WM_GETOBJECT during revocation. Invalidation alone does not clear Windows'
  HWND/event map and failed the combined UIA test despite passing in isolation.
- **Side Bar presentation (#470).** The left and right `CWorkbenchPanelHost`
  windows buffer their own title, actions and descendant page windows together.
  Keep that boundary at the Side Bar. The bottom Panel owns its presentation.
  Reserve repaint during page attachment, and let the committed layout present
  the final state. A synchronous child paint can expose the previous title.
  Verify both themes by capturing the visible Part throughout the switch.
  Check the title and body separately against the two settled frames.
- **Who publishes the frame decides whether a switch flickers (2026-09-11, #298).**
  `CSenpViewContainers::Impl::Layout` runs several times for one Side Bar page
  switch -- `Attach`, `LayoutProjection`, then `SetProjectionVisible` -- so a
  synchronous `RDW_UPDATENOW` there put every intermediate state on the screen
  and the extension views visibly flickered while the built-in containers, which
  defer to the one committed frame, did not. `Layout` therefore takes a
  `publish` flag: the workbench-driven entry points (attach, projected bounds,
  projected visibility, palette, `ApplyLayout`) only reserve the repaint and let
  `CEditWnd`'s committed-frame redraw or the host's own invalidation publish it,
  while a gesture that originates inside the container (collapse, keyboard move,
  sash drag, wheel scroll, title actions) owns its frame and still publishes it
  synchronously. This does not weaken the #17 rule in
  [`../../window/CLAUDE.md`](../../window/CLAUDE.md); it names the one owner of
  that single frame instead of letting every layer publish its own.
- A pane and the container root move with `SWP_NOCOPYBITS` for the same reason
  the Panel host does: the default bit copy smears the old content across the
  moved rectangle before `WM_PAINT` arrives. The sash decides show-or-hide once
  per pass; hiding it and showing it again within one layout was a guaranteed
  intermediate frame. `Attach` lays the panes out while the container is still
  hidden and shows it afterwards, so a retained page never appears at its
  previous geometry first.
- A view pane creates its header BUTTON up front, and a title action BUTTON
  (with the one tooltip window the action buttons share) the first time that
  action slot is used; the button then lives as long as the pane and is only
  hidden when its action goes away. Creating all eight slots and the tooltip
  for every pane cost about 30 ms on each window start for the built-in views
  (#413). A late button is moved directly behind its predecessor so the child
  order stays header, actions in slot order, body. Code that walks
  `Pane::controls` must skip a slot whose `window` is null.
- An owner-draw header or action BUTTON (and the declared tree view's Retry)
  returns 1 for `WM_ERASEBKGND`; its `WM_DRAWITEM` already fills the whole item.
  Showing a page erases a newly visible child synchronously with the btnface
  brush while `WM_PAINT` arrives a frame later, so the headers flashed as white
  boxes and then blinked out and back during a switch (#298 follow-up).
- The visual probe has no `CEditWnd`, so the fixture's `CommitFrame` stands in
  for the frame commit after every workbench-driven gesture. Without it the
  capture races an asynchronous paint and reports stale pixels that the real
  window never shows. `SenpViewContainer.LayoutReservesItsRepaintAndShowsAPageOnlyAtItsFinalGeometry`
  pins both halves: no frame is published during a switch, and the pane already
  has its final width when the container becomes visible.
- The built-in Outline header is also an inside-container gesture. Its collapse
  request updates the shared View state and final child bounds, then the host
  publishes that frame synchronously. A deferred host repaint left the old
  Outline rows beneath the collapsed header in all five collapse trials of a
  ten-transition screen capture (2026-09-23); expansion did not exhibit it.
  Keep the synchronous redraw in `RequestOutlineExpanded`, after the accepted
  request and final layout, so model-driven projection through
  `SetOutlineExpanded` still reserves rather than publishes its repaint. Run
  `tools/rendering/measure-frame-coherence.ps1 -Gesture OutlineToggle
  -ActivityBarPage Explorer -PresentedScreenOnly` for the direct screen gate;
  the same-geometry screen/PrintWindow gate checks independent capture noise.
- The built-in page wrapper paints its uncovered area with the current Side Bar
  background. The Outline child dialog is created lazily, so an expanded empty
  Outline otherwise leaves the wrapper's pixels white under a dark theme.
  Paint both `WM_PAINT` and `WM_PRINTCLIENT`, and invalidate visible wrappers
  when the palette changes. `ContributedPageTransaction.EmptyOutlinePagePaintsTheSelectedSideBarColor`
  checks the empty page and both dark and light palette projections.
- A retained Outline uses the shared ViewPane header and can outlive a native
  child theme reset. On repeated palette projection, `CDlgFuncList::SyncColor`
  checks the tree and list colors before reusing the cached appearance.
  In Light, compare the Outline background before and after Explorer to
  Search to Explorer, then resize it. The empty native tree must keep the
  Side Bar background throughout.
- Current supported placement is within this owner cohort. A product-owned or
  foreign cohort page without a retained-View transfer contract returns
  `Unsupported`. The pure catalog can describe a wider destination; that alone
  is not native support. Cross-cohort transfer and fallback require a complete
  publication/retention transaction before enabling that capability.
- The current projection captures collapse/size through `Snapshot` and accepts
  restored values at construction; it performs no durable writes. Profile
  restoration and dynamic package publication must be wired by native
  composition (U06). The v2 package gate is released now that the body, command,
  persistence and tool adapters exist. The two GitHub packages were offered
  rather than installed while those capabilities were incomplete; since #337
  they are installed by default, including into existing profiles on update
  (see the default-installation divergence in `../../senp/CLAUDE.md`).

Run the focused `SenpViewContainer`, `ViewPaneStackLayout`, existing page/layout,
SCM and `CustomUiAutomationProvider` tests after a solution build. Use
`tools/verify-senp-view-rendering.ps1` for the separately enabled visual probe;
ordinary tests never keep a window waiting for an external driver. Screen-vs-
PrintWindow evidence must include a same-geometry full-redraw noise floor and
prove both the gesture and process cleanup. The probe's stock EDIT body is a
test fixture, not a shipped Tree View or document provider.

- Contributed page removal revokes factory registration before native cleanup,
  then releases the pool entry including closed tombstones. Removal invalidates
  prepared additions and rejects a batch containing builtin/unknown pages before
  changing anything. Reentrant publication is blocked during removal. The SENP
  publication owner checks its exact catalog generation before removing pages;
  an obsolete owner must never unregister a replacement generation.
