/*!	@file
	@brief ファイル比較ダイアログボックス

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, JEPRO
	Copyright (C) 2001, Stonee, genta, JEPRO, YAZAKI
	Copyright (C) 2002, aroka, MIK, Moca
	Copyright (C) 2003, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "env/DLLSHAREDATA.h"
#include "dlg/CDlgCompare.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "func/Funccode.h"		// Stonee, 2001/03/12
#include "util/shell.h"
#include "util/file.h"
#include "util/string_ex2.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"

// ファイル内容比較 CDlgCompare.cpp	//@@@ 2002.01.07 add start MIK
const DWORD p_helpids[] = {	//12300
//	IDC_STATIC,						-1,
	IDOK,							HIDOK_CMP,					//OK
	IDCANCEL,						HIDCANCEL_CMP,				//キャンセル
	IDC_BUTTON_HELP,				HIDC_CMP_BUTTON_HELP,		//ヘルプ
	IDC_CHECK_TILE_H,				HIDC_CMP_CHECK_TILE_H,		//左右に表示
	IDC_LIST_FILES,					HIDC_CMP_LIST_FILES,		//ファイル一覧
	IDC_STATIC_COMPARESRC,			HIDC_CMP_STATIC_COMPARESRC,	//ソースファイル
	0, 0
};	//@@@ 2002.01.07 add end MIK

static const SAnchorList anchorList[] = {
	{IDOK,					ANCHOR_BOTTOM},
	{IDCANCEL,				ANCHOR_BOTTOM},
	{IDC_BUTTON_HELP,		ANCHOR_BOTTOM},
	{IDC_CHECK_TILE_H,		ANCHOR_LEFT},
	{IDC_LIST_FILES,        ANCHOR_ALL},
	{IDC_STATIC_COMPARESRC, ANCHOR_LEFT_RIGHT},
};

CDlgCompare::CDlgCompare(bool tile)
	: CDialog(true)
{
	/* サイズ変更時に位置を制御するコントロール数 */
	static_assert( int(std::size(anchorList)) == int(std::size(m_rcItems)) );

	m_bCompareAndTileHorz = tile;	/* 左右に並べて表示 */

	m_ptDefaultSize.x = -1;
	m_ptDefaultSize.y = -1;
	return;
}

/* モーダルダイアログの表示 */
int CDlgCompare::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent, const WCHAR* pszPath,
		cxx::WindowMessage::Handle& selected)
{
	m_sourcePath = pszPath;
	m_selectedWindow = nullptr;
	const auto result = CDialog::DoModal(hInstance, hwndParent, IDD_COMPARE);
	if (result == TRUE) selected = m_selectedWindow;
	return static_cast<int>(result);
}

BOOL CDlgCompare::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_HELP:
		/* 「内容比較」のヘルプ */
		//Stonee, 2001/03/12 第四引数を、機能番号からヘルプトピック番号を調べるようにした
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_COMPARE) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;

	case IDOK:			/* 左右に表示 */
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), GetData() );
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

/* ダイアログデータの設定 */
void CDlgCompare::SetData( void )
{
	(void)m_targets.Populate(GetItemHwnd(IDC_LIST_FILES), GetItemHwnd(IDC_STATIC_COMPARESRC),
		m_hwndParent, m_sourcePath.c_str(), dialog::ComparisonTargets::Match::FileName);
	if (legacy::shareddata::OpenSharedDataCapabilities(*m_pShareData).Settings().GroupsTabsInOneWindow()) {
		m_bCompareAndTileHorz = FALSE;
		::EnableWindow( GetItemHwnd( IDC_CHECK_TILE_H ), FALSE );
	}
	::CheckDlgButton( GetHwnd(), IDC_CHECK_TILE_H, m_bCompareAndTileHorz );
	return;
}

/* ダイアログデータの取得 */
/* TRUE==正常  FALSE==入力エラー */
int CDlgCompare::GetData( void )
{
	m_selectedWindow = m_targets.Selected(GetItemHwnd(IDC_LIST_FILES));
	if (!m_selectedWindow) return FALSE;
	m_bCompareAndTileHorz = IsDlgButtonCheckedBool(GetHwnd(), IDC_CHECK_TILE_H);
	return TRUE;
}

//@@@ 2002.01.18 add start
LPVOID CDlgCompare::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
//@@@ 2002.01.18 add end

BOOL CDlgCompare::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	CreateSizeBox();
	CDialog::OnSize();
	
	RECT rc;
	::GetWindowRect( hwndDlg, &rc );
	m_ptDefaultSize.x = rc.right - rc.left;
	m_ptDefaultSize.y = rc.bottom - rc.top;

	for( int i = 0; i < int(std::size(anchorList)); i++ ){
		GetItemClientRect( anchorList[i].id, m_rcItems[i] );
	}

	RestoreSavedBounds(m_pShareData->CommonSettings().m_sOthers.m_rcCompareDialog);

	return CDialog::OnInitDialog();
}

BOOL CDlgCompare::OnDestroy( void )
{
	CDialog::OnDestroy();
	SaveBounds(m_pShareData->EditCommonSettings().m_sOthers.m_rcCompareDialog);
	return TRUE;
}

BOOL CDlgCompare::OnSize(bool maximized)
{
	/* 基底クラスメンバ */
	CDialog::OnSize(maximized);

	RECT  rc;
	POINT ptNew;
	::GetWindowRect( GetHwnd(), &rc );
	ptNew.x = rc.right - rc.left;
	ptNew.y = rc.bottom - rc.top;

	for( int i = 0 ; i < int(std::size(anchorList)); i++ ){
		ResizeItem(anchorList[i], m_ptDefaultSize, ptNew, m_rcItems[i]);
	}
	::InvalidateRect( GetHwnd(), nullptr, TRUE );
	return TRUE;
}

BOOL CDlgCompare::OnMinMaxInfo(MINMAXINFO& limits)
{
	return LimitResize(limits, m_ptDefaultSize, { 2, 3 });
}
