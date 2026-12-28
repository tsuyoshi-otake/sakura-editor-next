/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "DetectIndentationStyle.h"

#include "doc/CEditDoc.h"
#include "config/app_constants.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <regex>

namespace {

const std::regex rePropLine{ R"(^\s*(\w+)\s*=\s*(\w+)\s*$)" };

constexpr std::string_view trim(std::string_view s) noexcept {
	constexpr std::string_view trim_chars = " \t";
	const auto first = s.find_first_not_of(trim_chars);
	if (first == std::string_view::npos) return {};
	const auto last = s.find_last_not_of(trim_chars);
	return s.substr(first, (last - first + 1));
}

inline bool strieq(std::string_view lhs, std::string_view rhs) {
	return 0 == _strnicmp(lhs.data(), rhs.data(), std::min(lhs.size(), rhs.size()));
}

inline void tolower(std::string& s) {
	std::ranges::transform(s, s.begin(), [](char c) {
		return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	});
}

bool glob_matches_extension(std::string_view glob, std::string_view extension)
{
	std::string g = std::string(glob);
	std::string e = std::string(extension);
	tolower(g);
	tolower(e);
	// *.ext
	if (g.starts_with("*" + e)) {
		return true;
	}
	// *.{h,cpp,ts}
	if (g.starts_with("*.{") && g.ends_with("}")) {
		const auto end = g.size() - 1;
		size_t pos = 3;
		while (pos < end) {
			size_t comma = g.find(',', pos);
			if (comma == std::string::npos || comma > end) {
				comma = end;
			}
			std::string_view candidate(g.data() + pos, comma - pos);
			if (e.substr(1) == candidate) {
				return true;
			}
			if (comma == end) break;
			pos = comma + 1;
		}
	}
	return false;
}

std::optional<IndentationStyle> FindEditorConfig(const CEditDoc* pcDoc)
{
	const auto& cFilePath = pcDoc->m_cDocFile.GetFilePathClass();
	if (!cFilePath.IsValidPath()) return std::nullopt;
	auto path = static_cast<std::filesystem::path>(cFilePath);
	if (!path.has_extension()) return std::nullopt;

	const auto extension = path.extension().string();
	const auto rootPath = path.root_path();
	while (path.has_parent_path()) {
		path = path.parent_path();
		const auto configPath = path / ".editorconfig";
		if (fexist(configPath)) {
			std::ifstream file(configPath);
			if (auto result = ParseEditorConfigIndentation(file, extension)) return result;
		}
		if (path == rootPath) break;
	}
	return std::nullopt;
}

} // namespace

std::optional<IndentationStyle> ParseEditorConfigIndentation(
	std::istream& file, std::string_view extension)
{
	using Character = IndentationStyle::Character;
	if (extension.empty() || extension.front() != '.') return std::nullopt;
	enum class Section { Preamble, BeforeMatch, Matching, AfterMatch };
	auto section = Section::Preamble;
	bool root = false;
	auto character = Character::Unknown;
	std::optional<int> indentSize;

	// Keep the first matching section only, but validate the complete file. A
	// malformed property in a later section must not publish a partial result.
	std::string rawLine;
	std::match_results<std::string_view::const_iterator> matches;
	bool firstLine = true;
	while (std::getline(file, rawLine)) {
		std::string_view line(rawLine);
		if (firstLine && line.starts_with("\xef\xbb\xbf")) line.remove_prefix(3);
		firstLine = false;
		line = trim(line);
		if (line.starts_with('[') && line.ends_with(']')) {
			if (section == Section::Matching || section == Section::AfterMatch) {
				section = Section::AfterMatch;
			}
			else {
				const auto name = line.substr(1, line.size() - 2);
				section = glob_matches_extension(name, extension) ? Section::Matching : Section::BeforeMatch;
			}
			continue;
		}
		if (line.starts_with('#') || line.starts_with(';')
			|| !std::regex_match(line.cbegin(), line.cend(), matches, rePropLine) || matches.size() != 3) {
			continue;
		}
		std::string key = matches[1].str();
		tolower(key);
		const std::string_view value(&(*matches[2].first), matches[2].length());
		if (section == Section::Preamble) {
			if (key == "root") root = strieq(value, "true");
			continue;
		}
		if (key == "indent_style" && section == Section::Matching) {
			if (strieq(value, "tab")) character = Character::Tabs;
			else if (strieq(value, "space")) character = Character::Spaces;
		}
		else if (key == "indent_size") {
			int width = -1; // indent_size = tab keeps the document's tab width.
			if (!strieq(value, "tab")
				&& std::from_chars(value.data(), value.data() + value.size(), width).ec != std::errc{}) {
				return std::nullopt;
			}
			if (section == Section::Matching) indentSize = width;
		}
		else if (key == "tab_width") {
			// Preserve the existing fallback for files with unsupported tab_width.
			return std::nullopt;
		}
	}

	if (file.bad()) return std::nullopt;
	if (section == Section::Matching || section == Section::AfterMatch) {
		if (character != Character::Unknown && indentSize) return IndentationStyle{ character, *indentSize };
		return IndentationStyle{};
	}
	if (root) return IndentationStyle{};
	return std::nullopt;
}

IndentationStyle DetectIndentationStyle(const CEditDoc* pcDoc, std::size_t nMaxLinesToCheck)
{
	using Character = IndentationStyle::Character;
	if (const auto configured = FindEditorConfig(pcDoc); configured && configured->character != Character::Unknown) {
		return *configured;
	}
	const auto& cDocLineMgr = pcDoc->m_cDocLineMgr;
	int nSpaceUsed = 0;
	int nTabUsed = 0;
	// 各行の行頭の文字が半角空白かタブ文字かをカウントする
	for (size_t i=0; i<nMaxLinesToCheck; ++i) {
		const CDocLine* pLine = cDocLineMgr.GetLine(CLogicInt((int)i));
		if (pLine == nullptr) {
			break;
		}
		auto len = pLine->GetLengthWithoutEOL();
		// check leading letters
		if (len == 0) {
			continue;
		}
		const wchar_t* str = pLine->GetPtr();
		wchar_t c = str[0];
		if (c == '\t') ++nTabUsed;
		else if (c == ' ') ++nSpaceUsed;
	}
	// 4倍以上行数に差がある場合は明確な差があると判断して、インデントに使われている文字種別を決定する
	if (nTabUsed > nSpaceUsed * 4) return { Character::Tabs };
	if (nSpaceUsed <= nTabUsed * 4) return {};

	// 半角空白でインデントが行われていると判断した場合、前の行とのインデント差の頻度を調べて最頻値のインデント差をタブ幅とする
	// https://heathermoor.medium.com/detecting-code-indentation-eff3ed0fb56b
	std::array<int, TABSPACE_MAX+1> indents{}; // # spaces indent -> # times seen
	int last = 0; // # leading spaces in the last line we saw
	for (size_t i=0; i<nMaxLinesToCheck; ++i) {
		const CDocLine* pLine = cDocLineMgr.GetLine(CLogicInt((int)i));
		if (pLine == nullptr) {
			break;
		}
		auto len = pLine->GetLengthWithoutEOL();
		// check leading letters
		if (len == 0) {
			continue;
		}
		const wchar_t* str = pLine->GetPtr();
		int width = 0;
		while (*str++ == ' ')
			++width;
		int indent = abs(width - last);
		if (indent > 1 && indent < indents.size()) {
			++indents[indent];
		}
		last = width;
	}
	// find most frequent non-zero width difference
	int max = 0;
	int maxIdx = -1;
	for (size_t i=1; i<indents.size(); ++i) {
		auto freq = indents[i];
		if (freq > max) {
			max = freq;
			maxIdx = (int)i;
		}
	}
	return { Character::Spaces, maxIdx };
}
