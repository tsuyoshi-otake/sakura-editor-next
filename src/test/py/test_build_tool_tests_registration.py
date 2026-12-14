"""Contract: ``tools/build/tests`` runs in CI through the CTest ``BuildToolTests``.

The CTest ``pytest`` target never collects ``tools/build/tests``: pytest's
default ``norecursedirs`` skips any directory named ``build``, and two modules
there import siblings by name.  Those tests went unrun until #136 found a
junction leak hidden behind three of their failures.  ``CMakeLists.txt`` now
registers them under unittest discovery. Every toolchain must run both
Python suites even when the main push matrix shares them across its legs.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[3]
CMAKE_LISTS = REPO_ROOT / "CMakeLists.txt"
BUILD_TOOL_TESTS = REPO_ROOT / "tools/build/tests"
BUILD_WORKFLOW = REPO_ROOT / ".github/workflows/build-sakura.yml"
MINGW_WORKFLOW = REPO_ROOT / ".github/workflows/build-on-msys2.yml"
RUNNER = REPO_ROOT / "tools/build/sakura_build_lib/runner.py"
_CTEST_SELECTION = re.compile(
    r"""[('"\s](-R|-E|-L|-LE|-U|--tests-regex|--exclude-regex|--label-regex|--label-exclude"""
    r"""|--tests-from-file|--exclude-from-file)['"\s]"""
)


def _add_test_block(text: str, name: str) -> str:
    start = text.index(f"add_test(NAME {name}\n")
    end = text.index("\n)\n", start)
    return text[start:end]


class BuildToolTestsRegistrationTests(unittest.TestCase):
    def test_cmake_registers_unittest_discovery_of_tools_build_tests(self) -> None:
        block = _add_test_block(CMAKE_LISTS.read_text(encoding="utf-8-sig"), "BuildToolTests")
        arguments = block.split()
        self.assertEqual(
            ["-m", "unittest", "discover", "-s", "tools/build/tests", "-p", '"test_*.py"'],
            arguments[arguments.index("-m"):arguments.index("WORKING_DIRECTORY")],
        )
        self.assertIn('"${UV_EXECUTABLE}"', arguments)
        self.assertIn("WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}", block)
        # Registration must cover both configurations even outside CI.
        self.assertNotIn("CONFIGURATIONS", block)

    def test_the_discovery_start_directory_holds_tests(self) -> None:
        # A rename that left the -s argument behind would discover nothing.
        self.assertTrue(BUILD_TOOL_TESTS.is_dir())
        self.assertGreaterEqual(len(list(BUILD_TOOL_TESTS.glob("test_*.py"))), 19)

    def test_only_the_first_main_push_shares_python_suites_per_toolchain(self) -> None:
        push = "github.event_name == 'push' && github.ref == 'refs/heads/main' && github.run_attempt == '1'"
        for workflow, name, condition in (
            (BUILD_WORKFLOW, "Run headless tests", "!inputs.release_promotion && " + push + " && 'Debug'"),
            (MINGW_WORKFLOW, "Run unit tests", push + " && 'Release'"),
        ):
            with self.subTest(workflow=workflow.name):
                text = workflow.read_text(encoding="utf-8-sig")
                self.assertEqual(text.count("SAKURA_CI_PYTHON_CONFIG:"), 1)
                self.assertIn("SAKURA_CI_PYTHON_CONFIG: ${{ " + condition + " || '' }}", text)
                step = text.split(f"- name: {name}\n", 1)[1].split("- name:", 1)[0]
                self.assertIn("ctest", step)
                self.assertIsNone(_CTEST_SELECTION.search(step), step)
                self.assertIn("--no-tests=error", step)
                self.assertNotIn("continue-on-error:", step)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ctest"), "requires CMake and CTest")
    def test_ctest_schedules_only_the_two_host_suites_and_defaults_to_all(self) -> None:
        # Configure the actual registration block without compiling any product.
        text = CMAKE_LISTS.read_text(encoding="utf-8-sig")
        registration = text[text.index("if(OpenCppCoverage_EXECUTABLE)"):]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.16)\nproject(schedule NONE)\nenable_testing()\n'
                'add_executable(tests1 IMPORTED)\n'
                'set_property(TARGET tests1 PROPERTY IMPORTED_LOCATION "${CMAKE_COMMAND}")\n'
                'set(UV_EXECUTABLE "${CMAKE_COMMAND}")\n' + registration, encoding="utf-8")
            for ci, owner, instrumented in (
                ("true", "Debug", False), ("true", "Release", True),
                ("true", "", False), ("true", "unknown", True), ("false", "Debug", False),
            ):
                env = {**os.environ, "GITHUB_ACTIONS": ci, "SAKURA_CI_PYTHON_CONFIG": owner}
                coverage = shutil.which("cmake") if instrumented else ""
                subprocess.run(
                    ["cmake", "-S", ".", "-B", "out", f"-DOpenCppCoverage_EXECUTABLE={coverage}"],
                    cwd=root, env=env, check=True, capture_output=True, timeout=45)
                for config in ("Debug", "Release"):
                    with self.subTest(ci=ci, owner=owner, config=config):
                        result = subprocess.run(
                            ["ctest", "--test-dir", "out", "-C", config, "--show-only=json-v1"],
                            cwd=root, env=env, check=True, capture_output=True, timeout=15)
                        names = [test["name"] for test in json.loads(result.stdout)["tests"]]
                        native = "CoverageTest" if instrumented and config == "Debug" else "UnitTest"
                        expected = [native]
                        if ci != "true" or owner not in ("Debug", "Release") or owner == config:
                            expected.extend(["pytest", "BuildToolTests"])
                        self.assertCountEqual(names, expected)

    def test_local_gnu_driver_runs_every_registered_test(self) -> None:
        runner = RUNNER.read_text(encoding="utf-8-sig")
        gnu_ctest = [
            line for line in runner.splitlines()
            if "commands.append(" in line and 'find_cmake_tool("ctest")' in line
        ]
        self.assertEqual(1, len(gnu_ctest))
        self.assertIsNone(_CTEST_SELECTION.search(gnu_ctest[0]), gnu_ctest[0])


if __name__ == "__main__":
    unittest.main()
