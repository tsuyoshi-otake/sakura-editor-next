# Shared build and resources

- Align MSBuild and CMake. Generate into the configured build directory. Use
  `sakura.cmake` and the vcpkg manifest for packages. Change `Funccode_x.hsrc`
  or `version.h.in` at source.
- Both toolchains link one `sakura_native_ffi` per build tree.
  Use `rust/native/rust-toolchain.toml`.
  Keep `panic = "unwind"`, catch panics at every C export and return typed errors.
  Distinguish linked candidates from selected production providers. Keep UTF-16
  on C++ and MinGW Output on C++. Check the packaged backend marker and hashes.
- Stage tools and DLLs with explicit providers and matching licenses. Prefer
  the [pinned ctags archive](../test/py/test_ctags_provenance.py). Report fallbacks.
  Test provider changes in a clean output directory. Keep [bregonig and migemo](../test/py/test_runtime_artifact_providers.py)
  on their vcpkg targets. Audit wildcard DLL copies. CI uses no diffutils payload.
- Edit `dependencies/dependencies.json` for third-party metadata. Regenerate
  `NOTICE` and the SBOM with `py -3 tools/dependency_ledger.py generate`, then
  run `py -3 tools/dependency_ledger.py check`.

## Incremental builds

- Preserve shared `CMakeTools` across leaf Clean/Rebuild. Declare real inputs and
  outputs. Serialize shared materialization, use committed gitlinks and resolve
  symlinks. Publish completion only after success. Avoid unconditional touches.
- Scope `/nr:false` and `TrackFileAccess=false` to nested Visual Studio builds.
  Follow [listing rules](../../sakura_core/CLAUDE.md#msbuild).
- Check shared logic on MSVC Debug/Release and MinGW. Verify the second build
  skips unchanged child work. Never share intermediates between concurrent builds.
  Confirm compiler, linker and nested build processes exit.
