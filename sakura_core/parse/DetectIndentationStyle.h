/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string_view>

class CEditDoc;

struct IndentationStyle
{
	enum class Character {
		Spaces,
		Tabs,
		Unknown,
	};

	const Character character = Character::Unknown;
	const int tabSpace = -1;
};

//! 1ファイル分の解決結果。nullopt なら親を調べ、Unknown なら探索を終了して文書から推定する。
//! extension は先頭のピリオドを含む。
[[nodiscard]] std::optional<IndentationStyle> ParseEditorConfigIndentation(
	std::istream& file, std::string_view extension);

[[nodiscard]] IndentationStyle DetectIndentationStyle(const CEditDoc* pcDoc, std::size_t nMaxLinesToCheck);
