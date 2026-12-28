/*!	@file
	@brief 印刷設定ダイアログ

	@author Norio Nakatani
	
	@date 2006.08.14 Moca 用紙方向コンボボックスを廃止し、ボタンを有効化．
		用紙名一覧の重複削除．
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, hor, Stonee
	Copyright (C) 2002, MIK, aroka, YAZAKI
	Copyright (C) 2003, かろと
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "dlg/CDlgPrintSetting.h"
#include <algorithm>
#include <climits>
#include "dlg/CDlgInput1.h"
#include "func/Funccode.h"		// Stonee, 2001/03/12
#include "util/shell.h"
#include "util/window.h"
#include "util/os.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "util/string_ex.h"
#include "sakura_rc.h"	// 2002/2/10 aroka
#include "sakura.hh"

// 印刷設定 CDlgPrintSetting.cpp	//@@@ 2002.01.07 add start MIK
const DWORD p_helpids[] = {	//12500
	IDC_COMBO_SETTINGNAME,			HIDC_PS_COMBO_SETTINGNAME,	//ページ設定
	IDC_BUTTON_EDITSETTINGNAME,		HIDC_PS_BUTTON_EDITSETTINGNAME,	//設定名変更
	IDC_COMBO_FONT_HAN,				HIDC_PS_COMBO_FONT_HAN,		//半角フォント
	IDC_COMBO_FONT_ZEN,				HIDC_PS_COMBO_FONT_ZEN,		//全角フォント
	IDC_EDIT_FONTHEIGHT,			HIDC_PS_EDIT_FONTHEIGHT,	//フォント高
	IDC_SPIN_FONTHEIGHT,			HIDC_PS_EDIT_FONTHEIGHT,	//12570,
	IDC_SPIN_LINESPACE,				HIDC_PS_EDIT_LINESPACE,		//12571,
	IDC_EDIT_LINESPACE,				HIDC_PS_EDIT_LINESPACE,		//行送り
	IDC_EDIT_DANSUU,				HIDC_PS_EDIT_DANSUU,		//段数
	IDC_SPIN_DANSUU,				HIDC_PS_EDIT_DANSUU,		//12572,
	IDC_EDIT_DANSPACE,				HIDC_PS_EDIT_DANSPACE,		//段の隙間
	IDC_SPIN_DANSPACE,				HIDC_PS_EDIT_DANSPACE,		//12573,
	IDC_COMBO_PAPER,				HIDC_PS_COMBO_PAPER,		//用紙サイズ
	IDC_RADIO_PORTRAIT,				HIDC_PS_STATIC_PAPERORIENT,	//横向き
	IDC_RADIO_LANDSCAPE,			HIDC_PS_STATIC_PAPERORIENT,	//縦向き
	IDC_EDIT_MARGINTY,				HIDC_PS_EDIT_MARGINTY,		//余白上
	IDC_SPIN_MARGINTY,				HIDC_PS_EDIT_MARGINTY,		//12574,
	IDC_EDIT_MARGINBY,				HIDC_PS_EDIT_MARGINBY,		//余白下
	IDC_SPIN_MARGINBY,				HIDC_PS_EDIT_MARGINBY,		//12575,
	IDC_EDIT_MARGINLX,				HIDC_PS_EDIT_MARGINLX,		//余白左
	IDC_SPIN_MARGINLX,				HIDC_PS_EDIT_MARGINLX,		//12576,
	IDC_EDIT_MARGINRX,				HIDC_PS_EDIT_MARGINRX,		//余白右
	IDC_SPIN_MARGINRX,				HIDC_PS_EDIT_MARGINRX,		//12577,
	IDC_CHECK_WORDWRAP,				HIDC_PS_CHECK_WORDWRAP,		//ワードラップ
	IDC_CHECK_LINENUMBER,			HIDC_PS_CHECK_LINENUMBER,	//行番号
	IDC_CHECK_PS_KINSOKUHEAD,		HIDC_PS_CHECK_KINSOKUHEAD,	//行頭禁則	//@@@ 2002.04.09 MIK
	IDC_CHECK_PS_KINSOKUTAIL,		HIDC_PS_CHECK_KINSOKUTAIL,	//行末禁則	//@@@ 2002.04.09 MIK
	IDC_CHECK_PS_KINSOKURET,		HIDC_PS_CHECK_KINSOKURET,	//改行文字をぶら下げる	//@@@ 2002.04.14 MIK
	IDC_CHECK_PS_KINSOKUKUTO,		HIDC_PS_CHECK_KINSOKUKUTO,	//句読点をぶら下げる	//@@@ 2002.04.17 MIK
	IDC_CHECK_COLORPRINT,			HIDC_PS_CHECK_COLORPRINT,	//カラー印刷			// 2013/4/26 Uchi
	IDC_EDIT_HEAD1,					HIDC_PS_EDIT_HEAD1,			//ヘッダー(左寄せ)		// 2006.10.11 ryoji
	IDC_EDIT_HEAD2,					HIDC_PS_EDIT_HEAD2,			//ヘッダー(中央寄せ)	// 2006.10.11 ryoji
	IDC_EDIT_HEAD3,					HIDC_PS_EDIT_HEAD3,			//ヘッダー(右寄せ)		// 2006.10.11 ryoji
	IDC_EDIT_FOOT1,					HIDC_PS_EDIT_FOOT1,			//フッター(左寄せ)		// 2006.10.11 ryoji
	IDC_EDIT_FOOT2,					HIDC_PS_EDIT_FOOT2,			//フッター(中央寄せ)	// 2006.10.11 ryoji
	IDC_EDIT_FOOT3,					HIDC_PS_EDIT_FOOT3,			//フッター(右寄せ)		// 2006.10.11 ryoji
	IDC_CHECK_USE_FONT_HEAD,		HIDC_PS_FONT_HEAD,			//ヘッダー(フォント)	// 2013.05.16 Uchi
	IDC_BUTTON_FONT_HEAD,			HIDC_PS_FONT_HEAD,			//ヘッダー(フォント)	// 2013.05.16 Uchi
	IDC_CHECK_USE_FONT_FOOT,		HIDC_PS_FONT_FOOT,			//フッター(フォント)	// 2013/5/16 Uchi
	IDC_BUTTON_FONT_FOOT,			HIDC_PS_FONT_FOOT,			//フッター(フォント)	// 2013/5/16 Uchi
	IDOK,							HIDOK_PS,					//OK
	IDCANCEL,						HIDCANCEL_PS,				//キャンセル
	IDC_BUTTON_HELP,				HIDC_PS_BUTTON_HELP,		//ヘルプ
	0, 0
};	//@@@ 2002.01.07 add end MIK

namespace {
struct PrintFontLists {
	const cxx::WindowMessage::Handle halfWidth;
	const cxx::WindowMessage::Handle fullWidth;

	static int CALLBACK Add(const LOGFONTW* font, const TEXTMETRICW*, DWORD, cxx::WindowMessage::Long context)
	{
		const auto& lists = *reinterpret_cast<const PrintFontLists*>(context);
		ApiWrap::Combo_AddString(lists.halfWidth, font->lfFaceName);
		ApiWrap::Combo_AddString(lists.fullWidth, font->lfFaceName);
		return 1;
	}
};
}

bool CDlgPrintSetting::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, int& current,
	std::span<PRINTSETTING, MAX_PRINTSETTINGARR> settings, int lineNumberColumns)
{
	if (GetHwnd()) return false;
	m_nCurrentPrintSetting = current >= 0 && current < MAX_PRINTSETTINGARR ? current : 0;
	std::copy(settings.begin(), settings.end(), m_PrintSettingArr);
	m_nLineNumberColumns = lineNumberColumns;
	m_bPrintableLinesAndColumnInvalid = false;
	const auto result = CDialog::DoModal(instance, parent, IDD_PRINTSETTING);
	// The child windows no longer borrow our preview fonts.
	m_headerFont.ReleaseOnDestroy();
	m_footerFont.ReleaseOnDestroy();
	if (result != TRUE) return false;
	std::copy(std::begin(m_PrintSettingArr), std::end(m_PrintSettingArr), settings.begin());
	current = m_nCurrentPrintSetting;
	return true;
}

BOOL CDlgPrintSetting::OnInitDialog()
{
	const auto hWndDlg = GetHwnd();

	/* コンボボックスのユーザー インターフェースを拡張インターフェースにする */
	ApiWrap::Combo_SetExtendedUI( GetItemHwnd( IDC_COMBO_SETTINGNAME ), TRUE );
	ApiWrap::Combo_SetExtendedUI( GetItemHwnd( IDC_COMBO_FONT_HAN ), TRUE );
	ApiWrap::Combo_SetExtendedUI( GetItemHwnd( IDC_COMBO_FONT_ZEN ), TRUE );
	ApiWrap::Combo_SetExtendedUI( GetItemHwnd( IDC_COMBO_PAPER ), TRUE );

	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_FONTHEIGHT,  7,   200);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_LINESPACE,   0,   150);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_DANSUU,      1,   4);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_DANSPACE,    0,   30);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_MARGINTY,    0,   50);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_MARGINBY,    0,   50);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_MARGINLX,    0,   50);
	apiwrap::SetUpDownRange(hWndDlg, IDC_SPIN_MARGINRX,    0,   50);

	return CDialog::OnInitDialog();
}

BOOL CDlgPrintSetting::OnCbnSelChange(ControlSource control)
{
//	if( GetItemHwnd( IDC_COMBO_SETTINGNAME ) == control.sender ){
	switch( control.id ){
	case IDC_COMBO_SETTINGNAME:
		/* 設定のタイプが変わった */
		OnChangeSettingType( TRUE );
		return TRUE;
	case IDC_COMBO_FONT_HAN:
	case IDC_COMBO_FONT_ZEN:
	case IDC_COMBO_PAPER:
		UpdatePrintableLineAndColumn();
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	default:
		break;
	}
	return FALSE;
}

void CDlgPrintSetting::RenameSelectedSetting(int index, std::wstring_view name)
{
	// 名前入力中に別の印刷設定に切り替わった場合は変更しない。
	if (name.empty() || !GetHwnd() || index != m_nCurrentPrintSetting) return;
	if (m_PrintSettingArr[index].Rename(name) && !PopulateSettings()) CloseDialog(FALSE);
}

BOOL CDlgPrintSetting::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_HELP:
		/* 「印刷ページ設定」のヘルプ */
		//Stonee, 2001/03/12 第四引数を、機能番号からヘルプトピック番号を調べるようにした
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_PRINT_PAGESETUP) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;
	case IDC_BUTTON_EDITSETTINGNAME: {
		WCHAR szWork[256];
		CDlgInput1 cDlgInput1;
		const int index = m_nCurrentPrintSetting;
		wcscpy_s(szWork, m_PrintSettingArr[index].Name());
		if (!cDlgInput1.DoModal(m_hInstance, GetHwnd(), LS(STR_DLGPRNST1), LS(STR_DLGPRNST2),
			std::size(m_PrintSettingArr[index].Name()) - 1, szWork)) return TRUE;
		RenameSelectedSetting(index, szWork);
		return TRUE;
	}
	case IDC_BUTTON_FONT_HEAD:
		{
			LOGFONT	lf = m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader;
			INT		nPointSize;

			if (lf.lfFaceName[0] == L'\0') {
				// 半角フォントを設定
				wcscpy( lf.lfFaceName, m_PrintSettingArr[m_nCurrentPrintSetting].m_szPrintFontFaceHan );
				// 1/10mm→画面ドット数
				lf.lfHeight = -( m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight * 
					::GetDeviceCaps ( ::GetDC( m_hwndParent ), LOGPIXELSY ) / 254 );
			}

			if (MySelectFont( &lf, &nPointSize, GetHwnd(), false)) {
				m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader = lf;
				m_PrintSettingArr[m_nCurrentPrintSetting].m_nHeaderPointSize = nPointSize;
				SetFontName( IDC_STATIC_FONT_HEAD, IDC_CHECK_USE_FONT_HEAD,
					m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader,
					m_PrintSettingArr[m_nCurrentPrintSetting].m_nHeaderPointSize );
				UpdatePrintableLineAndColumn();
			}
		}
		return TRUE;
	case IDC_BUTTON_FONT_FOOT:
		{
			LOGFONT	lf = m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter;
			INT		nPointSize;

			if (lf.lfFaceName[0] == L'\0') {
				// 半角フォントを設定
				wcscpy( lf.lfFaceName, m_PrintSettingArr[m_nCurrentPrintSetting].m_szPrintFontFaceHan );
				// 1/10mm→画面ドット数
				lf.lfHeight = -( m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight * 
					::GetDeviceCaps ( ::GetDC( m_hwndParent ), LOGPIXELSY ) / 254 );
			}

			if (MySelectFont( &lf, &nPointSize, GetHwnd(), false)) {
				m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter = lf;
				m_PrintSettingArr[m_nCurrentPrintSetting].m_nFooterPointSize = nPointSize;
				SetFontName( IDC_STATIC_FONT_FOOT, IDC_CHECK_USE_FONT_FOOT,
					m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter,
					m_PrintSettingArr[m_nCurrentPrintSetting].m_nFooterPointSize );
				UpdatePrintableLineAndColumn();
			}
		}
		return TRUE;
	case IDC_CHECK_USE_FONT_HEAD:
		if (m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader.lfFaceName[0] != L'\0') {
			memset( &m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader, 0, sizeof(LOGFONT) );
			m_PrintSettingArr[m_nCurrentPrintSetting].m_nHeaderPointSize = 0;
			SetFontName( IDC_STATIC_FONT_HEAD, IDC_CHECK_USE_FONT_HEAD,
				m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader,
				m_PrintSettingArr[m_nCurrentPrintSetting].m_nHeaderPointSize );
		}
		UpdatePrintableLineAndColumn();
		return TRUE;
	case IDC_CHECK_USE_FONT_FOOT:
		if (m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter.lfFaceName[0] != L'\0') {
			memset( &m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter, 0, sizeof(LOGFONT) );
			m_PrintSettingArr[m_nCurrentPrintSetting].m_nFooterPointSize = 0;
			SetFontName( IDC_STATIC_FONT_FOOT, IDC_CHECK_USE_FONT_FOOT,
				m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter,
				m_PrintSettingArr[m_nCurrentPrintSetting].m_nFooterPointSize );
		}
		UpdatePrintableLineAndColumn();
		return TRUE;
	case IDOK:
		if( CalcPrintableLineAndColumn() ){
			/* ダイアログデータの取得 */
			::EndDialog( GetHwnd(), GetData() );
		}
		return TRUE;
	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;
	case IDC_RADIO_PORTRAIT:
	case IDC_RADIO_LANDSCAPE:
		UpdatePrintableLineAndColumn();
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	case IDC_CHECK_LINENUMBER:
		UpdatePrintableLineAndColumn();
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgPrintSetting::OnStnClicked( int wID )
{
	switch( wID ){
	case IDC_STATIC_ENABLECOLUMNS:
	case IDC_STATIC_ENABLELINES:
		// 現状クリックは受け付けていないが、メッセージ処理したいのでここに配置 2013.5.5 aroka
		// メッセージが連続して送られたときは一回だけ対応する 2013.5.5 aroka
		if( m_bPrintableLinesAndColumnInvalid ){
			m_bPrintableLinesAndColumnInvalid = false;
			CalcPrintableLineAndColumn();
		}
		return TRUE;
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnStnClicked( wID );
}

BOOL CDlgPrintSetting::OnEnChange(ControlSource control)
{
	switch( control.id ){
	case IDC_EDIT_FONTHEIGHT:	// フォント幅の最小値が非０のため'12'と入力すると'1'のところで蹴られてしまう 2013.5.5 aroka
		if( ::GetDlgItemInt( GetHwnd(), IDC_EDIT_FONTHEIGHT, nullptr, FALSE ) >=10 ){	// 二桁以上の場合は領域チェック 2013.5.20 aroka
			UpdatePrintableLineAndColumn();
		}
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	case IDC_EDIT_LINESPACE:
	case IDC_EDIT_DANSUU:
	case IDC_EDIT_DANSPACE:
	case IDC_EDIT_MARGINTY:
	case IDC_EDIT_MARGINBY:
	case IDC_EDIT_MARGINLX:
	case IDC_EDIT_MARGINRX:
		UpdatePrintableLineAndColumn();
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnEnChange(control);
}

// IMEのオープン状態復帰用
static BOOL s_isImmOpenBkup;

// IMEを使用したくないコントロールのID判定
static bool isImeUndesirable(int id)
{
	switch (id) {
	case IDC_EDIT_FONTHEIGHT:
	case IDC_EDIT_LINESPACE:
	case IDC_EDIT_DANSUU:
	case IDC_EDIT_DANSPACE:
	case IDC_EDIT_MARGINTY:
	case IDC_EDIT_MARGINBY:
	case IDC_EDIT_MARGINLX:
	case IDC_EDIT_MARGINRX:
		return true;
	default:
		return false;
	}
}

BOOL CDlgPrintSetting::OnEnSetFocus(ControlSource control)
{
	if (isImeUndesirable(control.id))
		ImeSetOpen(control.sender, FALSE, &s_isImmOpenBkup);
	return 0;
}

BOOL CDlgPrintSetting::OnEnKillFocus(ControlSource control)
{
	switch( control.id ){
	case IDC_EDIT_FONTHEIGHT:
	//case IDC_EDIT_LINESPACE:	// EN_CHANGE で計算しているので冗長かな、と思いコメントアウト 2013.5.5 aroka
	//case IDC_EDIT_DANSUU:
	//case IDC_EDIT_DANSPACE:
	//case IDC_EDIT_MARGINTY:
	//case IDC_EDIT_MARGINBY:
	//case IDC_EDIT_MARGINLX:
	//case IDC_EDIT_MARGINRX:
	case IDC_EDIT_HEAD1:	// テキスト編集のたびにチェックすると遅いのでフォーカス移動時のみ 2013.5.12 aroka
	case IDC_EDIT_HEAD2:
	case IDC_EDIT_HEAD3:
	case IDC_EDIT_FOOT1:
	case IDC_EDIT_FOOT2:
	case IDC_EDIT_FOOT3:
		UpdatePrintableLineAndColumn();
		break;	// ここでは行と桁の更新要求のみ。後の処理はCDialogに任せる。
	default:
		break;
	}

	if (isImeUndesirable(control.id))
		ImeSetOpen(control.sender, s_isImmOpenBkup, nullptr);

	/* 基底クラスメンバ */
	return CDialog::OnEnKillFocus(control);
}

/* ダイアログデータの設定 */
bool CDlgPrintSetting::PopulateSettings()
{
	const auto names = GetItemHwnd(IDC_COMBO_SETTINGNAME);
	if (!names) return false;
	ApiWrap::Combo_ResetContent(names);
	int selection = CB_ERR;
	for (int index = 0; index < MAX_PRINTSETTINGARR; ++index) {
		const int row = ApiWrap::Combo_AddString(names, m_PrintSettingArr[index].Name());
		if (row < 0 || ApiWrap::Combo_SetItemData(names, row, index) == CB_ERR) return false;
		if (index == m_nCurrentPrintSetting) selection = row;
	}
	return selection != CB_ERR && ApiWrap::Combo_SetCurSel(names, selection) != CB_ERR;
}

void CDlgPrintSetting::SetData()
{
	{
		const PrintFontLists lists{ GetItemHwnd(IDC_COMBO_FONT_HAN), GetItemHwnd(IDC_COMBO_FONT_ZEN) };
		ApiWrap::Combo_ResetContent(lists.halfWidth);
		ApiWrap::Combo_ResetContent(lists.fullWidth);
		cxx::ResourceHolder<&::ReleaseDC> dc{ m_hwndParent };
		dc.reset(::GetDC(m_hwndParent));
		if (dc) ::EnumFontFamiliesW(dc.get(), nullptr, PrintFontLists::Add, cxx::WindowMessage::ToLong(&lists));
	}
	const auto paper = GetItemHwnd(IDC_COMBO_PAPER);
	ApiWrap::Combo_ResetContent(paper);
	for (int i = 0; i < CPrint::m_nPaperInfoArrNum; ++i) {
		const auto& info = CPrint::m_paperInfoArr[i];
		const auto row = ApiWrap::Combo_AddString(paper, info.m_pszName);
		if (row < 0 || ApiWrap::Combo_SetItemData(paper, row, info.m_nId) == CB_ERR) {
			CloseDialog(FALSE);
			return;
		}
	}
	if (!PopulateSettings()) {
		CloseDialog(FALSE);
		return;
	}
	OnChangeSettingType(FALSE);
}

/* ダイアログデータの取得 */
/* TRUE==正常 FALSE==入力エラー */
int CDlgPrintSetting::GetData( void )
{
	const auto paper = GetItemHwnd(IDC_COMBO_PAPER);
	const int row = ApiWrap::Combo_GetCurSel(paper);
	if (row == CB_ERR) return FALSE;
	const auto paperSize = ApiWrap::Combo_GetItemData(paper, row);
	if (paperSize == CB_ERR || paperSize < SHRT_MIN || paperSize > SHRT_MAX) return FALSE;
	int nWork;
	const auto readFont = [this](int id, auto& destination) {
		const auto combo = GetItemHwnd(id);
		const int selected = ApiWrap::Combo_GetCurSel(combo);
		if (selected != CB_ERR) ApiWrap::Combo_GetLBText(combo, selected, destination);
	};
	readFont(IDC_COMBO_FONT_HAN, m_PrintSettingArr[m_nCurrentPrintSetting].m_szPrintFontFaceHan);
	readFont(IDC_COMBO_FONT_ZEN, m_PrintSettingArr[m_nCurrentPrintSetting].m_szPrintFontFaceZen);

	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_FONTHEIGHT, nullptr, FALSE );
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_LINESPACE, nullptr, FALSE );
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_DANSUU, nullptr, FALSE );
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_DANSPACE, nullptr, FALSE ) * 10;

	/* 入力値(数値)のエラーチェックをして正しい値を返す */
	nWork = DataCheckAndCorrect( IDC_EDIT_FONTHEIGHT, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight = nWork;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_FONTHEIGHT, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight, FALSE );
	}
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontWidth = ( m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight+1 ) / 2;

	nWork = DataCheckAndCorrect( IDC_EDIT_LINESPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing = nWork;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_LINESPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing, FALSE );
	}
	nWork = DataCheckAndCorrect( IDC_EDIT_DANSUU, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu = nWork;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_DANSUU, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu, FALSE );
	}
	nWork = DataCheckAndCorrect( IDC_EDIT_DANSPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace / 10 );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace / 10 ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace = nWork * 10;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_DANSPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace / 10, FALSE );
	}

	/* 用紙サイズ一覧 */
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintPaperSize = static_cast<short>(paperSize);

	// 用紙の向き
	// 2006.08.14 Moca 用紙方向コンボボックスを廃止し、ボタンを有効化
	if( IsDlgButtonCheckedBool( GetHwnd(), IDC_RADIO_PORTRAIT ) ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintPaperOrientation = DMORIENT_PORTRAIT;
	}else{
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintPaperOrientation = DMORIENT_LANDSCAPE;
	}

	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINTY, nullptr, FALSE ) * 10;
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINBY, nullptr, FALSE ) * 10;
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINLX, nullptr, FALSE ) * 10;
	m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX = ::GetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINRX, nullptr, FALSE ) * 10;

	/* 入力値(数値)のエラーチェックをして正しい値を返す */
	nWork = DataCheckAndCorrect( IDC_EDIT_MARGINTY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY / 10 );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY / 10 ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY = nWork * 10;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINTY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY / 10, FALSE );
	}
	nWork = DataCheckAndCorrect( IDC_EDIT_MARGINBY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY / 10 );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY / 10 ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY = nWork * 10;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINBY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY / 10, FALSE );
	}
	nWork = DataCheckAndCorrect( IDC_EDIT_MARGINLX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX / 10 );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX / 10 ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX = nWork * 10;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINLX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX / 10, FALSE );
	}
	nWork = DataCheckAndCorrect( IDC_EDIT_MARGINRX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX / 10 );
	if( nWork != m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX / 10 ){
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX = nWork * 10;
		::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINRX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX / 10, FALSE );
	}

	// 行番号を印刷
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintLineNumber = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_LINENUMBER );
	// 英文ワードラップ
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintWordWrap = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_WORDWRAP );

	//行頭禁則	//@@@ 2002.04.09 MIK
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuHead = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_PS_KINSOKUHEAD );
	//行末禁則	//@@@ 2002.04.09 MIK
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuTail = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_PS_KINSOKUTAIL );
	//改行文字をぶら下げる	//@@@ 2002.04.13 MIK
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuRet = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_PS_KINSOKURET );
	//句読点をぶら下げる	//@@@ 2002.04.17 MIK
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuKuto = IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_PS_KINSOKUKUTO );

	// カラー印刷
	m_PrintSettingArr[m_nCurrentPrintSetting].m_bColorPrint =
		( BST_CHECKED == ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_COLORPRINT ) );

	//@@@ 2002.2.4 YAZAKI
	/* ヘッダー */
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_HEAD1, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[0], HEADER_MAX );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_HEAD2, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[1], HEADER_MAX );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_HEAD3, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[2], HEADER_MAX );	//	100文字で制限しないと。。。

	/* フッター */
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_FOOT1, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[0], HEADER_MAX );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_FOOT2, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[1], HEADER_MAX );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_FOOT3, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[2], HEADER_MAX );	//	100文字で制限しないと。。。

	// ヘッダーフォント
	if (!IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_USE_FONT_HEAD )) {
		memset( &m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader, 0, sizeof(LOGFONT) );
	}
	// フッターフォント
	if (!IsDlgButtonCheckedBool( GetHwnd(), IDC_CHECK_USE_FONT_FOOT )) {
		memset( &m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter, 0, sizeof(LOGFONT) );
	}

	return TRUE;
}

/* 設定のタイプが変わった */
void CDlgPrintSetting::OnChangeSettingType( BOOL bGetData )
{
	const auto names = GetItemHwnd(IDC_COMBO_SETTINGNAME);
	const auto row = ApiWrap::Combo_GetCurSel(names);
	if (row == CB_ERR) return;
	const auto index = ApiWrap::Combo_GetItemData(names, row);
	if (index < 0 || index >= MAX_PRINTSETTINGARR) return;
	if (bGetData) GetData();
	m_nCurrentPrintSetting = static_cast<int>(index);
	const auto& setting = m_PrintSettingArr[m_nCurrentPrintSetting];
	const auto selectFont = [this](int id, const wchar_t* name) {
		const auto combo = GetItemHwnd(id);
		const int selected = ApiWrap::Combo_FindStringExact(combo, 0, name);
		ApiWrap::Combo_SetCurSel(combo, selected);
	};
	selectFont(IDC_COMBO_FONT_HAN, setting.HalfWidthFont());
	selectFont(IDC_COMBO_FONT_ZEN, setting.FullWidthFont());

	::SetDlgItemInt( GetHwnd(), IDC_EDIT_FONTHEIGHT, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintFontHeight, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_LINESPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintLineSpacing, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_DANSUU, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDansuu, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_DANSPACE, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintDanSpace / 10, FALSE );

	/* 用紙サイズ一覧 */
	const auto paper = GetItemHwnd(IDC_COMBO_PAPER);
	const int count = ApiWrap::Combo_GetCount(paper);
	for (int i = 0; i < count; ++i) {
		if (setting.m_nPrintPaperSize == ApiWrap::Combo_GetItemData(paper, i)) {
			ApiWrap::Combo_SetCurSel(paper, i);
			break;
		}
	}

	// 用紙の向き
	// 2006.08.14 Moca 用紙方向コンボボックスを廃止し、ボタンを有効化
	bool bIsPortrait = ( m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintPaperOrientation == DMORIENT_PORTRAIT );
	CheckDlgButtonBool( GetHwnd(), IDC_RADIO_PORTRAIT, bIsPortrait );
	CheckDlgButtonBool( GetHwnd(), IDC_RADIO_LANDSCAPE, !bIsPortrait );

	// 余白
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINTY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginTY / 10, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINBY, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginBY / 10, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINLX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginLX / 10, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_EDIT_MARGINRX, m_PrintSettingArr[m_nCurrentPrintSetting].m_nPrintMarginRX / 10, FALSE );

	// 行番号を印刷
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_LINENUMBER, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintLineNumber );
	// 英文ワードラップ
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_WORDWRAP, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintWordWrap );

	// 行頭禁則	//@@@ 2002.04.09 MIK
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_PS_KINSOKUHEAD, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuHead );
	// 行末禁則	//@@@ 2002.04.09 MIK
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_PS_KINSOKUTAIL, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuTail );

	// 改行文字をぶら下げる	//@@@ 2002.04.13 MIK
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_PS_KINSOKURET, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuRet );
	// 句読点をぶら下げる	//@@@ 2002.04.17 MIK
	CheckDlgButtonBool( GetHwnd(), IDC_CHECK_PS_KINSOKUKUTO, m_PrintSettingArr[m_nCurrentPrintSetting].m_bPrintKinsokuKuto );

	// カラー印刷
	::CheckDlgButton( GetHwnd(), IDC_CHECK_COLORPRINT, 
		m_PrintSettingArr[m_nCurrentPrintSetting].m_bColorPrint ? BST_CHECKED : BST_UNCHECKED);

	/* ヘッダー */
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_HEAD1, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[POS_LEFT] );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_HEAD2, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[POS_CENTER] );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_HEAD3, m_PrintSettingArr[m_nCurrentPrintSetting].m_szHeaderForm[POS_RIGHT] );	//	100文字で制限しないと。。。

	/* フッター */
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_FOOT1, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[POS_LEFT] );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_FOOT2, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[POS_CENTER] );	//	100文字で制限しないと。。。
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_FOOT3, m_PrintSettingArr[m_nCurrentPrintSetting].m_szFooterForm[POS_RIGHT] );	//	100文字で制限しないと。。。

	// ヘッダーフォント
	SetFontName( IDC_STATIC_FONT_HEAD, IDC_CHECK_USE_FONT_HEAD,
		m_PrintSettingArr[m_nCurrentPrintSetting].m_lfHeader,
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nHeaderPointSize );
	// フッターフォント
	SetFontName( IDC_STATIC_FONT_FOOT, IDC_CHECK_USE_FONT_FOOT,
		m_PrintSettingArr[m_nCurrentPrintSetting].m_lfFooter,
		m_PrintSettingArr[m_nCurrentPrintSetting].m_nFooterPointSize );

	UpdatePrintableLineAndColumn();
	return;
}

const struct {
	int ctrlid;
	int minval;
	int maxval;
} sDataRange[] = {
	{ IDC_EDIT_FONTHEIGHT,	7,	200},	//!< 1/10mm
	{ IDC_EDIT_LINESPACE,	0,	150},	//!< %
	{ IDC_EDIT_DANSUU,		1,	4  },
	{ IDC_EDIT_DANSPACE,	0,	30 },	//!< mm
	{ IDC_EDIT_MARGINTY,	0,	50 },	//!< mm
	{ IDC_EDIT_MARGINBY,	0,	50 },	//!< mm
	{ IDC_EDIT_MARGINLX,	0,	50 },	//!< mm
	{ IDC_EDIT_MARGINRX,	0,	50 },	//!< mm
};

/* 入力値(数値)のエラーチェックをして正しい値を返す */
int CDlgPrintSetting::DataCheckAndCorrect( int nCtrlId, int nData )
{
	int nIdx = -1;
	switch( nCtrlId ){
	case IDC_EDIT_FONTHEIGHT:	nIdx = 0;		break;
	case IDC_EDIT_LINESPACE:	nIdx = 1;		break;
	case IDC_EDIT_DANSUU:		nIdx = 2;		break;
	case IDC_EDIT_DANSPACE:		nIdx = 3;		break;
	case IDC_EDIT_MARGINTY:		nIdx = 4;		break;
	case IDC_EDIT_MARGINBY:		nIdx = 5;		break;
	case IDC_EDIT_MARGINLX:		nIdx = 6;		break;
	case IDC_EDIT_MARGINRX:		nIdx = 7;		break;
	default:
		break;
	}
	if( nIdx >= 0 ){
		if( nData <= sDataRange[nIdx].minval ){
			nData = sDataRange[nIdx].minval;
 		}
		if( nData > sDataRange[nIdx].maxval ){
			nData = sDataRange[nIdx].maxval;
 		}
	}
	return nData;
}

/*!
	印字可能行数と桁数を計算
	@date 2013.05.05 aroka OnTimerから移動
	@retval 印字可能領域があれば TRUE  // 2013.05.20 aroka
*/
BOOL CDlgPrintSetting::CalcPrintableLineAndColumn()
{
	int				nEnableColumns;		/* 行あたりの文字数 */
	int				nEnableLines;		/* 縦方向の行数 */
	if (!GetData()) return FALSE;
	// GetPaperSize fills dimensions in its driver record. Keep those computed
	// values local to the preview and never overwrite the printer selection.
	auto preview = m_PrintSettingArr[m_nCurrentPrintSetting];
	preview.PreparePaper();
	short nPaperAllWidth = 0;
	short nPaperAllHeight = 0;
	if (!CPrint::GetPaperSize(&nPaperAllWidth, &nPaperAllHeight, &preview.m_mdmDevMode)) return FALSE;
	auto* pPS = &preview;
	/* 行あたりの文字数(行番号込み) */
	nEnableColumns = CPrint::CalculatePrintableColumns( pPS, nPaperAllWidth, pPS->m_bPrintLineNumber?m_nLineNumberColumns:0 );	/* 印字可能桁数/ページ */
	/* 縦方向の行数 */
	nEnableLines = CPrint::CalculatePrintableLines( pPS, nPaperAllHeight );			/* 印字可能行数/ページ */

	::SetDlgItemInt( GetHwnd(), IDC_STATIC_ENABLECOLUMNS, nEnableColumns, FALSE );
	::SetDlgItemInt( GetHwnd(), IDC_STATIC_ENABLELINES, nEnableLines, FALSE );

	// フォントのポイント数	2013/5/9 Uchi
	// 1pt = 1/72in = 25.4/72mm
	int		nFontPoints = pPS->m_nPrintFontHeight * 720 / 254;
	WCHAR	szFontPoints[20];
	auto_snprintf_s(szFontPoints, std::size(szFontPoints), L"%d.%dpt", nFontPoints/10, nFontPoints%10 );
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_FONTSIZE, szFontPoints );

	// 印字可能領域がない場合は OK を押せなくする 2013.5.10 aroka
	if( nEnableColumns == 0 || nEnableLines == 0 ){
		::EnableWindow( GetItemHwnd( IDOK ), FALSE );
		return FALSE;
	}else{
		::EnableWindow( GetItemHwnd( IDOK ), TRUE );
		return TRUE;
	}
}

// 行数と桁数の更新を要求（メッセージキューにポストする）
// ダイアログ初期化の途中で EN_CHANGE に反応すると計算がおかしくなるため、関数呼び出しではなくPostMessageで処理 2013.5.5 aroka
void CDlgPrintSetting::UpdatePrintableLineAndColumn()
{
	if (m_bPrintableLinesAndColumnInvalid) return;
	const auto columns = GetItemHwnd(IDC_STATIC_ENABLECOLUMNS);
	if (!columns) return;
	m_bPrintableLinesAndColumnInvalid = ::PostMessageW(GetHwnd(), WM_COMMAND,
		MAKEWPARAM(IDC_STATIC_ENABLECOLUMNS, STN_CLICKED), cxx::WindowMessage::ToLong(columns)) != FALSE;
}

//@@@ 2002.01.18 add start
LPVOID CDlgPrintSetting::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
//@@@ 2002.01.18 add end

// フォント名/使用ボタンの設定
void CDlgPrintSetting::SetFontName( int idTxt, int idUse, LOGFONT& lf, int nPointSize )
{
	WCHAR	szName[100];
	const auto label = GetItemHwnd(idTxt);
	if (!label) return;
	auto& owner = idTxt == IDC_STATIC_FONT_HEAD ? m_headerFont : m_footerFont;
	bool	bUseFont = lf.lfFaceName[0] != L'\0';

	CheckDlgButtonBool( GetHwnd(), idUse, bUseFont);
	::EnableWindow( GetItemHwnd( idUse ), bUseFont );
	if (bUseFont) {
		// サイズだけはダイアログフォントに合わせ
		// それ以外は引数lfで指定された設定を採用
		LOGFONT	lfCreate = lf;
		LOGFONT	lfDialogFont = {};
		::GetObject( GetDialogFont(), sizeof(LOGFONT), &lfDialogFont );
		lfCreate.lfHeight = lfDialogFont.lfHeight;

		if (const auto font = ::CreateFontIndirect(&lfCreate)) {
			cxx::WindowMessage::Send(label, WM_SETFONT, font, FALSE);
			owner.Adopt(font);
		}

		// フォント名/サイズの作成
		int		nMM = MulDiv( nPointSize, 254, 720 );	// フォントサイズ計算(pt->1/10mm)
		auto_sprintf(szName, nPointSize%10 ? L"%.32s(%.1fpt/%d.%dmm)" : L"%.32s(%.0fpt/%d.%dmm)",
					lf.lfFaceName,
					double(nPointSize)/10,
					nMM/10, nMM/10);
	}
	else {
		cxx::WindowMessage::Send(label, WM_SETFONT, GetDialogFont(), FALSE);
		owner.Adopt(nullptr);
		szName[0] = L'\0';
	}
	ApiWrap::Wnd_SetText(label, szName);
}
