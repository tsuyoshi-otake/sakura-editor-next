# Native test diagnostics

## Running Tests

Use the [build, unattended filter and cleanup instructions](../../src/test/CLAUDE.md#running-tests)
from the repository root. An isolated profile can still open a real window.

If [inventory verification](../../src/test/CLAUDE.md#test-inventory) reports missing selectors,
compare the runner set with the `kind: test` entries in [modules.json](../../src/main/modules/modules.json).
Omitting `--runner` selects all declared Debug outputs. Explicit overrides must cover that entire set.
GoogleTest applies `GTEST_FILTER` even to `--gtest_list_tests`, so the headless CI environment can
hide valid tests during manual discovery. `collect` assigns fresh IDs for one runner and cannot
preserve the mappings for the other runners.

## Conditional native tests

Compare GoogleTest XML by full selector. A skipped case requires a completed,
passing result in the appropriate run. Keep disabled capture probes and cases
excluded by the unattended filter separate.

| Cases | Required setup and evidence |
| --- | --- |
| Remote live tests and workspace forwarding | Follow [the remote fixture instructions](../../tools/verify-remote-development.md) separately for WSL and SSH. Use fresh sync and edit folders per transport, opt in to transfers, provision the generated TeX sample and serve the HTTP fixture on Linux loopback. |
| SENP protocol, processes, owner composition and live GitHub | Use [the runtime probe](#senp-processes-and-rendering) with `--live-github <checkout>` for a signed-in GitHub CLI and a repository with issues, pull requests, completed jobs and accessible logs. Check both native and live XML files. The offline flag applies to Cargo. |
| Local debugger and forwarding | Supply the absolute interpreter path of an isolated debugpy environment in `SAKURA_DEBUGPY_TEST_PYTHON`. Verify adapter restart, outstanding I/O, a stopped Python session and binary relay shutdown. |
| TeX and terminal measurements | Set `SAKURA_TEX_TEST_FOLDER` to a disposable TeX sample with its engine cache prepared. Set `SAKURA_TERMINAL_BASELINE_OUTPUT` to a writable temporary JSON path. |
| Signature and handle inheritance | Use a signed Git for Windows executable from the MinGW64 or UCRT64 installation. Verify the original and a modified temporary copy. Run `InheritedHandleList.RealChildInheritsOnlyTheListedHandles` for the child-only selector. Set `GTEST_OUTPUT` to a fresh child XML path and pass a separate `--gtest_output` path to the parent. Check the child's result directly. |

### Explicit measurements and negative cases

Use a Release build, a 20-minute timeout and `--gtest_also_run_disabled_tests`
with this exact filter for both compilers. Write XML to a fresh scratch path
and check each selected case ran and passed. A filter matching nothing can
also exit successfully.

```
--gtest_filter=CSearchAgent.DISABLED_SearchStringMicrobenchmark:CpuDispatchTest.DISABLED_*Microbenchmark:CUtf8Test.DISABLED_Utf8ToUniMicrobenchmark:OutputServiceProviderMeasurement.DISABLED_CompileSelectedProviderWorkload
```

The CPU, UTF-8 and search measurements time fixed workloads. The Output test
needs `SAKURA_OUTPUT_BENCHMARK_CONFIGURATION=Release` and an unused JSONL path
in `SAKURA_OUTPUT_BENCHMARK_OUTPUT`. Scope both to the child. Timings from
concurrent runs only establish successful execution. For comparable runs use
[measure-output-provider.ps1](../../tools/measure-output-provider.ps1).
Keep the measurement selectors stable and opt-in.

The ordinary failure examples exercise fixture, alias and individual assertion
failures through GoogleTest SPI. Missing or extra failures fail the enclosing
example. `ClipboardEncoding` owns shared conversion settings and uses explicit
UTF-8 bytes and mocked clipboard access. `CZipFile.UninitializedApartment`
starts a fresh process and verifies COM is uninitialized before exercising
the failure path. Include these cases in shuffled runs.

## Build dependencies

- Keep `generate_miniz` a dependency of `tests1` only. Adding it to `ALL` breaks app-only builds.
  Resolve GoogleTest through vcpkg and check that a second unchanged build skips staging,
  the PPA stub, Miniz, test ZIPs and plugin assets. Keep FileTracker enabled in parent projects.
- `miniz-cpp/zip_file.hpp` emits function bodies, so including it twice causes duplicate definitions.
  Extend `ZipArchiveFixture.h` when another test needs archive access.

## Native fixtures

- Build [bounded-process-test-child](../../src/test/cpp/fixtures/bounded-process-test-child.cpp)
  beside tests1 in both builds. It starts the grandchild and reports its PID
  without reinitializing GoogleTest. The observer opens the live process
  before the 1,800 ms deadline and waits on that handle after timeout.
  The same fixture checks that the GitHub CLI policy removes ambient
  variables within the original 3,000 ms budget. Its negative control must
  detect a deliberately retained test variable without logging its value.
  [BoundedProcessRunnerTest](../../src/test/cpp/tests1/platform/BoundedProcessRunnerTest.cpp)
  also uses this child for pipe backpressure, end of input, independent output
  limits, observer rejection and nonzero exits. Keep the child independent
  of the editor and GoogleTest so startup does not consume the I/O deadline.

- A COM decoder can reject valid data silently if the test thread has no apartment.
  Reproduce with `x64\Debug\tests1.exe --gtest_filter=<Suite>.<Test>` in a fresh process.
  Use `cxx::COleInit` from `UiaTestSuite.hpp` or the scoped guard in `test-csakuraenvironment.cpp`.
  Never call `CoUninitialize` for an apartment inherited after `RPC_E_CHANGED_MODE`.
- Scope native saves with `CCurrentDirectoryBackupPoint`. `CDocEditor::OnAfterSave`
  switches to the target directory, and later charset tests locate their Rust
  fixtures by walking up from the process working directory.
- Initialize the character-width cache before constructing `CEditDoc`. In `LoadFinalization.*`,
  cover lossy success and assert all listeners run even when one throws.
- Run UI Automation lifetime cases together as well as in isolation. Stale window handles or
  event registrations can surface only when a later fixture reuses a handle.

## SENP processes and rendering

After rebuilding Debug, run each relevant probe from the repository root.

```cmd
py -3 tools/verify-senp-runtime.py --offline
pwsh -NoProfile -File tools/verify-senp-view-rendering.ps1
pwsh -NoProfile -File tools/verify-senp-view-rendering.ps1 -ProbeSet TreeViews
```

The [runtime probe](../senp-v2-runtime.md) sets `SAKURA_SENP_RUNTIME_FIXTURES` for the test peer
and WIT component. Check both C++/Rust codec directions, process cases and child exits.
Keep fixtures temporary and out of product outputs and installed extensions.

The rendering script enables the otherwise disabled capture probe. Compare screen pixels with
PrintWindow and check redraw noise at the same geometry. The tree probe uses delayed fixtures
for expansion, resize, scroll and refresh. Queue both pointer down and up or cancel before
dispatching. A synchronous down can block in the native TreeView drag-detection loop.
A hidden process can consume its first show request. Check visibility and hit testing
before reading pixels. Moving the pointer over a pane changes its title actions.
The probe prefers another monitor when available. It never hides user windows.

## Workbench persistence

- Recover an inactive input and reject the native commit. Verify that rollback removes exactly
  that input, reports rollback failure explicitly and permits retry after a successful abort.
  Edit events capture no text. Each requested flush captures one stable snapshot.
- Change the PID and keep the same profile. The Machine key `workbench.layout` and payload
  must remain stable. Distinguish missing, unavailable and corrupt data. A later shutdown must
  preserve unknown schema versions. Simulate a second writer with a newer global revision.

## Workbench interactions

- Reject duplicate IDs and invalid extents without applying partial geometry. Cancel a splitter
  drag and assert zero persistence callbacks. Mutate layout in a listener and verify delivery
  queues the next revision. Focused Views must belong to the visible active container.
- Seed `Bootstrap().UserDataProfile().Resources().Settings()` with a profile distinct from Control.
  Pass the selected ID to every `ConfigurationTarget`. Test disabled, unknown, unsupported and
  throwing commands separately. Keep legacy integer aliases confined to Menu and Keybinding.

## Tasks and panel services

- Exercise empty and reordered multi-root workspaces. Assert folder overrides stay local,
  invalid reloads retain last-good data and task artifacts never enter effective Settings.
  Verify argv boundaries, PowerShell quoting, working directory, terminal size and one exit result.
- Trigger stop from a callback and check the external owner waits for callbacks and watchers
  before publishing `Stopped`. Exercise close before start and during startup with a shared deadline.
- Check full marker URIs and ranges, UTF-8-safe Output truncation, active-channel fallback
  and repeated reveal requests. For matchers, combine malformed captures and size limits with
  multiline loops and relative paths lacking a workspace root.

## Per-image diagnostics

Check `Image File Execution Options` for Full Page Heap on `tests1.exe` before diagnosing
slow allocations. Leave instrumentation enabled for fault and lifecycle tests. For timing only,
use a differently named copy under a task-specific temporary directory if the suite has no
executable-relative resources. Run from the repository root and record matching SHA-256 hashes,
command, timeout, exit status and process cleanup. Keep the original timing threshold.

The [32 MiB Rich Edit test](../../src/test/cpp/tests1/workbench/SenpTextResourceViewTest.cpp)
automates this separation. Its parent creates a private temporary directory,
copies the running image, launches only that selector, checks its exit and
collects four successive 8 MiB measurements. The child enforces 60 seconds
for the 512 appends and reports completion only after validating all text.
The parent bounds the entire process at 90 seconds including startup and
verification, and removes the copy on exit. Missing metrics fail the test.
All other native view tests run in the original image.
