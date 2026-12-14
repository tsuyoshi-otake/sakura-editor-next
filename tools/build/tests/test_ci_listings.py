"""The Release headless suite must see the very image that emitted the shipped ASM."""

import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS_BUILD = Path(__file__).resolve().parents[1]
if str(TOOLS_BUILD) not in sys.path:
    sys.path.insert(0, str(TOOLS_BUILD))

import sakura_build
from sakura_build_lib.ci_listings import adopt_product, record_product
from sakura_build_lib.runner import BuildError, product_listing_command, solution_commands


class ListingProductTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.repo = Path(work.name).resolve()
        self.staging = self.repo / "build/ci-listings"
        self.image = Path("x64/Release/sakura.exe")
        self.symbols = self.image.with_suffix(".pdb")
        self.asm = Path("build/x64/Release/sakura_core/example.asm")
        env = patch.dict(os.environ, {
            "GITHUB_REPOSITORY": "example/editor", "GITHUB_SHA": "a" * 40,
            "GITHUB_RUN_ID": "12", "GITHUB_RUN_ATTEMPT": "1", "SAKURA_BUILD_SOURCE_SHA": "a" * 40,
            # The MinGW matrix runs these tests with its own C++ Output selector.
            "SAKURA_UTF16_BACKEND": "cpp", "SAKURA_OUTPUT_BACKEND": "rust",
            "CMD_MSBUILD": sys.executable,
        })
        env.start()
        self.addCleanup(env.stop)
        self.contract = sakura_build.production_package_environment({})
        for relative in (self.image, self.symbols, self.asm):
            (self.repo / relative).parent.mkdir(exist_ok=True, parents=True)
            (self.staging / relative).parent.mkdir(exist_ok=True, parents=True)
            (self.staging / relative).write_bytes(b"listing-" + relative.suffix.encode())
        (self.repo / self.image).write_bytes(b"solution")
        (self.repo / self.symbols).write_bytes(b"original-symbols")
        record_product(self.staging, "plan", self.contract)

    def test_only_the_paired_product_replaces_the_solution_output(self):
        tests = (self.repo / self.image).with_name("tests1.exe")
        tests.write_bytes(b"tests")
        (self.staging / self.image).with_name("tests1.exe").write_bytes(b"unrelated")
        adopt_product(self.repo, "plan", self.contract)
        for relative in (self.image, self.symbols, self.asm):
            self.assertEqual((self.repo / relative).read_bytes(), b"listing-" + relative.suffix.encode())
        self.assertEqual(tests.read_bytes(), b"tests")

    def assert_rejected(self, plan="plan", contract=None):
        with self.assertRaises(BuildError) as raised:
            adopt_product(self.repo, plan, contract or self.contract)
        self.assertEqual(raised.exception.code, "CI_LISTING_PRODUCT_INVALID")
        self.assertEqual((self.repo / self.image).read_bytes(), b"solution")
        self.assertEqual((self.repo / self.symbols).read_bytes(), b"original-symbols")
        self.assertFalse((self.repo / self.asm).exists())

    def test_another_source_run_attempt_plan_or_contract_cannot_supply_the_image(self):
        for key in ("GITHUB_SHA", "GITHUB_REPOSITORY", "GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT"):
            with self.subTest(key=key), patch.dict(os.environ, {key: "different"}):
                self.assert_rejected()
        self.assert_rejected(plan="different")
        self.assert_rejected(contract={**self.contract, "SAKURA_OUTPUT_BACKEND": "cpp"})

    def test_missing_and_damaged_files_fail_before_adoption(self):
        for relative in (self.image, self.symbols, self.asm, Path("build/listing-product.json")):
            path = self.staging / relative
            original = path.read_bytes()
            with self.subTest(relative=relative):
                path.unlink()
                self.assert_rejected()
                path.write_bytes(b"changed")
                self.assert_rejected()
                path.write_bytes(original)
        (self.repo / self.asm).with_name("stale.asm").write_bytes(b"stale")
        self.assert_rejected()

    def test_isolated_and_fallback_links_keep_the_original_second_phase(self):
        phase = product_listing_command(self.repo, "x64", "Release", 4)
        self.assertEqual(phase, solution_commands(self.repo, "x64", "Release", 4, assembly_listings=True)[1])
        self.assertIn("/m:1", phase)
        self.assertIn("/p:CL_MPCount=4", phase)
        self.assertIn("/p:SAKURA_GENERATE_ASSEMBLY_LISTINGS=true", phase)

    def test_unavailable_download_rebuilds_only_the_product_and_propagates_failure(self):
        with patch.object(sakura_build, "_ensure_package_closure", return_value={"plan_hash": "plan"}), \
             patch.object(sakura_build, "run_commands", return_value=6) as run:
            self.assertEqual(sakura_build.main(["ci", "listings", "local", "--jobs", "4"]), 6)
        commands, repo = run.call_args.args
        self.assertEqual(commands, [product_listing_command(repo, "x64", "Release", 4)])
        self.assertEqual(run.call_args.kwargs["environment"], self.contract)
