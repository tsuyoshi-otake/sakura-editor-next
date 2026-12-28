# Sakura Editor NEXT

## VS Code compatibility takes priority

- Match actual VS Code behavior. Check uncertain defaults, placement, shortcuts,
  commands and failure states against VS Code before implementing them.
- Keep Parts, ViewContainers and Views distinct. Use the exact upstream command,
  Part, ViewContainer and View IDs. Preserve their lifetimes. Outline belongs to
  Explorer in the Primary Side Bar. The Secondary Side Bar starts empty.
- Fail closed with a typed unsupported result. Never substitute a placeholder or
  unrelated legacy action. Record platform constraints and the chosen behavior
  in the owning `CLAUDE.md`, linking to design details when needed.

## Repository scope

- Work directly on `main` in `tsuyoshi-otake/sakura-editor-next`. Specify the
  repository explicitly in hosted CLI calls. Create or reuse a tracking Issue.
  Branch or open a PR only if requested this turn. Commit only when asked, and
  push only when asked. Write detailed English commits referencing the Issue.
- Upstream is read-only reference material. No fetch/pull, remote changes, Git
  operations or Issue/PR changes there without explicit authorization. Confirm the
  exact target and action first and keep upstream work separate. Change `externals/`
  only for requested integration or upstream work.
- Apply scoped `CLAUDE.md` files along the affected paths. Keep local rules there.
  Link to [design notes](docs/subsystems/README.md) for non-obvious constraints.
  Leave run logs and historical test counts out. Keep `.claude/memory/` untracked.

## Changes and verification

- Keep UI dependencies pointing toward stable core contracts. Preserve cleanup and
  explicit completion on every exit. Keep user-facing Japanese and existing identifiers.
- Edit inputs to generated headers (`Funccode_define.h`, `Funccode_enum.h`, `version.h`).
  Update both MSBuild project and filters for C++ source changes. Check CMake separately.
  Keep `.cpp`/`.h` ASCII or UTF-8 with BOM, `.rc`/`.rc2` UTF-16 with BOM.
- [Build from the root](CONTRIBUTING.md#ビルド手順). `build-dev.bat x64 Debug` builds the app only.
  Use `build-sln.bat x64 Debug` before tests. Read [test precautions](src/test/CLAUDE.md#running-tests)
  before unattended runs. Check MSBuild orchestration in Debug and Release, shared CMake
  on MinGW too. Run `run-cppcheck.bat <Platform> <Configuration>` where applicable.
- Replicate CI Python installs in a task venv with
  `uv pip install --require-hashes --no-build --no-deps -r requirements.txt`.
  Keep [build documentation](tools/CLAUDE.md) in sync with interface changes.
- For layout, paint, invalidation or movement use [dual captures](.claude/skills/stale-pixel-verification/SKILL.md).
  For startup compare medians of at least five identical runs using the
  [measurement procedure](tools/startup-performance.md) and [baselines](.claude/skills/startup-benchmarks/SKILL.md).
