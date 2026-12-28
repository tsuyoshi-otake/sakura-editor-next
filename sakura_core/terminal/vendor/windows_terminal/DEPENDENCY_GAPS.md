# Dependency gaps and integration boundary

This vendor drop tracks the pinned upstream files while excluding the Windows Terminal framework and host layers. Sakura compiles a dependency-closed parser/input subset through Sakura-owned adapters and compatibility code; it does not adopt the upstream application, renderer, or host architecture.

## Integrated dependency-closed subset

- `src/types/CodepointWidthDetector.cpp`, `src/terminal/parser/stateMachine.cpp`, `src/terminal/input/terminalInput.cpp`, and `src/terminal/input/mouseInput.cpp` are compiled without Sakura's `StdAfx` PCH with the upstream interface headers.
- `stateMachine.cpp` uses Sakura's `CallbackBoundary.h` to preserve callback failure results and captures `this` explicitly. The parser owns its engine. The imported subset omits external engine access, injection markers, last-character tracking, post-CSI callbacks and external mode changes. The same ANSI and C1 initialization and CSI transitions run on each chunk.
- `CodepointWidthDetector.cpp` and its header keep forward grapheme scans and the original tables. The adapter reads the first cluster. It never scans backwards or registers a renderer for width decisions. Ambiguous characters keep their original default of one cell. Verify split graphemes and emoji sequences when updating this subset. The width detector limits `msvc::forceinline` annotations to Microsoft-compatible compilers.
- The input encoders need only the combined Ctrl and Alt masks from `src/types/inc/IInputEvent.hpp`. Keep this header pinned for provenance and the two combinations in the compatibility header. Neither encoder synthesizes input records. The local import omits queries for input modes and Kitty flags, the unused flag stacks and unused enumset operations. Sakura continues to disable the Kitty keyboard protocol explicitly.
- The private engine interface in `IStateMachineEngine.hpp` borrows `VTParameters` and its spans only for the synchronous dispatch. Rebuild both the engine and parser when updating this interface. In `DispatchTypes.hpp`, numeric parameters, flags and subparameter spans require explicit construction. The parser preserves the difference between an omitted parameter and zero. The VT identifier formatter and digit accumulator need no instance state.
- The parser accepts explicit engine ownership. Its tracing calls use a stateless private adapter, leaving the ETW sources intact. The parser flushes any cached partial sequence before the current run and stops on failure. The imported `src/types/inc/utils.hpp` omits the declaration and flags for the unimplemented upstream paste filter. Sakura owns paste encoding in `EncodeTerminalClipboardPaste`.
- The parser starts with an empty run in `stateMachine.hpp`. In `terminalInput.hpp` and `terminalInput.cpp` the four code units start at zero. The keyboard helper creates its zero-initialized key array lazily, retaining the layout lookup on the first translated key. The two upstream warnings about uninitialized members no longer need local suppression.
- The constructor change to `terminalInput.cpp` initializes the scalars of `EncodingHelper` to zero and constructs its empty `std::wstring_view` directly. Clearing the object with `memset` assumes that an all-zero representation denotes a valid empty view. When updating the snapshot, check whether upstream has removed the bytewise initialization and verify the key encoding tests. The upstream hash remains in `IMPORTED_FILES.md` alongside the LF-normalized local hash.
- `src/terminal/parser/tracing.cpp` remains a pinned, hash-tracked source snapshot but is not compiled. Its ETW tracing is not required for terminal operation and is supplied by a Sakura-owned no-op compatibility implementation, avoiding the incompatible Shift-JIS execution-charset and TraceLogging pragma combination.
- `sakura_compat/WindowsTerminalCompat.{h,cpp}` supplies the selected upstream files' private PCH contract: Win32 declarations, fmt, Microsoft GSL, WIL, the required TIL subset, parser logging, and the keypad feature policy.
- `src/terminal/parser/precomp.h` and `src/terminal/input/precomp.h` are Sakura-owned PCH replacements. `src/terminal/types/inc/utils.hpp` forwards the exported utility declarations for the upstream relative include.
- `terminal/unicode/TerminalGraphemeWidth.cpp` is the one-way adapter. Public Sakura model/parser headers do not expose vendored types.
- `TerminalModel` uses this adapter for Unicode 16.0 grapheme boundaries, emoji sequences, and cell width.
- `terminal/parser/TerminalParser.{h,cpp}` adapts `StateMachine` to Sakura's terminal model, and `terminal/input/SakuraTerminalInputAdapter.{h,cpp}` adapts the upstream keyboard, mouse, and focus encoders to Sakura input events.

## Deliberately excluded dependencies

- Sakura consumes the resolved vcpkg packages fmt 10.1.1, Microsoft GSL 4.0.0#1, and WIL 2023-10-28. Their installed `share/{fmt,ms-gsl,wil}/copyright` payloads are staged under `sakura_core/terminal/vendor/licenses/` for release packaging.
- The compatibility boundary implements only the TIL and checked-arithmetic surface required by the selected translation units. It does not import Chromium `base`, the full upstream TIL implementation, or the Windows Terminal feature framework.
- Windows Terminal's ETW `parser/tracing.cpp` is deliberately excluded from compilation. Sakura uses no-op tracing only, and does not import a Windows Terminal telemetry host or TraceLogging provider.
- The remaining Windows Terminal parser/input files, renderer, host, XAML/WinUI, TextBuffer, application layer, build metadata, tests, fuzzers, and generated-tool projects remain excluded.

The integration changes above preserve the upstream namespaces and the inputs and outputs of the operations used by the Sakura adapters. The compatibility shims and Sakura adapters are local files and are not represented as upstream imports.

## MinGW compatibility boundary (Issue #83)

The MinGW build uses the same dependency-closed subset; it does not enable a
second terminal implementation. `sakura_compat/` supplies the narrow compiler
surface needed by the unchanged imports: the `__assume` caller contract, the
two ETW declaration headers required by `tracing.hpp` (the tracing TU remains
excluded), and the `wil::unique_hfile`/`wil::str_printf` declarations reached by
the selected parser/input headers. These shims are added only to the MinGW
include path and do not shadow the MSVC SDK or WIL headers. The WIL portion is
limited to the typed flag-operation macros reached by the selected input files.

This is not a general WIL or Windows SDK port. Any new vendor usage outside
this closed surface must either remain an advisory MinGW boundary or receive a
separate compatibility decision; do not grow the shim opportunistically.
