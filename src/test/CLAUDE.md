# Test infrastructure

## Adding Tests

- Register sources in both `sakura_core/tests1.vcxproj` and its `.filters` file. Keep CMake discovery working.
  Stage generated inputs before use in both builds. A no-op build must skip them.
  [Miniz and tracking](../../docs/subsystems/tests.md#build-dependencies) stay scoped to their owning targets.
- Reuse `ShareDataTestSuite`, `EditorTestSuite` or `UiaTestSuite` for shared lifetimes.
  Own and balance each [COM apartment](../../docs/subsystems/tests.md#native-fixtures).
  Only `ZipArchiveFixture.cpp` includes `miniz-cpp/zip_file.hpp`.
- Keep live network and machine-specific tests opt-in. Keep new fixture rules beside the suite.
  See [platform](cpp/tests1/platform/CLAUDE.md), [workbench](cpp/tests1/workbench/CLAUDE.md)
  and [integration](integration/CLAUDE.md) for their contracts.

## Running Tests

1. From the root, run `build-sln.bat x64 Debug`. The app-only build skips tests.
2. Use a timeout. The full `x64\Debug\tests1.exe` can display editors with an isolated
   default profile, dialogs and other interactive UI. For unattended smoke runs use

   ```cmd
   x64\Debug\tests1.exe --gtest_filter=-MacroMgrTest.*:CPpaTest.*:SelectFileTest.*:FileDialog/FileDialogTest.*:CDlgProfileMgrTest.*:TrayWndTest.*:EditWndTest.*:WinMainFuncTest.*:WinMain/WinMainTest.*
   ```

   Check `--gtest_list_tests` before changing exclusions. Run affected excluded cases interactively.
3. Check that the runner, `tests1.exe` and test-launched `sakura.exe` exited even on failure.
   Stop only this run's survivors, parents first, and check again.

For the other Debug runners use `py -3 tools/build/sakura_build.py test components --context msvc-x64-debug`.
Run the [SENP process and rendering probes](../../docs/subsystems/tests.md#senp-processes-and-rendering) when affected.
A skipped process case cannot establish runtime support.
Leave [per-image diagnostics](../../docs/subsystems/tests.md#per-image-diagnostics) intact.

### Test inventory

Every addition, move, rename or retirement affects [the baseline](test-inventory.json).
Use `py -3 tools/build/sakura_build.py` with the following subcommands.

1. Build **all** declared test runners in x64 Debug, including
   `build component <id> --context msvc-x64-debug` per generated runner.
   Discover from original binaries without `GTEST_*`. New runners must support GoogleTest listing and filters.
2. Update with `test inventory refresh-runtime src/test/test-inventory.json`. Never use `collect`,
   partial discovery, a failed listing or an unexpected empty result.
   Preserve IDs with `--remap stable-test-id=runner-id::selector` after confirming a move or rename.
   When re-enabling a disabled case also pass `--enable stable-test-id` for its remap.
   For deliberate deletions use `--retire stable-test-id` and list retired IDs in the commit.
3. Run `test inventory verify-runtime src/test/test-inventory.json`. Expect zero missing
   and unexpected selectors for [every declared runner](../../docs/subsystems/tests.md#running-tests).
