# CI and release boundaries

[Workflow rules](../../.github/CLAUDE.md) · [Build commands](../../tools/build.md)

## Windows build contract

The [PR gate](../../.github/workflows/pr-gate.yml) decides once from the exact
base/head diff. Only known documentation additions and edits from the same
repository can omit native jobs. Missing evidence, renames, deletes and unknown
paths require full coverage. An unreadable diff fails planning.

- Warming vcpkg's binary cache does not materialize the active package root.
  Always run restore, including after a plan-hash cache hit, to validate it.
  Scope [restore and design-time checks](../../src/test/py/test_package_restore_gate_scope.py)
  to owned native projects. The root targets also reach C# and generated projects.
- Run CTest with the [shared suite selection](../../src/test/headless-suite-selection.env)
  and run generated [component tests](../../src/test/py/test_component_test_runners_ci.py)
  separately. When sharing Python suites across legs, check the effective CTest
  registration on both legs and the fallback for retries.
- PRs omit distribution steps. Exercise help, BmpTools, installer and ZIP consumers
  separately when changing shared build orchestration.

## Release listings

LTCG in `tests1` can replay product objects' `/Fa` paths. Keep solution listings
off. A product-only pass owns the final EXE, PDB and listings together.

On a main push the Release consumer can [adopt a parallel build](../../tools/build/tests/test_ci_listings.py)
**before** CTest. Verify repository, SHA, run, attempt, package plan, production
settings and every digest. A missing download permits a local product pass.
A malformed handoff fails. Never replace the application after testing.

## Rust audit and tests

Audit both locked workspaces and preserve publisher, hash and version checks.
Keep the [pinned native toolchain](../../src/test/py/test_native_rust_toolchain_parity.py)
shared by MSVC and MinGW. A linked Rust candidate does not authorize a provider
change. Verify the compiled backend marker and packaged executable digest.

## MinGW evidence

The advisory setting belongs to the job. A failing command must still fail its
step. Check executed XML cases for Output conformance and encoded EOL coverage.
Retain the rebuild trace against the binaries actually tested. Both MinGW
configurations are required for **release promotion**.

## Tool versions and permissions

Use reviewed pins for actions, uv, RustSec tools and MSYS2. Apply the
[CRT pin](../../src/test/py/test_mingw_crt_pin.py) after both locked MSYS2 setups.
Restore caches on any event but save only on trusted pushes. Never let a PR
publish production artifacts or replace a trusted cache.

## Release promotion

1. Resolve the canonical tag against a reachable main commit and matching build
   revision. Require [trusted source checks](../../src/test/py/test_release_promotion_source_checks.py)
   from GitHub Actions. Reject active retries. Preserve timestamp strings.
2. [Reuse](../../src/test/py/test_release_package_reuse_contracts.py) only a proven
   main-push record and its exact archives. Missing evidence permits an exact-SHA
   rebuild. Contradictory evidence fails closed. Validate both paths identically.
3. Check installer and executable hashes and versions. Smoke-test the packaged
   bytes in isolation. Use helpers from `github.workflow_sha` throughout.
4. Grant `contents: write` only to the final publish job. Verify the draft's
   uploaded digests before making it public. Keep the standalone installer
   name compatible with [the updater](update.md#release-trust).
