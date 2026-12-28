"""Executable contracts for the fail-closed main pull-request CI planner."""

from __future__ import annotations

import re
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[3]
TOOLS_BUILD = REPO_ROOT / "tools/build"
BUILD_WORKFLOW = REPO_ROOT / ".github/workflows/build-sakura.yml"
MINGW_WORKFLOW = REPO_ROOT / ".github/workflows/build-on-msys2.yml"
NATIVE_RUST_TOOLCHAIN = REPO_ROOT / "rust/native/rust-toolchain.toml"
SENP_RUST_TOOLCHAIN = REPO_ROOT / "rust/senp/rust-toolchain.toml"
CPU_DISPATCH_TEST = REPO_ROOT / "src/test/cpp/tests1/test-cpudispatch.cpp"

if str(TOOLS_BUILD) not in sys.path:
    sys.path.insert(0, str(TOOLS_BUILD))

from sakura_build_lib.ci_plan import (  # noqa: E402
    CiChangedFile,
    CiPlanError,
    changed_files_between,
    plan_ci,
)


BASE_SHA = "a" * 40
HEAD_SHA = "b" * 40
REPOSITORY = "tsuyoshi-otake/sakura-editor-next"


def decide(*changes: CiChangedFile | str, event_name: str = "pull_request") -> dict[str, object]:
    return plan_ci(
        changes,
        event_name=event_name,
        repository=REPOSITORY,
        head_repository=REPOSITORY,
        base_sha=BASE_SHA if event_name == "pull_request" else None,
        head_sha=HEAD_SHA if event_name == "pull_request" else None,
    )


class CiPlanDecisionTests(unittest.TestCase):
    def assertFull(self, result: dict[str, object], reason: str) -> None:
        self.assertEqual(result["mode"], "full_native")
        self.assertEqual(result["reason_codes"], [reason])
        self.assertEqual(result["jobs"], {"check_encoding": True, "native_build": True})

    def test_markdown_only_pull_request_omits_native_build(self) -> None:
        result = decide("README.md", "sakura_core/workbench/CLAUDE.md")
        self.assertEqual(result["mode"], "docs_only")
        self.assertEqual(result["reason_codes"], ["documentation_only"])
        self.assertEqual(result["jobs"], {"check_encoding": True, "native_build": False})

    def test_formal_sources_select_required_native_checks(self) -> None:
        for path in ("docs/formal/ControlStartupHandshake.tla",
                     "docs/formal/ControlStartupHandshake_Current.cfg"):
            with self.subTest(path=path):
                self.assertFull(decide(path), "native_or_unknown_change")
        self.assertEqual(decide("docs/evidence/結果 1.json")["mode"], "docs_only")

    def test_native_or_unknown_change_is_full(self) -> None:
        self.assertFull(decide("sakura_core/foo.cpp"), "native_or_unknown_change")
        self.assertFull(decide("unexpected.data"), "native_or_unknown_change")

    def test_issue267_rust_workspace_and_integration_paths_are_full_native(self) -> None:
        paths = (
            "rust/native/Cargo.toml",
            "rust/native/sakura_simd/Cargo.toml",
            "rust/native/sakura_native_ffi/Cargo.toml",
            "rust/native/sakura_unicode_core/Cargo.toml",
            "rust/native/sakura_document_codec/Cargo.toml",
            "rust/native/Cargo.lock",
            "rust/native/rust-toolchain.toml",
            "rust/native/sakura_simd/src/lib.rs",
            "rust/native/sakura_native_ffi/src/lib.rs",
            "rust/native/sakura_unicode_core/src/lib.rs",
            "rust/native/sakura_document_codec/src/lib.rs",
            "rust/senp/Cargo.toml",
            "rust/senp/Cargo.lock",
            "sakura_core/util/CpuDispatchRust.cpp",
            "sakura_core/util/RustUtf16Scan.h",
            "src/main/msbuild/sakura-rust-core.targets",
            "src/main/cmake/sakura-utf16-backend.cmake",
            "src/main/cmake/build-rust-sakura-core.cmake",
        )
        for path in paths:
            with self.subTest(path=path):
                self.assertFull(decide(path), "native_or_unknown_change")

    def test_adding_any_non_document_change_can_only_strengthen_the_plan(self) -> None:
        docs = decide("README.md")
        mixed = decide("README.md", "sakura_core/foo.cpp")
        strength = {"docs_only": 0, "full_native": 1}
        self.assertGreaterEqual(strength[str(mixed["mode"])], strength[str(docs["mode"])])

    def test_delete_rename_copy_and_type_change_are_full(self) -> None:
        for status in ("D", "R100", "C100", "T"):
            with self.subTest(status=status):
                self.assertFull(
                    decide(CiChangedFile("docs/README.md", status)),
                    "native_or_unknown_change",
                )

    def test_empty_diff_and_fork_are_full(self) -> None:
        self.assertFull(decide(), "no_changed_files")
        result = plan_ci(
            ["README.md"],
            event_name="pull_request",
            repository=REPOSITORY,
            head_repository="someone/fork",
            base_sha=BASE_SHA,
            head_sha=HEAD_SHA,
        )
        self.assertFull(result, "untrusted_or_unknown_head_repository")

    def test_main_push_and_other_non_pr_events_are_always_full(self) -> None:
        for event_name in ("push", "workflow_dispatch", "workflow_call"):
            with self.subTest(event_name=event_name):
                self.assertFull(decide("README.md", event_name=event_name), "non_pull_request_event")

    def test_invalid_sha_and_escaping_path_are_rejected(self) -> None:
        with self.assertRaisesRegex(CiPlanError, "base SHA"):
            plan_ci(
                ["README.md"],
                event_name="pull_request",
                repository=REPOSITORY,
                head_repository=REPOSITORY,
                base_sha="not-a-sha",
                head_sha=HEAD_SHA,
            )
        with self.assertRaisesRegex(CiPlanError, "repository-relative"):
            decide("../README.md")


class CiRustNativeWorkflowContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.workflow = BUILD_WORKFLOW.read_text(encoding="utf-8-sig")
        self.mingw_workflow = MINGW_WORKFLOW.read_text(encoding="utf-8-sig")
        with NATIVE_RUST_TOOLCHAIN.open("rb") as stream:
            native_toolchain = tomllib.load(stream)["toolchain"]
        with SENP_RUST_TOOLCHAIN.open("rb") as stream:
            senp_toolchain = tomllib.load(stream)["toolchain"]
        self.toolchain = native_toolchain["channel"]
        self.senp_toolchain = senp_toolchain["channel"]
        self.native_toolchain_targets = native_toolchain["targets"]
        self.senp_toolchain_targets = senp_toolchain["targets"]

    def step(self, name: str) -> str:
        marker = f"    - name: {name}\n"
        self.assertEqual(
            self.workflow.count(marker),
            1,
            f"expected exactly one workflow step named {name!r}",
        )
        start = self.workflow.index(marker)
        end = self.workflow.find("\n    - name:", start + len(marker))
        if end < 0:
            end = len(self.workflow)
        return self.workflow[start:end]

    def test_toolchain_toml_is_the_single_exact_ci_pin(self) -> None:
        self.assertRegex(self.toolchain, r"^[0-9]+\.[0-9]+\.[0-9]+$")
        self.assertEqual(self.toolchain, self.senp_toolchain)
        # Both Windows targets are declared because both toolchains link the
        # one native staticlib (#303); this gate still installs only the MSVC
        # one, since it never builds the GNU archive.
        self.assertEqual(
            self.native_toolchain_targets,
            ["x86_64-pc-windows-msvc", "x86_64-pc-windows-gnu"],
        )
        self.assertEqual(
            self.senp_toolchain_targets,
            ["x86_64-pc-windows-msvc", "wasm32-unknown-unknown"],
        )
        prepare = self.step("Prepare pinned Rust toolchain")
        self.assertIn("Get-Content -LiteralPath 'rust-toolchain.toml' -Raw", prepare)
        self.assertIn("Get-Content -LiteralPath '..\\senp\\rust-toolchain.toml' -Raw", prepare)
        self.assertIn("Native and SENP must pin the same Rust toolchain release", prepare)
        self.assertIn("channel must be an exact numeric release", prepare)
        self.assertIn('"RUST_TOOLCHAIN_PIN=$pin"', prepare)
        self.assertIn("rustup toolchain install $pin", prepare)
        self.assertIn("$toolchainArgument = \"+$pin\"", prepare)
        self.assertNotIn(f"toolchain install {self.toolchain}", self.workflow)
        self.assertNotIn(f"cargo +{self.toolchain}", self.workflow)

    def test_static_gate_proves_split_workspace_and_single_staticlib_shape(self) -> None:
        static_gate = self.step("Rust static checks (Debug matrix cell)")
        self.assertIn(
            "if: ${{ !inputs.release_promotion && matrix.config == 'Debug' }}",
            static_gate,
        )
        self.assertIn("fmt --all -- --check", static_gate)
        self.assertIn("metadata --locked --no-deps --format-version 1", static_gate)
        self.assertIn("ConvertFrom-Json", static_gate)
        self.assertIn(
            "$metadata.packages | Where-Object { $_.name -eq 'sakura-native-ffi' }",
            static_gate,
        )
        self.assertIn(
            "$metadata.packages | Where-Object { $_.name -eq 'sakura-simd' }",
            static_gate,
        )
        self.assertIn(
            "$metadata.packages | Where-Object { $_.name -eq 'sakura-unicode-core' }",
            static_gate,
        )
        self.assertIn(
            "$metadata.packages | Where-Object { $_.name -eq 'sakura-document-codec' }",
            static_gate,
        )
        self.assertIn("sakura-native-ffi must own the final link edges", static_gate)
        self.assertIn(
            "sakura-native-ffi must own the final link edges to all native rlibs.",
            static_gate,
        )
        self.assertIn(
            "($simdTargets[0].kind -join ',') -ne 'rlib'",
            static_gate,
        )
        self.assertIn(
            "($unicodeTargets[0].kind -join ',') -ne 'rlib'",
            static_gate,
        )
        self.assertIn(
            "($codecTargets[0].kind -join ',') -ne 'rlib'",
            static_gate,
        )
        self.assertIn("'..\\senp\\Cargo.toml'", static_gate)
        self.assertIn("Native workspace must expose exactly one staticlib", static_gate)
        self.assertIn("$targets[0].kind", static_gate)
        self.assertIn("$targets[0].crate_types", static_gate)
        self.assertIn(
            "clippy --workspace --all-targets --all-features --locked -- -D warnings",
            static_gate,
        )

    def job(self, name: str) -> str:
        marker = f"\n  {name}:\n"
        self.assertEqual(
            self.workflow.count(marker),
            1,
            f"expected exactly one workflow job named {name!r}",
        )
        start = self.workflow.index(marker) + 1
        following = re.compile(r"^  [A-Za-z0-9_-]+:\n", re.MULTILINE).search(
            self.workflow, start + len(marker) - 1
        )
        return self.workflow[start:following.start() if following else len(self.workflow)]

    def test_cargo_gates_run_beside_the_native_job_that_keeps_the_headless_gate(self) -> None:
        cargo_gate = self.step("Rust tests and product staticlib (${{ matrix.config }})")
        self.assertIn("test --workspace --locked --release", cargo_gate)
        self.assertIn("test --workspace --locked --no-fail-fast", cargo_gate)
        self.assertIn("--manifest-path '..\\senp\\Cargo.toml'", cargo_gate)
        self.assertIn(
            "build --package sakura-native-ffi --locked "
            "--target x86_64-pc-windows-msvc",
            cargo_gate,
        )

        # #375: the Cargo suites build into rust/<workspace>/target and read
        # nothing MSBuild produces, so they run in their own matrix job from
        # the start of the workflow instead of after the native headless tests.
        native = self.job("build")
        rust_tests = self.job("rust-tests")
        for name in (
            "Prepare pinned Rust toolchain",
            "Rust static checks (Debug matrix cell)",
            "Rust tests and product staticlib (${{ matrix.config }})",
        ):
            with self.subTest(step=name):
                self.assertIn(f"    - name: {name}\n", rust_tests)
                self.assertNotIn(f"    - name: {name}\n", native)
        self.assertNotIn("cargo", native)
        self.assertNotIn("    needs:", rust_tests)
        # The release resolver requires "Rust tests (Debug)" and "Rust tests
        # (Release)"; a matrix job publishes "<name> (<config>)" check runs.
        self.assertIn("    name: Rust tests\n", rust_tests)
        self.assertIn("        config:\n          - Debug\n          - Release\n", rust_tests)
        self.assertNotIn("platform:", rust_tests)
        self.assertIn(
            "if: ${{ !inputs.release_promotion && "
            "(github.event_name != 'pull_request' || inputs.run_native_build) }}",
            rust_tests,
        )
        # The focused Rust/FFI checks run tests1.exe, so they stay with the
        # build that produced it.
        for name in (
            "Rust candidate integration initialization (cpp production, ${{ matrix.config }})",
            "Rust candidate differential tests (cpp production, ${{ matrix.config }})",
        ):
            with self.subTest(step=name):
                self.assertIn(f"    - name: {name}\n", native)

        self.assertIn("SAKURA_UTF16_BACKEND: cpp", self.workflow)
        self.assertNotIn("SAKURA_UTF16_BACKEND: rust", self.workflow)
        self.assertIn("SAKURA_UTF16_PRODUCTION_PACKAGE: true", self.workflow)
        self.assertNotIn("SAKURA_UTF16_BACKEND: both", self.workflow)
        self.assertNotIn("MSBuild Rust integration (rust", self.workflow)
        self.assertNotIn("MSBuild Rust backend full headless gate", self.workflow)
        self.assertNotIn("SAKURA_UTF16_PRODUCTION_PACKAGE: false", self.workflow)
        native_headless = self.step("Run headless tests")
        self.assertIn("& ctest", native_headless)
        self.assertIn("'--test-dir' 'build/${{ matrix.platform }}/CMakeTools'", native_headless)
        self.assertIn("'--timeout' '600'", native_headless)
        self.assertIn("    - name: Run headless tests\n", native)
        self.assertIn(
            "needs: [check-encoding, rust-security-audit, build-vcpkg-msvc, build, rust-tests]",
            self.workflow,
        )
        self.assertIn("RUST_TESTS_RESULT: ${{ needs.rust-tests.result }}", self.workflow)

    def test_native_rust_export_check_follows_the_staticlib_build(self) -> None:
        steps = self.job("rust-tests").split("\n    - name: ")[1:]
        names = [step.splitlines()[0] for step in steps]
        build = names.index("Rust tests and product staticlib (${{ matrix.config }})")
        self.assertEqual(names[build + 1 : build + 2], ["Verify native Rust C ABI exports"])
        # Exclude the comment that explains the prohibited pipeline.
        check = "\n".join(
            line for line in steps[build + 1].splitlines()
            if not line.lstrip().startswith("#")
        )
        self.assertNotRegex(check, r"(?m)^      (?:if|continue-on-error):")
        self.assertNotIn("Select-Object -First", check)
        self.assertIn("$dumpbinCandidates = @(& $vswhere", check)
        self.assertIn(
            "py -3 tools/verify-native-rust-exports.py --format dumpbin --tool $dumpbin --archive $archive",
            check,
        )
        self.assertIn("'${{ matrix.config }}'.ToLowerInvariant()", check)
        self.assertIn(
            "rust/native/target/x86_64-pc-windows-msvc/$profileDir/sakura_native_ffi.lib",
            check,
        )

    def test_cargo_audit_uses_a_pinned_verified_official_binary(self) -> None:
        self.assertIn("  rust-security-audit:\n", self.workflow)
        self.assertIn("readonly version='0.22.2'", self.workflow)
        self.assertIn(
            "readonly expected_sha256='ab28a1bdb54db4d5d8ad5981cf1f959410370b3d28250dbd35f6a44248620e39'",
            self.workflow,
        )
        self.assertIn("sha256sum --check --strict", self.workflow)
        self.assertIn("test -x \"${executable}\"", self.workflow)
        self.assertIn("audit --file rust/native/Cargo.lock", self.workflow)
        self.assertIn("audit --file rust/senp/Cargo.lock", self.workflow)
        self.assertNotIn("cargo install cargo-audit", self.workflow)
        self.assertIn("AUDIT_RESULT: ${{ needs.rust-security-audit.result }}", self.workflow)

    def test_audit_exceptions_expire_with_the_lock(self) -> None:
        # Owner-approved temporary exceptions in .cargo/audit.toml, keyed by the
        # crate version each was assessed against. The update that moves a crate
        # must delete its entry here and its IDs there.
        exceptions = {
            ("zip", "5.1.1", "#335"): ["RUSTSEC-2026-0367", "RUSTSEC-2026-0368", "RUSTSEC-2026-0369"],
            ("zip", "5.1.1", "#396"): ["RUSTSEC-2026-0429"],
            ("zip", "5.1.1", "#437"): ["RUSTSEC-2026-0545", "RUSTSEC-2026-0547", "RUSTSEC-2026-0548"],
        }
        config = tomllib.loads((REPO_ROOT / ".cargo/audit.toml").read_text(encoding="utf-8"))
        self.assertEqual(
            sorted(advisory for advisories in exceptions.values() for advisory in advisories),
            sorted(config["advisories"]["ignore"]),
        )
        lock = tomllib.loads((REPO_ROOT / "rust/senp/Cargo.lock").read_text(encoding="utf-8"))
        locked = {(package["name"], package["version"]) for package in lock["package"]}
        for crate, version, issue in exceptions:
            with self.subTest(crate=crate):
                self.assertTrue(
                    (crate, version) in locked,
                    f"rust/senp no longer locks {crate} {version}; delete its audit exception ({issue})",
                )

    def test_rust_gates_preserve_historical_release_promotion(self) -> None:
        for name in (
            "Prepare pinned Rust toolchain",
            "Rust tests and product staticlib (${{ matrix.config }})",
            "Rust candidate integration initialization (cpp production, ${{ matrix.config }})",
            "Rust candidate differential tests (cpp production, ${{ matrix.config }})",
        ):
            with self.subTest(step=name):
                self.assertIn(
                    "if: ${{ !inputs.release_promotion }}",
                    self.step(name),
                )

    def test_focused_filters_exist_and_fail_closed_on_inventory_or_count_drift(self) -> None:
        required_names = set(
            re.findall(r"'CpuDispatchTest\.([A-Za-z0-9_]+)'", self.workflow)
        )
        source_names = set(
            re.findall(
                r"TEST\(CpuDispatchTest,\s*([A-Za-z0-9_]+)\)",
                CPU_DISPATCH_TEST.read_text(encoding="utf-8-sig"),
            )
        )
        self.assertTrue(required_names)
        self.assertEqual(required_names - source_names, set())
        self.assertNotIn(
            "RustUtf16ScannersRespectFfiAndThreePageGuardContracts",
            self.workflow,
        )
        for name in (
            "RustUtf16ScannersRejectInvalidFfiSpans",
            "RustUtf16ScannersMatchEveryLegalAlignment",
            "RustUtf16ScannersTouchBothGuardPagesAtEveryShortLength",
        ):
            self.assertIn(f"'CpuDispatchTest.{name}'", self.workflow)
        self.assertEqual(len(required_names), 9)
        self.assertEqual(self.workflow.count("Invoke-RequiredGTests.ps1 -TestBinary $test -Names "), 2)
        self.assertIn("-Names 'CpuDispatchTest.ConcurrentInitializationAndDiagnosticsAreStable'", self.workflow)
        self.assertIn("-Names $requiredTests", self.workflow)
        runner = (REPO_ROOT / "tools/Invoke-RequiredGTests.ps1").read_text(encoding="utf-16")
        for check in (
            "$LASTEXITCODE -ne 0",
            "StringComparer]::Ordinal",
            "!$remaining.Add($name)",
            "!$remaining.Remove($id)",
            "$case.status -cne 'run'",
            "$case.result -cne 'completed'",
            "$remaining.Count -ne 0",
        ):
            self.assertIn(check, runner)


    def test_mingw_workflow_cannot_inherit_a_rust_backend(self) -> None:
        mingw_job = self.mingw_workflow[
            self.mingw_workflow.index("  mingw:\n") :
        ]
        self.assertRegex(
            mingw_job,
            r"(?m)^    env:\n(?:^      .+\n)*"
            r"^      SAKURA_UTF16_BACKEND: cpp$",
        )


class CiPlanGitDiffTests(unittest.TestCase):
    def run_git(self, repo: Path, *arguments: str) -> str:
        completed = subprocess.run(
            ("git", "-c", "user.name=CI Plan Test", "-c", "user.email=ci-plan@example.invalid", *arguments),
            cwd=repo,
            check=True,
            capture_output=True,
            text=True,
        )
        return completed.stdout.strip()

    def test_exact_base_head_diff_preserves_spaces_unicode_and_status(self) -> None:
        with tempfile.TemporaryDirectory() as raw_directory:
            repo = Path(raw_directory)
            self.run_git(repo, "init", "--initial-branch=main")
            document = repo / "docs" / "設計 メモ.md"
            document.parent.mkdir()
            document.write_text("before\n", encoding="utf-8")
            self.run_git(repo, "add", "--", document.relative_to(repo).as_posix())
            self.run_git(repo, "-c", "commit.gpgsign=false", "commit", "-m", "base")
            base = self.run_git(repo, "rev-parse", "HEAD")

            document.write_text("after\n", encoding="utf-8")
            self.run_git(repo, "add", "--", document.relative_to(repo).as_posix())
            self.run_git(repo, "-c", "commit.gpgsign=false", "commit", "-m", "head")
            head = self.run_git(repo, "rev-parse", "HEAD")

            self.assertEqual(
                changed_files_between(repo, base, head),
                (CiChangedFile("docs/設計 メモ.md", "M"),),
            )

    def test_rename_status_cannot_be_misclassified_as_documentation_only(self) -> None:
        with tempfile.TemporaryDirectory() as raw_directory:
            repo = Path(raw_directory)
            self.run_git(repo, "init", "--initial-branch=main")
            original = repo / "README.md"
            renamed = repo / "docs" / "README.md"
            original.write_text("documentation\n", encoding="utf-8")
            self.run_git(repo, "add", "README.md")
            self.run_git(repo, "-c", "commit.gpgsign=false", "commit", "-m", "base")
            base = self.run_git(repo, "rev-parse", "HEAD")

            renamed.parent.mkdir()
            self.run_git(repo, "mv", "README.md", "docs/README.md")
            self.run_git(repo, "-c", "commit.gpgsign=false", "commit", "-m", "head")
            head = self.run_git(repo, "rev-parse", "HEAD")

            changes = changed_files_between(repo, base, head)
            self.assertEqual(changes, (CiChangedFile("docs/README.md", "R100"),))
            decision = decide(*changes)
            self.assertEqual(decision["mode"], "full_native")
            self.assertEqual(decision["reason_codes"], ["native_or_unknown_change"])


if __name__ == "__main__":
    unittest.main()
