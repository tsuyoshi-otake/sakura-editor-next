/*!	@file
	@brief TSVモード管理
*/
/*
	Copyright (C) 2015, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CTSVMODEINFO_3AD2F099_5EBE_493E_9DD3_FEBAEDDE9513_H_
#define SAKURA_CTSVMODEINFO_3AD2F099_5EBE_493E_9DD3_FEBAEDDE9513_H_
#pragma once

#include <vector>
#include "basis/SakuraBasis.h"

// TSVモード
#define TSV_MODE_NONE	0	// TSVモードなし
#define TSV_MODE_TSV	1	// TSVモード
#define TSV_MODE_CSV	2	// CSVモード

class CDocLineMgr;

// TSVモード情報
class CTsvModeInfo {
	
public:
	[[nodiscard]] int Mode() const noexcept { return m_nTsvMode; }
	[[nodiscard]] bool IsSeparator(wchar_t ch) const noexcept
	{
		return (m_nTsvMode == TSV_MODE_TSV && ch == L'\t')
			|| (m_nTsvMode == TSV_MODE_CSV && ch == L',');
	}
	void SetCharacterWidth(CLayoutInt widest, CLayoutInt basic) noexcept
	{
		m_nMaxCharLayoutX = widest < basic ? basic : widest;
	}
	void SelectMode(int mode, const CDocLineMgr* lines)
	{
		if (m_nTsvMode != mode) Rebuild(mode, lines);
	}
	// Loading a different document requires recalculation even in the same mode.
	void Rebuild(int mode, const CDocLineMgr* lines);
	void SwapTabLengths(CTsvModeInfo& other) noexcept { m_tabLength.swap(other.m_tabLength); }
	[[nodiscard]] CLayoutInt GetActualTabLength(CLayoutInt pos) const;

private:
	int m_nTsvMode = TSV_MODE_NONE;
	CLayoutInt m_nMaxCharLayoutX{ 1 };
	std::vector<int> m_tabLength;
};
#endif /* SAKURA_CTSVMODEINFO_3AD2F099_5EBE_493E_9DD3_FEBAEDDE9513_H_ */
