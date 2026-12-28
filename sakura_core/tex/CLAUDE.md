# TeX source and PDF preview (#465)

See the [user workflow](../../docs/tex.md). `CType_Tex` owns type defaults and
section extraction. `CEditWnd::ExecuteTexCommand` checks the active document,
including its saved state for a build. Register the public LaTeX Workshop
[build and view command IDs](https://github.com/James-Yu/LaTeX-Workshop/blob/master/package.json#L784-L799)
in the workbench palette. Leave Ctrl+Alt+B bound to VS Code's secondary side bar.

`latex-workshop.build` explicitly runs one trusted PATH executable on a local
source. The [Tectonic CLI](https://tectonic-typesetting.github.io/book/latest/ref/v1cli.html)
is invoked with `--untrusted --only-cached` through the bounded process runner.
Use a fresh output directory for each request. A failure must never select an
old PDF. The editor has no VS Code extension host for build recipes or webviews,
so it offers a native, modeless preview, with no implicit package download,
automatic build, root detection or SyncTeX. Do not execute document directives.
Direct remote compilation is typed unsupported. A user may build through an
explicit Linux task and use `latex-workshop.view` instead.

`tex::PdfName` derives a sibling name. Only the caller knows its authority.
`PreviewRemoteTex` accepts bytes from the active RemoteFiles provider after
checking the request, session epoch, input URI and version. `LoadLocal` handles
only Win32 paths. One PreviewWindow per editor owns the immutable PDF and a
single worker. Closing signals cancellation. Render one page at a time through
[Windows.Data.Pdf](https://learn.microsoft.com/en-us/uwp/api/windows.data.pdf.pdfdocument).
Hosts lacking the SDK/runtime report renderer unavailability. No shell viewer
or HTML renderer is launched. Export creates a new file only. Markdown formulas
are handled entirely by [the Markdown preview](../markdown/CLAUDE.md).

## Reproducing the integration checks

1. In an isolated folder use the sample in the guide with `\newpage Second page`
   before `\end{document}` as `Example 名.tex`. Place a different one-page PDF
   at `Example 名.pdf`. Make `invalid.tex` contain an undefined command and put
   a copy of the one-page PDF at `invalid.pdf`. Prime Tectonic's cache with a
   trusted sample using the same fonts and packages in a separate folder.
2. Set `SAKURA_TEX_TEST_FOLDER` to that absolute Windows folder and run
   `tests1.exe --gtest_filter=TexDocument*.*` in the x64 Debug build. Check both
   pages, out-of-range rejection, diagnostics and byte preservation. On a
   build without the WinRT PDF SDK, expect RendererUnavailable and no pixels,
   with the same compilation and file preservation checks.
   For the graphics lifetime regression, also run the two selectors
   `TerminalDWriteRenderer.ShapesU23F5AndCachesRealGlyphIndex:TexDocumentLive.*`
   in one MSVC Release process with the same fixture. Check its exit code
   after GoogleTest prints its summary. Release the pages and streams before
   asking COM to release unused resources, retaining the normal unload delay.
3. The [remote fixture](../../tools/verify-remote-development.md) generates
   `tex/Preview 名.pdf` with two pages. Run `-Scenario workspace-features` on
   each transport. `RemoteTexLiveTest` checks the digest before rendering,
   ink on opposite sides on the two pages, a page beyond the end, wrong
   filename case and the out-of-root link. The runner sets
   `SAKURA_REMOTE_TEX_FIXTURE=generated`. This path requires no compiler.
4. For an additional byte comparison against the one-page Windows sample
   put the same `Example 名.pdf` under `senext-edit-fixture/tex`, without a
   lowercase copy. Keep the generated `outside.pdf` symlink. Set
   `SAKURA_REMOTE_TEX_FIXTURE=1` in addition to the transport variables and
   Windows folder in step 2. Run `tests1.exe --gtest_filter=RemoteTexLiveTest.*`.
