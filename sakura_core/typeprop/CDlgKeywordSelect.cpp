/*! @file
	@brief 強調キーワード選択ダイアログ

	@author MIK
	@date 2005/01/13 作成
*/
/*
	Copyright (C) 2005, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <algorithm>
#include "CDlgKeywordSelect.h"
#include "env/DLLSHAREDATA.h"
#include "env/CKeyWordSetMgr.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"

static const DWORD p_helpids[] = {	// 2006.10.10 ryoji
	IDOK,				HIDOK_KEYWORD_SELECT,
	IDCANCEL,			HIDCANCEL_KEYWORD_SELECT,
	IDC_COMBO1,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO2,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO3,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO4,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO5,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO6,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO7,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO8,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO9,			HIDC_COMBO_KEYWORD_SELECT,
	IDC_COMBO10,		HIDC_COMBO_KEYWORD_SELECT,
	0, 0
};

static const int keyword_select_target_combo[ KEYWORD_SELECT_NUM ] = {
	IDC_COMBO1,
	IDC_COMBO2,
	IDC_COMBO3,
	IDC_COMBO4,
	IDC_COMBO5,
	IDC_COMBO6,
	IDC_COMBO7,
	IDC_COMBO8,
	IDC_COMBO9,
	IDC_COMBO10
};

bool CDlgKeywordSelect::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	std::span<int, KEYWORD_SELECT_NUM> sets)
{
	if (GetHwnd()) return false;
	std::copy(sets.begin(), sets.end(), m_sets.begin());
	if (CDialog::DoModal(instance, parent, IDD_DIALOG_KEYWORD_SELECT) != IDOK) return false;
	std::copy(m_sets.begin(), m_sets.end(), sets.begin());
	return true;
}

BOOL CDlgKeywordSelect::OnBnClicked(int id)
{
	if (id == IDOK && !GetData()) return CDialog::OnBnClicked(IDCANCEL);
	return CDialog::OnBnClicked(id);
}

void CDlgKeywordSelect::SetData()
{
	const auto& keywords = m_pShareData->CommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr;
	for (int index = 0; index < KEYWORD_SELECT_NUM; ++index) {
		const auto combo = GetItemHwnd(keyword_select_target_combo[index]);
		ApiWrap::Combo_ResetContent(combo);
		if (!combo || ApiWrap::Combo_AddString(combo, L" ") != 0) {
			CloseDialog(IDCANCEL);
			return;
		}
		int count = 0;
		while (const auto* name = keywords.GetTypeName(count)) {
			if (ApiWrap::Combo_AddString(combo, name) != count + 1) {
				CloseDialog(IDCANCEL);
				return;
			}
			++count;
		}
		const auto set = m_sets[index];
		ApiWrap::Combo_SetCurSel(combo, set >= 0 && set < count ? set + 1 : 0);
	}
}

int CDlgKeywordSelect::GetData()
{
	const auto& keywords = m_pShareData->CommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr;
	for (int index = 0; index < KEYWORD_SELECT_NUM; ++index) {
		const auto combo = GetItemHwnd(keyword_select_target_combo[index]);
		const auto row = ApiWrap::Combo_GetCurSel(combo);
		if (!combo || (row > 0 && !keywords.GetTypeName(row - 1))) return FALSE;
		m_sets[index] = row > 0 ? row - 1 : -1;
	}
	return TRUE;
}

LPVOID CDlgKeywordSelect::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}
