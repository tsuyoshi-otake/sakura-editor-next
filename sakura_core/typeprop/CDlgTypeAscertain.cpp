/*!	@file
	@brief タイプ別設定インポート確認ダイアログ

	@author Uchi
	@date 2010/4/17 新規作成
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CDlgTypeAscertain.h"
#include "env/CDocTypeManager.h"
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdControl.h"
#include "cxx/ResourceHolder.hpp"
#include "CSelectLang.h"
#include "env/DLLSHAREDATA.h"
#include "sakura.hh"
#include "sakura_rc.h"

// タイプ別設定インポート確認 CDlgTypeAscertain.cpp
const DWORD p_helpids[] = {
	IDC_RADIO_TYPE_TO,		HIDC_RADIO_TYPE_TO,		//タイプ別名
	IDC_RADIO_TYPE_ADD,		HIDC_RADIO_TYPE_ADD,	//タイプ別追加
	IDC_COMBO_COLORS,		HIDC_COMBO_COLORS,		//色指定
	IDOK,					HIDOK_DTA,				//OK
	IDCANCEL,				HIDCANCEL_DTA,			//キャンセル
	IDC_BUTTON_HELP,		HIDC_DTA_BUTTON_HELP,	//ヘルプ
//	IDC_STATIC,				-1,
	0, 0
};

CDlgTypeAscertain::CDlgTypeAscertain(std::wstring importFile, std::wstring targetName, std::wstring fileTypeName)
	: m_importFile(std::move(importFile))
	, m_targetName(std::move(targetName))
	, m_fileTypeName(std::move(fileTypeName))
{
}

std::optional<CDlgTypeAscertain::Selection> CDlgTypeAscertain::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent)
{
	m_selection.reset();
	if (CDialog::DoModal(instance, parent, IDD_TYPE_ASCERTAIN) != TRUE) return std::nullopt;
	return std::exchange(m_selection, std::nullopt);
}

// ボタンクリック
BOOL CDlgTypeAscertain::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_HELP:
		/* 「タイプ別設定インポート」のヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, HLP000338 );
		return TRUE;
	case IDOK: {
		const bool addType = IsDlgButtonCheckedBool(GetHwnd(), IDC_RADIO_TYPE_ADD);
		const auto combo = GetItemHwnd(IDC_COMBO_COLORS);
		int colorType = ApiWrap::Combo_GetCurSel(combo) - 1;
		std::wstring colorFile;
		if (colorType >= MAX_TYPES) {
			WCHAR label[_MAX_PATH + 20];
			WCHAR filename[_MAX_PATH + 20];
			if (ApiWrap::Combo_GetLBText(combo, colorType + 1, label) > 0
				&& swscanf_s(label, L"File -- %ls", filename, static_cast<unsigned>(std::size(filename))) > 0) {
				colorFile = filename;
				colorType = MAX_TYPES;
			}
		}
		m_selection.emplace(colorType, std::move(colorFile), addType);
		::EndDialog(GetHwnd(), TRUE);
		return TRUE;
	}
	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

/* ダイアログデータの設定 */
void CDlgTypeAscertain::SetData( void )
{
	// タイプ名設定
	std::wstring typeNameTo = m_targetName + L"(&B)";
	::SetWindowText( GetItemHwnd( IDC_RADIO_TYPE_TO    ), typeNameTo.c_str() );
	::SetWindowText( GetItemHwnd( IDC_STATIC_TYPE_FILE ), m_fileTypeName.c_str() );

	::CheckDlgButton( GetHwnd(), IDC_RADIO_TYPE_ADD, TRUE );

	WCHAR	szText[_MAX_PATH + 10];
	const auto hwndCombo = GetItemHwnd(IDC_COMBO_COLORS);
	/* コンボボックスを空にする */
	ApiWrap::Combo_ResetContent( hwndCombo );
	/* 一行目はそのまま */
	ApiWrap::Combo_AddString( hwndCombo, LS(STR_DLGTYPEASC_IMPORT) );

	// エディタ内の設定
	// A combo insertion can dispatch messages. Bound this pass by the original
	// count and let the manager revalidate each type before reading it.
	const auto count = m_pShareData->TypeCount();
	CDocTypeManager types;
	for (int nIdx = 0; nIdx < count && nIdx < MAX_TYPES; ++nIdx) {
		const STypeConfigMini* type = nullptr;
		if (!types.GetTypeConfigMini(CTypeConfig(nIdx), &type)) {
			continue;
		}
		if (type->Extensions()[0] != L'\0' ) {		/* タイプ属性：拡張子リスト */
			auto_sprintf( szText, L"%s (%s)",
				type->Name(),	/* タイプ属性：名称 */
				type->Extensions()	/* タイプ属性：拡張子リスト */
			);
		}
		else{
			auto_sprintf( szText, L"%s",
				type->Name()	/* タイプ属性：拡称 */
			);
		}
		ApiWrap::Combo_AddString( hwndCombo, szText );
	}
	// 読込色設定ファイル設定
	WCHAR folder[_MAX_PATH + 1]{};
	::SplitPath_FolderAndFile(m_importFile.c_str(), folder, nullptr);
	const auto pattern = std::wstring(folder) + L"\\*.col";
	WIN32_FIND_DATAW file{};
	const auto first = ::FindFirstFileW(pattern.c_str(), &file);
	if (first != INVALID_HANDLE_VALUE) {
		cxx::ResourceHolder<&::FindClose> find(first);
		do {
			if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			auto_sprintf(szText, L"File -- %s", file.cFileName);
			ApiWrap::Combo_AddString(hwndCombo, szText);
		} while (::FindNextFileW(find.get(), &file));
	}

	// コンボボックスのデフォルト選択
	ApiWrap::Combo_SetCurSel( hwndCombo, 0 );
	return;
}

LPVOID CDlgTypeAscertain::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
