/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CType.h"
#include "view/colors/EColorIndexType.h"

/*! Markdown

	This is intentionally a separate type instead of extending the Text type.
	Existing profiles retain their saved Text settings, while a new profile gets
	a Markdown type selected by its file extension.
*/
void CType_Markdown::InitTypeConfigImp(LanguageDefaults defaults)
{
	defaults.Identify(L"Markdown", L"md,markdown,mdown,mkd");

	// HTML comments are valid Markdown blocks and the standard comment colorer
	// handles multi-line comments once these delimiters are configured.
	defaults.BlockComment(0, L"<!--", L"-->" );
	defaults.OutlineParser(OUTLINE_TEXT);

	// Sakura's regular-expression colorer is line-oriented.  These defaults
	// cover the Markdown constructs it can represent without a new parser;
	// fenced code contents continue to use their declared language's plain text.
	defaults.RegexKeywords({
		{ COLORIDX_KEYWORD1, L"m/^[ \\t]{0,3}#{1,6}(?=[ \\t]|$).*/k" },
		{ COLORIDX_WSTRING, L"m/^[ \\t]*(```|~~~)[^`~\\r\\n]*/k" },
		{ COLORIDX_WSTRING, L"/`[^`\\r\\n]+`/k" },
		{ COLORIDX_URL, L"/(?<=\\]\\()(?:<)?[^)\\s>]+/k" },
		{ COLORIDX_KEYWORD2, L"/(\\*\\*|__)(?=\\S)(?:.*?\\S)\\1/k" },
		{ COLORIDX_KEYWORD2, L"/(\\*|_)(?=\\S)(?:[^*\\r\\n]*?\\S)\\1/k" },
		{ COLORIDX_KEYWORD2, L"m/^[ \\t]*(?:[-+*]|\\d+[.)])(?=[ \\t])/k" },
	});

	// Headings should stand out even in a profile using the default color theme.
	defaults.BoldColor(COLORIDX_KEYWORD1);
}
