/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CCOLOR_KEYWORDSET_AAB04E86_EB95_447C_B07B_AB44395B2F7F_H_
#define SAKURA_CCOLOR_KEYWORDSET_AAB04E86_EB95_447C_B07B_AB44395B2F7F_H_
#pragma once

#include "view/colors/CColorStrategy.h"

class CKeyWordSetMgr;

class CColor_KeywordSet final : public CColorStrategy{
public:
	// The owning pool borrows the mapping for longer than this strategy.
	// SearchKeyWord2 may lazily sort the selected set.
	explicit CColor_KeywordSet(CKeyWordSetMgr& keywords) noexcept;
	EColorIndexType GetStrategyColor() const override{ return (EColorIndexType)(COLORIDX_KEYWORD1 + m_nKeywordIndex); }
	void InitStrategyStatus() override{ m_nCOMMENTEND = 0; }
	bool BeginColor(const CStringRef& cStr, int nPos) override;
	bool EndColor(const CStringRef& cStr, int nPos) override;
	bool Disp() const override{ return true; }
private:
	CKeyWordSetMgr& m_keywords;
	int m_nKeywordIndex;
	int m_nCOMMENTEND;
};
#endif /* SAKURA_CCOLOR_KEYWORDSET_AAB04E86_EB95_447C_B07B_AB44395B2F7F_H_ */
