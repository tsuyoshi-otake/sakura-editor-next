# CI workflows

- Keep `pr-gate.yml` the required PR parent. Plan the exact base/head once.
  Unknown diffs require full checks. Keep publishing and cache writes on trusted
  pushes. Preserve minimal permissions and reviewed pins. Respect the three-day
  dependency cooldown, including uv and manually updated tools.
- [MSVC](../docs/subsystems/ci.md#windows-build-contract) requires both x64 configurations,
  explicit package restore, `build-sln.bat`, the shared headless suite and component
  tests. Keep host Python coverage across the matrix. Preserve [Rust checks](../docs/subsystems/ci.md#rust-audit-and-tests)
  and audits of both lockfiles.
- [MinGW](../docs/subsystems/ci.md#mingw-evidence) is advisory only at job level.
  Keep command failures visible, locked MSYS2/CRT, both C++ selectors, execution
  counts and rebuild evidence. Use [pinned tools](../docs/subsystems/ci.md#tool-versions-and-permissions)
  without third-party package feeds.
- Run tests before packaging. Keep [listing production](../docs/subsystems/ci.md#release-listings)
  separate from the solution. [Promotion](../docs/subsystems/ci.md#release-promotion)
  requires trusted main checks, exact source and provenance, verified payloads
  and helpers from `github.workflow_sha`. Preserve timestamp strings.
- Check YAML, matrix conditions and event-specific paths. Run relevant contract
  tests under `src/test/py`, including trusted-push paths absent on PRs.
  Preserve UTF-16LE BOM and CRLF for PowerShell in the working tree.
