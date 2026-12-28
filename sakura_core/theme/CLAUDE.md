# Theme tokens

- `CColorThemeRegistry` resolves the bundled dark/light JSONC themes by ID or
  label. Unknown settings use the saved mode. If loading fails, the compiled
  palette must match the embedded defaults. External themes remain unsupported.
- `CEditWnd::ApplyWorkbenchTheme` alone updates `CThemeService`'s process-local
  overlays and active light-kind flag, including on error. Publish one revision
  and invalidate affected surfaces. Only `ColorThemeKind.Light` selects light
  file icons. Never infer theme kind from brightness or saved mode.
- Keep [surface roles](../../docs/subsystems/theme.md#surface-colors)
  distinct. Primary Side Bar uses `sideBar`, the right host uses `panel` and
  the bottom Panel uses `bottomPanel`. Give buttons, focus, Quick Input fields,
  selection and drop targets their own tokens. Derive missing button hover
  colors from the resolved button background.
- [Pre-compose GDI tokens](../../docs/subsystems/theme.md#alpha-and-contrast)
  over the correct canvas and document the math. Preserve alpha for scrollbar,
  minimap, terminal drop and whitespace roles until the consumer knows the
  background. Selection and search override editor decorations.
- Keep [scope resolution](../../docs/subsystems/theme.md#scope-matching)
  independent of the tokenizer. Match descendant selectors by specificity,
  with later rules winning ties. Enabled semantic foregrounds take precedence.
- Keep system contrast intact. Suppress diff washes in High Contrast. Both
  contrast modes share the Git extension's hcDark values. Send decoration
  roles through `ExplorerPalette` so Explorer never reads theme keys.
- Update every positional initializer and exact-token test with palette changes.
  Check live theme switches at supported DPIs, including High Contrast and
  fallback paths. Verify retained controls repaint with the new snapshot.
