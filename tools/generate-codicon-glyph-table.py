#!/usr/bin/env python3
"""Generate CodiconGlyphTable.h from the pinned npm archive without running npm scripts."""

from __future__ import annotations

import argparse
import base64
import hashlib
import io
from pathlib import Path
import re
import struct
import tarfile

ICONS = Path(__file__).resolve().parents[1] / "sakura_core" / "workbench" / "icons"
HEADER = ICONS / "CodiconGlyphTable.h"
PACKAGE_SHA512 = "KIDWUYxG6eh+DHRg+3G4bS487T+g1ZkLfB4HylOBbCcHsvLdfLMRM/m92DS1Ljhi8nglLr9ucwwWhHTEAC+DpA=="
REGISTRATION = re.compile(r"register\('([a-z0-9-]+)', (0x[a-f0-9]+)\)")


def glyphs_in_font(font: bytes) -> set[int]:
    """Return BMP private-use characters with a nonzero glyph in the format-12 cmap."""
    count = struct.unpack_from(">H", font, 4)[0]
    for index in range(count):
        tag, _, offset, length = struct.unpack_from(">4sIII", font, 12 + 16 * index)
        if tag == b"cmap":
            cmap = font[offset : offset + length]
            break
    else:
        raise ValueError("Missing codicon cmap")

    glyphs: set[int] = set()
    tables = struct.unpack_from(">H", cmap, 2)[0]
    for index in range(tables):
        subtable = struct.unpack_from(">I", cmap, 8 + 8 * index)[0]
        if struct.unpack_from(">H", cmap, subtable)[0] != 12:
            continue
        groups = struct.unpack_from(">I", cmap, subtable + 12)[0]
        for group in range(groups):
            first, last, glyph = struct.unpack_from(">III", cmap, subtable + 16 + group * 12)
            start = max(0xE000, first + (glyph == 0))
            glyphs.update(range(start, min(0xF8FF, last) + 1))
    return glyphs


def read_entries(archive: Path) -> list[tuple[str, int]]:
    package = archive.read_bytes()
    if hashlib.sha512(package).digest() != base64.b64decode(PACKAGE_SHA512):
        raise ValueError("Expected the pinned @vscode/codicons@0.0.46-24 npm archive")
    with tarfile.open(fileobj=io.BytesIO(package), mode="r:gz") as source:
        # Only these two members are read. No extraction, imports or lifecycle hooks.
        library = source.extractfile("package/dist/codiconsLibrary.ts")
        font = source.extractfile("package/dist/codicon.ttf")
        if library is None or font is None:
            raise ValueError("Missing codicon source or font")
        text = library.read().decode("utf-8")
        font_bytes = font.read()
    if font_bytes != (ICONS / "codicon.ttf").read_bytes():
        raise ValueError("The bundled codicon font differs from the pinned archive")
    entries = sorted((name, int(code, 16)) for name, code in REGISTRATION.findall(text))
    if len(entries) != 746 or len(entries) != text.count("register("):
        raise ValueError("Unexpected number or syntax of codicon registrations")
    if len({name for name, _ in entries}) != len(entries):
        raise ValueError("Duplicate codicon name")
    missing = {code for _, code in entries} - glyphs_in_font(font_bytes)
    if missing:
        raise ValueError(f"Missing codicon glyphs {sorted(missing)}")
    return entries


PRELUDE = r"""/*! @file
	@brief 同梱 codicon.ttf のアイコン名 → コードポイント表（自動生成）

	実 VS Code の `$(name)` は `vs/base/common/codicons.ts` の `Codicon` が持つ語彙で
	解決される。その本体は codicons パッケージが生成する `dist/codiconsLibrary.ts` で
	あり、このヘッダーはその `register(<name>, <codepoint>)` を 1 対 1 で写したもの
	である。**手で編集しないこと。**
	生成手順: CODICONS-ATTRIBUTION.md、tools/generate-codicon-glyph-table.py

	生成元: npm `@vscode/codicons@0.0.46-24` の `dist/codiconsLibrary.ts`。
	同じパッケージの `dist/codicon.ttf` を sakura.exe へ埋め込んでいるので、ここに
	並ぶコードポイントはすべてそのフォントの cmap に実グリフを持つ（生成時に検証済み。
	746 件すべてが cmap format 12 のグループに存在した）。

	ライセンスと帰属は同ディレクトリの CODICONS-ATTRIBUTION.md を参照。
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CODICONGLYPHTABLE_9E1C4A77_0B3D_4F52_9A6E_1D8B5C2E7A40_H_
#define SAKURA_CODICONGLYPHTABLE_9E1C4A77_0B3D_4F52_9A6E_1D8B5C2E7A40_H_
#pragma once

#include <algorithm>
#include <iterator>
#include <optional>
#include <string_view>

namespace workbench::icons {

//! codicon.ttf が定義するアイコン 1 件。name は昇順に並ぶ（下の static_assert で保証）。
struct SCodiconGlyphEntry {
	constexpr SCodiconGlyphEntry(std::wstring_view glyphName, wchar_t codePoint) noexcept
		: name(glyphName), character(codePoint) {}

	const std::wstring_view name;  //!< `$(name)` の name。[a-z0-9-]+
	const wchar_t character;       //!< そのアイコンのコードポイント（すべて BMP の私用領域）
};

//! `codiconsLibrary` の全 746 件。名前の昇順（wchar_t の辞書順）。
inline constexpr SCodiconGlyphEntry kCodiconGlyphs[] = {
"""

EPILOGUE = r"""};

// 二分探索の前提。生成器が壊れたら実行時ではなくコンパイル時に落とす。
consteval bool HasValidCodiconGlyphs()
{
	static_assert(std::size(kCodiconGlyphs) == 746);
	for (std::size_t i = 0; i < std::size(kCodiconGlyphs); ++i) {
		const auto& entry = kCodiconGlyphs[i];
		if (entry.name.empty() || entry.character < 0xE000 || entry.character > 0xF8FF) return false;
		if (i && kCodiconGlyphs[i - 1].name >= entry.name) return false;
	}
	return true;
}

static_assert(HasValidCodiconGlyphs(), "Expected 746 sorted unique Codicon names with BMP private-use glyphs.");

/*!
	@brief アイコン名から同梱 codicon.ttf のコードポイントを引く

	@retval std::nullopt この表に無い名前。上流 VS Code の `Codicon` にも無い名前は
	                     向こうでも解決できないので、呼び出し側は自分のフォールバックへ
	                     落ちてよい。
*/
[[nodiscard]] inline constexpr std::optional<wchar_t> FindCodiconGlyph(std::wstring_view name) noexcept
{
	const auto found = std::lower_bound(std::begin(kCodiconGlyphs), std::end(kCodiconGlyphs), name,
		[](const SCodiconGlyphEntry& entry, std::wstring_view key) noexcept { return entry.name < key; });
	if (found == std::end(kCodiconGlyphs) || found->name != name) return std::nullopt;
	return found->character;
}

} // namespace workbench::icons

#endif /* SAKURA_CODICONGLYPHTABLE_9E1C4A77_0B3D_4F52_9A6E_1D8B5C2E7A40_H_ */
"""


def generate(archive: Path) -> bytes:
    entries = read_entries(archive)
    rows = "".join(f"\t{{ L\"{name}\", L'\\u{code:04X}' }},\n" for name, code in entries)
    return (PRELUDE + rows + EPILOGUE).encode("utf-8-sig")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", required=True, type=Path, help="Pinned codicons-0.0.46-24.tgz")
    parser.add_argument("--check", action="store_true", help="Check without writing the header")
    args = parser.parse_args()
    expected = generate(args.archive)
    if args.check:
        if not HEADER.is_file() or HEADER.read_bytes().replace(b"\r\n", b"\n") != expected:
            print(f"Regenerate {HEADER} from the pinned archive")
            return 1
    else:
        HEADER.write_bytes(expected)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
