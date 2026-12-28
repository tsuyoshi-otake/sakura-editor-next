# Build tools

- Run [entry scripts](../CONTRIBUTING.md#ビルド手順) from the root. Validate documented platforms,
  quote paths, use `setlocal` and `/nr:false`, propagate child exit codes and clean up.
  Keep [assembly listings](../sakura_core/CLAUDE.md#msbuild) opt-in.
- Update [build steps](build.md), [scripts](build-batchfiles.md), [variables](build-envvars.md)
  and [tool discovery](find-tools.md) with the interface. Expose `NUM_VSVERSION`, keep
  `ARG_VSVERSION` internal. Use `SKIP_CREATE_GITHASH=1` only for stable comparisons.
- Keep dependency checks incremental. No fixed sleeps. Bound retries
  to exact executable replacement or transient downloads within the original deadline.
  Fail compilation errors, 404s and checksum mismatches immediately.
- Scope native path aliases by owner token, never launcher PID. Lock the parent
  only during creation and cleanup. Preserve live junctions and Python 3.10
  compatibility. Exercise races with real processes in an isolated alias root.

## Checks

- Before CI require `py -3 tools/build/sakura_build.py --format json lint checkout-invariance`
  and `py -3 tools/build/sakura_build.py generate --check`. They check different properties.
- Run `python -m unittest discover -s tools/build/tests -p "test_*.py"` for the CLI.
  Workflow tests live in `src/test/py`. Architecture tests use pytest.
- For [dependency changes](../src/main/CLAUDE.md) regenerate and check the ledger.
  If the Rust Unicode version changes, update the pins, generated header and
  `sakura_uri_tests` together. Run [the generator](generate-unicode-lowercase-table.py)
  with `--ucd-dir <pinned-data>`, then repeat with `--check`.
