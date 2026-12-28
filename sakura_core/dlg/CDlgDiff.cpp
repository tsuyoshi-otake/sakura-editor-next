/*!	@file
	@brief DIFF差分表示ダイアログボックス

	@author MIK
	@date 2002.5.27
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, Stonee, genta, JEPRO, YAZAKI
	Copyright (C) 2002, aroka, MIK, Moca
	Copyright (C) 2003, MIK, genta
	Copyright (C) 2004, MIK, genta, じゅうじ
	Copyright (C) 2006, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "env/DLLSHAREDATA.h"
#include "dlg/CDlgDiff.h"
#include "dlg/CDlgOpenFile.h"
#include "func/Funccode.h"
#include "util/shell.h"
#include "util/string_ex2.h"
#include "util/file.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"

const DWORD p_helpids[] = {	//13200
	IDC_BUTTON_DIFF_DST,		HIDC_BUTTON_DIFF_DST,
	IDC_CHECK_DIFF_OPT_BLINE,	HIDC_CHECK_DIFF_OPT_BLINE,
	IDC_CHECK_DIFF_OPT_CASE,	HIDC_CHECK_DIFF_OPT_CASE,
	IDC_CHECK_DIFF_OPT_SPACE,	HIDC_CHECK_DIFF_OPT_SPACE,
	IDC_CHECK_DIFF_OPT_SPCCHG,	HIDC_CHECK_DIFF_OPT_SPCCHG,
	IDC_CHECK_DIFF_OPT_TABSPC,	HIDC_CHECK_DIFF_OPT_TABSPC,
	IDC_EDIT_DIFF_DST,			HIDC_EDIT_DIFF_DST,
	IDC_FRAME_DIFF_FILE12,		HIDC_RADIO_DIFF_FILE1,
	IDC_RADIO_DIFF_FILE1,		HIDC_RADIO_DIFF_FILE1,
	IDC_RADIO_DIFF_FILE2,		HIDC_RADIO_DIFF_FILE2,
	IDC_FRAME_DIFF_DST,			HIDC_RADIO_DIFF_DST1,
	IDC_RADIO_DIFF_DST1,		HIDC_RADIO_DIFF_DST1,
	IDC_RADIO_DIFF_DST2,		HIDC_RADIO_DIFF_DST2,
	IDC_LIST_DIFF_FILES,		HIDC_LIST_DIFF_FILES,
	IDC_STATIC_DIFF_SRC,		HIDC_STATIC_DIFF_SRC,
	IDOK,						HIDC_DIFF_IDOK,
	IDCANCEL,					HIDC_DIFF_IDCANCEL,
	IDC_BUTTON_HELP,			HIDC_BUTTON_DIFF_HELP,
	IDC_CHECK_DIFF_EXEC_STATE,	HIDC_CHECK_DIFF_EXEC_STATE,	//DIFF差分が見つからないときにメッセージを表示  2003.05.12 MIK
	IDC_CHECK_NOTIFYNOTFOUND,	HIDC_CHECK_DIFF_NOTIFYNOTFOUND,	// 見つからないときにメッセージを表示	// 2006.10.10 ryoji
	IDC_CHECK_SEARCHALL,		HIDC_CHECK_DIFF_SEARCHALL,		// 先頭（末尾）から再検索する	// 2006.10.10 ryoji
//	IDC_FRAME_SEARCH_MSG,		HIDC_FRAME_DIFF_SEARCH_MSG,
//	IDC_STATIC,					-1,
	0, 0
};

static const SAnchorList anchorList[] = {
	{IDC_BUTTON_DIFF_DST,       ANCHOR_RIGHT},
	{IDC_CHECK_DIFF_OPT_BLINE,  ANCHOR_BOTTOM},
	{IDC_CHECK_DIFF_OPT_CASE,   ANCHOR_BOTTOM},
	{IDC_CHECK_DIFF_OPT_SPACE,  ANCHOR_BOTTOM},
	{IDC_CHECK_DIFF_OPT_SPCCHG, ANCHOR_BOTTOM},
	{IDC_CHECK_DIFF_OPT_TABSPC, ANCHOR_BOTTOM},
	{IDC_EDIT_DIFF_DST,         ANCHOR_LEFT_RIGHT},
	{IDC_FRAME_DIFF_FILE12,     ANCHOR_BOTTOM},
	{IDC_RADIO_DIFF_FILE1,      ANCHOR_BOTTOM},
	{IDC_RADIO_DIFF_FILE2,      ANCHOR_BOTTOM},
	{IDC_FRAME_DIFF_DST,        ANCHOR_ALL},
	{IDC_RADIO_DIFF_DST1,		ANCHOR_TOP_LEFT},
	{IDC_RADIO_DIFF_DST2,		ANCHOR_TOP_LEFT},
	{IDC_LIST_DIFF_FILES,       ANCHOR_ALL},
	{IDC_STATIC_DIFF_SRC,       ANCHOR_LEFT_RIGHT},
	{IDOK,                      ANCHOR_BOTTOM},
	{IDCANCEL,                  ANCHOR_BOTTOM},
	{IDC_BUTTON_HELP,           ANCHOR_BOTTOM},
	{IDC_CHECK_DIFF_EXEC_STATE, ANCHOR_BOTTOM},
	{IDC_CHECK_NOTIFYNOTFOUND,  ANCHOR_BOTTOM},
	{IDC_CHECK_SEARCHALL,       ANCHOR_BOTTOM},
	{IDC_FRAME_SEARCH_MSG,      ANCHOR_BOTTOM},
};

CDlgDiff::CDlgDiff()
	: CDialog(true)
{
	/* サイズ変更時に位置を制御するコントロール数 */
	static_assert( int(std::size(anchorList)) == int(std::size(m_rcItems)) );

	return;
}

/* モーダルダイアログの表示 */
int CDlgDiff::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent, const WCHAR* pszPath)
{
	m_window = nullptr;
	m_destination = {};
	m_szFile2[0] = 0;
	wcscpy_s(m_szFile1, pszPath);

	return (int)CDialog::DoModal( hInstance, hwndParent, IDD_DIFF );
}

BOOL CDlgDiff::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_DIFF_DIALOG) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;

	case IDC_BUTTON_DIFF_DST:	/* 参照 */
		{
			CDlgOpenFile	cDlgOpenFile;
			WCHAR			szPath[_MAX_PATH];
			wcscpy( szPath, m_szFile2 );
			/* ファイルオープンダイアログの初期化 */
			cDlgOpenFile.Create(
				GetHwnd(),
				L"*.*",
				m_szFile1 /*m_szFile2*/
			);
			if( cDlgOpenFile.DoModal_GetOpenFileName( szPath ) )
			{
				wcscpy_s( m_szFile2, szPath );
				ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_DIFF_DST, m_szFile2 );
				//外部ファイルを選択状態に
				::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST1, TRUE );
				::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST2, FALSE );
				ApiWrap::List_SetCurSel( GetItemHwnd(IDC_LIST_DIFF_FILES), -1 );
			}
		}
		return TRUE;

	case IDOK:			/* 左右に表示 */
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), GetData() );
		return TRUE;

	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;

	case IDC_RADIO_DIFF_DST1:
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST2, FALSE );
		//::EnableWindow( GetItemHwnd( IDC_EDIT_DIFF_DST ), TRUE );
		//::EnableWindow( GetItemHwnd( IDC_BUTTON_DIFF_DST ), TRUE );
		//::EnableWindow( GetItemHwnd( IDC_LIST_DIFF_FILES ), FALSE );
		//	Feb. 28, 2004 genta 選択解除前に前回の位置を記憶
		{
			int n = ApiWrap::List_GetCurSel( GetItemHwnd( IDC_LIST_DIFF_FILES ) );
			if( n != LB_ERR ){
				m_nIndexSave = n;
			}
		}
		ApiWrap::List_SetCurSel( GetItemHwnd( IDC_LIST_DIFF_FILES), -1 );
		return TRUE;

	case IDC_RADIO_DIFF_DST2:
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST1, FALSE );
		//::EnableWindow( GetItemHwnd( IDC_EDIT_DIFF_DST ), FALSE );
		//::EnableWindow( GetItemHwnd( IDC_BUTTON_DIFF_DST ), FALSE );
		//::EnableWindow( GetItemHwnd( IDC_LIST_DIFF_FILES ), TRUE );
		{
			//	Aug. 9, 2003 genta
			//	ListBoxが選択されていなかったら，先頭のファイルを選択する．
			auto hwndList = GetItemHwnd( IDC_LIST_DIFF_FILES );
			if( ApiWrap::List_GetCurSel( hwndList ) == LB_ERR )
			{
				ApiWrap::List_SetCurSel( hwndList, m_nIndexSave );
			}
		}
		return TRUE;

	case IDC_RADIO_DIFF_FILE1:
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE2, FALSE );
		return TRUE;

	case IDC_RADIO_DIFF_FILE2:
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE1, FALSE );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

/* ダイアログデータの設定 */
void CDlgDiff::SetData( void )
{
	//オプション
	m_nDiffFlgOpt = m_pShareData->DiffOptions();
	if( m_nDiffFlgOpt & 0x0001 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_OPT_CASE,   TRUE );
	if( m_nDiffFlgOpt & 0x0002 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_OPT_SPACE,  TRUE );
	if( m_nDiffFlgOpt & 0x0004 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_OPT_SPCCHG, TRUE );
	if( m_nDiffFlgOpt & 0x0008 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_OPT_BLINE,  TRUE );
	if( m_nDiffFlgOpt & 0x0010 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_OPT_TABSPC, TRUE );

	//新旧ファイル
	if( m_nDiffFlgOpt & 0x0020 )
	{
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE1, FALSE );
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE2, TRUE );
	}
	else
	{
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE1, TRUE );
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_FILE2, FALSE );
	}
	//::EnableWindow( GetItemHwnd( IDC_FRAME_DIFF_FILE12 ), FALSE );
	//::EnableWindow( GetItemHwnd( IDC_RADIO_DIFF_FILE1 ), FALSE );
	//::EnableWindow( GetItemHwnd( IDC_RADIO_DIFF_FILE2 ), FALSE );

	//DIFF差分が見つからないときにメッセージを表示 2003.05.12 MIK
	if( m_nDiffFlgOpt & 0x0040 ) ::CheckDlgButton( GetHwnd(), IDC_CHECK_DIFF_EXEC_STATE, TRUE );

	/* 見つからないときメッセージを表示 */
	::CheckDlgButton( GetHwnd(), IDC_CHECK_NOTIFYNOTFOUND, m_pShareData->CommonSettings().m_sSearch.m_bNOTIFYNOTFOUND );
	
	/* 先頭（末尾）から再検索 */
	::CheckDlgButton( GetHwnd(), IDC_CHECK_SEARCHALL, m_pShareData->CommonSettings().m_sSearch.m_bSearchAll );

	const auto list = GetItemHwnd(IDC_LIST_DIFF_FILES);
	const int selected = m_targets.Populate(list, GetItemHwnd(IDC_STATIC_DIFF_SRC),
		m_hwndParent, m_szFile1, dialog::ComparisonTargets::Match::FileNameAndEncoding);
	const bool hasEditors = selected != LB_ERR;
	m_nIndexSave = hasEditors ? selected : 0;
	::CheckDlgButton(GetHwnd(), IDC_RADIO_DIFF_DST1, !hasEditors);
	::CheckDlgButton(GetHwnd(), IDC_RADIO_DIFF_DST2, hasEditors);
	::EnableWindow(GetItemHwnd(IDC_RADIO_DIFF_DST2), hasEditors);
	::EnableWindow(list, hasEditors);

	return;
}

/* ダイアログデータの取得 */
/* TRUE==正常  FALSE==入力エラー */
int CDlgDiff::GetData( void )
{
	BOOL	ret = TRUE;

	//DIFFオプション
	m_nDiffFlgOpt = 0;
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_OPT_CASE   ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0001;
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_OPT_SPACE  ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0002;
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_OPT_SPCCHG ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0004;
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_OPT_BLINE  ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0008;
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_OPT_TABSPC ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0010;
	//ファイル新旧
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_RADIO_DIFF_FILE2      ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0020;
	//DIFF差分が見つからないときにメッセージを表示 2003.05.12 MIK
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_DIFF_EXEC_STATE ) == BST_CHECKED ) m_nDiffFlgOpt |= 0x0040;
	m_pShareData->SetDiffOptions(m_nDiffFlgOpt);

	// A path-based target has unknown encoding until the file is opened.
	if (IsDlgButtonCheckedBool(GetHwnd(), IDC_RADIO_DIFF_DST1)) {
		std::wstring path;
		ret = ApiWrap::DlgItem_GetText(GetHwnd(), IDC_EDIT_DIFF_DST, path)
			&& !path.empty() && m_destination.TrySetPath(path);
		m_destination.SetEncoding(CODE_ERROR, false);
	} else if (IsDlgButtonCheckedBool(GetHwnd(), IDC_RADIO_DIFF_DST2)) {
		const auto list = GetItemHwnd(IDC_LIST_DIFF_FILES);
		const auto window = m_targets.Selected(list);
		if (window) {
			const auto info = legacy::shareddata::win32::ReadWindowEditInfo(window);
			// The synchronous query can process messages, including a close or
			// a different selection. Commit only the row that answered.
			ret = CommitSelectedEditor(list, window, info);
		} else {
			ret = FALSE;
		}
	} else {
		ret = FALSE;
	}

	/* 見つからないときメッセージを表示 */
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_NOTIFYNOTFOUND ) == BST_CHECKED )
		m_pShareData->EditCommonSettings().m_sSearch.m_bNOTIFYNOTFOUND = TRUE;
	else
		m_pShareData->EditCommonSettings().m_sSearch.m_bNOTIFYNOTFOUND = FALSE;

	/* 先頭（末尾）から再検索 */
	if( ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_SEARCHALL ) == BST_CHECKED )
		m_pShareData->EditCommonSettings().m_sSearch.m_bSearchAll = TRUE;
	else
		m_pShareData->EditCommonSettings().m_sSearch.m_bSearchAll = FALSE;

	return ret;
}

bool CDlgDiff::CommitSelectedEditor(cxx::WindowMessage::Handle list,
	cxx::WindowMessage::Handle window, const EditInfo& info)
{
	if (m_targets.Selected(list) != window) return false;
	m_destination = info;
	m_window = window;
	return true;
}

BOOL CDlgDiff::OnLbnSelChange(ControlSource control)
{
	if (control.id == IDC_LIST_DIFF_FILES && control.sender == GetItemHwnd(control.id)) {
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST1, FALSE );
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST2, TRUE );
		return TRUE;
	}

	/* 基底クラスメンバ */
	return CDialog::OnLbnSelChange(control);
}

BOOL CDlgDiff::OnEnChange(ControlSource control)
{
	if (control.id == IDC_EDIT_DIFF_DST && control.sender == GetItemHwnd(control.id)) {
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST1, TRUE );
		::CheckDlgButton( GetHwnd(), IDC_RADIO_DIFF_DST2, FALSE );
		//	Feb. 28, 2004 genta 選択解除前に前回の位置を記憶して選択解除
		int n = ApiWrap::List_GetCurSel( GetItemHwnd( IDC_LIST_DIFF_FILES ) );
		if( n != LB_ERR ){
			m_nIndexSave = n;
		}
		ApiWrap::List_SetCurSel( GetItemHwnd( IDC_LIST_DIFF_FILES), -1 );
		return TRUE;
	}

	/* 基底クラスメンバ */
	return CDialog::OnEnChange(control);
}

LPVOID CDlgDiff::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}

BOOL CDlgDiff::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	CreateSizeBox();
	CDialog::OnSize();
	
	LONG_PTR lStyle;
	lStyle = ::GetWindowLongPtr( GetItemHwnd(IDC_FRAME_DIFF_DST ), GWL_EXSTYLE );
	::SetWindowLongPtr( GetItemHwnd(IDC_FRAME_DIFF_DST ), GWL_EXSTYLE, lStyle | WS_EX_TRANSPARENT );
	lStyle = ::GetWindowLongPtr( GetItemHwnd(IDC_FRAME_DIFF_FILE12 ), GWL_EXSTYLE );
	::SetWindowLongPtr( GetItemHwnd(IDC_FRAME_DIFF_FILE12 ), GWL_EXSTYLE, lStyle | WS_EX_TRANSPARENT );
	lStyle = ::GetWindowLongPtr( GetItemHwnd(IDC_FRAME_SEARCH_MSG ), GWL_EXSTYLE );
	::SetWindowLongPtr( GetItemHwnd(IDC_FRAME_SEARCH_MSG ), GWL_EXSTYLE, lStyle | WS_EX_TRANSPARENT );

	RECT rc;
	::GetWindowRect( hwndDlg, &rc );
	m_ptDefaultSize.x = rc.right - rc.left;
	m_ptDefaultSize.y = rc.bottom - rc.top;

	for( int i = 0; i < int(std::size(anchorList)); i++){
		GetItemClientRect( anchorList[i].id, m_rcItems[i] );
	}

	RestoreSavedBounds(m_pShareData->CommonSettings().m_sOthers.m_rcDiffDialog);

	return CDialog::OnInitDialog();
}

BOOL CDlgDiff::OnDestroy( void )
{
	CDialog::OnDestroy();
	SaveBounds(m_pShareData->EditCommonSettings().m_sOthers.m_rcDiffDialog);
	return TRUE;
}

BOOL CDlgDiff::OnSize(bool maximized)
{
	/* 基底クラスメンバ */
	CDialog::OnSize(maximized);

	RECT  rc;
	POINT ptNew;
	::GetWindowRect( GetHwnd(), &rc );
	ptNew.x = rc.right - rc.left;
	ptNew.y = rc.bottom - rc.top;

	for( int i = 0; i < int(std::size(anchorList)); i++){
		ResizeItem(anchorList[i], m_ptDefaultSize, ptNew, m_rcItems[i]);
	}
	::InvalidateRect( GetHwnd(), nullptr, TRUE );
	return TRUE;
}

BOOL CDlgDiff::OnMinMaxInfo(MINMAXINFO& limits)
{
	return LimitResize(limits, m_ptDefaultSize, { 2, 2 });
}

BOOL CDlgDiff::OnLbnDblclk(int wID)
{
	if (wID != IDC_LIST_DIFF_FILES || !m_targets.Selected(GetItemHwnd(wID))) return FALSE;
	return OnBnClicked(IDOK);
}
