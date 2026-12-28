/*! @file */
/*
	Copyright (C) 2015, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CTsvModeInfo.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include "doc/logic/CDocLine.h"
#include "doc/logic/CDocLineMgr.h"

// タブ位置を再計算する
void CTsvModeInfo::Rebuild(int mode, const CDocLineMgr* lines)
{
	// Compute locally so an interrupted rebuild cannot expose half of a table.
	std::vector<int> stops;
	if (mode != TSV_MODE_NONE && lines) {
		const wchar_t separator = mode == TSV_MODE_TSV ? L'\t' : L',';
		const auto bounded = [](std::int64_t width) {
			return static_cast<int>((std::min<std::int64_t>)(width, (std::numeric_limits<int>::max)()));
		};
		const auto lineCount = lines->GetLineCount();
		for (CLogicInt index(0); index < lineCount; ++index) {
			const auto* line = lines->GetLine(index);
			int length;
			const auto* text = line->GetDocLineStrWithEOL(&length);
			std::size_t field = 0;
			std::int64_t width = 0;
			const auto finishField = [&] {
				if (field == stops.size()) stops.push_back(bounded(width));
				else stops[field] = (std::max)(stops[field], bounded(width));
				++field;
				width = 0;
			};
			for (int i = 0; i < length;) {
				if (WCODE::IsLineDelimiter(text[i], true)) break;
				if (text[i] == separator) {
					finishField();
					++i;
				} else {
					if (text[i] == WCODE::TAB) ++width;
					else width += static_cast<int>(CNativeW::GetKetaOfChar(text, length, i));
					i += CNativeW::GetSizeOfChar(text, length, i);
				}
			}
			finishField();
		}

		std::int64_t position = 0;
		for (auto& stop : stops) {
			position += static_cast<std::int64_t>(stop) + 2;
			stop = bounded(position);
		}
	}
	m_tabLength.swap(stops);
	m_nTsvMode = mode;
}

// Stops are nondecreasing. A position exactly on a stop advances to the next
// one, with a two-column fallback beyond the final field.
CLayoutInt CTsvModeInfo::GetActualTabLength(CLayoutInt pos) const
{
	const auto pixels = static_cast<std::int64_t>(Int(m_nMaxCharLayoutX));
	const auto current = static_cast<std::int64_t>(Int(pos));
	const auto next = std::upper_bound(m_tabLength.begin(), m_tabLength.end(), current,
		[pixels](std::int64_t x, int stop) { return x < stop * pixels; });
	const auto width = next == m_tabLength.end() ? pixels * 2 : *next * pixels - current;
	return CLayoutInt(static_cast<int>((std::min<std::int64_t>)(width, (std::numeric_limits<int>::max)())));
}
