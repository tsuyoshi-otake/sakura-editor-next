"""Move the isolated x64 Release listing link into its same-run test workspace."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
from typing import Mapping

from .runner import BuildError


_STAGING = Path("build/ci-listings")
_RECORD = Path("build/listing-product.json")
_ASSEMBLY = Path("build/x64/Release/sakura_core")
_IMAGE = Path("x64/Release/sakura.exe")
_SYMBOLS = _IMAGE.with_suffix(".pdb")


def _invalid(message: str) -> BuildError:
    return BuildError("CI_LISTING_PRODUCT_INVALID", message, 6)


def _record(root: Path, plan_hash: str, contract: Mapping[str, str]) -> dict[str, object]:
    identity = {}
    for key in ("GITHUB_REPOSITORY", "GITHUB_SHA", "GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT"):
        if not os.environ.get(key):
            raise _invalid(f"missing {key}")
        identity[key] = os.environ[key]
    if identity["GITHUB_SHA"] != os.environ.get("SAKURA_BUILD_SOURCE_SHA"):
        raise _invalid("the release source must be the push commit")

    # Derive the allowlist from the staged tree. Never interpret a manifest
    # key as a source or destination path.
    listings = sorted((root / _ASSEMBLY).glob("*.asm"))
    if not listings:
        raise _invalid("the product link produced no assembly listings")
    files = {}
    for path in (root / _IMAGE, root / _SYMBOLS, *listings):
        if not path.is_file() or path.resolve() != path or not path.stat().st_size:
            raise _invalid(f"missing, empty or redirected product file: {path}")
        with path.open("rb") as stream:
            files[path.relative_to(root).as_posix()] = hashlib.file_digest(stream, "sha256").hexdigest()
    return {"identity": identity, "contract": dict(contract), "plan_hash": plan_hash, "files": files}


def record_product(repo: Path, plan_hash: str, contract: Mapping[str, str]) -> None:
    try:
        record = _record(repo, plan_hash, contract)
        (repo / _RECORD).write_text(json.dumps(record, sort_keys=True), encoding="utf-8")
    except OSError as error:
        raise _invalid(f"could not record the listing product: {error}") from error


def adopt_product(repo: Path, plan_hash: str, contract: Mapping[str, str]) -> None:
    """Verify the complete handoff before changing anything in the solution output."""
    staging = repo / _STAGING
    try:
        expected = json.loads((staging / _RECORD).read_text(encoding="utf-8"))
        if _record(staging, plan_hash, contract) != expected:
            raise _invalid("listing product identity, package plan, contract or hashes differ")
        if any((repo / _ASSEMBLY).glob("*.asm")):
            raise _invalid("solution unexpectedly produced assembly listings")
        # The two roots are on the same volume. Install the image last. A
        # failed move fails the job before tests, packaging or publication.
        for path in (staging / _ASSEMBLY).glob("*.asm"):
            path.replace(repo / _ASSEMBLY / path.name)
        for relative in (_SYMBOLS, _IMAGE):
            (staging / relative).replace(repo / relative)
    except (OSError, ValueError) as error:
        raise _invalid(f"could not adopt the listing product: {error}") from error
