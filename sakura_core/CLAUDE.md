# Native application

- `WinMain` delegates startup, profile and process selection to `CProcessFactory`.
  [Control](_main/CLAUDE.md) owns cross-instance coordination.
  Each `CNormalProcess` creates one `CEditApp` with one document and frame.
  Initialize document-dependent services only after `CEditDoc` exists.
- Keep window and document state local. Never extend the `DLLSHAREDATA` ABI
  with revisioned platform state or endpoint metadata. Use [Control IPC](platform/controlipc/CLAUDE.md).
- Keep UI adapters downstream of service contracts. At phase boundaries update
  local invariants, the compatibility matrix and remaining legacy dependencies.

## MSBuild

- Keep shared PCHs narrow. Change `Funccode_x.hsrc` and version templates at source.
  Keep parent FileTracker enabled. Scope exceptions to [nested builds](../src/main/CLAUDE.md).
- Give generators and executable removal complete incremental inputs and outputs.
  Use `tools/Remove-FileWithRetry.ps1` for bounded replacement and retain failures.
  A repeat build must skip compilation, linking, deletion and unchanged children.
- [Assembly listings](../tools/build.md#アセンブリ一覧の生成) are opt-in.
  Finish solution/tests with listings off before a product-only `/m:1` pass.
  Delete provisional listings before Link. Keep parallel compilation and `/CGTHREADS:1`.
- If a Debug object uses a stale field offset, inspect its `CL.read.1.tlog`.
  A PCH-only entry is valid only when the PCH already covers every direct
  header. Rebuild affected objects if tracking missed inputs (#367).
