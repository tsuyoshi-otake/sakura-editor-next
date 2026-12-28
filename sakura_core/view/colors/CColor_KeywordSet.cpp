/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "env/CKeyWordSetMgr.h"
#include "parse/CWordParse.h"
#include "types/CType.h"
#include "CColor_KeywordSet.h"
#include <limits>
#include "mem/CNativeW.h"
#include "charset/charcode.h"

/** startより後ろの語の境界の位置を返す。
	startより前の文字は読まない。一番大きい戻り値は str.GetLength()と等しくなる。
*/
static int NextWordBreak( const CStringRef& str, const int start );

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     キーワードセット                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

CColor_KeywordSet::CColor_KeywordSet(CKeyWordSetMgr& keywords) noexcept
: m_keywords(keywords)
, m_nKeywordIndex(0)
, m_nCOMMENTEND(0)
{
}

// 2005.01.13 MIK 強調キーワード数追加に伴う配列化
bool CColor_KeywordSet::BeginColor(const CStringRef& cStr, int nPos)
{
	if( !cStr.IsValid() || nPos < 0 || nPos >= cStr.GetLength() ) {
		return false; // どうにもできない。
	}

	/*
		Summary:
			現在位置からキーワードを抜き出し、そのキーワードが登録単語ならば、色を変える
	*/

	const ECharKind charKind = CWordParse::WhatKindOfChar( cStr.GetPtr(), cStr.GetLength() , nPos );
	if( charKind <= CK_SPACE ){
		return false; // この文字はキーワード対象文字ではない。
	}
	if( 0 < nPos ){
		const ECharKind charKindPrev = CWordParse::WhatKindOfChar( cStr.GetPtr(), cStr.GetLength() , nPos-1 );
		const ECharKind charKindTwo = CWordParse::WhatKindOfTwoChars4KW( charKindPrev, charKind );
		if( charKindTwo != CK_NULL ){
			return false;
		}
	}

	const int posNextWordHead = NextWordBreak( cStr, nPos );
	for( int i = 0; i < MAX_KEYWORDSET_PER_TYPE; ++i ) {
		if( ! m_pTypeData->Syntax().Colors()[ COLORIDX_KEYWORD1 + i ].Visible() ) {
			continue; // 色設定が非表示なのでスキップ。
		}
		const int iKwdSet = m_pTypeData->Syntax().KeywordSets()[i];
		if (iKwdSet < 0 || iKwdSet >= m_keywords.m_nKeyWordSetNum || iKwdSet >= MAX_SETNUM) {
			continue;
		}
		// Retain the longest complete match while the manager reports a
		// longer prefix. A failed word break must not retry at the same offset.
		int posWordEnd = nPos;
		int candidate = posNextWordHead;
		while (nPos < candidate && candidate <= cStr.GetLength()) {
			const int result = m_keywords.SearchKeyWord2(iKwdSet, cStr.GetPtr() + nPos, candidate - nPos);
			if (result >= 0) posWordEnd = candidate;
			if (result != -2 && result != (std::numeric_limits<int>::max)()) break;
			if (candidate == cStr.GetLength()) break;
			const int next = NextWordBreak(cStr, candidate);
			if (next <= candidate) break;
			candidate = next;
		}

		// nPos...posWordEnd がキーワード。
		if( nPos < posWordEnd ) {
			this->m_nCOMMENTEND = posWordEnd;
			this->m_nKeywordIndex = i;
			return true;
		}
	}
	return false;
}

bool CColor_KeywordSet::EndColor([[maybe_unused]] const CStringRef& cStr, int nPos)
{
	return nPos == this->m_nCOMMENTEND;
}

static inline int NextWordBreak( const CStringRef& str, const int start )
{
	CLogicInt nColumnNew;
	if( CWordParse::SearchNextWordPosition4KW( str.GetPtr(), CLogicInt(str.GetLength()), CLogicInt(start), &nColumnNew, true ) ){
		return nColumnNew;
	}
	return start;
}
