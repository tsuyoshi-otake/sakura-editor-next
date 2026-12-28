# TextMate tokenization

- Own grammar compilation, Onigmo matching, line tokenization and the incremental
  cache here. SENP selects enabled grammars. `CEditView_Paint` passes outer-to-inner
  token scopes to the theme resolver. Keep both modules independent of one
  another and keep workbench dependencies out of the tokenizer.
- Parse JSON via `JsoncDocument` and preserve pattern array order. Never resolve
  XInclude, DTDs or declared entities in plist input. Respect the
  [grammar limits](../../docs/subsystems/theme.md#grammar-limits)
  around nested repositories, captures, root scopes and `$base` resolution.
- [Link Onigmo statically](../../docs/subsystems/theme.md#onigmo-linkage)
  with `ONIG_EXTERN=extern` at the C++ include. Never compile the C sources
  into editor or test projects. TextMate uses UTF-8, but bregonig needs CP932
  in the shared package. Keep package manifests and module outputs in sync.
- [TextMateLineCache](../../docs/subsystems/theme.md#incremental-line-cache)
  stores only the visited prefix. Track invalid ranges over the full logical
  line count. Splice the edit delta, retain a valid convergence anchor and
  reset on full edits or count mismatches.
- Resolve from the first invalid line within the UI paint budget. Compare
  stacks structurally, including the owning grammar and substituted end rule.
  Stop propagation at convergence without clearing unrelated invalid ranges.
  Keep prior tokens visible and report the first newly invalidated line.
- Exercise [the focused suites](../../src/test/cpp/tests1/textmate/), including UTF-16 match offsets, malformed
  grammars and multiline state. Check edits crossing the unvisited suffix and
  verify selection, search and High Contrast retain precedence over token colors.
