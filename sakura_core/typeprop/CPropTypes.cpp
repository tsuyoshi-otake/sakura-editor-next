/*!	@file
	@brief タイプ別設定ダイアログボックス

	@author Norio Nakatani
	@date 1998/12/24  新規作成
*/
/*
	Copyright (C) 1998-2002, Norio Nakatani
	Copyright (C) 2000, jepro, genta
	Copyright (C) 2001, jepro, genta, MIK, hor, Stonee, asa-o
	Copyright (C) 2002, YAZAKI, aroka, MIK, genta, こおり, Moca
	Copyright (C) 2003, MIK, zenryaku, Moca, naoh, KEITA, genta
	Copyright (C) 2005, MIK, genta, Moca, ryoji
	Copyright (C) 2006, ryoji, fon, novice
	Copyright (C) 2007, ryoji, genta
	Copyright (C) 2008, nasukoji
	Copyright (C) 2009, ryoji, genta
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CPropTypes.h"
#include "CEditApp.h"
#include "view/colors/EColorIndexType.h"
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "env/DLLSHAREDATA.h"
#include "sakura_rc.h"
#include <algorithm>

void TypeMethodList::Add(int id, const WCHAR* name)
{
	if (name) m_plugins.emplace_back(id, name);
}

void TypeMethodList::Remove(int id)
{
	const auto found = std::ranges::find_if(m_plugins, [id](const auto& plugin) { return plugin.first == id; });
	if (found != m_plugins.end()) m_plugins.erase(found);
}

int TypeMethodList::Populate(cxx::WindowMessage::Handle combo, int current) const
{
	// A control can notify its parent synchronously. Keep the displayed plugin names stable.
	const auto plugins = m_plugins;
	ApiWrap::Combo_ResetContent(combo);
	int selection = 0;
	const auto append = [combo, current, &selection](int id, const WCHAR* name) {
		const int index = ApiWrap::Combo_AddString(combo, name);
		if (index < 0) return;
		if (ApiWrap::Combo_SetItemData(combo, index, id) == CB_ERR) {
			::SendMessage(combo, CB_DELETESTRING, cxx::WindowMessage::ToWord(index), 0);
			return;
		}
		if (current == id) selection = index;
	};
	for (const auto& [id, resource] : m_builtins) {
		append(id, static_cast<size_t>(resource) < m_nativeNames.size() ? m_nativeNames[resource] : LS(resource));
	}
	for (const auto& [id, name] : plugins) append(id, name.c_str());
	return selection;
}

std::optional<int> TypeMethodList::Selected(cxx::WindowMessage::Handle combo)
{
	const auto index = ApiWrap::Combo_GetCurSel(combo);
	if (index < 0) return std::nullopt;
	const auto id = ApiWrap::Combo_GetItemData(combo, index);
	if (id == CB_ERR) return std::nullopt;
	return static_cast<int>(id);
}

CPropTypes::CPropTypes() = default;
CPropTypes::~CPropTypes() = default;

/* 初期化 */
void CPropTypes::Create( HINSTANCE hInstApp, cxx::WindowMessage::Handle hwndParent )
{
	m_hInstance = hInstApp;		/* アプリケーションインスタンスのハンドル */
	m_hwndParent = hwndParent;	/* オーナーウィンドウのハンドル */
}

// キーワード：タイプ別設定タブ順序(プロパティシート)
/* プロパティシートの作成 */
INT_PTR CPropTypes::DoPropertySheet( int nPageNum )
{
	// カスタム色を共有メモリから取得
	memcpy_raw( m_dwCustColors, m_pShareData->CustomColors(), sizeof(m_dwCustColors) );
	// 2005.11.30 Moca カスタム色の先頭にテキスト色を設定しておく
	m_dwCustColors[0] = m_Types.Syntax().Colors()[COLORIDX_TEXT].Colors().Text();
	m_dwCustColors[1] = m_Types.Syntax().Colors()[COLORIDX_TEXT].Colors().Background();

	m_bChangeKeyWordSet = false;
	CPropTypesScreen screenPage(*this);
	CPropTypesColor colorPage(*this);
	CPropTypesWindow windowPage(*this);
	CPropTypesSupport supportPage(*this);
	CPropTypesRegex regexPage(*this);
	CPropTypesKeyHelp keyHelpPage(*this);
	const PROPSHEETPAGE pages[] = {
		screenPage.Describe(STR_PROPTYPE_SCREEN, IDD_PROP_SCREEN),
		colorPage.Describe(STR_PROPTYPE_COLOR, IDD_PROP_COLOR),
		windowPage.Describe(STR_PROPTYPE_WINDOW, IDD_PROP_WINDOW),
		supportPage.Describe(STR_PROPTYPE_SUPPORT, IDD_PROP_SUPPORT),
		regexPage.Describe(STR_PROPTYPE_REGEX_KEYWORD, IDD_PROP_REGEX),
		keyHelpPage.Describe(STR_PROPTYPE_KEYWORD_HELP, IDD_PROP_KEYHELP),
	};
	static_assert(std::size(pages) == ID_PROPTYPE_PAGENUM_MAX);
	const auto nRet = PropertyPage::ShowSheet(m_hwndParent, STR_PROPTYPE, STR_PROPTYPE_ERR, pages,
		nPageNum == -1 ? static_cast<int>(m_nPageNum) : nPageNum);

	// カスタム色を共有メモリに設定
	m_pShareData->SaveCustomColors(m_dwCustColors);

	return nRet;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         イベント                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/* ヘルプ */
//2001.05.18 Stonee 機能番号からヘルプトピック番号を調べるようにした
//2001.07.03 JEPRO  支援タブのヘルプを有効化
//2001.11.17 MIK    IDD_PROP_REGEX
void TypeSettingsPage::OnHelp( cxx::WindowMessage::Handle hwndParent, int nPageID )
{
	int		nContextID;
	switch( nPageID ){
	case IDD_PROP_SCREEN:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_SCREEN);			break;
	case IDD_PROP_COLOR:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_COLOR);			break;
	case IDD_PROP_WINDOW:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_WINDOW);			break;
	case IDD_PROP_SUPPORT:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_HELPER);			break;
	case IDD_PROP_REGEX:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_REGEX_KEYWORD);	break;
	case IDD_PROP_KEYHELP:	nContextID = ::FuncID_To_HelpContextID(F_TYPE_KEYHELP);			break;
	default:				nContextID = -1;												break;
	}
	if( -1 != nContextID ){
		MyWinHelp( hwndParent, HELP_CONTEXT, nContextID );	// 2006.10.10 ryoji MyWinHelpに変更に変更
	}
}
