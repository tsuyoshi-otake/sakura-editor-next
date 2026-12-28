/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "basis/GrepInfo.h"
#include <utility>

void GrepInfo::SetArgument(Argument argument, std::wstring_view text)
{
	CNativeW value(text.data(), text.size());
	value.Replace(L"\"\"", L"\"");
	switch( argument ) {
	case Argument::Key: cmGrepKey = std::move(value); break;
	case Argument::Replacement: m_replacement = std::move(value); break;
	case Argument::Files: cmGrepFile = std::move(value); break;
	case Argument::Folder: cmGrepFolder = std::move(value); break;
	}
}

// Apply successive -GOPT tokens in order. Unknown flags are ignored. The
// final line mode, output style and encoding win, including a later -GCODE.
void GrepInfo::ApplyFlags(std::wstring_view flags) noexcept
{
	bool regex = sGrepSearchOption.UsesRegex();
	bool matchCase = sGrepSearchOption.MatchCase();
	bool wholeWords = sGrepSearchOption.WholeWords();
	for( const auto flag : flags ) {
		switch( flag ) {
		case L'X': bGrepCurFolder = true; break;
		case L'U': bGrepStdout = true; break;
		case L'H': bGrepHeader = false; break;
		case L'S': bGrepSubFolder = true; break;
		case L'L': matchCase = true; break;
		case L'R': regex = true; break;
		case L'W': wholeWords = true; break;
		case L'K': SetEncoding(CODE_AUTODETECT); break; // 2002/09/21 Moca 互換性保持
		case L'P': nGrepOutputLineType = 1; break; // 該当部分
		case L'N': nGrepOutputLineType = 2; break; // 否マッチ行
		case L'1':
		case L'2':
		case L'3': nGrepOutputStyle = flag - L'0'; break;
		case L'F': bGrepOutputFileOnly = true; break;
		case L'B': bGrepOutputBaseFolder = true; break;
		case L'D': bGrepSeparateFolder = true; break;
		case L'C': bGrepPaste = true; break;
		case L'O': bGrepBackup = true; break;
		default: break;
		}
	}
	sGrepSearchOption = SSearchOption(regex, matchCase, wholeWords);
}
