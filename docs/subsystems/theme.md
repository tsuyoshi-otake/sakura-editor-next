# Native colors and TextMate tokenization

[Theme rules](../../sakura_core/theme/CLAUDE.md) · [Tokenizer rules](../../sakura_core/textmate/CLAUDE.md)

## Surface colors

| Role | Resolution and common traps |
|---|---|
| Bundled dark theme | Explorer uses `sideBar.background` (#293134). The right host and bottom Panel both default to #252526 but have independent fields. |
| Button hover | VS Code's `button.hoverBackground` fallback scales the resolved HSL lightness by 1.2 for dark and 0.8 for light. A focus accent cannot supply the button state. |
| Quick Input | Resolve `quickInput.background`, `input.*` and `list.*` separately. A selected row's fill and focus outline can differ. |
| Drop targets | A list uses `list.dropBackground` and system highlight in High Contrast. A terminal overlay falls back from `terminal.dropBackground` to `editorGroup.dropBackground`. |
| Git decorations | Use the Git extension's ten `contributes.colors` defaults. Sakura shares one High Contrast palette and the extension has no separate hcLight section. |
| File icons | VS Code applies light overrides under the `.vs` class only. High Contrast Light uses the base icons despite mapping to `ThemeMode::Light`. |

## Alpha and contrast

GDI text requires opaque colors. For example, VS Code's dark
`descriptionForeground` at 70% of #CCCCCC on #1E1E1E yields #989898.
Recompute literals if the canvas changes. High Contrast uses `COLOR_WINDOWTEXT`
for descriptions and `COLOR_GRAYTEXT` only for disabled text. Inserted,
removed and diagonal diff fills resolve over the editor canvas. Their upstream
contrast defaults are null, represented by the window color.

`ResolveOverlayScrollbarColors` blends each state over its owning surface.
Blend `editorWhitespace.foreground` over the editor canvas when painting tabs,
spaces, control marks and EOL. After a Light switch, check that these figures
do not leak classic dark backgrounds. Classic colors apply without a theme.

## Scope matching

`CEditView_Paint` passes `TextMateToken::scopes` as a plain vector of strings
to `TextMateScopeColorResolver`. Match whitespace-separated descendant selectors
in ancestor order, summing matched dot segments. An empty selector supplies a
default. Fail closed on direct child, exclusion and grouping operators
(`>`, `-`, `|`, `,`). See `TextMateScopeColorResolverTest` for tie handling.

### Grammar limits

- Only root repository entries resolve. `$base` uses `$self` in the absence of
  injection. The root rule omits the grammar's outer `scopeName`.
- Nested capture patterns compile without re-tokenizing the range. Group zero
  adds no scope. Preserve the owning grammar on external frames.
- The JSONC object map sorts keys. Rely on array order and named lookups.
  Plist `data` and `date` remain strings. A declared external entity reference
  must fail as unknown in `TextMatePlistGrammarLoaderTest`.

## Incremental line cache

Following VS Code's `TrackingTokenizationStateStore`, invalid lines form sorted
disjoint half-open ranges. With R ranges, an edit updates ranges in O(R) and a
lookup costs O(log R). A million-line reset should allocate no line entries.

- Keep the last replaced line's end state on the last produced line. A 1-to-1
  edit moves no entries. Mark at least one produced line invalid.
- An edit entirely in the unvisited suffix changes counts and ranges only.
  Crossing the boundary discards the affected stored tail since the last
  replaced line has no end state. Only unvisited lines lack prior tokens.
- Compare `endOrWhileSource` after begin-match substitution along with rule,
  grammar, names, while flag and parents. Exercise a multiline string that
  closes on the next line and an independent invalid range beyond convergence.

## Onigmo linkage

Onigmo NEXT derives from k-takata/Onigmo. Its static package serves both
TextMate and bregonig. Use `Onigmo::onigmo` in CMake. MSBuild auto-link does not supply the C++ include-site definition
needed to avoid `dllimport` and LNK4217. On MinGW the GNU `libonigmo.a` cannot
feed bregonig's nmake link. That path needs a COFF `onigmo_s.lib`.
`OnigmoRegexEngineTest` covers invalid patterns and UTF-16 capture offsets.
