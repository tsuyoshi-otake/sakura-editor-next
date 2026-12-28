/*!	@file
	@brief プラグイン設定ダイアログボックス

	@author Uchi
	@date 2010/3/22
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <algorithm>
#include <iterator>
#include <limits.h>
#include "dlg/CDlgPluginOption.h"
#include "prop/CPropCommon.h"
#include "util/shell.h"
#include "util/window.h"
#include "util/string_ex2.h"
#include "util/module.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"

// BOOL変数の表示
#define	BOOL_DISP_TRUE	L"\u2611"
#define	BOOL_DISP_FALSE	L"\u2610"

using namespace std::string_literals;

namespace {
constexpr int MAX_LENGTH_VALUE = 1024;
constexpr std::wstring_view OPTION_TYPE_BOOL = L"bool";
constexpr std::wstring_view OPTION_TYPE_INT = L"int";
constexpr std::wstring_view OPTION_TYPE_SEL = L"sel";
constexpr std::wstring_view OPTION_TYPE_DIR = L"dir";
}

void CDlgPluginOption::ShowEditor(int id, bool show)
{
	const auto control = GetItemHwnd(id);
	if (!control) return;
	::ShowWindow(control, show ? SW_SHOW : SW_HIDE);
	::EnableWindow(control, show);
}

const DWORD p_helpids[] = {
	IDC_LIST_PLUGIN_OPTIONS,		HIDC_LIST_PLUGIN_OPTIONS,		// オプションリスト
	IDC_EDIT_PLUGIN_OPTION,			HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_EDIT_PLUGIN_OPTION_DIR,		HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_BUTTON_PLUGIN_OPTION_DIR,	HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_EDIT_PLUGIN_OPTION_NUM,		HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_SPIN_PLUGIN_OPTION,			HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_CHECK_PLUGIN_OPTION,		HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDC_COMBO_PLUGIN_OPTION,		HIDC_EDIT_PLUGIN_OPTION,		// オプション編集
	IDOK,							HIDC_FAVORITE_IDOK,				//OK
	IDCANCEL,						HIDC_FAVORITE_IDCANCEL,			//キャンセル
	IDC_PLUGIN_README,				HIDC_PLUGIN_README,				//ReadMe
	IDC_BUTTON_HELP,				HIDC_BUTTON_FAVORITE_HELP,		//ヘルプ
//	IDC_STATIC,						-1,
	0, 0
};

bool CDlgPluginOption::EditPluginOptions(HINSTANCE instance, cxx::WindowMessage::Handle parent, int pluginId)
{
	if (GetHwnd()) return false;
	const auto* plugin = CPluginManager::getInstance()->GetPlugin(pluginId);
	if (!plugin || pluginId < 0 || pluginId >= MAX_PLUGIN) {
		::ErrorMessage(parent, LS(STR_DLGPLUGINOPT_LOAD));
		return false;
	}
	m_pluginId = pluginId;
	m_pluginKey = plugin->m_sId;
	m_pluginName = plugin->m_sName;
	m_optionPath = plugin->GetOptionPath();
	m_options.clear();
	m_options.reserve(plugin->m_options.size());
	std::transform(plugin->m_options.begin(), plugin->m_options.end(), std::back_inserter(m_options),
		[](const auto& option) -> const CPluginOption& { return *option; });
	m_sReadMeName = m_owner.GetReadMeFile(m_pShareData->CommonSettings().m_sPlugin.m_PluginTable[pluginId].m_szName);
	m_Line = -1;
	return CDialog::DoModal(instance, parent, IDD_PLUGIN_OPTION) == TRUE;
}

bool CDlgPluginOption::CanSave() const
{
	const auto* current = CPluginManager::getInstance()->GetPlugin(m_pluginId);
	return current && current->m_sId == m_pluginKey && current->GetOptionPath() == m_optionPath;
}

bool CDlgPluginOption::HasRow(int row) const noexcept
{
	return static_cast<size_t>(row) < m_options.size();
}

/* ダイアログデータの設定 */
void CDlgPluginOption::SetData( void )
{
	int		i;
	LV_ITEM	lvi;
	WCHAR	buf[MAX_LENGTH_VALUE+1];
	bool bLoadDefault = false;

	// タイトル
	auto_sprintf( buf, LS(STR_DLGPLUGINOPT_TITLE), m_pluginName.c_str());
	::SetWindowText( GetHwnd(), buf );

	// リスト
	const auto hwndList = GetItemHwnd( IDC_LIST_PLUGIN_OPTIONS );
	ListView_DeleteAllItems( hwndList );	// リストを空にする
	m_Line = -1;							// 行非選択

	auto cProfile = std::make_unique<CDataProfile>();
	cProfile->SetReadingMode();
	cProfile->ReadProfile( m_optionPath.c_str() );

	for (i = 0; HasRow(i); ++i) {
		const auto& option = m_options[i];

		auto_snprintf_s(buf, std::size(buf), L"%ls", option.GetLabel().c_str());
		lvi.mask     = LVIF_TEXT | LVIF_PARAM;
		lvi.pszText  = buf;
		lvi.iItem    = i;
		lvi.iSubItem = 0;
		lvi.lParam   = option.GetIndex();
		if (ListView_InsertItem(hwndList, &lvi) != i) {
			CloseDialog(FALSE);
			return;
		}

		std::wstring sSection;
		std::wstring sKey;
		std::wstring sValue;

		option.GetKey(&sSection, &sKey);
		if( sSection.empty() || sKey.empty() ) {
			sValue.clear();
		}
		else {
			if( !cProfile->IOProfileData( sSection.c_str(), sKey.c_str(), sValue ) ){
				// Optionが見つからなかったらDefault値を設定
				sValue = option.GetDefaultVal();
				if( sValue.length() ){
					bLoadDefault = true;
					cProfile->SetWritingMode();
					cProfile->IOProfileData( sSection.c_str(), sKey.c_str(), sValue );
					cProfile->SetReadingMode();
				}
			}
		}

		if (option.GetType() == OPTION_TYPE_BOOL) {
			wcscpy_s( buf, sValue == L"0"s || sValue.empty() ? BOOL_DISP_FALSE : BOOL_DISP_TRUE );
		}
		else if (option.GetType() == OPTION_TYPE_INT) {
			// 数値へ正規化
			auto_sprintf( buf, L"%d", _wtoi(sValue.c_str()));
		}
		else if (option.GetType() == OPTION_TYPE_SEL) {
			// 値から表示へ
			std::wstring	sView;
			std::wstring	sTrg;
			std::vector<std::wstring>	selects;
			selects = option.GetSelects();

			buf[0] = L'\0';
			for (auto it2 = selects.cbegin(); it2 != selects.cend(); it2++) {
				SepSelect(*it2, &sView, &sTrg);
				if (sValue == sTrg) {
					auto_snprintf_s(buf, std::size(buf), L"%ls", sView.c_str());
					break;
				}
			}
		}
		else {
			auto_snprintf_s(buf, std::size(buf), L"%ls", sValue.c_str());
		}
		lvi.mask     = LVIF_TEXT;
		lvi.iItem    = i;
		lvi.iSubItem = 1;
		lvi.pszText  = buf;
		ListView_SetItem( hwndList, &lvi );
		ListView_SetItemState( hwndList, i, 0, LVIS_SELECTED | LVIS_FOCUSED );
	}

	if (bLoadDefault && CanSave()) {
		cProfile->SetWritingMode();
		cProfile->WriteProfile( m_optionPath.c_str() ,(m_pluginName + LS(STR_DLGPLUGINOPT_INIHEAD)).c_str());
	}

	if (i ==0) {
		// オプションが無い
		::EnableWindow( GetItemHwnd( IDC_LIST_PLUGIN_OPTIONS    ), FALSE );
		::EnableWindow( GetItemHwnd( IDOK                       ), FALSE );
	
		ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_MSG, LS(STR_DLGPLUGINOPT_OPTION) );
	}

	// ReadMe Button
	::EnableWindow( GetItemHwnd( IDC_PLUGIN_README ), !m_sReadMeName.empty() );
	return;
}

/* ダイアログデータの取得 */
/* TRUE==正常  FALSE==入力エラー */
int CDlgPluginOption::GetData( void )
{
	if (!CanSave()) return FALSE;
	// .ini ファイルへの書き込み
	int		i;
	LV_ITEM	lvi;

	// リスト
	const auto hwndList = GetItemHwnd( IDC_LIST_PLUGIN_OPTIONS );

	auto cProfile = std::make_unique<CDataProfile>();
	cProfile->SetReadingMode();
	cProfile->ReadProfile( m_optionPath.c_str() );
	cProfile->SetWritingMode();

	WCHAR	buf[MAX_LENGTH_VALUE+1];
	for (i = 0; HasRow(i); ++i) {
		const auto& option = m_options[i];

		memset_raw( &lvi, 0, sizeof( lvi ));
		lvi.mask       = LVIF_TEXT;
		lvi.iItem      = i;
		lvi.iSubItem   = 1;
		lvi.pszText    = buf;
		lvi.cchTextMax = MAX_LENGTH_VALUE+1;
		if (!ListView_GetItem(hwndList, &lvi)) return FALSE;

		if (option.GetType() == OPTION_TYPE_BOOL) {
			if (wcscmp(buf,  BOOL_DISP_FALSE) == 0) {
				wcscpy (buf, L"0");
			}
			else {
				wcscpy (buf, L"1");
			}
		}
		else if (option.GetType() == OPTION_TYPE_SEL) {
			// 表示から値へ
			std::wstring	sView;
			std::wstring	sTrg;
			std::vector<std::wstring>	selects;
			selects = option.GetSelects();
			std::wstring sWbuf = buf;

			for (auto it2 = selects.cbegin(); it2 != selects.cend(); it2++) {
				SepSelect(*it2, &sView, &sTrg);
				if (sView == sWbuf) {
					if (sTrg.size() >= std::size(buf)) return FALSE;
					wcscpy_s(buf, sTrg.c_str());
					break;
				}
			}
		}

		std::wstring sSection;
		std::wstring sKey;
		std::wstring sValue;

		option.GetKey(&sSection, &sKey);
		if( sSection.empty() || sKey.empty() ) {
			continue;
		}

		sValue = buf;

		cProfile->IOProfileData( sSection.c_str(), sKey.c_str(), sValue );
	}

	return WriteOptionsIfCurrent(*cProfile);
}

bool CDlgPluginOption::WriteOptionsIfCurrent(CDataProfile& profile) const
{
	// ListView_GetItem dispatches messages. Recheck the plugin and destination
	// at the write boundary, even if they matched when collection began.
	return CanSave() && profile.WriteProfile(m_optionPath.c_str(),
		(m_pluginName + LS(STR_DLGPLUGINOPT_INIHEAD)).c_str());
}

BOOL CDlgPluginOption::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	const auto hwndList = GetItemHwnd(IDC_LIST_PLUGIN_OPTIONS);
	LVCOLUMNW col{};
	RECT rc{};
	::GetWindowRect( hwndList, &rc );

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 40 / 100;
	col.pszText  = const_cast<WCHAR*>(LS(STR_DLGPLUGINOPT_LIST1));
	col.iSubItem = 0;
	ListView_InsertColumn( hwndList, 0, &col );

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 55 / 100;
	col.pszText  = const_cast<WCHAR*>(LS(STR_DLGPLUGINOPT_LIST2));
	col.iSubItem = 1;
	ListView_InsertColumn( hwndList, 1, &col );

	/* 行選択 */
	ListView_SetExtendedListViewStyleEx(hwndList, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
	SelectEdit(IDC_EDIT_PLUGIN_OPTION);
	::EnableWindow(GetItemHwnd(IDC_EDIT_PLUGIN_OPTION), FALSE);

	// 桁数制限
	ApiWrap::EditCtl_LimitText( GetDlgItem( hwndDlg, IDC_EDIT_PLUGIN_OPTION     ), MAX_LENGTH_VALUE );
	ApiWrap::EditCtl_LimitText( GetDlgItem( hwndDlg, IDC_EDIT_PLUGIN_OPTION_DIR ), _MAX_PATH );
	ApiWrap::EditCtl_LimitText( GetDlgItem( hwndDlg, IDC_EDIT_PLUGIN_OPTION_NUM ), 11 );

	apiwrap::SetUpDownRange(hwndDlg, IDC_SPIN_PLUGIN_OPTION, INT_MIN, INT_MAX);

	/* 基底クラスメンバ */
	return CDialog::OnInitDialog();
}

BOOL CDlgPluginOption::OnNotify(NMHDR* pNMHDR)
{
	if (!pNMHDR->hwndFrom || pNMHDR->idFrom > INT_MAX
		|| GetItemHwnd(static_cast<int>(pNMHDR->idFrom)) != pNMHDR->hwndFrom) return FALSE;
	switch (pNMHDR->idFrom) {
	case IDC_LIST_PLUGIN_OPTIONS:
		switch( pNMHDR->code ){
		case LVN_ITEMCHANGED:
			ChangeListPosition( );
			break;
		case NM_DBLCLK:
			// リストビューへのダブルクリックで編集領域へ移動	2013/5/23 Uchi
			MoveFocusToEdit();
			break;
		default:
			break;
		}
		return TRUE;

	case IDC_SPIN_PLUGIN_OPTION:
		// 編集中のデータの戻し
		SetFromEdit( m_Line );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnNotify(pNMHDR);
}

BOOL CDlgPluginOption::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_CHECK_PLUGIN_OPTION:
		// 編集中のデータの戻し
		SetFromEdit( m_Line );
		return TRUE;

	case IDC_BUTTON_PLUGIN_OPTION_DIR:	// 2013/05/22 Uchi
		// ディレクトリ選択
		SelectDirectory( m_Line );
		return TRUE;

	case IDC_PLUGIN_README:		// 2012/12/22 Uchi
		// ReadMe
		{
			if (!m_sReadMeName.empty()) {
				if (!m_owner.BrowseReadMe(m_sReadMeName)) {
					WarningMessage( GetHwnd(), LS(STR_PROPCOMPLG_ERR2) );
				}
			}else{
				WarningMessage( GetHwnd(), LS(STR_PROPCOMPLG_ERR3) );
			}
		}
		return TRUE;

	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, HLP000153 );	// 『プラグイン設定』Helpの指定 	2011/11/26 Uchi
		return TRUE;

	case IDOK:
		// 編集中のデータの戻し
		SetFromEdit( m_Line );
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), (BOOL)GetData() );
		return TRUE;

	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgPluginOption::OnCbnSelChange(ControlSource control)
{
	switch( control.id ){
	case IDC_COMBO_PLUGIN_OPTION:
		// 編集中のデータの戻し
		SetFromEdit( m_Line );

		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnCbnSelChange(control);
}

BOOL CDlgPluginOption::OnEnChange(ControlSource control)
{
	switch( control.id ){
	case IDC_EDIT_PLUGIN_OPTION:
	case IDC_EDIT_PLUGIN_OPTION_DIR:
	case IDC_EDIT_PLUGIN_OPTION_NUM:
		// 編集中のデータの戻し
		SetFromEdit( m_Line );

		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnEnChange(control);
}

BOOL CDlgPluginOption::OnActivate(bool active)
{
	if (!active) SetFromEdit(m_Line);
	return FALSE;
}

LPVOID CDlgPluginOption::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}

void CDlgPluginOption::ChangeListPosition( void )
{
	const auto list = GetItemHwnd(IDC_LIST_PLUGIN_OPTIONS);
	const int current = ListView_GetNextItem(list, -1, LVNI_SELECTED);
	if (!HasRow(current) || current == m_Line) return;
	SetFromEdit(m_Line);
	// Setting the editor's text sends EN_CHANGE. Never write an incompletely
	// populated control back to the row being switched to.
	m_Line = -1;
	SetToEdit(current);
	m_Line = current;
}

int CDlgPluginOption::EditorFor(int row) const
{
	if (!HasRow(row)) return 0;
	const auto& type = m_options[row].GetType();
	if (type == OPTION_TYPE_BOOL) return IDC_CHECK_PLUGIN_OPTION;
	if (type == OPTION_TYPE_INT) return IDC_EDIT_PLUGIN_OPTION_NUM;
	if (type == OPTION_TYPE_SEL) return IDC_COMBO_PLUGIN_OPTION;
	if (type == OPTION_TYPE_DIR) return IDC_EDIT_PLUGIN_OPTION_DIR;
	return IDC_EDIT_PLUGIN_OPTION;
}

void CDlgPluginOption::MoveFocusToEdit()
{
	const auto list = GetItemHwnd(IDC_LIST_PLUGIN_OPTIONS);
	const int editor = EditorFor(ListView_GetNextItem(list, -1, LVNI_SELECTED));
	if (editor) ::SetFocus(GetItemHwnd(editor));
}

// 編集領域に書き込み
void CDlgPluginOption::SetToEdit( int iLine )
{
	const int editor = EditorFor(iLine);
	if (!editor) return;
	WCHAR value[MAX_LENGTH_VALUE + 1]{};
	LVITEMW item{};
	item.mask = LVIF_TEXT;
	item.iItem = iLine;
	item.iSubItem = 1;
	item.pszText = value;
	item.cchTextMax = int(std::size(value));
	if (!ListView_GetItem(GetItemHwnd(IDC_LIST_PLUGIN_OPTIONS), &item)) return;
	const auto& option = m_options[iLine];
	if (editor == IDC_CHECK_PLUGIN_OPTION) {
		CheckDlgButtonBool(GetHwnd(), editor, wcscmp(value, BOOL_DISP_FALSE) != 0);
		ApiWrap::DlgItem_SetText(GetHwnd(), editor, option.GetLabel().c_str());
	} else if (editor == IDC_COMBO_PLUGIN_OPTION) {
		const auto combo = GetItemHwnd(editor);
		ApiWrap::Combo_ResetContent(combo);
		int selected = CB_ERR;
		for (const auto& definition : option.GetSelects()) {
			std::wstring label;
			std::wstring stored;
			SepSelect(definition, &label, &stored);
			const int row = ApiWrap::Combo_AddString(combo, label.c_str());
			if (row >= 0 && label == value) selected = row;
		}
		ApiWrap::Combo_SetCurSel(combo, selected);
	} else {
		ApiWrap::DlgItem_SetText(GetHwnd(), editor, value);
	}
	SelectEdit(editor);
}

void CDlgPluginOption::SelectEdit(int editor)
{
	for (const auto id : { IDC_EDIT_PLUGIN_OPTION, IDC_EDIT_PLUGIN_OPTION_DIR, IDC_EDIT_PLUGIN_OPTION_NUM,
		IDC_CHECK_PLUGIN_OPTION, IDC_COMBO_PLUGIN_OPTION }) ShowEditor(id, editor == id);
	ShowEditor(IDC_BUTTON_PLUGIN_OPTION_DIR, editor == IDC_EDIT_PLUGIN_OPTION_DIR);
	ShowEditor(IDC_SPIN_PLUGIN_OPTION, editor == IDC_EDIT_PLUGIN_OPTION_NUM);
}

void CDlgPluginOption::SetFromEdit(int iLine)
{
	const int editor = EditorFor(iLine);
	if (!editor) return;
	WCHAR value[MAX_LENGTH_VALUE + 1]{};
	if (editor == IDC_CHECK_PLUGIN_OPTION) {
		wcscpy_s(value, IsDlgButtonCheckedBool(GetHwnd(), editor) ? BOOL_DISP_TRUE : BOOL_DISP_FALSE);
	} else if (editor == IDC_EDIT_PLUGIN_OPTION_NUM) {
		const auto number = static_cast<int>(::GetDlgItemInt(GetHwnd(), editor, nullptr, TRUE));
		auto_sprintf(value, L"%d", number);
	} else {
		ApiWrap::DlgItem_GetText(GetHwnd(), editor, value, std::size(value));
	}
	ListView_SetItemText(GetItemHwnd(IDC_LIST_PLUGIN_OPTIONS), iLine, 1, value);
}

// 選択用文字列分解
void CDlgPluginOption::SepSelect(const std::wstring& sTrg, std::wstring* spView, std::wstring* spValue)
{
	if (const auto ix = sTrg.find(L':'); ix == std::wstring::npos) {
		*spView = *spValue = sTrg;
	}
	else {
#ifdef _DEBUG
		*spView  = sTrg;
#else
		*spView  = sTrg.substr( 0, ix );
#endif
		*spValue = sTrg.substr( ix + 1 );
	}
}

// ディレクトリを選択する
void CDlgPluginOption::SelectDirectory( int iLine )
{
	if (EditorFor(iLine) != IDC_EDIT_PLUGIN_OPTION_DIR) return;
	WCHAR	szDir[_MAX_PATH+1]{};

	/* 検索フォルダー */
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_PLUGIN_OPTION_DIR, szDir, int(std::size(szDir)) );

	if (_IS_REL_PATH( szDir )) {
		WCHAR folder[_MAX_PATH + 1]{};
		wcscpy_s(folder, szDir);
		GetInidirOrExedir( szDir, folder );
	}

	const auto& label = m_options[iLine].GetLabel();
	WCHAR sTitle[MAX_LENGTH_VALUE + 10]{};
	auto_snprintf_s(sTitle, std::size(sTitle), LS(STR_DLGPLUGINOPT_SELECT), label.c_str());
	if (SelectDir(GetHwnd(), sTitle, szDir, szDir) && m_Line == iLine && GetHwnd()) {
		//	末尾に\マークを追加する．
		AddLastChar( szDir, int(std::size(szDir)), L'\\' );
		ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_PLUGIN_OPTION_DIR, szDir );
	}
}
