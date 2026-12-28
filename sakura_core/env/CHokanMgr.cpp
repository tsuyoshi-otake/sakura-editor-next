/*!	@file
	@brief キーワード補完

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro, genta
	Copyright (C) 2001, asa-o
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, Moca, KEITA
	Copyright (C) 2004, genta, Moca, novice
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/
#include "StdAfx.h"
#include "env/CDicMgr.h"
#include <memory>
#include "env/CHokanMgr.h"
#include "env/CShareData.h"
#include "view/CEditView.h"
#include "plugin/CJackManager.h"
#include "plugin/CComplementIfObj.h"
#include "util/input.h"
#include "util/os.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"

namespace {
// A list belongs to a single completion window. Its subclass and context expire
// with that child, even if another editor opens its own list in the meantime.
LRESULT CALLBACK HokanListProc(cxx::WindowMessage::Handle list, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR id, DWORD_PTR context)
{
	if (message == WM_NCDESTROY) {
		::RemoveWindowSubclass(list, HokanListProc, id);
	} else if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
		// Select without activating the popup.
		const auto hit = ::SendMessageW(list, LB_ITEMFROMPOINT, 0, value);
		auto* const owner = reinterpret_cast<CHokanMgr*>(context);
		if (!HIWORD(hit) && owner && owner->GetHwnd() && ::GetParent(list) == owner->GetHwnd()) {
			if (message == WM_LBUTTONDOWN) {
				ApiWrap::List_SetCurSel(list, LOWORD(hit));
				owner->OnLbnSelChange({ list, IDC_LIST_WORDS });
			} else {
				owner->DoHokan(0);
			}
		}
		return 0;
	}
	return ::DefSubclassProc(list, message, word, value);
}
}

cxx::WindowMessage::Handle CHokanMgr::DoModeless(HINSTANCE instance,
	cxx::WindowMessage::Handle parent, CEditView& source)
{
	if (GetHwnd()) return nullptr;
	ChangeView(source);
	const auto window = ShowForView(instance, parent, IDD_HOKAN, SW_HIDE);
	if (!window) return nullptr;
	const auto list = GetItemHwnd(IDC_LIST_WORDS);
	if (!list || !::SetWindowSubclass(list, HokanListProc, IDC_LIST_WORDS, reinterpret_cast<DWORD_PTR>(this))) {
		CloseDialog(0);
		return nullptr;
	}
	if (const auto* const view = BoundView()) ::SetFocus(view->GetHwnd());
	if (window != GetHwnd()) return nullptr;
	OnSize(false);
	return window == GetHwnd() ? window : nullptr;
}

// A plug-in or command may have detached the pane or changed the dialog's view.
// Use the newly resolved view only if it still identifies the original target.
CEditView* CHokanMgr::ResolveCompletionTarget(const CEditView* expected) const noexcept
{
	auto* const current = BoundView();
	return current == expected ? current : nullptr;
}

void CHokanMgr::Hide( void )
{
	::ShowWindow( GetHwnd(), SW_HIDE );

	/* 入力フォーカスを受け取ったときの処理 */
	if (auto* const pcEditView = BoundView()) {
		pcEditView->OnSetFocus();
	}
}

/*!	初期化
	pcmemHokanWord == NULLのとき、補完候補がひとつだったら、補完ウィンドウを表示しないで終了します。
	Search()呼び出し元で確定処理を進めてください。

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
size_t CHokanMgr::Search(
	const POINT*	ppoWin,
	int				nWinHeight,
	int				nColumnWidth,
	const wchar_t*	pszCurWord,
	const WCHAR*	pszHokanFile,
	bool			bHokanLoHiCase,	// 入力補完機能：英大文字小文字を同一視する 2001/06/19 asa-o
	bool			bHokanByFile,	// 編集中データから候補を探す 2003.06.23 Moca
	int				nHokanType,
	bool			bHokanByKeyword,
	CNativeW*		pcmemHokanWord	// 2001/06/19 asa-o
)
{
	auto* pcEditView = BoundView();
	if (!pcEditView || !GetHwnd()) return 0;

	/*
	||  補完キーワードの検索
	||
	||  ・見つかった候補をすべて返す(改行で区切って返す)
	||  ・指定された候補の最大数を超えると処理を中断する
	||  ・見つかった数を返す
	||
	*/
	vector_ex<std::wstring> candidates;
	CDicMgr::HokanSearch(
		pszCurWord,
		bHokanLoHiCase,								// 引数からに変更	2001/06/19 asa-o
		candidates,
		0, //Max候補数
		pszHokanFile
	);

	// 2003.05.16 Moca 追加 編集中データ内から候補を探す
	if( bHokanByFile ){
		pcEditView->HokanSearchByFile(
			pszCurWord,
			bHokanLoHiCase,
			candidates,
			1024 // 編集中データからなので数を制限しておく
		);
	}
	// 2012.10.13 Moca 強調キーワードから候補を探す
	if( bHokanByKeyword ){
		HokanSearchByKeyword(
			pszCurWord,
			bHokanLoHiCase,
			candidates
		);
	}

	{
		int nOption = (
			  (bHokanLoHiCase ? 0x01 : 0)
			  | (bHokanByFile ? 0x02 : 0)
			);
		
		CPlug::Array plugs;
		CPlug::Array plugType;
		CJackManager::getInstance()->GetUsablePlug( PP_COMPLEMENTGLOBAL, 0, &plugs );
		if( nHokanType != 0 ){
			CJackManager::getInstance()->GetUsablePlug( PP_COMPLEMENT, nHokanType, &plugType );
			if( 0 < plugType.size() ){
				plugs.push_back( plugType[0] );
			}
		}

		for( auto it = plugs.begin(); it != plugs.end(); ++it ){
			//インターフェースオブジェクト準備
			CWSHIfObj::List params;
			auto owner = CWSHIfObj::to_com_pointer(
				std::make_unique<CComplementIfObj>(pszCurWord, std::move(candidates), nOption));
			auto* objComp = static_cast<CComplementIfObj*>(owner.GetInterfacePtr());
			params.push_back( objComp );
			//プラグイン呼び出し
			(*it)->Invoke(pcEditView, params);
			pcEditView = ResolveCompletionTarget(pcEditView);
			if (!pcEditView || !GetHwnd()) return 0;
			candidates = objComp->TakeCandidates();
		}
	}

	if (candidates.empty()) return 0;
	// 自動確定できる候補が一つだけなら、ウィンドウは表示しない。
	if (candidates.size() == 1 && pcmemHokanWord) {
		pcmemHokanWord->SetString(candidates.front().c_str());
		return 1;
	}

	m_poWin = *ppoWin;
	const auto hwndList = GetItemHwnd(IDC_LIST_WORDS);
	if (!hwndList) return 0;
	ApiWrap::List_ResetContent( hwndList );
	for (const auto& candidate : candidates) {
		ApiWrap::List_AddString(hwndList, candidate.c_str());
	}
	ApiWrap::List_SetCurSel( hwndList, 0 );

//@@	::EnableWindow( ::GetParent( ::GetParent( m_hwndParent ) ), FALSE );

	int nX;
	int nY;
	int nCX;
	int nCY;
	RECT	rcDesktop;
	//	May 01, 2004 genta マルチモニタ対応
	::GetMonitorWorkRect( GetHwnd(), &rcDesktop );

	nX = m_poWin.x - nColumnWidth;
	nY = m_poWin.y + nWinHeight + 4;
	nCX = m_nWidth;
	nCY = m_nHeight;

	/* 下に入るなら */
	if( nY + nCY < rcDesktop.bottom ){
		/* 何もしない */
	}else
	/* 上に入るなら */
	if( rcDesktop.top < m_poWin.y - m_nHeight - 4 ){
		/* 上に出す */
		nY = m_poWin.y - m_nHeight - 4;
	}else
	/* 上に出すか下に出すか(広いほうに出す) */
	if(	rcDesktop.bottom - nY > m_poWin.y ){
		/* 下に出す */
//		m_nHeight = rcDesktop.bottom - nY;
		nCY = rcDesktop.bottom - nY;
	}else{
		/* 上に出す */
		nY = rcDesktop.top;
		nCY = m_poWin.y - 4 - rcDesktop.top;
	}

//	2001/06/19 Start by asa-o: 表示位置補正

	// 右に入る
	if(nX + nCX < rcDesktop.right ){
		// そのまま
	}else
	// 左に入る
	if(rcDesktop.left < nX - nCX + 8){
		// 左に表示
		nX -= nCX - 8;
	}else{
		// サイズを調整して右に表示
		nCX = t_max((int)(rcDesktop.right - nX) , 100);	// 最低サイズを100くらいに
	}

//	2001/06/19 End

//	2001/06/18 Start by asa-o: 補正後の位置・サイズを保存
	m_poWin.x = nX;
	m_poWin.y = nY;
	m_nHeight = nCY;
	m_nWidth = nCX;
//	2001/06/18 End

	/* はみ出すなら小さくする */
//	if( rcDesktop.bottom < nY + nCY ){
//		/* 下にはみ出す */
//		if( m_poWin.y - 4 - nCY < 0 ){
//			/* 上にはみ出す */
//			/* →高さだけ調節 */
//			nCY = rcDesktop.bottom - nY - 4;
//		}else{
//
//		}
//
//	}
	::MoveWindow( GetHwnd(), nX, nY, nCX, nCY, TRUE );
	::ShowWindow( GetHwnd(), SW_SHOWNA );

//	2001/06/18 asa-o:
	ShowTip();	// 補完ウィンドウで選択中の単語にキーワードヘルプを表示

	return candidates.size();
}

void CHokanMgr::HokanSearchByKeyword(
	const wchar_t*	pszCurWord,
	bool 			bHokanLoHiCase,
	vector_ex<std::wstring>& 	vKouho
){
	const auto* const pcEditView = BoundView();
	if (!pcEditView) return;
	const STypeConfig& type = pcEditView->GetDocument()->m_cDocType.GetDocumentAttribute();
	CKeyWordSetMgr& keywordMgr = m_pShareData->EditCommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr;
	const auto nKeyLen = int(wcslen(pszCurWord));
	for( int n = 0; n < MAX_KEYWORDSET_PER_TYPE; n++ ){
		int kwdset = type.Syntax().KeywordSets()[n];
		if( kwdset == -1 ){
			continue;
		}
		const int keyCount = keywordMgr.GetKeyWordNum(kwdset);
		for(int i = 0; i < keyCount; i++){
			const wchar_t* word = keywordMgr.GetKeyWord(kwdset,i);
			int nRet;
			if( bHokanLoHiCase ){
				nRet = wmemicmp(pszCurWord, word, nKeyLen );
			}else{
				nRet = wmemcmp(pszCurWord, word, nKeyLen );
			}
			if( nRet != 0 ){
				continue;
			}
			std::wstring strWord(word);
			AddKouhoUnique(vKouho, strWord);
		}
	}
}

/*!
	標準以外のメッセージを捕捉する
*/
INT_PTR CHokanMgr::DispatchEvent(cxx::WindowMessage::Handle hWnd, UINT wMsg,
	cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	// 念のため IME 関連のメッセージが来るようならビューに処理させる
	// 何かの環境依存（常駐ソフト？）によるものかもしれないが、
	// フォーカスが無くても IME 関連メッセージがこっちに来るケースがあったので、その対策
	if((wMsg >= WM_IME_STARTCOMPOSITION && wMsg <= WM_IME_KEYLAST) || (wMsg >= WM_IME_SETCONTEXT && wMsg <= WM_IME_KEYUP)){
		auto* const pcEditView = BoundView();
		if (!pcEditView) return FALSE;
		pcEditView->DispatchEvent( pcEditView->GetHwnd(), wMsg, wParam, lParam );
		return TRUE;
	}

	switch( wMsg ){
	case WM_MOUSEACTIVATE:
		// アクティブにしないでおく
		::SetWindowLongPtr( GetHwnd(), DWLP_MSGRESULT, MA_NOACTIVATE );
		return TRUE;
	case WM_LBUTTONDOWN:
		return TRUE;	// クライアント領域はリストボックスで埋まっているのでここへは来ないはずだけど念のため
	case WM_NCLBUTTONDOWN:
		// ここでもアクティブ化防止の対策が必要
		// ::SetCapture() して自前でサイズ変更する
		{
			POINT ptStart;
			POINT pt;
			RECT rcStart;
			RECT rc;
			::GetCursorPos( &ptStart );
			::GetWindowRect( GetHwnd(), &rcStart );
			::SetCapture( GetHwnd() );
			// GetMessageW can dispatch sent messages before returning the queued one.
			const auto ownsDrag = [this, hWnd]() noexcept {
				return GetHwnd() == hWnd && ::GetCapture() == hWnd;
			};
			while (ownsDrag()) {
				MSG msg{};
				const auto status = ::GetMessageW(&msg, nullptr, 0, 0);
				if (status <= 0) {
					if (::GetCapture() == hWnd) ::ReleaseCapture();
					if (status == 0) ::PostQuitMessage(static_cast<int>(msg.wParam));
					break;
				}
				if (!ownsDrag()) {
					::DispatchMessageW(&msg);
					break;
				}

				switch (msg.message){
				case WM_MOUSEMOVE:
					rc = rcStart;
					::GetCursorPos( &pt );
					{
						switch( wParam ){
						case HTTOP:
							rc.top += pt.y - ptStart.y;
							break;
						case HTBOTTOM:
							rc.bottom += pt.y - ptStart.y;
							break;
						case HTLEFT:
							rc.left += pt.x - ptStart.x;
							break;
						case HTRIGHT:
							rc.right += pt.x - ptStart.x;
							break;
						case HTTOPLEFT:
							rc.top += pt.y - ptStart.y;
							rc.left += pt.x - ptStart.x;
							break;
						case HTTOPRIGHT:
							rc.top += pt.y - ptStart.y;
							rc.right += pt.x - ptStart.x;
							break;
						case HTBOTTOMLEFT:
							rc.bottom += pt.y - ptStart.y;
							rc.left += pt.x - ptStart.x;
							break;
						case HTBOTTOMRIGHT:
							rc.bottom += pt.y - ptStart.y;
							rc.right += pt.x - ptStart.x;
							break;
						default:
							break;
						}
						::MoveWindow( GetHwnd(), rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, TRUE );
					}
					break;
				case WM_LBUTTONUP:
				case WM_RBUTTONDOWN:
					::ReleaseCapture();
					break;
				case WM_KEYDOWN:
					if( msg.wParam == VK_ESCAPE ){
						// キャンセル
						::ReleaseCapture();
					}
					break;
				default:
					::DispatchMessage( &msg );
					break;
				}
			}
		}
		return TRUE;
	default:
		return CDialog::DispatchEvent(hWnd, wMsg, wParam, lParam);
	}
}

BOOL CHokanMgr::OnMinMaxInfo(MINMAXINFO& limits)
{
	limits.ptMinTrackSize.x = ::GetSystemMetrics(SM_CXVSCROLL) * 4;
	limits.ptMinTrackSize.y = ::GetSystemMetrics(SM_CYHSCROLL) * 4;
	return FALSE;
}

BOOL CHokanMgr::OnSize(bool maximized)
{
	/* 基底クラスメンバ */
	CDialog::OnSize(maximized);

	const auto list = GetItemHwnd(IDC_LIST_WORDS);
	if (!list) return FALSE;
	RECT rcDlg{};
	::GetWindowRect(GetHwnd(), &rcDlg);
	m_xPos = rcDlg.left;
	m_yPos = rcDlg.top;
	m_nWidth = rcDlg.right - rcDlg.left;
	m_nHeight = rcDlg.bottom - rcDlg.top;

	::GetClientRect( GetHwnd(), &rcDlg );
	int nClientWidth = rcDlg.right - rcDlg.left;  // width of client area
	int nClientHeight = rcDlg.bottom - rcDlg.top; // height of client area

//	2001/06/18 Start by asa-o: サイズ変更後の位置を保存
	m_poWin.x = rcDlg.left - 4;
	m_poWin.y = rcDlg.top - 3;
	::ClientToScreen(GetHwnd(),&m_poWin);
//	2001/06/18 End

	RECT bounds{};
	GetItemClientRect(IDC_LIST_WORDS, bounds);
	::SetWindowPos(list, nullptr, bounds.left, bounds.top,
		nClientWidth - bounds.left * 2, nClientHeight - bounds.top * 2, SWP_NOOWNERZORDER | SWP_NOZORDER);

//	2001/06/18 asa-o:
	ShowTip();	// 補完ウィンドウで選択中の単語にキーワードヘルプを表示

	return TRUE;
}

BOOL CHokanMgr::OnLbnSelChange(ControlSource)
{
//	2001/06/18 asa-o:
	ShowTip();	// 補完ウィンドウで選択中の単語にキーワードヘルプを表示
	return TRUE;
}

/* 補完実行 */
BOOL CHokanMgr::DoHokan( int nVKey )
{
	DEBUG_TRACE( L"CHokanMgr::DoHokan( nVKey==%xh )\n", nVKey );

	/* 補完候補決定キー */
	if( VK_RETURN	== nVKey && !m_pShareData->CommonSettings().m_sHelper.m_bHokanKey_RETURN )	return FALSE;/* VK_RETURN 補完決定キーが有効/無効 */
	if( VK_TAB		== nVKey && !m_pShareData->CommonSettings().m_sHelper.m_bHokanKey_TAB ) 		return FALSE;/* VK_TAB    補完決定キーが有効/無効 */
	if( VK_RIGHT	== nVKey && !m_pShareData->CommonSettings().m_sHelper.m_bHokanKey_RIGHT )		return FALSE;/* VK_RIGHT  補完決定キーが有効/無効 */

	const auto hList = GetItemHwnd(IDC_LIST_WORDS);
	if (!hList) return FALSE;
	const int nItem = ApiWrap::List_GetCurSel( hList );
	if( LB_ERR == nItem ){
		return FALSE;
	}

	std::wstring strLabel;
	if( !ApiWrap::List_GetText( hList, nItem, strLabel ) ){
		return FALSE;
	}

 	/* テキストを貼り付け */
	auto* const pcEditView = BoundView();
	if (!pcEditView) return FALSE;
	//	Apr. 28, 2000 genta
	pcEditView->GetCommander().HandleCommand( F_WordDeleteToStart, false, 0, 0, 0, 0 );
	auto* const target = ResolveCompletionTarget(pcEditView);
	if (!target) return FALSE;
	target->GetCommander().HandleCommand(F_INSTEXT_W, true,
		cxx::WindowMessage::ToLong(strLabel.data()), strLabel.length(), TRUE, 0);

	Hide();

	return TRUE;
}

// -1 consumes a key in the completion list, -2 leaves it to the editor.
int CHokanMgr::KeyProc(cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	const auto list = GetItemHwnd(IDC_LIST_WORDS);
	if (!list || !BoundView()) return -2;
	const auto vkey = LOWORD(wParam);

	switch( vkey ){
	case VK_HOME:
	case VK_END:
	case VK_UP:
	case VK_DOWN:
	case VK_PRIOR:
	case VK_NEXT:
		/* リストボックスのデフォルトの動作をさせる */
		::SendMessageW(list, WM_KEYDOWN, wParam, lParam);
		return -1;
	case VK_RETURN:
	case VK_TAB:
	case VK_RIGHT:
#if 0
	case VK_SPACE:
#endif
		/* 補完実行 */
		if( DoHokan( vkey ) ){
			return -1;
		}else{
			return -2;
		}
	case VK_ESCAPE:
	case VK_LEFT:
		return -2;
	default:
		break;
	}
	return -2;
}

//	2001/06/18 Start by asa-o: 補完ウィンドウで選択中の単語にキーワードヘルプを表示
void CHokanMgr::ShowTip()
{
	INT			nItem,
				nTopItem,
				nItemHeight;
	POINT		point;
	RECT rcHokanWin{};

	const auto hwndCtrl = GetItemHwnd(IDC_LIST_WORDS);
	if (!hwndCtrl) return;
	nItem = ApiWrap::List_GetCurSel( hwndCtrl );
	if( LB_ERR == nItem )	return ;

	std::wstring strLabel;
	if( !ApiWrap::List_GetText( hwndCtrl, nItem, strLabel ) ) return;

	auto* const pcEditView = BoundView();
	if (!pcEditView) return;

	// すでに辞書Tipが表示されていたら
	if( pcEditView->m_dwTipTimer == 0 )
	{
		// 辞書Tipを消す
		pcEditView -> m_cTipWnd.Hide();
		pcEditView -> m_dwTipTimer = ::GetTickCount();
	}

	// 表示する位置を決定
	nTopItem = ApiWrap::List_GetTopIndex( hwndCtrl );
	nItemHeight = ApiWrap::List_GetItemHeight( hwndCtrl, 0 );
	point.x = m_poWin.x + m_nWidth;
	point.y = m_poWin.y + 4 + (nItem - nTopItem) * nItemHeight;
	// 2001/06/19 asa-o 選択中の単語が補完ウィンドウに表示されているなら辞書Tipを表示
	if( point.y > m_poWin.y && point.y < m_poWin.y + m_nHeight )
	{
		::SetRect( &rcHokanWin , m_poWin.x, m_poWin.y, m_poWin.x + m_nWidth, m_poWin.y + m_nHeight );
		if( !pcEditView -> ShowKeywordHelp( point, strLabel.data(), &rcHokanWin ) )
			pcEditView -> m_dwTipTimer = ::GetTickCount();	// 表示するべきキーワードヘルプが無い
	}
}
//	2001/06/18 End

bool CHokanMgr::AddKouhoUnique(vector_ex<std::wstring>& kouhoList, const std::wstring& strWord)
{
	return kouhoList.push_back_unique(strWord);
}

//@@@ 2002.01.18 add start
const DWORD p_helpids[] = {
	0, 0
};

LPVOID CHokanMgr::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
//@@@ 2002.01.18 add end
