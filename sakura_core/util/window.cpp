/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "env/CSakuraEnvironment.h"
#include "CSelectLang.h"
#include <limits.h>
#include <limits>
#include "window.h"
#include <sstream>
#include "apiwrap/StdApi.h"
#include "config/system_constants.h"
#include <dwmapi.h>	//DwmGetColorizationColor

/*!
 * @brief CDPIのインスタンスを取得する
 */
/* static */ CDPI& CDPI::Instance()
{
	if (!gm_Instance) {
		gm_Instance = std::make_unique<CDPI>();
	}
	return *gm_Instance;
}

/*!
 * @brief システムDPIから構築する
 */
CDPI::CDPI() noexcept
{
	using MemDcHolder = cxx::ResourceHolder<&::DeleteDC>;
	MemDcHolder hDC{ ::CreateCompatibleDC(nullptr) };

	m_DpiX = ::GetDeviceCaps(hDC, LOGPIXELSX);
	m_DpiY = ::GetDeviceCaps(hDC, LOGPIXELSY);
}

void CDPI::ScaleRect(LPRECT lprc) const noexcept
{
	lprc->left		= ScaleX(lprc->left);
	lprc->right		= ScaleX(lprc->right);
	lprc->top		= ScaleY(lprc->top);
	lprc->bottom	= ScaleY(lprc->bottom);
}

void CDPI::UnscaleRect(LPRECT lprc) const noexcept
{
	lprc->left		= UnscaleX(lprc->left);
	lprc->right		= UnscaleX(lprc->right);
	lprc->top		= UnscaleY(lprc->top);
	lprc->bottom	= UnscaleY(lprc->bottom);
}

LONG DpiScaleX(LONG x) { return CDPI::Instance().ScaleX(x); }
LONG DpiScaleY(LONG y) { return CDPI::Instance().ScaleY(y); }
LONG DpiUnscaleX(LONG x) { return CDPI::Instance().UnscaleX(x); }
LONG DpiUnscaleY(LONG y) { return CDPI::Instance().UnscaleY(y); }
void DpiScaleRect(LPRECT lprc) { CDPI::Instance().ScaleRect(lprc); }
void DpiUnscaleRect(LPRECT lprc) { CDPI::Instance().UnscaleRect(lprc); }
LONG DpiPointsToPixels(LONG pt, LONG ptMag) { return CDPI::Instance().PointsToPixels(pt, ptMag); }
LONG DpiPixelsToPoints(LONG px, LONG ptMag) { return CDPI::Instance().PixelsToPoints(px, ptMag); }

/**	指定したウィンドウの祖先のハンドルを取得する

	GetAncestor() APIがWin95で使えないのでそのかわり

	WS_POPUPスタイルを持たないウィンドウ（ex.CDlgFuncListダイアログ）だと、
	GA_ROOTOWNERでは編集ウィンドウまで遡れないみたい。GetAncestor() APIでも同様。
	本関数固有に用意したGA_ROOTOWNER2では遡ることができる。

	@author ryoji
	@date 2007.07.01 ryoji 新規
	@date 2007.10.22 ryoji フラグ値としてGA_ROOTOWNER2（本関数固有）を追加
	@date 2008.04.09 ryoji GA_ROOTOWNER2 は可能な限り祖先を遡るように動作修正
*/
cxx::WindowMessage::Handle MyGetAncestor( cxx::WindowMessage::Handle hWnd, UINT gaFlags )
{
	const auto desktop = ::GetDesktopWindow();
	if (hWnd == desktop) return nullptr;
	const auto isChild = [](cxx::WindowMessage::Handle window) {
		return (::GetWindowLongPtr(window, GWL_STYLE) & WS_CHILD) != 0;
	};
	auto hwndAncestor = hWnd;
	switch (gaFlags) {
	case GA_PARENT:
		return isChild(hWnd) ? ::GetParent(hWnd) : desktop;
	case GA_ROOT:
		while (isChild(hwndAncestor)) hwndAncestor = ::GetParent(hwndAncestor);
		break;
	case GA_ROOTOWNER:
	case GA_ROOTOWNER2:
		for (;;) {
			auto parent = ::GetParent(hwndAncestor);
			if (!parent && gaFlags == GA_ROOTOWNER2) parent = ::GetWindow(hwndAncestor, GW_OWNER);
			if (!parent || parent == hwndAncestor) break;
			hwndAncestor = parent;
		}
		break;
	default:
		return nullptr;
	}

	return hwndAncestor;
}

/*!
	処理中のユーザー操作を可能にする
	ブロッキングフック(?)（メッセージ配送

	@date 2003.07.04 genta 一回の呼び出しで複数メッセージを処理するように
*/
BOOL BlockingHook( cxx::WindowMessage::Handle hwndDlgCancel )
{
	MSG		msg;
	BOOL	ret;
	//	Jun. 04, 2003 genta メッセージをあるだけ処理するように
	while(( ret = (BOOL)::PeekMessage( &msg, nullptr, 0, 0, PM_REMOVE )) != 0 ){
		if ( msg.message == WM_QUIT ){
			return FALSE;
		}
		if( nullptr != hwndDlgCancel && IsDialogMessage( hwndDlgCancel, &msg ) ){
		}else{
			::TranslateMessage( &msg );
			::DispatchMessage( &msg );
		}
	}
	return TRUE/*ret*/;
}

/** フレームウィンドウをアクティブにする
	@date 2007.11.07 ryoji 対象がdisableのときは最近のポップアップをフォアグラウンド化する．
		（モーダルダイアログやメッセージボックスを表示しているようなとき）
*/
void ActivateFrameWindow( cxx::WindowMessage::Handle hwnd )
{
	// 編集ウィンドウでタブまとめ表示の場合は表示位置を復元する
	const auto data = legacy::shareddata::RequireSharedDataCapabilities();
	const bool adjust = data.Settings().GroupsTabsInOneWindow() && IsSakuraMainWindow(hwnd);
	if (adjust) {
		if (data.Macro().Snapshot().IsEditWindowChanging()) return;
		data.MacroWriter().SetEditWindowChanging(true);

		// The receiving UI thread adjusts the placement before activation.
		DWORD_PTR result{};
		::SendMessageTimeout(hwnd, MYWM_TAB_WINDOW_NOTIFY, TWNT_WNDPL_ADJUST,
			0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 10000, &result);
	}

	// 対象がdisableのときは最近のポップアップをフォアグラウンド化する
	const auto hwndActivate = ::IsWindowEnabled( hwnd )? hwnd: ::GetLastActivePopup( hwnd );
	if( ::IsIconic( hwnd ) ){
		::ShowWindow( hwnd, SW_RESTORE );
	}
	else if ( ::IsZoomed( hwnd ) ){
		::ShowWindow( hwnd, SW_MAXIMIZE );
	}
	else {
		::ShowWindow( hwnd, SW_SHOW );
	}
	::SetForegroundWindow( hwndActivate );
	::BringWindowToTop( hwndActivate );

	// A nested activation of a popup must not release the outer tab switch.
	if (adjust) data.MacroWriter().SetEditWindowChanging(false);
}

/*!
 * C++から扱いづらいWindows API関数のラッパーを定義する名前空間。
 *
 * 名前空間名は仮定義。
 * ・既存 ApiWrap とは別名にする
 * ・既存 cxx とカブるが、window 関連なので分けておく。
 *
 * 定義は関数名のアルファベット順、グループ化はしない。
 */
namespace apiwrap {

/*!
 * @brief ボタンにチェックを入れる
 *
 * チェックボタンまたはラジオボタンをチェック状態にする。
 * 
 * @note BS_AUTOCHECKBOX か BS_AUTORADIOBUTTON を付与しておくこと。
 */
void CheckDlgButton(cxx::WindowMessage::Handle hDlg, int nIDButton, bool bCheck)
{
	const auto uCheck = bCheck ? BST_CHECKED : BST_UNCHECKED;
	::CheckDlgButton(hDlg,nIDButton, uCheck);
}

/*!
 * @brief コントロールの有効／無効を切り替える
 */
bool EnableDlgItem(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, bool nEnable)
{
	bool ret = false;
	if (const auto hWndCtl = ::GetDlgItem(hWndDlg, nIDDlgItem)) {
		ret = ::EnableWindow(hWndCtl, nEnable);
	}
	return ret;
}

/*!
 * @brief ダイアログボックス項目のテキストを取得する
 */
static std::optional<int> DialogTextLength(cxx::WindowMessage::Handle dialog, int id)
{
	const auto item = ::GetDlgItem(dialog, id);
	if (!item) return std::nullopt;
	const auto length = cxx::WindowMessage::Send(item, WM_GETTEXTLENGTH);
	if (length < 0 || length >= (std::numeric_limits<int>::max)()) return std::nullopt;
	return static_cast<int>(length);
}

SGetTextResult GetDlgItemTextW(cxx::WindowMessage::Handle dialog, int id)
{
	const auto length = DialogTextLength(dialog, id);
	if (!length) return {};
	if (!*length) return SGetTextResult{ std::wstring{} };

	std::wstring buffer(static_cast<std::size_t>(*length) + 1, L'\0');
	const auto copied = ::GetDlgItemTextW(dialog, id, buffer.data(), *length + 1);
	if (copied > static_cast<UINT>(*length)) return {};
	buffer.resize(copied);
	return SGetTextResult{ std::move(buffer) };
}

SGetTextResult GetDlgItemTextW(cxx::WindowMessage::Handle dialog, int id, std::span<WCHAR> buffer)
{
	const auto length = DialogTextLength(dialog, id);
	if (!length) return {};
	if (!*length) return SGetTextResult{ std::wstring{} };
	if (std::ssize(buffer) <= *length) return {};
	const auto capacity = std::min<std::size_t>(buffer.size(), (std::numeric_limits<int>::max)());
	const auto copied = ::GetDlgItemTextW(dialog, id, buffer.data(), static_cast<int>(capacity));
	return SGetTextResult::Borrow(buffer, copied);
}

/*!
 * @brief トラックバーの現在位置を取得する
 */
WORD GetTrackBarPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem)
{
	return WORD(::SendDlgItemMessageW(hWndDlg, nIDDlgItem, TBM_GETPOS, 0L, 0L));
}

/*!
 * @brief アップダウンコントロールの現在位置を取得する
 */
int GetUpDownPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem)
{
	return int(::SendDlgItemMessageW(hWndDlg, nIDDlgItem, UDM_GETPOS, 0L, 0L));
}

/*!
 * @brief ボタンがチェックされているか調べる
 *
 * チェックボタンまたはラジオボタンのチェック状態を確認する
 *
 * @note BS_AUTOCHECKBOX か BS_AUTORADIOBUTTON を付与しておくこと。
 */
bool IsDlgButtonChecked(cxx::WindowMessage::Handle hDlg, int nIDButton)
{
	const auto uChecked = ::IsDlgButtonChecked(hDlg, nIDButton);
	return uChecked & BST_CHECKED;
}

/*!
 * @brief コントロールの有効かどうか調べる
 */
bool IsDlgItemEnabled(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem)
{
	bool ret = false;
	if (const auto hWndCtl = ::GetDlgItem(hWndDlg, nIDDlgItem)) {
		ret = ::IsWindowEnabled(hWndCtl);
	}
	return ret;
}

/*!
 * @brief ダイアログボックス項目のテキストを設定する
 */
bool SetDlgItemTextW(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, std::wstring_view text)
{
	// コントロールが存在しない場合は失敗とする
	if (!::GetDlgItem(hWndDlg, nIDDlgItem)) return false;

	// Win32 requires a terminator. The view may be a prefix of a longer string.
	const std::wstring terminated(text);
	return ::SetDlgItemTextW(hWndDlg, nIDDlgItem, terminated.c_str()) != FALSE;
}

/*!
 * @brief トラックバーの現在位置を変更する
 */
void SetTrackBarPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, WORD pos, bool bRedraw)
{
	::SendDlgItemMessageW(hWndDlg, nIDDlgItem, TBM_SETPOS, cxx::WindowMessage::ToWord(bRedraw), cxx::WindowMessage::ToLong(pos));
}

/*!
 * @brief アップダウンコントロールの現在位置を変更する
 */
void SetUpDownPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, WORD pos)
{
	::SendDlgItemMessageW(hWndDlg, nIDDlgItem, UDM_SETPOS, 0L, cxx::WindowMessage::ToLong(pos));
}

} // namespace apiwrap

/*!
 * @brief コントロールに設定されたフォントで初期化する
 */
CTextWidthCalc::CTextWidthCalc(cxx::WindowMessage::Handle hParent, int nID)
	: CTextWidthCalc(::GetDlgItem(hParent, nID))
{
}

/*!
 * @brief ウインドウに設定されたフォントで初期化する
 */
CTextWidthCalc::CTextWidthCalc(cxx::WindowMessage::Handle hWnd)
	: CTextWidthCalc(GetWindowFont(hWnd))
{
}

/*!
 * @brief 指定したフォントで初期化する
 */
CTextWidthCalc::CTextWidthCalc(HFONT font)
	: CTextWidthCalc(static_cast<HDC>(nullptr))
{
	if (LOGFONT lf{}; ::GetObjectW(font, sizeof(lf), &lf)) {
		hFont = ::CreateFontIndirectW(&lf);
	}
	hFontOld = ::SelectObject(GetDC(), hFont);
}

/*!
 * @brief 指定したデバイスコンテキストで初期化する
 *
 * @note フォント以外の設定を適用したい場合に使う。
 */
CTextWidthCalc::CTextWidthCalc(_In_opt_ HDC hdc)
	: hDC(::CreateCompatibleDC(hdc))
	, hFontOld(GetDC())
{
}

bool CTextWidthCalc::SetWidthIfMax([[maybe_unused]] int width)
{
	return SetWidthIfMax(0, INT_MIN);
}

bool CTextWidthCalc::SetWidthIfMax(int width, int extCx)
{
	if( INT_MIN == extCx ){
		extCx = nExt;
	}
	if( nCx < width + extCx ){
		nCx = width + extCx;
		return true;
	}
	return false;
}

bool CTextWidthCalc::SetTextWidthIfMax(LPCWSTR pszText)
{
	return SetTextWidthIfMax(pszText, INT_MIN);
}

bool CTextWidthCalc::SetTextWidthIfMax(LPCWSTR pszText, int extCx)
{
	if (SIZE size; ::GetTextExtentPoint32W(hDC, PSZ_ARGS(pszText), &size)) {
		return SetWidthIfMax(size.cx, extCx);
	}
	return false;
}

int CTextWidthCalc::GetTextWidth(LPCWSTR pszText) const
{
	if (SIZE size; ::GetTextExtentPoint32W(hDC, PSZ_ARGS(pszText), &size)) {
		return size.cx;
	}
	return 0;
}

int CTextWidthCalc::GetTextHeight() const
{
	TEXTMETRIC tm;
	::GetTextMetrics(hDC, &tm);
	return tm.tmHeight;
}

CFontAutoDeleter::CFontAutoDeleter(const Me& other)
{
	operator = (other);
}

CFontAutoDeleter& CFontAutoDeleter::operator = (const Me& other)
{
	if (this == &other) return *this;
	Clear();

	if (const auto& hFont = other.m_hFont) {
		if (LOGFONT lf = {};
			::GetObjectW(hFont, sizeof(lf), &lf)) {
			m_hFont = ::CreateFontIndirectW(&lf);
		}
	}

	return *this;
}

CFontAutoDeleter::CFontAutoDeleter(Me&& other) noexcept
{
	operator = (std::move(other));
}

CFontAutoDeleter& CFontAutoDeleter::operator = (Me&& other) noexcept
{
	Clear();

	m_hFont = other.m_hFont.release();

	return *this;
}

CFontAutoDeleter::~CFontAutoDeleter() noexcept
{
	Clear();
}

void CFontAutoDeleter::Clear() noexcept
{
	m_hFont = nullptr;
}

void CFontAutoDeleter::Adopt(HFONT font) noexcept
{
	if (font != m_hFont.get()) m_hFont = font;
}

/*! ウィンドウのリリース(WM_DESTROY用)
*/
void CFontAutoDeleter::ReleaseOnDestroy()
{
	Clear();
}

/*!
	システムフォントに準拠したフォントを取得
	@param[in]	nLogicalHeight	フォント高さ(論理単位)
	@return		フォントハンドル(破棄禁止)
*/
HFONT GetSystemBasedFont( LONG nLogicalHeight )
{
	// キー:文字列化したLOGFONT
	static std::map<std::wstring, HFONT> fontStock;

	NONCLIENTMETRICS metrics = { CCSIZEOF_STRUCT( NONCLIENTMETRICS, lfMessageFont ) };
	if( !SystemParametersInfo( SPI_GETNONCLIENTMETRICS, 0, &metrics, 0 ) ) {
		return nullptr;
	}
	LOGFONT lfFont = metrics.lfMessageFont;
	lfFont.lfHeight = nLogicalHeight;

	std::wostringstream key;
	key << lfFont.lfHeight << " "
		<< lfFont.lfWidth << " "
		<< lfFont.lfEscapement << " "
		<< lfFont.lfOrientation << " "
		<< lfFont.lfWeight << " "
		<< lfFont.lfItalic << " "
		<< lfFont.lfUnderline << " "
		<< lfFont.lfStrikeOut << " "
		<< lfFont.lfCharSet << " "
		<< lfFont.lfOutPrecision << " "
		<< lfFont.lfClipPrecision << " "
		<< lfFont.lfQuality << " "
		<< lfFont.lfPitchAndFamily << " "
		<< lfFont.lfFaceName;
	auto found = fontStock.find( key.str() );
	if( found != fontStock.end() ) {
		return found->second;
	}

	HFONT hFont = CreateFontIndirect( &lfFont );
	if( hFont != nullptr ) {
		fontStock[key.str()] = hFont;
	}

	return hFont;
}

/*!
	SetFontRecursiveで使用するコールバック関数
	@param[in]	hwnd	設定先のウィンドウハンドル
	@param[in]	hFont	フォントハンドル
*/
BOOL CALLBACK SetFontRecursiveProc( cxx::WindowMessage::Handle hwnd, cxx::WindowMessage::Long hFont )
{
	// EnumChildWindows already enumerates descendants at every depth.
	cxx::WindowMessage::Send<void>(hwnd, WM_SETFONT, hFont, FALSE);
	return TRUE;
}

/*!
	指定したウィンドウおよびその子孫にフォントを設定
	@param[in]	hwnd	設定先のウィンドウハンドル
	@param[in]	hFont	フォントハンドル
*/
void SetFontRecursive( cxx::WindowMessage::Handle hwnd, HFONT hFont )
{
	if (!hwnd) return;
	cxx::WindowMessage::Send<void>(hwnd, WM_SETFONT, hFont, FALSE);
	::EnumChildWindows(hwnd, SetFontRecursiveProc, cxx::WindowMessage::ToLong(hFont));
}

/*!
	ダイアログボックス用のフォントを設定
	@param[in]	hwnd		設定対象ダイアログボックスのウィンドウハンドル
	@param[in]	force		強制設定有無(TRUE:必ず設定 FALSE:日本語の場合は設定しそれ以外では設定しない)
	@return		ダイアログボックスに設定されたフォントハンドル(破棄禁止)
*/
HFONT UpdateDialogFont( cxx::WindowMessage::Handle hwnd, BOOL force )
{
	auto hFontDialog = cxx::WindowMessage::Send<HFONT>(hwnd, WM_GETFONT);

	if( !force && wcsncmp_literal( CSelectLang::getDefaultLangString(), _T("Japanese") ) != 0 ){
		return hFontDialog;
	}

	// 現在設定済みフォントと同じ高さのシステムフォント風フォントを得て再設定
	LOGFONT lfDialog = {};
	GetObject( hFontDialog, sizeof( lfDialog ), &lfDialog );
	HFONT hFontSystemBased = GetSystemBasedFont( lfDialog.lfHeight );
	if( hFontSystemBased != nullptr ){
		SetFontRecursive( hwnd, hFontSystemBased );
		hFontDialog = hFontSystemBased;
	}

	return hFontDialog;
}

/*!
	アクセントカラーを取得
	@param[out]	pColorOut	アクセントカラーを格納(nullptr許容)
	@retval		true		取得成功
	@retval		false		取得失敗
*/
bool GetSystemAccentColor( COLORREF* pColorOut )
{
	DWORD dwArgb = 0;
	BOOL bOpaque = FALSE;
	bool bResult = FALSE;
	if( SUCCEEDED( ::DwmGetColorizationColor( &dwArgb, &bOpaque ) ) ){
		if( pColorOut != nullptr ){
			*pColorOut = RGB( (dwArgb >> 16) & 0xFFU, (dwArgb >> 8) & 0xFFU, dwArgb & 0xFFU );
		}
		bResult = TRUE;
	}
	return bResult;
}
