/*!	@file
	@brief タグジャンプリストダイアログボックス

	@author MIK
	@date 2003.4.13
	@date 2005.03.31 MIK キーワード指定TagJump対応のため大幅に変更
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2005, MIK
	Copyright (C) 2006, genta, ryoji
	Copyright (C) 2010, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "dlg/CDlgTagJumpList.h"
#include "env/CSortedTagJumpList.h"
#include "func/Funccode.h"
#include "env/DLLSHAREDATA.h"
#include "util/container.h"
#include "util/shell.h"
#include "util/file.h"
#include "util/window.h"
#include "util/tchar_convert.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "mem/CNativeA.h"

#include "sakura_rc.h"
#include "sakura.hh"

const DWORD p_helpids[] = {
	IDC_LIST_TAGJUMP,		HIDC_LIST_TAGJUMPLIST,			//ファイル
	IDOK,					HIDC_TAGJUMPLIST_IDOK,			//OK
	IDCANCEL,				HIDC_TAGJUMPLIST_IDCANCEL,		//キャンセル
	IDC_BUTTON_HELP,		HIDC_BUTTON_TAGJUMPLIST_HELP,	//ヘルプ
	IDC_KEYWORD,			HDIC_TAGJUMPLIST_KEYWORD,		//キーワード
	IDC_CHECK_ICASE,		HIDC_CHECK_ICASE,
	IDC_CHECK_ANYWHERE,		HIDC_CHECK_ANYWHERE,
	IDC_BUTTON_NEXTTAG,		HIDC_BUTTON_NEXTTAG,
	IDC_BUTTON_PREVTAG,		HIDC_BUTTON_PREVTAG,
//	IDC_STATIC,				-1,
	0, 0
};

static const SAnchorList anchorList[] = {
	{IDC_STATIC_BASEDIR,	ANCHOR_BOTTOM},
	{IDC_STATIC_KEYWORD,	ANCHOR_BOTTOM},
	{IDC_KEYWORD,			ANCHOR_BOTTOM},
	{IDC_LIST_TAGJUMP,		ANCHOR_ALL},
	{IDC_BUTTON_PREVTAG,	ANCHOR_BOTTOM},
	{IDC_BUTTON_NEXTTAG,	ANCHOR_BOTTOM},
	{IDC_BUTTON_HELP,		ANCHOR_BOTTOM},
	{IDOK,					ANCHOR_BOTTOM},
	{IDCANCEL,				ANCHOR_BOTTOM},
	{IDC_CHECK_ICASE,		ANCHOR_BOTTOM},
	{IDC_CHECK_ANYWHERE,	ANCHOR_BOTTOM},
};

//タグファイルのフォーマット	//	@@ 2005.03.31 MIK 定数化
//	@@ 2005.04.03 MIK キーワードに空白が含まれる場合の考慮
constexpr char TAG_FORMAT_2_A[] = "%[^\t\r\n]\t%[^\t\r\n]\t%d;\"\t%s\t%s";
constexpr char TAG_FORMAT_1_A[] = "%[^\t\r\n]\t%[^\t\r\n]\t%d";
constexpr char TAG_FILE_INFO_A[] = "%[^\t\r\n]\t%[^\t\r\n]\t%[^\t\r\n]";
// #define TAG_FORMAT_E_FILE_A  "%[^\t\r\n,],%d"
// #define TAG_FORMAT_E_NAME_A  "%[^\x7f\r\n]\x7f%[^\x7ff\r\n\x01]\x01%d,%d"

//	@@ 2005.03.31 MIK
//キーワードを入力して該当する情報を表示するまでの時間(ミリ秒)
#define TAGJUMP_TIMER_DELAY 700
#define TAGJUMP_TIMER_DELAY_SHORT 50

/*
	ctags.exe が出力する、拡張子と対応する種類
*/
static const WCHAR *p_extentions[] = {
	/*asm*/			L"asm,s",								L"d=define,l=label,m=macro,t=type",
	/*asp*/			L"asp,asa",								L"f=function,s=sub",
	/*awk*/			L"awk,gawk,mawk",						L"f=function",
	/*beta*/		L"bet",									L"f=fragment,p=pattern,s=slot,v=virtual",
	/*c*/			L"c,h",									L"c=class,d=macro,e=enumerator,f=function,g=enum,m=member,n=namespace,p=prototype,s=struct,t=typedef,u=union,v=variable,x=externvar",
	/*c++*/			L"c++,cc,cp,cpp,cxx,h++,hh,hp,hpp,hxx",	L"c=class,d=macro,e=enumerator,f=function,g=enum,m=member,n=namespace,p=prototype,s=struct,t=typedef,u=union,v=variable,x=externvar",
	/*java*/		L"java",									L"c=class,d=macro,e=enumerator,f=function,g=enum,m=member,n=namespace,p=prototype,s=struct,t=typedef,u=union,v=variable,x=externvar",
	/*vera*/		L"vr,vri,vrh",							L"c=class,d=macro,e=enumerator,f=function,g=enum,m=member,n=namespace,p=prototype,s=struct,t=typedef,u=union,v=variable,x=externvar",
	/*cobol*/		L"cbl,cob",								L"d=data,f=file,g=group,p=paragraph,P=program,s=section",
	/*eiffel*/		L"e",									L"c=class,f=feature,l=local",
	/*fortran*/		L"f,for,ftn,f77,f90,f95",				L"b=block data,c=common,e=entry,f=function,i=interface,k=component,l=label,L=local,m=module,n=namelist,p=program,s=subroutine,t=type,v=variable",
	/*lisp*/		L"cl,clisp,el,l,lisp,lsp,ml",			L"f=function",
	/*lua*/			L"lua",									L"f=function",
	/*makefile*/	L"mak",									L"m=macro",
	/*pascal*/		L"p,pas",								L"f=function,p=procedure",
	/*perl*/		L"pl,pm,perl",							L"s=subroutine,p=package",
	/*php*/			L"php,php3,phtml",						L"c=class,f=function",
	/*python*/		L"py,python",							L"c=class,f=function,m=member",
	/*rexx*/		L"cmd,rexx,rx",							L"s=subroutine",
	/*ruby*/		L"rb",									L"c=class,f=method,F=singleton method,m=mixin",
	/*scheme*/		L"sch,scheme,scm,sm",					L"f=function,s=set",
	/*sh*/			L"sh,bsh,bash,ksh,zsh",					L"f=function",
	/*slang*/		L"sl",									L"f=function,n=namespace",
	/*sql*/			L"sql",									L"c=cursor,d=prototype,f=function,F=field,l=local,P=package,p=procedure,r=record,s=subtype,t=table,T=trigger,v=variable",
	/*tcl*/			L"tcl,tk,wish,itcl",						L"p=procedure,c=class,f=method",
	/*verilog*/		L"v",									L"f=function,m=module,P=parameter,p=port,r=reg,t=task,v=variable,w=wire",
	/*vim*/			L"vim",									L"f=function,v=variable",
	/*yacc*/		L"y",									L"l=label",
//	/*vb*/			L"bas,cls,ctl,dob,dsr,frm,pag",			L"a=attribute,c=class,f=function,l=label,s=procedure,v=variable",
					nullptr,									nullptr
};

inline bool CDlgTagJumpList::IsDirectTagJump(){
	return m_bDirectTagJump;
}

inline void CDlgTagJumpList::ClearPrevFindInfo(){
	m_psFindPrev->m_nMatchAll = -1;
	m_psFind0Match->m_nDepth  = -1;
	m_psFind0Match->m_nMatchAll = 0;
}

WCHAR* CopyDirDir( std::span<WCHAR> destination, const WCHAR* target, const WCHAR* base );

CDlgTagJumpList::CDlgTagJumpList(bool bDirectTagJump)
	: CDialog(true),
	  m_bDirectTagJump(bDirectTagJump)
{
	/* サイズ変更時に位置を制御するコントロール数 */
	static_assert( int(std::size(anchorList)) == int(std::size(m_rcItems)) );

	// 2010.07.22 Moca ページング採用で 最大値を100→50に減らす
	m_pcList = std::make_unique<CSortedTagJumpList>(50);
	m_psFindPrev = std::make_unique<STagFindState>();
	m_psFind0Match = std::make_unique<STagFindState>();
	m_ptDefaultSize.x = -1;
	m_ptDefaultSize.y = -1;
	ClearPrevFindInfo();
}

CDlgTagJumpList::~CDlgTagJumpList()
{
	Empty();

	if( m_pszFileName ) free( m_pszFileName );
	m_pszFileName = nullptr;
	if( m_pszKeyword ) free( m_pszKeyword );
	m_pszKeyword = nullptr;

	StopTimer();
}

/*!
	タイマー停止

	@author MIK
	@date 2005.03.31 新規作成
*/
void CDlgTagJumpList::StopTimer( void )
{
	m_searchTimer.Stop();
}

/*!
	タイマー開始
	
	キーワード指定時，一定期間文字入力がなければリストを更新するため
	「一定期間」を計るタイマーが必要

	@author MIK
	@date 2005.03.31 新規作成
*/
void CDlgTagJumpList::StartTimer( int nDelay = TAGJUMP_TIMER_DELAY )
{
	StopTimer();
	if (!m_searchTimer.Arm(GetHwnd(), 12345, nDelay)) {
		// 入力後の検索をタイマー確保失敗で失わない。
		FindNext(true);
	}
}

/*!
	リストのクリア

	@author MIK
	@date 2005.03.31 新規作成
*/
void CDlgTagJumpList::Empty( void )
{
	m_nIndex = -1;
	m_pcList->Empty();
}

/*
	モーダルダイアログの表示

	タグジャンプの種類はコンストラクタで決まる。
*/
int CDlgTagJumpList::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent)
{
	int ret = (int)CDialog::DoModal( hInstance, hwndParent, IDD_TAGJUMPLIST );
	StopTimer();
	return ret;
}

/* ダイアログデータの設定 */
void CDlgTagJumpList::SetData( void )
{
	if( IsDirectTagJump() ){
		m_bTagJumpICase = FALSE;
		::CheckDlgButton( GetHwnd(), IDC_CHECK_ICASE, BST_UNCHECKED );
		m_bTagJumpPartialMatch = FALSE;
		::CheckDlgButton( GetHwnd(), IDC_CHECK_ANYWHERE, BST_UNCHECKED );
		m_bTagJumpExactMatch = TRUE;

		if( m_pszKeyword != nullptr ){
			ApiWrap::DlgItem_SetText( GetHwnd(), IDC_KEYWORD, m_pszKeyword );
		}
	}
	//	From Here 2005.04.03 MIK 設定値の読み込み
	else{
		const auto hwndKey = GetItemHwnd(IDC_KEYWORD);

		m_bTagJumpICase = m_pShareData->TagJumps().IgnoreCase();
		::CheckDlgButton( GetHwnd(), IDC_CHECK_ICASE, m_bTagJumpICase ? BST_CHECKED : BST_UNCHECKED );
		m_bTagJumpPartialMatch = m_pShareData->TagJumps().PartialMatch();
		::CheckDlgButton( GetHwnd(), IDC_CHECK_ANYWHERE, m_bTagJumpPartialMatch ? BST_CHECKED : BST_UNCHECKED );
		m_bTagJumpExactMatch = FALSE;
		ApiWrap::Combo_LimitText( hwndKey, _MAX_PATH-1 );
		CRecentTagjumpKeyword cRecentTagJump;
		for( int i = 0; i < cRecentTagJump.GetItemCount(); i++ ){
			ApiWrap::Combo_AddString( hwndKey, cRecentTagJump.GetItemText(i) );
		}
		if( m_pszKeyword != nullptr ){
			ApiWrap::DlgItem_SetText( GetHwnd(), IDC_KEYWORD, m_pszKeyword );
		}
		else if( cRecentTagJump.GetItemCount() > 0 ){
			ApiWrap::Combo_SetCurSel( hwndKey, 0 );
		}
		cRecentTagJump.Terminate();
	}
	//	To Here 2005.04.03 MIK 設定値の読み込み
	
	SetTextDir();

	UpdateData(true);

	// 念のため上からUpdateDataの後に移動
	if( ! IsDirectTagJump() ){
		StartTimer( TAGJUMP_TIMER_DELAY_SHORT ); // 最初は規定時間待たない
	}
}

/*! @brief Jump候補の更新

	@date 2005.03.31 MIK 
		ダイアログOpen時以外にも更新が必要なためSetData()より分離
*/
void CDlgTagJumpList::UpdateData( bool bInit )
{
	const auto hwndList = GetItemHwnd(IDC_LIST_TAGJUMP);
	if (!hwndList) return;
	ListView_DeleteAllItems(hwndList);
	const int count = m_pcList->GetCount();
	LV_ITEM lvi{};
	int nIndex;
	for (nIndex = 0; nIndex < count; ++nIndex) {
		const auto* item = m_pcList->GetPtr(nIndex);
		if (!item) break;

		// 同期通知の再入前に、リストビューへ渡す表示用の値を確定する。
		auto keyword = item->keyword;
		auto filename = item->filename;
		auto note = item->note;
		auto type = GetNameByType(item->type, filename.c_str());
		auto line = std::to_wstring(item->no);
		auto depth = std::to_wstring(item->depth);
		if (item->baseDirId) depth = L"(" + depth + L")";

		lvi.mask = LVIF_TEXT;
		lvi.iItem = nIndex;
		lvi.iSubItem = 0;
		lvi.pszText = keyword.data();
		ListView_InsertItem(hwndList, &lvi);
		ListView_SetItemText(hwndList, nIndex, 1, depth.data());
		ListView_SetItemText(hwndList, nIndex, 2, line.data());
		ListView_SetItemText(hwndList, nIndex, 3, type.data());
		ListView_SetItemText(hwndList, nIndex, 4, filename.data());
		ListView_SetItemText(hwndList, nIndex, 5, note.data());

		ListView_SetItemState( hwndList, nIndex, 0, LVIS_SELECTED | LVIS_FOCUSED );
	}

	const WCHAR* pszMsgText = nullptr;

	//	数が多すぎる場合は切り捨てた旨を末尾に挿入
//	if( m_pcList->IsOverflow() ){
		// 2010.04.03 「次」「前」ボタン追加して Overflowしなくなった
//		pszMsgText = L"(これ以降は切り捨てました)";
//	}
	if( (! bInit) && m_pcList->GetCount() == 0 ){
		pszMsgText = LS(STR_DLGTAGJMP2);
	}
	if( pszMsgText ){
		lvi.mask     = LVIF_TEXT | LVIF_PARAM;
		lvi.iItem    = nIndex;
		lvi.iSubItem = 0;
		lvi.pszText  = const_cast<WCHAR*>(LS(STR_DLGTAGJMP1));
		lvi.lParam   = -1;
		ListView_InsertItem( hwndList, &lvi );
//		ListView_SetItemText( hwndList, nIndex, 1, L"" );
//		ListView_SetItemText( hwndList, nIndex, 2, L"" );
//		ListView_SetItemText( hwndList, nIndex, 3, L"" );
		ListView_SetItemText( hwndList, nIndex, 4, const_cast<WCHAR*>(pszMsgText) );
//		ListView_SetItemText( hwndList, nIndex, 5, L"" );
	}

	if( IsDirectTagJump() && 0 == m_nTop && ! m_bNextItem ){
		// ダイレクトタグジャンプで、ページングの必要がないときは非表示
		::ShowWindow( GetItemHwnd( IDC_BUTTON_NEXTTAG ), SW_HIDE );
		::ShowWindow( GetItemHwnd( IDC_BUTTON_PREVTAG ), SW_HIDE );
	}else{
		::EnableWindow( GetItemHwnd( IDC_BUTTON_NEXTTAG ), m_bNextItem );
		::EnableWindow( GetItemHwnd( IDC_BUTTON_PREVTAG ), (0 < m_nTop) );
	}

	m_nIndex = SearchBestTag();
	if( m_nIndex != -1 )
	{
		ListView_SetItemState( hwndList, m_nIndex, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED );
		ListView_EnsureVisible( hwndList, m_nIndex, FALSE );
	}

	return;
}

/*!	ダイアログデータの取得

	@return TRUE: 正常, FALSE: 入力エラー

	@date 2005.04.03 MIK 設定値の保存処理追加
*/
int CDlgTagJumpList::GetData( void )
{
	const auto hwndList = GetItemHwnd(IDC_LIST_TAGJUMP);
	m_nIndex = hwndList ? ListView_GetNextItem(hwndList, -1, LVIS_SELECTED) : -1;
	// Persist the options even when OK closes an empty search. The message
	// row shown for "no results" is never a jump target or a history entry.
	if (!IsDirectTagJump()) {
		m_pShareData->TagJumps().SetMatchOptions(m_bTagJumpICase != FALSE, m_bTagJumpPartialMatch != FALSE);
	}
	if (m_nIndex < 0 || m_nIndex >= m_pcList->GetCount()) {
		m_nIndex = -1;
		return FALSE;
	}
	if (!IsDirectTagJump()) {
		wchar_t	tmp[MAX_TAG_STRING_LENGTH];
		tmp[0] = L'\0';
		ApiWrap::DlgItem_GetText( GetHwnd(), IDC_KEYWORD, tmp, int(std::size(tmp)) );
		SetKeyword( tmp );

		//設定を保存
		CRecentTagjumpKeyword cRecentTagJumpKeyword;
		cRecentTagJumpKeyword.AppendItem( m_pszKeyword );
		cRecentTagJumpKeyword.Terminate();
	}

	return TRUE;
}

/*!
	@date 2005.03.31 MIK
		階層カラムの追加．キーワード指定欄の追加
*/
BOOL CDlgTagJumpList::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	RECT rc{};
	BOOL		bRet;

	EnableDialogNotifications();

	CreateSizeBox();
	CDialog::OnSize();
	
	::GetWindowRect( hwndDlg, &rc );
	m_ptDefaultSize.x = rc.right - rc.left;
	m_ptDefaultSize.y = rc.bottom - rc.top;

	for( int i = 0; i < int(std::size(anchorList)); i++ ){
		GetItemClientRect( anchorList[i].id, m_rcItems[i] );
	}

	RestoreSavedBounds(m_pShareData->CommonSettings().m_sOthers.m_rcTagJumpDialog);

	// ウィンドウのリサイズ
	SetDialogPosSize();

	const auto hwndList = GetItemHwnd(IDC_LIST_TAGJUMP);
	if (!hwndList || !::GetWindowRect(hwndList, &rc)) {
		CloseDialog(FALSE);
		return FALSE;
	}
	const int width = (rc.right - rc.left) - ::GetSystemMetrics(SM_CXHSCROLL) - CTextWidthCalc::WIDTH_MARGIN_SCROLLBER;
	const auto addColumn = [&](int index, int alignment, int percent, const wchar_t* label) {
		LV_COLUMN column{};
		column.mask = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
		column.fmt = alignment;
		column.cx = width * percent / 100;
		column.pszText = const_cast<WCHAR*>(label);
		column.iSubItem = index;
		ListView_InsertColumn(hwndList, index, &column);
	};
	addColumn(0, LVCFMT_LEFT, 20, LS(STR_DLGTAGJMP_LIST1));
	addColumn(1, LVCFMT_CENTER, 7, LS(STR_DLGTAGJMP_LIST2));
	addColumn(2, LVCFMT_RIGHT, 8, LS(STR_DLGTAGJMP_LIST3));
	addColumn(3, LVCFMT_LEFT, 9, LS(STR_DLGTAGJMP_LIST4));
	addColumn(4, LVCFMT_LEFT, 35, LS(STR_DLGTAGJMP_LIST5));
	addColumn(5, LVCFMT_LEFT, 21, LS(STR_DLGTAGJMP_LIST6));
	ListView_SetExtendedListViewStyleEx(hwndList, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);

	// ダイレクトタブジャンプの時は、キーワードを非表示
	auto hwndKey = GetItemHwnd( IDC_KEYWORD );
	int nShowFlag = (IsDirectTagJump() ? SW_HIDE : SW_SHOW);
	::ShowWindow( GetItemHwnd( IDC_STATIC_KEYWORD ), nShowFlag );
	::ShowWindow( hwndKey, nShowFlag );
	::ShowWindow( GetItemHwnd( IDC_CHECK_ICASE ), nShowFlag );
	::ShowWindow( GetItemHwnd( IDC_CHECK_ANYWHERE ), nShowFlag );
	if( IsDirectTagJump() ){
		//ダイレクトタグジャンプ
		bRet = TRUE;
	}else{
		//キーワード指定
		::SetFocus( hwndKey );
		bRet = FALSE;	//for set focus
	}

	SetComboBoxDeleter(hwndKey, m_cRecentKeyword);

	/* 基底クラスメンバ */
	CDialog::OnInitDialog();
	
	return bRet;
}

BOOL CDlgTagJumpList::OnDestroy( void )
{
	StopTimer();
	CDialog::OnDestroy();
	SaveBounds(m_pShareData->EditCommonSettings().m_sOthers.m_rcTagJumpDialog);
	return TRUE;
}

BOOL CDlgTagJumpList::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID( F_TAGJUMP_LIST ) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;

	case IDOK:			/* 左右に表示 */
		StopTimer();
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), (BOOL)GetData() );
		return TRUE;

	case IDCANCEL:
		StopTimer();
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;

	// From Here 2005.04.03 MIK 検索条件設定
	case IDC_CHECK_ICASE:
		m_bTagJumpICase = ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_ICASE ) == BST_CHECKED;
		StartTimer( TAGJUMP_TIMER_DELAY_SHORT );
		return TRUE;

	case IDC_CHECK_ANYWHERE:
		m_bTagJumpPartialMatch = ::IsDlgButtonChecked( GetHwnd(), IDC_CHECK_ANYWHERE ) == BST_CHECKED;
		StartTimer( TAGJUMP_TIMER_DELAY_SHORT );
		return TRUE;
	// To Here 2005.04.03 MIK 検索条件設定

	case IDC_BUTTON_NEXTTAG:
		m_nTop += m_pcList->GetCapacity();
		StopTimer();
		FindNext( false );
		return TRUE;
	case IDC_BUTTON_PREVTAG:
		m_nTop = t_max(0, m_nTop - m_pcList->GetCapacity());
		StopTimer();
		FindNext( false );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgTagJumpList::OnSize(bool maximized)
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

BOOL CDlgTagJumpList::OnMinMaxInfo(MINMAXINFO& limits)
{
	return LimitResize(limits, m_ptDefaultSize, { 2, 3 });
}

BOOL CDlgTagJumpList::OnNotify(NMHDR* pNMHDR)
{
	if (pNMHDR->code == NM_DBLCLK && pNMHDR->idFrom == IDC_LIST_TAGJUMP
		&& pNMHDR->hwndFrom && pNMHDR->hwndFrom == GetItemHwnd(IDC_LIST_TAGJUMP)) {
		return OnBnClicked(IDOK);
	}

	/* 基底クラスメンバ */
	return CDialog::OnNotify(pNMHDR);
}

/*!
	タイマー経過

	タイマーを停止し，候補リストを更新する
*/
BOOL CDlgTagJumpList::OnTimer(UINT_PTR timerId)
{
	if (!m_searchTimer.Matches(timerId)) return FALSE;
	StopTimer();

	FindNext( true );

	return TRUE;
}

/*!
	タイマー経過

	タイマーを開始し，候補リストを更新する準備をする
*/
BOOL CDlgTagJumpList::OnCbnEditChange(ControlSource control)
{
	StartTimer();

	/* 基底クラスメンバ */
	return CDialog::OnCbnEditChange(control);
}

BOOL CDlgTagJumpList::OnCbnSelChange(ControlSource control)
{
	StartTimer();

	/* 基底クラスメンバ */
	return CDialog::OnCbnSelChange(control);
}

LPVOID CDlgTagJumpList::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}

#if 0
bool CDlgTagJumpList::AddParamA( const ACHAR *s0, const ACHAR *s1, int n2, const ACHAR *s3, const ACHAR *s4, int depth, int fileBase )
{
	if( -1 == m_nIndex ) m_nIndex = 0;	//規定値

	ClearPrevFindInfo();
	m_bNextItem = false;
	m_pcList->AddParamA( s0, s1, n2, s3[0], s4, depth, fileBase );

	return true;
}
#endif

bool CDlgTagJumpList::GetSelectedFullPathAndLine( WCHAR *fullPath, int count, int *lineNum, int *depth )
{
	if( 1 != m_pcList->GetCount() ){
		if( -1 == m_nIndex || m_nIndex >= m_pcList->GetCount() ) return false;
	}else{
		m_nIndex = 0;
	}
	return GetFullPathAndLine( m_nIndex, fullPath, count, lineNum, depth );
}

/*
	@param lineNum [out] オプション
	@param depth [out] オプション
*/
bool CDlgTagJumpList::GetFullPathAndLine( int index, WCHAR *fullPath, int count, int *lineNum, int *depth )
{
	WCHAR path[1024];
	WCHAR fileName[1024];
	WCHAR dirFileName[1024];
	int tempDepth = 0;
	SplitPath_FolderAndFile( GetFilePath(), path, nullptr );
	AddLastYenFromDirectoryPath( path );
	
	if( !m_pcList->GetJumpTarget(index, fileName, lineNum, tempDepth, dirFileName) ) return false;
	if( depth ){
		*depth = tempDepth;
	}
	const WCHAR* fileNamePath;
	// ファイル名、ディレクトリ指定、基準ファイルパス、の順に適用。途中でフルパスならそのまま。
	if( dirFileName[0] ){
		AddLastYenFromDirectoryPath( dirFileName );
		const WCHAR	*p = fileName;
		if( p[0] == L'\\' ){
			wcscpy( dirFileName, p );
		}else if( iswalpha( p[0] ) && p[1] == L':' ){
			wcscpy( dirFileName, p );
		}else{
			// 相対パス：連結する
			if( wcslen(dirFileName) + wcslen(p) >= std::size(dirFileName) ) return false;
			wcscat_s(dirFileName, std::size(dirFileName), p);
		}
		fileNamePath = dirFileName;
	}else{
		fileNamePath = fileName;
	}
	bool ret = nullptr != GetFullPathFromDepth( fullPath, count, path, fileNamePath, tempDepth );
	if(ret){
		DEBUG_TRACE( L"jump to: %s\n", static_cast<const WCHAR*>(fullPath) );
	}else{
		DEBUG_TRACE( L"jump to: error\n" );
	}
	return ret;
}

/*!
	@return 「.ext」形式のタイプ情報。
*/
std::wstring CDlgTagJumpList::GetNameByType(WCHAR type, const WCHAR* name)
{
	const WCHAR	*p;
	WCHAR	*token;
	int		i;
	//	2005.03.31 MIK
	WCHAR	tmp[MAX_TAG_STRING_LENGTH];
	WCHAR* context = nullptr;

	p = wcsrchr( name, L'.' );
	if( ! p ) p = L".c";	//見つからないときは ".c" と想定する。
	p++;

	for( i = 0; p_extentions[i]; i += 2 )
	{
		wcscpy( tmp, p_extentions[i] );
		token = wcstok_s( tmp, L",", &context);
		while( token )
		{
			if( _wcsicmp( p, token ) == 0 )
			{
				wcscpy( tmp, p_extentions[i+1] );
				token = wcstok_s( tmp, L",", &context);
				while( token )
				{
					if( token[0] == type )
					{
						return &token[2];
					}

					token = wcstok_s( nullptr, L",", &context);
				}

				return {};
			}

			token = wcstok_s( nullptr, L",", &context);
		}
	}

	return {};
}

/*!
	基準ファイル名を設定
*/
void CDlgTagJumpList::SetFileName( const WCHAR *pszFileName )
{
	assert_warning( pszFileName );
	if( nullptr == pszFileName ) return;

	if( m_pszFileName ) free( m_pszFileName );

	m_pszFileName = _wcsdup( pszFileName );
	
	m_nLoop = CalcMaxUpDirectory( m_pszFileName );
}

/*!
	検索キーワードの設定

*/
void CDlgTagJumpList::SetKeyword( const wchar_t *pszKeyword )
{
	if( nullptr == pszKeyword ) return;

	if( m_pszKeyword ) free( m_pszKeyword );

	m_pszKeyword = _wcsdup( pszKeyword );

	return;
}

namespace {

// Lower rank is better. The first matching row wins ties, independently of
// the current selection or the time taken to resolve the other paths.
class TagPath final {
public:
	void Split(const wchar_t* path)
	{
		_wsplitpath_s(path, m_drive, m_path, m_file, m_extension);
		m_pathLength = wcslen(m_path);
	}

	[[nodiscard]] int Rank(const TagPath& candidate) const
	{
		const bool sameDirectory = _wcsicmp(m_path, candidate.m_path) == 0;
		const bool sameFolder = sameDirectory && _wcsicmp(m_drive, candidate.m_drive) == 0;
		if (_wcsicmp(m_file, candidate.m_file) != 0) return sameFolder ? 7 : 8;
		if (sameFolder) return 1;
		const bool sameExtension = _wcsicmp(m_extension, candidate.m_extension) == 0;
		if (sameDirectory && sameExtension) return 2;
		const bool suffix = m_pathLength >= candidate.m_pathLength
			&& _wcsicmp(m_path + m_pathLength - candidate.m_pathLength, candidate.m_path) == 0;
		if (suffix) return sameExtension ? 3 : 4;
		return sameExtension ? 5 : 6;
	}

private:
	WCHAR m_drive[_MAX_DRIVE * 2]{};
	WCHAR m_path[_MAX_PATH * 4]{};
	WCHAR m_file[_MAX_PATH * 4]{};
	WCHAR m_extension[_MAX_EXT * 2]{};
	size_t m_pathLength = 0;
};

} // namespace

/*!
	得られた候補から最も期待に近いと思われるものを
	選び出す．(初期選択位置決定のため)

	@return 選択されたアイテムのindex

	@date 2014.06.14 ファイル名・拡張子以外にドライブ・パスも考慮するように
*/
int CDlgTagJumpList::SearchBestTag( void )
{
	if( m_pcList->GetCount() <= 0 ) return -1;	//選べません。
	if( nullptr == m_pszFileName ) return 0;

	auto paths = std::make_unique<TagPath[]>(2);
	auto& source = paths[0];
	auto& target = paths[1];
	source.Split(m_pszFileName);
	int bestRank = 8;
	int best = 0;
	const int count = m_pcList->GetCount();
	for (int i = 0; i < count; ++i) {
		WCHAR path[_MAX_PATH]{};
		if (!GetFullPathAndLine(i, path, int(std::size(path)), nullptr, nullptr)) continue;
		WCHAR resolved[_MAX_PATH * 4]{};
		const auto* file = GetLongFileName(path, resolved) ? resolved : path;
		if (_wcsicmp(m_pszFileName, file) == 0) return i;
		target.Split(file);
		if (const int rank = source.Rank(target); rank < bestRank) {
			bestRank = rank;
			best = i;
		}
	}
	return best;
}

/*!
	@param bNewFind 新しい検索条件(次・前のときfalse)
*/
void CDlgTagJumpList::FindNext( bool bNewFind )
{
	wchar_t	szKey[ MAX_TAG_STRING_LENGTH ];
	szKey[0] = L'\0';
	ApiWrap::DlgItem_GetText( GetHwnd(), IDC_KEYWORD, szKey, int(std::size(szKey)) );
	if( bNewFind ){
		// 前回のキーワードからの絞込検索のときで、tagsをスキップできるときはスキップ
		if( -1 < m_psFind0Match->m_nDepth
			&& (m_bTagJumpPartialMatch == m_bOldTagJumpPartialMatch || FALSE == m_bTagJumpPartialMatch)
			&& (m_bTagJumpICase    == m_bOldTagJumpICase    || FALSE == m_bTagJumpICase)
			&& 0 == wcsncmp( m_strOldKeyword.GetStringPtr(), szKey, m_strOldKeyword.GetStringLength() ) ){
			// 元のキーワードで１件もヒットしないtagsがあるので飛ばす
			// 条件は同じか、厳しくなるなら問題ない
		}else{
			ClearPrevFindInfo();
		}
		m_nTop = 0;
	}
	find_key( szKey );
	UpdateData( false );
}

/*!
	ダイレクトタグジャンプ検索(DoModal前に実行)
*/
int CDlgTagJumpList::FindDirectTagJump()
{
	return find_key_core(
		0,	// 0開始
		m_pszKeyword,
		false, // 部分一致
		true,  // 完全一致
		false, // 大小を区別
		true,  // 自動モード
		m_pShareData->CommonSettings().m_sSearch.m_nTagJumpMode
	);
}

void CDlgTagJumpList::find_key( const wchar_t* keyword )
{
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_KEYWORD, LS(STR_DLGTAGJMP3) );
	::UpdateWindow(GetItemHwnd(IDC_STATIC_KEYWORD));

	find_key_core(
		m_nTop,
		keyword,
		FALSE != m_bTagJumpPartialMatch,
		FALSE != m_bTagJumpExactMatch,
		FALSE != m_bTagJumpICase,
		IsDirectTagJump(),
		IsDirectTagJump() ? (m_pShareData->CommonSettings().m_sSearch.m_nTagJumpMode) : m_pShareData->CommonSettings().m_sSearch.m_nTagJumpModeKeyword
	);
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_KEYWORD, LS(STR_DLGTAGJMP_LIST1) );
	::UpdateWindow(GetItemHwnd(IDC_STATIC_KEYWORD));
}

inline void SkipLine(FILE* fp) {
	// 改行コードまでを捨てる
	int ch = fgetc( fp );
	while( ch != '\n' && ch != EOF ){
		ch = fgetc( fp );
	}
}

/*!
	タグファイルからキーワードにマッチするデータを抽出し，m_cListに設定する

	@date 2007.03.13 genta バッファオーバーラン暫定対処でバッファサイズ変更
	@date 2010.04.02 Moca いろいろ変更。SJISで読む。ページング, format=1の解釈、タグファイル情報の利用
		「全tagsの検索結果をソートして先頭からCapaticyまで」を「tagsファイル順(=depth)順、キーワード順」に変更
	@date 2010.07.21 find_key→find_key_coreにして、CViewCommander::Command_TagJumpByTagsFileと統合
*/
int CDlgTagJumpList::find_key_core(
	int  nTop,
	const wchar_t* keyword,
	bool bTagJumpPartialMatch, // 部分一致
	bool bTagJumpExactMatch, // 完全一致
	bool bTagJumpICase,
	bool bTagJumpICaseByTags, // Tagファイル側のソートに従う
	int  nDefaultNextMode
){
	assert_warning( !(bTagJumpPartialMatch && bTagJumpExactMatch) );

	// to_acharは一時バッファで破壊される可能性があるのでコピー
	CNativeA cmemKeyA = CNativeA(to_achar(keyword));
	const ACHAR* paszKeyword = cmemKeyA.GetStringPtr();
	int	length = cmemKeyA.GetStringLength();

	Empty();

	m_strOldKeyword.SetString( keyword );
	m_bOldTagJumpPartialMatch = bTagJumpPartialMatch;
	m_bOldTagJumpICase    = bTagJumpICase;
	m_bNextItem = false;

	if( length == 0 ){
		ClearPrevFindInfo();
		return -1;
	}
	// 往復変換してみて一致しなかったら、検索キーには一致しないということにする
	if( 0 != wcscmp( to_wchar( paszKeyword ), keyword ) ){
		ClearPrevFindInfo();
		return -1;
	}
	CSortedTagJumpList& cList = *m_pcList;
	STagFindState state;
	state.m_nNextMode = nDefaultNextMode;
	state.m_nLoop     = -1;
	
	// 前回の結果から検索対象tagsを絞る
	if( m_psFindPrev->m_nMatchAll <= nTop && -1 < m_psFindPrev->m_nMatchAll ){
		// 指定ページの検索をスキップ
		state = *m_psFindPrev;
		DEBUG_TRACE( L"skip count  d:%d m:%d n:%d\n", state.m_nDepth, state.m_nMatchAll, state.m_nNextMode );
	}else if( 0 <= m_psFind0Match->m_nDepth ){
		// depthが浅い順にヒットしなかった分をスキップ
		state = *m_psFind0Match;
		DEBUG_TRACE( L"skip 0match d:%d m:%d n:%d\n", state.m_nDepth, state.m_nMatchAll, state.m_nNextMode );
	}else{
		// 初回or使えないときはクリア
		ClearPrevFindInfo();
		// ファイル名をコピーしたあと、ディレクトリ(最後\)のみにする
		wcscpy( state.m_szCurPath, GetFilePath() );
		state.m_szCurPath[ GetFileName() - GetFilePath() ] = L'\0';
		state.m_nLoop = m_nLoop;
	}
	
	WCHAR	szTagFile[1024];		//タグファイル
	WCHAR	szNextPath[1024];		//次検索フォルダー
	szNextPath[0] = L'\0';
	vector_ex<std::wstring> seachDirs;

	// パスのJumpで循環している場合に最大値を規制する
	for( ; state.m_nDepth <= state.m_nLoop && state.m_nDepth < (_MAX_PATH/2); state.m_nDepth++ )
	{
		// 0 次のファイルは検索しない
		// 1 1つでもヒットしたら次は検索しない
		// 2 完全一致のときは1に同じ。 それ以外は3に同じ
		// 3 必ず次も検索
		if( 0 == state.m_nNextMode ) break;
		if( 1 == state.m_nNextMode && 0 < state.m_nMatchAll ) break;
		if( 2 == state.m_nNextMode && bTagJumpExactMatch && 0 < state.m_nMatchAll ) break; 

		{
			std::wstring curPath = state.m_szCurPath;
			if( seachDirs.exist( curPath ) ){
				// 検索済み =>終了
				break;
			}
			seachDirs.push_back( curPath );
		}

		//タグファイル名を作成する。
		auto_sprintf( szTagFile, L"%s%s", state.m_szCurPath, TAG_FILENAME_T );
		DEBUG_TRACE( L"tag: %s\n", szTagFile );
		
		//タグファイルを開く。
		FILE* fp = nullptr;
		_wfopen_s(&fp, szTagFile, L"rb");
		if( fp )
		{
			DEBUG_TRACE( L"open tags\n" );
			bool bSorted = true;
			bool bFoldcase = false;
			bool  bRet;
			int  nTagFormat = 2; // 2は1も読めるのでデフォルトは2
			int  baseDirId = 0;
			if( state.m_bJumpPath ){
				baseDirId = cList.AddBaseDir( state.m_szCurPath );
			}
			state.m_nNextMode = nDefaultNextMode;

			const STagSearchRule rule{
				bTagJumpExactMatch, bTagJumpPartialMatch, bTagJumpICase, baseDirId, nTop
			};

			// tagsファイルのパラメータを読みこみ
			bRet = ReadTagsParameter(fp, bTagJumpICaseByTags, &state, cList, &nTagFormat, &bSorted, &bFoldcase, &bTagJumpICase, szNextPath, &baseDirId);
			if ( bRet ) {
				if ( bSorted && !bFoldcase && !bTagJumpICase && ( bTagJumpExactMatch && !bTagJumpPartialMatch ) ) {
					//二分探索が可能な場合は二分探索を行う
					find_key_for_BinarySearch(fp, paszKeyword, nTagFormat, &state, rule );
				} else {
					//線形探索
					find_key_for_LinearSearch(fp, paszKeyword, nTagFormat, &state, rule, bSorted, bFoldcase, length );
				}
			}

			//ファイルを閉じる。
			fclose( fp );
			DEBUG_TRACE( L"close m:%d\n ", state.m_nMatchAll );
		}
		
		if( szNextPath[0] ){
			state.m_bJumpPath = true;
			wcscpy( state.m_szCurPath, szNextPath );
			std::wstring path = state.m_szCurPath;
			path += L"\\dummy";
			state.m_nLoop = CalcMaxUpDirectory( path.c_str() );
			state.m_nDepth = 0;
			szNextPath[0] = 0;
		}else{
//			wcscat( state.m_szCurPath, L"..\\" );
			//カレントパスを1階層上へ。
			DirUp( state.m_szCurPath );
		}
		
		if( 0 != state.m_nMatchAll && false == m_bNextItem ){
			// 0 ページめくり用: 打ち切られていないので次のページでは、このtagsの次から検索できる
			// (最後に通過したものを保持)
			*m_psFindPrev = state;
			++(m_psFindPrev->m_nDepth);
			DEBUG_TRACE( L"FindPrev udpate: d:%d m:%d n:%d L:%d j:%d\n" , m_psFindPrev->m_nDepth, m_psFindPrev->m_nMatchAll, m_psFindPrev->m_nNextMode, m_psFindPrev->m_nLoop, (int)m_psFindPrev->m_bJumpPath );
		}
		if( 0 == state.m_nMatchAll ){
			// キーワード絞込み用: 次の絞り込み検索では、このtagsの次から検索できる
			// (最後に通過したものを保持)
			*m_psFind0Match = state;
			++(m_psFind0Match->m_nDepth);
			DEBUG_TRACE( L"Find0Match udpate: d:%d m:%d n:%d L:%d j:%d\n" , m_psFind0Match->m_nDepth, m_psFind0Match->m_nMatchAll, m_psFind0Match->m_nNextMode, m_psFind0Match->m_nLoop, (int)m_psFind0Match->m_bJumpPath );
		}
		if( m_bNextItem ){
			break;
		}
	}
	return state.m_nMatchAll;
}

/*
	「!_TAG_」で始まるパラメータの読み込み処理
*/
bool CDlgTagJumpList::ReadTagsParameter(
	FILE* fp,
	bool bTagJumpICaseByTags,
	STagFindState* state,
	CSortedTagJumpList& cList,
	int* nTagFormat,
	bool* bSorted,
	bool* bFoldcase,
	bool* bTagJumpICase,
	WCHAR (&szNextPath)[1024],
	int* baseDirId
)
{
	ACHAR	szLineData[1024];		//行バッファ
	ACHAR	s[4][1024];
	int nLines = 0;
	int n2;
	fpos_t old_offset = 0;

	// バッファの後ろから2文字目が\0かどうかで、行末まで読み込んだか確認する
	constexpr auto nLINEDATA_LAST_CHAR = int(std::size(szLineData)) - 2;
	szLineData[nLINEDATA_LAST_CHAR] = '\0';

	while( fgets( szLineData, int(std::size(szLineData)), fp ) ) {
		nLines++;
		// fgetsが行すべてを読み込めていない場合の考慮
		if( '\0' != szLineData[nLINEDATA_LAST_CHAR] && '\n' != szLineData[nLINEDATA_LAST_CHAR] ){
			SkipLine(fp);
		}
		if( 1 == nLines && szLineData[0] == '\x0c' ){
			// etagsなので次のファイル
			return false;
		}
		if ('!' == szLineData[0]) {
			if (0 == strncmp_literal(szLineData + 1, "_TAG_")) {
				const unsigned fieldSize = static_cast<unsigned>(std::size(s[0]));
				int nRet;
				s[0][0] = s[1][0] = s[2][0] = 0;
				nRet = sscanf_s(
					szLineData,
					TAG_FILE_INFO_A,	//tagsファイル情報
					s[0], fieldSize, s[1], fieldSize, s[2], fieldSize
				);
				if (nRet < 2) {
					szLineData[nLINEDATA_LAST_CHAR] = '\0';
					continue;
				}
				const ACHAR* pTag = s[0] + 6;
				if (0 == strncmp_literal(pTag, "FILE_FORMAT")) {
					n2 = atoi(s[1]);
					if (1 <= n2 && n2 <= 2) {
						*nTagFormat = n2;
					}
				}
				else if (0 == strncmp_literal(pTag, "FILE_SORTED")) {
					n2 = atoi(s[1]);
					*bSorted = (1 == n2);
					*bFoldcase = (2 == n2);
					if (bTagJumpICaseByTags) {
						*bTagJumpICase = *bFoldcase;
					}
				}
				else if (0 == strncmp_literal(pTag, "S_SEARCH_NEXT")) {
					// 独自拡張:次に検索するtagファイルの指定
					if ('0' <= s[1][0] && s[1][0] <= '3') {
						n2 = atoi(s[1]);
						if (0 <= n2 && n2 <= 3) {
							state->m_nNextMode = n2;
						}
						if (1 <= n2 && s[2][0]) {
							// s[2] == 絶対パス(ディレクトリ)
							WCHAR baseWork[1024]{};
							CopyDirDir(baseWork, to_wchar(s[2]), state->m_szCurPath);
							szNextPath[0] = 0;
							if (!GetLongFileName(baseWork, szNextPath)) {
								// エラーなら変換前を適用
								auto_strcpy_s(szNextPath, baseWork);
							}
						}
					}
				}
				else if (0 == strncmp_literal(pTag, "S_FILE_BASEDIR")) {
					WCHAR baseWork[1024]{};
					// 独自拡張:ファイル名の基準ディレクトリ
					if (state->m_bJumpPath) {
						// パス親読み替え中は、相対パスだった場合に連結が必要
						CopyDirDir(baseWork, to_wchar(s[1]), state->m_szCurPath);
						*baseDirId = cList.AddBaseDir(baseWork);
					}
					else {
						wcscpy(baseWork, to_wchar(s[1]));
						AddLastYenFromDirectoryPath(baseWork);
						*baseDirId = cList.AddBaseDir(baseWork);
					}
				}
			}
			szLineData[nLINEDATA_LAST_CHAR] = '\0';
			//巻き戻し用に現在のオフセット位置を退避
			old_offset = ftell(fp);
			if (old_offset == -1) { //読み取りエラー or ファイル終端に到達時はタグファイルとして扱わない
				return false;
			}
			continue;
		}
		else {
			fsetpos(fp, &old_offset);
			break;
		}
	}
	return true;
}

bool CDlgTagJumpList::parseTagsLine(ACHAR s[][1024], ACHAR* szLineData, int* n2, int nTagFormat)
{
	bool bRet = true;

	s[0][0] = s[1][0] = s[2][0] = s[3][0] = '\0';
	*n2 = 0;
	//	@@ 2005.03.31 MIK TAG_FORMAT定数化
	const unsigned fieldSize = static_cast<unsigned>(std::size(s[0]));
	int nRet;
	if (2 == nTagFormat) {
		nRet = sscanf_s(
			szLineData,
			TAG_FORMAT_2_A,	//拡張tagsフォーマット
			s[0], fieldSize, s[1], fieldSize, n2, s[2], fieldSize, s[3], fieldSize
		);
		// 2010.04.02 nRet < 4 を3に変更。標準フォーマットも読み込む
		if (nRet < 3) bRet = false;
		if (*n2 <= 0) bRet = false;	//行番号不正(-excmd=nが指定されてないかも)
	}
	else {
		nRet = sscanf_s(
			szLineData,
			TAG_FORMAT_1_A,	//tagsフォーマット
			s[0], fieldSize, s[1], fieldSize, n2
		);
		if (nRet < 2) bRet = false;
		if (*n2 <= 0) bRet = false;
	}

	return bRet;
}

/*
	キーをtagsファイルから二分探索
*/
void CDlgTagJumpList::find_key_for_BinarySearch(
	FILE* fp,
	const ACHAR* paszKeyword,
	int nTagFormat,
	STagFindState* state,
	const STagSearchRule& rule
){
	ACHAR	szLineData[1024];		//行バッファ
	ACHAR	s[4][1024];
	CSortedTagJumpList& cList = *m_pcList;
	const int nCap = cList.GetCapacity();
	int n2;
	//int nSearchCnt = 0;

	typedef enum {
		STATE_START,
		STATE_LINEAR,
		STATE_BINARY,
		STATE_SKIP_BACK,
		STATE_STEP_FORWARD
	} SearchState;
	SearchState eSearchState = STATE_BINARY;
	
	// バッファの後ろから2文字目が\0かどうかで、行末まで読み込んだか確認する
	constexpr auto nLINEDATA_LAST_CHAR = int(std::size(szLineData)) - 2;
	szLineData[nLINEDATA_LAST_CHAR] = '\0';

	// 初期設定 tagsファイルの中央のキーまでシーク
	// 正確にはbyte数にてシークしているため中央のキーではない
	fpos_t low_offset, high_offset, curr_offset;
	low_offset = 0;
	fseek(fp, 0, SEEK_END);
	fgetpos(fp, &high_offset);
	curr_offset = low_offset + ((high_offset - low_offset) / 2);
	fsetpos(fp, &curr_offset);
	// 改行コードまでを捨てる
	fgets(szLineData, int(std::size(szLineData)), fp);

	while( fgets( szLineData, int(std::size(szLineData)), fp ) ) {
		// fgetsが行すべてを読み込めていない場合の考慮
		if( '\0' != szLineData[nLINEDATA_LAST_CHAR] && '\n' != szLineData[nLINEDATA_LAST_CHAR] ){
			SkipLine(fp);
		}

		if ( !parseTagsLine(s, szLineData, &n2, nTagFormat) ) {
			goto next_line;
		}

		// 完全一致検索
		int  cmp;
		cmp = strcmp( s[0], paszKeyword );

		if( 0 == cmp ){
			//一致
			if (eSearchState == STATE_BINARY) {
				eSearchState = STATE_SKIP_BACK;
			}
			else if (eSearchState == STATE_SKIP_BACK) {
				// do nothing
			}
			else if (eSearchState == STATE_STEP_FORWARD) {
				state->m_nMatchAll++;
				if ( (rule.nTop) < (state->m_nMatchAll) ) {
					if (cList.GetCount() < nCap) {
						cList.AddParamA(s[0], s[1], n2, s[2][0], s[3], state->m_nDepth, rule.baseDirId);
					}
					else {
						// 探索打ち切り(次ページでやり直し)
						m_bNextItem = true;
						break;
					}
				}
			}
		}
		else if( 0 > cmp ) {
			// paszKeyword > s[0]
			if (eSearchState == STATE_BINARY) {
				low_offset = curr_offset;
			}
			else if (eSearchState == STATE_SKIP_BACK) {
				eSearchState = STATE_STEP_FORWARD;
			}
		}
		else { // 0 < cmp
			// paszKeyword < s[0]
			if (eSearchState == STATE_BINARY) {
				high_offset = curr_offset;
			}
			else if (eSearchState == STATE_STEP_FORWARD) {
				//探索終了
				break;
			}
		}

		// 次に探索するoffset位置算出
		if (eSearchState == STATE_BINARY) {
			fpos_t temp;
			temp = low_offset + ((high_offset - low_offset) / 2);
			if (temp == curr_offset) {
				// 一致無しのため探索終了
				break;
			}
			curr_offset = temp;
			fsetpos(fp, &curr_offset);
			fgets(szLineData, int(std::size(szLineData)), fp);
		}
		else if (eSearchState == STATE_SKIP_BACK) {
			curr_offset -= 1024 * 2;
			if (curr_offset < 0) {
				curr_offset = 0;
				eSearchState = STATE_STEP_FORWARD;
			}
			fsetpos(fp, &curr_offset);
			fgets(szLineData, int(std::size(szLineData)), fp);
		}

next_line:
		;
		szLineData[nLINEDATA_LAST_CHAR] = '\0';
	}
}

/*
	キーをtagsファイルから線形探索
*/
void CDlgTagJumpList::find_key_for_LinearSearch(
	FILE* fp,
	const ACHAR* paszKeyword,
	int nTagFormat,
	STagFindState* state,
	const STagSearchRule& rule,
	bool bSorted,
	bool bFoldcase,
	int length
){
	ACHAR	szLineData[1024];		//行バッファ
	ACHAR	s[4][1024];
	CSortedTagJumpList& cList = *m_pcList;
	const int nCap = cList.GetCapacity();
	int		n2;
	
	// バッファの後ろから2文字目が\0かどうかで、行末まで読み込んだか確認する
	constexpr auto nLINEDATA_LAST_CHAR = int(std::size(szLineData)) - 2;
	szLineData[nLINEDATA_LAST_CHAR] = '\0';

	while( fgets( szLineData, int(std::size(szLineData)), fp ) ) {
		// fgetsが行すべてを読み込めていない場合の考慮
		if( '\0' != szLineData[nLINEDATA_LAST_CHAR] && '\n' != szLineData[nLINEDATA_LAST_CHAR] ){
			SkipLine(fp);
		}
		if( szLineData[0] < '!' ) goto next_line;

		if ( !parseTagsLine(s, szLineData, &n2, nTagFormat) ) {
			goto next_line;
		}

		int  cmp;
		if( rule.bTagJumpPartialMatch ){
			if( rule.bTagJumpICase ){
				cmp = stristr_j( s[0], paszKeyword ) != nullptr ? 0 : -1;
			}else{
				cmp = strstr_j( s[0], paszKeyword ) != nullptr ? 0 : -1;
			}
		}else{
			if( rule.bTagJumpExactMatch ){
				// 完全一致
				if( rule.bTagJumpICase ){
					cmp = my_stricmp( s[0], paszKeyword );
				}else{
					cmp = strcmp( s[0], paszKeyword );
				}
			}else{
				// 前方一致
				if( rule.bTagJumpICase ){
					cmp = my_strnicmp( s[0], paszKeyword, length );
				}else{
					cmp = strncmp( s[0], paszKeyword, length );
				}
			}
		}
		if( 0 == cmp ){
			state->m_nMatchAll++;
			if( (rule.nTop) < (state->m_nMatchAll) ){
				if( cList.GetCount() < nCap ){
					cList.AddParamA( s[0], s[1], n2, s[2][0], s[3], state->m_nDepth, rule.baseDirId );
				}else{
					// 探索打ち切り(次ページでやり直し)
					m_bNextItem = true;
					break;
				}
			}
		}
		else if( 0 < cmp ){
			//	tagsはソートされているので，先頭からのcase sensitiveな
			//	比較結果によって検索の時は処理の打ち切りが可能
			//	2005.04.05 MIK バグ修正
			if( (!rule.bTagJumpICase) && bSorted && (!rule.bTagJumpPartialMatch) ) break;
			// 2010.07.21 Foldcase時も打ち切る。ただしtagsとサクラ側のソート順が同じでなければならない
			if( rule.bTagJumpICase  && bFoldcase && (!rule.bTagJumpPartialMatch) ) break;
		}
next_line:
		;
		szLineData[nLINEDATA_LAST_CHAR] = '\0';
	}
}

/*!
	パスからファイル名部分のみを取り出す．(2バイト対応)
*/
const WCHAR* CDlgTagJumpList::GetFileName( void )
{
	return GetFileTitlePointer(GetFilePath());
}

void CDlgTagJumpList::SetTextDir()
{
	if( GetHwnd() ){
		ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_BASEDIR, L"" );
		if( GetFileName() ){
			std::wstring strPath = GetFilePath();
			strPath[ GetFileName() - GetFilePath() ] = L'\0';
			ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_BASEDIR, strPath.c_str() );
		}
	}
}

int CDlgTagJumpList::CalcMaxUpDirectory( const WCHAR* p )
{
	int loop = CalcDirectoryDepth( p );
	if( loop <  0 ) loop =  0;
	if( loop > (_MAX_PATH/2) ) loop = (_MAX_PATH/2);	//\A\B\C...のようなとき1フォルダーで2文字消費するので...
	return loop;
}

/*!
	
	@date 2010.04.02 Moca Command_TagJumpByTagsFileKeywordから分離・移動
	@param basePath [in,out] \付ディレクトリパス絶対パス推奨。書き換わるのに注意
	@param fileName [in] 相対・絶対ファイル名パス
	@param depth    [in] fineNameが絶対パスの時無視。1==1つ上のディレクトリ
	@retval pszOutput 成功 「C:\dir1\filename.txt」の形式(..\付加は廃止)
	@retval NULL   失敗
*/
WCHAR* CDlgTagJumpList::GetFullPathFromDepth( WCHAR* pszOutput, int count,
	WCHAR* basePath, const WCHAR* fileName, int depth )
{
	DEBUG_TRACE( L"base  %s\n", basePath );
	DEBUG_TRACE( L"file  %s\n", fileName );
	DEBUG_TRACE( L"depth %d\n",  depth );
	//完全パス名を作成する。
	const WCHAR	*p = fileName;
	if( p[0] == L'\\' ){	//ドライブなし絶対パスか？
		if( count <= 0 || auto_strcpy_s(pszOutput, count, p) != 0 ) return nullptr;	//何も加工しない。
	}else if( iswalpha( p[0] ) && p[1] == L':' ){	//絶対パスか？
		if( count <= 0 || auto_strcpy_s(pszOutput, count, p) != 0 ) return nullptr;	//何も加工しない。
	}else{
		for( int i = 0; i < depth; i++ ){
			//wcscat( basePath, L"..\\" );
			DirUp( basePath );
		}
		if( -1 == auto_snprintf_s( pszOutput, count, L"%s%s", basePath, p ) ){
			return nullptr;
		}
	}
	return pszOutput;
}

/*!
	ディレクトリとディレクトリを連結する
*/
WCHAR* CopyDirDir( std::span<WCHAR> destination, const WCHAR* target, const WCHAR* base )
{
	const auto destLen = std::size(destination);

	assert(0 < destLen);

	auto dest = std::data(destination);

	if( _IS_REL_PATH( target ) ){
		::wcscpy_s(dest, destLen, base);
		AddLastYenFromDirectoryPath(destination);
		if (dest[0]) ::wcscat_s(dest, destLen, target);
	}else{
		::wcscpy_s(dest, destLen, target);
	}
	AddLastYenFromDirectoryPath(destination);
	return dest;
}

/*
	@param dir [in,out] フォルダーのパス 
	in == C:\dir\subdir\
	out == C:\dir\
*/
WCHAR* CDlgTagJumpList::DirUp( WCHAR* dir )
{
	CutLastYenFromDirectoryPath( dir );
	const WCHAR *p = GetFileTitlePointer(dir); //最後の\の次の文字を取得 last_index_of('\\') + 1;
	if( 0 < p - dir){
		dir[p - dir] = '\0';
	}
	return dir;
}
