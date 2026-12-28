/*!	@file
	@brief バージョン情報ダイアログ

	@author Norio Nakatani
	@date	1998/3/13 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, genta, jepro
	Copyright (C) 2001, genta, jepro
	Copyright (C) 2002, MIK, genta, aroka
	Copyright (C) 2003, Moca
	Copyright (C) 2004, Moca
	Copyright (C) 2005, genta
	Copyright (C) 2006, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "dlg/CDlgAbout.h"
#include "cxx/WindowMessage.hpp"
#include <CommCtrl.h>
#include "uiparts/HandCursor.h"
#include "util/file.h"
#include "util/module.h"
#include "util/os.h"
#include "util/shell.h"
#include "util/window.h"
#include "sakura_rc.h" // 2002/2/10 aroka 復帰
#include "version.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "apiwrap/DarkMode.h"
#include "CSelectLang.h"
#include "sakura.hh"
#include "config/app_constants.h"
#include "config/system_constants.h"
#include "theme/CThemeService.h"

// バージョン情報 CDlgAbout.cpp	//@@@ 2002.01.07 add start MIK
const DWORD p_helpids[] = {	//12900
	IDOK,					HIDOK_ABOUT,
	IDC_EDIT_ABOUT,			HIDC_ABOUT_EDIT_ABOUT,
//	IDC_STATIC_URL_UR,		12970,
//	IDC_STATIC_URL_ORG,		12971,
//	IDC_STATIC_UPDATE,		12972,
//	IDC_STATIC_VER,			12973,
//	IDC_STATIC,				-1,
	0, 0
};	//@@@ 2002.01.07 add end MIK

//	From Here Feb. 7, 2002 genta
// 2006.01.17 Moca COMPILER_VERを追加
// 2010.04.15 Moca icc/dmcを追加しCPUを分離
#if defined(_M_AMD64)
#  define TARGET_M_SUFFIX "_A64"
#else
#  define TARGET_M_SUFFIX ""
#endif

#if defined(__BORLANDC__)
// borland c++
// http://docwiki.embarcadero.com/RADStudio/Rio/en/Predefined_Macros
// http://docwiki.embarcadero.com/RADStudio/Rio/en/Predefined_Macros#C.2B.2B_Compiler_Versions_in_Predefined_Macros
#  define COMPILER_TYPE "B"
#  define COMPILER_VER  __BORLANDC__ 
#elif defined(__GNUG__)
// __GNUG__ = (__GNUC__ && __cplusplus)
// GNU C++
// https://gcc.gnu.org/onlinedocs/cpp/Common-Predefined-Macros.html
#  define COMPILER_TYPE "G"
#  define COMPILER_VER (__GNUC__ * 10000 + __GNUC_MINOR__  * 100 + __GNUC_PATCHLEVEL__)
#elif defined(__INTEL_COMPILER)
// Intel Compiler
// https://software.intel.com/en-us/cpp-compiler-developer-guide-and-reference-additional-predefined-macros
#  define COMPILER_TYPE "I"
#  define COMPILER_VER __INTEL_COMPILER
#elif defined(__DMC__)
// Digital Mars C/C++
// https://digitalmars.com/ctg/predefined.html
#  define COMPILER_TYPE "D"
#  define COMPILER_VER __DMC__
#elif defined(_MSC_VER)
// https://docs.microsoft.com/en-us/cpp/preprocessor/predefined-macros?view=vs-2019
#  define COMPILER_TYPE "V"
#  define COMPILER_VER _MSC_VER
#else
// unknown
#  define COMPILER_TYPE "U"
#  define COMPILER_VER 0
#endif
//	To Here Feb. 7, 2002 genta

#define TARGET_STRING_MODEL "WP"

#ifdef _DEBUG
	#define TARGET_DEBUG_MODE "D"
#else
	#define TARGET_DEBUG_MODE "R"
#endif

#if defined(CI_BUILD_URL)
#pragma message("CI_BUILD_URL: " CI_BUILD_URL)
#endif
#if defined(CI_BUILD_NUMBER_LABEL)
#pragma message("CI_BUILD_NUMBER_LABEL: " CI_BUILD_NUMBER_LABEL)
#endif

namespace {
	HFONT CreateAboutFont( const CDialog& dialog, int pointSize, int weight )
	{
		const auto hwnd = dialog.GetHwnd();
		const auto baseFont = cxx::WindowMessage::Send<HFONT>(hwnd, WM_GETFONT);
		LOGFONTW font{};
		if( ::GetObjectW( baseFont, sizeof( font ), &font ) == 0 ) return nullptr;
		const UINT dpi = ::GetDpiForWindow( hwnd );
		font.lfHeight = -::MulDiv( pointSize, dpi == 0 ? 96 : dpi, 72 );
		font.lfWidth = 0;
		font.lfWeight = weight;
		return ::CreateFontIndirectW( &font );
	}

	void CompactAboutFooter( const CDialog& dialog )
	{
		const auto hwnd = dialog.GetHwnd();
		const int omittedRows =
			(::GetDlgItem( hwnd, IDC_STATIC_GIT_CAPTION ) == nullptr ? 1 : 0) +
			(::GetDlgItem( hwnd, IDC_STATIC_URL_CI_BUILD_CAPTION ) == nullptr ? 1 : 0) +
			(::GetDlgItem( hwnd, IDC_STATIC_URL_GITHUB_CAPTION ) == nullptr ? 1 : 0);
		if( omittedRows == 0 ) return;

		RECT units{ 0, 0, 0, 14 * omittedRows };
		if( !::MapDialogRect( hwnd, &units ) ) return;
		const int delta = units.bottom;
		RECT bounds{};
		if( !::GetWindowRect( hwnd, &bounds ) ) return;
		constexpr int footerIds[]{ IDC_STATIC_ABOUT_AUTHOR, IDC_STATIC_ABOUT_FORK_COPYRIGHT,
			IDC_STATIC_ABOUT_COPYRIGHT,
			IDC_STATIC_ABOUT_TRANSLATION, IDC_BUTTON_COPY, IDOK };
		RECT positions[std::size( footerIds )]{};
		for( size_t index = 0; index < std::size( footerIds ); ++index ){
			const auto child = ::GetDlgItem( hwnd, footerIds[index] );
			if( child == nullptr || !::GetWindowRect( child, &positions[index] ) ) return;
			::MapWindowPoints( nullptr, hwnd, reinterpret_cast<POINT*>( &positions[index] ), 2 );
		}

		for( size_t index = 0; index < std::size( footerIds ); ++index ){
			const RECT& position = positions[index];
			if( !::SetWindowPos( ::GetDlgItem( hwnd, footerIds[index] ), nullptr, position.left, position.top - delta, 0, 0,
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE ) ){
				for( size_t previous = 0; previous < index; ++previous ){
					::SetWindowPos( ::GetDlgItem( hwnd, footerIds[previous] ), nullptr, positions[previous].left, positions[previous].top,
						0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE );
				}
				return;
			}
		}
		if( ::SetWindowPos( hwnd, nullptr, bounds.left, bounds.top + delta / 2,
			bounds.right - bounds.left, bounds.bottom - bounds.top - delta,
			SWP_NOZORDER | SWP_NOACTIVATE ) ) return;
		for( size_t index = 0; index < std::size( footerIds ); ++index ){
			::SetWindowPos( ::GetDlgItem( hwnd, footerIds[index] ), nullptr, positions[index].left, positions[index].top,
				0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE );
		}
	}
}

/* モーダルダイアログの表示 */
int CDlgAbout::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent)
{
	if (GetHwnd() || (parent && !::IsWindow(parent))) return -1;
	return static_cast<int>(CDialog::DoModal(instance, parent, IDD_ABOUT));
}

/*! 初期化処理
	@date 2008.05.05 novice GetModuleHandle(NULL)→NULLに変更
	@date 2011.04.10 nasukoji	各国語メッセージリソース対応
	@date 2013.04.07 novice svn revision 情報追加
*/
BOOL CDlgAbout::OnInitDialog()
{
	WCHAR			szFile[_MAX_PATH];

	/* この実行ファイルの情報 */
	::GetModuleFileName( nullptr, szFile, int(std::size(szFile)) );
	
	/* バージョン情報 */
	//	Nov. 6, 2000 genta	Unofficial Releaseのバージョンとして設定
	//	Jun. 8, 2001 genta	GPL化に伴い、OfficialなReleaseとしての道を歩み始める
	//	Feb. 7, 2002 genta コンパイラ情報追加
	//	2004.05.13 Moca バージョン番号は、プロセスごとに取得する
	//	2010.04.15 Moca コンパイラ情報を分離/WINヘッダー,N_SHAREDATA_VERSION追加

	CNativeW cmemMsg;
	CNativeW buildSummary;

	// 1行目
	// バージョン情報
	DWORD dwVersionMS, dwVersionLS;
	GetAppVersionInfo( nullptr, VS_VERSION_INFO, &dwVersionMS, &dwVersionLS );
	
	// Pass build metadata as text, including any percent signs in a URL.
	cmemMsg.AppendStringF(
		L"%ls Ver. %d.%d.%d.%d %ls%ls\r\n",
		LS(STR_GSTR_APPNAME),
		HIWORD(dwVersionMS), LOWORD(dwVersionMS), HIWORD(dwVersionLS), LOWORD(dwVersionLS), // e.g. {2, 3, 2, 0}
		LTEXT(BUILD_ENV_NAME), LTEXT(VERSION_HASH)
	);

	// 2行目
#ifdef GIT_COMMIT_HASH
	cmemMsg.AppendStringF( L"(GitHash %ls)\r\n", LTEXT(GIT_COMMIT_HASH) );
	buildSummary.AppendStringF( L"Git: %ls\r\n", LTEXT(GIT_COMMIT_HASH) );
#endif

	// 3行目
#ifdef GIT_REMOTE_ORIGIN_URL
	cmemMsg.AppendStringF( L"(GitURL %ls)\r\n", LTEXT(GIT_REMOTE_ORIGIN_URL) );
#endif

	// 段落区切り
	cmemMsg.AppendString( L"\r\n" );

	// コンパイル情報
	CNativeW compileLine;
	compileLine.AppendStringF(
		L"Compiler: %ls%ls%d %ls%ls WIN%03x/I%03x/N%03x\r\n",
		LTEXT(COMPILER_TYPE), LTEXT(TARGET_M_SUFFIX), COMPILER_VER,
		LTEXT(TARGET_STRING_MODEL), LTEXT(TARGET_DEBUG_MODE), WINVER, _WIN32_IE, _WIN32_WINNT
	);
	cmemMsg.AppendString( compileLine.GetStringPtr() );
	buildSummary.AppendString( compileLine.GetStringPtr() );

	// 更新日情報
	//	Oct. 22, 2005 genta タイムスタンプ取得の共通関数利用
	CFileTime cFileTime;
	GetLastWriteTimestamp( szFile, &cFileTime );
	const auto modified = cFileTime.GetSYSTEMTIME();
	CNativeW modifiedLine;
	modifiedLine.AppendStringF(
		L"Modified: %d/%d/%d %02d:%02d:%02d\r\n",
		modified.wYear,
		modified.wMonth,
		modified.wDay,
		modified.wHour,
		modified.wMinute,
		modified.wSecond
	);
	cmemMsg.AppendString( modifiedLine.GetStringPtr() );
	buildSummary.AppendString( modifiedLine.GetStringPtr() );

	// パッチの情報をコンパイル時に渡せるようにする
#ifdef SKR_PATCH_INFO
	cmemMsg.AppendString( L"      " );
	const WCHAR szPatchInfo[] = SKR_PATCH_INFO;
	constexpr auto patchInfoLen = std::size(szPatchInfo) - 1;
	cmemMsg.AppendString( szPatchInfo, t_min(80, patchInfoLen) );
	buildSummary.AppendString( szPatchInfo, t_min(80, patchInfoLen) );
#endif
	cmemMsg.AppendString( L"\r\n");

	m_fullVersionInfo = cmemMsg.GetStringPtr();
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_VER, buildSummary.GetStringPtr() );

	//	From Here Jun. 8, 2001 genta
	//	Edit Boxにメッセージを追加する．
	// 2011.06.01 nasukoji	各国語メッセージリソース対応
	LPCWSTR pszDesc = LS( IDS_ABOUT_DESCRIPTION );
	WCHAR szMsg[2048];
	if( pszDesc[0] != '\0' ) {
		wcsncpy_s(szMsg, pszDesc, _TRUNCATE);
		ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_ABOUT, szMsg );
	}
	//	To Here Jun. 8, 2001 genta

	//	From Here Dec. 2, 2002 genta
	//	アイコンをカスタマイズアイコンに合わせる
	HICON hIcon = GetAppIcon( m_hInstance, ICON_DEFAULT_APP, FN_APP_ICON, false );
	const auto hIconWnd = GetItemHwnd( IDC_STATIC_MYICON );
	
	if( hIconWnd != nullptr && hIcon != nullptr ){
		ApiWrap::StCtl_SetIcon( hIconWnd, hIcon );
	}
	//	To Here Dec. 2, 2002 genta

	/* 基底クラスメンバ */
	(void)CDialog::OnInitDialog();

	::SetDlgItemTextW( GetHwnd(), IDC_STATIC_ABOUT_NAME, GetAppName() );
#ifdef _WIN64
	constexpr wchar_t architecture[] = L"x64";
#else
	constexpr wchar_t architecture[] = L"x86";
#endif
#ifdef _DEBUG
	constexpr wchar_t configuration[] = L"Debug";
#else
	constexpr wchar_t configuration[] = L"Release";
#endif
	WCHAR versionText[96]{};
	swprintf_s( versionText, L"%u.%u.%u.%u  |  %ls  |  %ls",
		HIWORD( dwVersionMS ), LOWORD( dwVersionMS ), HIWORD( dwVersionLS ), LOWORD( dwVersionLS ),
		architecture, configuration );
	::SetDlgItemTextW( GetHwnd(), IDC_STATIC_ABOUT_VERSION, versionText );

	m_headingFont.reset(CreateAboutFont(*this, 14, FW_SEMIBOLD));
	m_sectionFont.reset(CreateAboutFont(*this, 9, FW_SEMIBOLD));
	if (m_headingFont) {
		SetWindowFont(GetItemHwnd(IDC_STATIC_ABOUT_NAME), m_headingFont.get(), TRUE);
	}
	if (m_sectionFont) {
		SetWindowFont(GetItemHwnd(IDC_STATIC_ABOUT_BUILD_HEADING), m_sectionFont.get(), TRUE);
		SetWindowFont(GetItemHwnd(IDC_STATIC_ABOUT_LINKS_HEADING), m_sectionFont.get(), TRUE);
	}
	CompactAboutFooter( *this );

	// URLウィンドウをサブクラス化する
	m_UrlUrWnd.Attach(*this, IDC_STATIC_URL_UR);
#ifdef GIT_REMOTE_ORIGIN_URL
	m_UrlGitWnd.Attach(*this, IDC_STATIC_URL_GIT);
#endif
#ifdef CI_BUILD_NUMBER_LABEL
	m_UrlBuildLinkWnd.Attach(*this, IDC_STATIC_URL_CI_BUILD);
#endif
#if defined( GITHUB_COMMIT_URL )
	m_UrlGitHubCommitWnd.Attach(*this, IDC_STATIC_URL_GITHUB_COMMIT);
#endif
#if defined( GITHUB_PR_HEAD_URL )
	m_UrlGitHubPRWnd.Attach(*this, IDC_STATIC_URL_GITHUB_PR);
#endif

	//	Oct. 22, 2005 genta 原作者ホームページが無くなったので削除
	//m_UrlOrgWnd.SubclassWindow( GetItemHwnd(IDC_STATIC_URL_ORG ) );

	/* デフォルトでは一番最初のタブオーダーの要素になるので明示的に OK ボタンにフォーカスを合わせる */
	::SetFocus(GetItemHwnd(IDOK));

	/*
		SetFocus() の効果を有効にするために FALSE を返す
		参考: https://msdn.microsoft.com/ja-jp/library/fwz35s59.aspx
	*/
	return FALSE;
}

BOOL CDlgAbout::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_COPY:
		SetClipboardText( GetHwnd(), m_fullVersionInfo.c_str(), static_cast<int>( m_fullVersionInfo.size() ) );
		return TRUE;
	default:
		break;
	}
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgAbout::OnStnClicked( int wID )
{
	switch( wID ){
	//	2006.07.27 genta 原作者連絡先のボタンを削除 (ヘルプから削除されているため)
	case IDC_STATIC_URL_UR:
	case IDC_STATIC_URL_GIT:
//	case IDC_STATIC_URL_ORG:	del 2008/7/4 Uchi
		//	Web Browserの起動
		{
			WCHAR buf[512];
			::GetWindowText( GetItemHwnd( wID ), buf, int(std::size(buf)) );
			::ShellExecute( GetHwnd(), nullptr, buf, nullptr, nullptr, SW_SHOWNORMAL );
			return TRUE;
		}
	case IDC_STATIC_URL_CI_BUILD:
		{
#if defined(CI_BUILD_URL)
			::ShellExecute(GetHwnd(), nullptr, _T(CI_BUILD_URL), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(GIT_REMOTE_ORIGIN_URL)
			::ShellExecute(GetHwnd(), nullptr, _T(GIT_REMOTE_ORIGIN_URL), nullptr, nullptr, SW_SHOWNORMAL);
#endif
			return TRUE;
		}
	case IDC_STATIC_URL_GITHUB_COMMIT:
#if defined(GITHUB_COMMIT_URL)
		::ShellExecute(GetHwnd(), nullptr, _T(GITHUB_COMMIT_URL), nullptr, nullptr, SW_SHOWNORMAL);
#endif
		return TRUE;
	case IDC_STATIC_URL_GITHUB_PR:
#if defined(GITHUB_PR_HEAD_URL)
		::ShellExecute(GetHwnd(), nullptr, _T(GITHUB_PR_HEAD_URL), nullptr, nullptr, SW_SHOWNORMAL);
#endif
		return TRUE;
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnStnClicked( wID );
}

//@@@ 2002.01.18 add start
LPVOID CDlgAbout::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}

void CDlgAbout::Link::Attach(const CDlgAbout& dialog, int id)
{
	const auto control = ::GetDlgItem(dialog.GetHwnd(), id);
	if (!control || !::SetWindowSubclass(control, Proc, id, reinterpret_cast<DWORD_PTR>(this))) return;

	// Keep the original font if the control has no usable font or GDI
	// cannot allocate its underlined variant.
	LOGFONTW font{};
	const auto base = cxx::WindowMessage::Send<HFONT>(control, WM_GETFONT);
	if (base && ::GetObjectW(base, sizeof(font), &font)) {
		font.lfUnderline = TRUE;
		m_font.reset(::CreateFontIndirectW(&font));
		if (m_font) cxx::WindowMessage::Send(control, WM_SETFONT, m_font.get(), FALSE);
	}

	std::wstring text;
	if (ApiWrap::Wnd_GetText(control, text)) SizeToText(control, text.c_str());
}

LRESULT CALLBACK CDlgAbout::Link::Proc(cxx::WindowMessage::Handle control, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR id, DWORD_PTR context)
{
	auto& link = *reinterpret_cast<Link*>(context);
	switch (message) {
	case WM_SETCURSOR:
		SetHandCursor();
		return 0;
	case WM_LBUTTONDOWN:
		cxx::WindowMessage::Send(::GetParent(control), WM_NEXTDLGCTL, control, TRUE);
		break;
	case WM_SETFOCUS:
	case WM_KILLFOCUS:
		::InvalidateRect(control, nullptr, TRUE);
		::UpdateWindow(control);
		break;
	case WM_GETDLGCODE:
		return DLGC_DEFPUSHBUTTON | DLGC_WANTARROWS;
	case WM_MOUSEMOVE:
		if (!link.m_highlighted) {
			TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, control, 0 };
			if (::TrackMouseEvent(&tracking)) {
				link.m_highlighted = true;
				::InvalidateRect(control, nullptr, TRUE);
			}
		}
		break;
	case WM_MOUSELEAVE:
		link.m_highlighted = false;
		::InvalidateRect(control, nullptr, TRUE);
		break;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const auto dc = ::BeginPaint(control, &paint);
		if (!dc) return 0;
		RECT bounds{};
		::GetClientRect(control, &bounds);
		WCHAR text[512]{};
		const auto length = ::GetWindowTextW(control, text, static_cast<int>(std::size(text)));
		const auto font = cxx::WindowMessage::Send<HFONT>(control, WM_GETFONT);
		const auto old = font ? ::SelectObject(dc, font) : nullptr;
		::SetBkMode(dc, TRANSPARENT);
		const auto mode = IsDarkModeActive() ? theme::ThemeMode::Dark : theme::ThemeMode::Light;
		const auto palette = theme::CThemeService::EffectivePalette(mode);
		const auto role = link.m_highlighted ? theme::ColorRole::ButtonHoverBackground : theme::ColorRole::Accent;
		::SetTextColor(dc, palette.Color(role).ToColorRef());
		::TextOutW(dc, ::DpiScaleX(2), 0, text, length);
		if (old) ::SelectObject(dc, old);
		if (::GetFocus() == control) ::DrawFocusRect(dc, &bounds);
		::EndPaint(control, &paint);
		return 0;
	}
	case WM_ERASEBKGND: {
		const auto dc = reinterpret_cast<HDC>(word);
		RECT bounds{};
		const auto background = cxx::WindowMessage::Send<HBRUSH>(
			::GetParent(control), WM_CTLCOLORSTATIC, dc, control);
		if (background && ::GetClientRect(control, &bounds) && ::FillRect(dc, &bounds, background)) return 1;
		break;
	}
	case WM_NCDESTROY: {
		::RemoveWindowSubclass(control, Proc, id);
		const auto result = ::DefSubclassProc(control, message, word, param);
		link.m_font.reset(nullptr);
		link.m_highlighted = false;
		return result;
	}
	case WM_SETTEXT: {
		const auto result = ::DefSubclassProc(control, message, word, param);
		if (result) SizeToText(control, reinterpret_cast<const wchar_t*>(param));
		return result;
	}
	}
	return ::DefSubclassProc(control, message, word, param);
}

void CDlgAbout::Link::SizeToText(cxx::WindowMessage::Handle control, const wchar_t* text)
{
	if (!text || !*text) return;
	cxx::ResourceHolder<&::ReleaseDC> dc(control);
	dc.reset(::GetDC(control));
	if (!dc) return;
	const auto font = cxx::WindowMessage::Send<HFONT>(control, WM_GETFONT);
	const auto old = font ? ::SelectObject(dc.get(), font) : nullptr;
	RECT bounds{};
	const auto measured = ::DrawTextW(dc.get(), text, -1, &bounds, DT_CALCRECT);
	if (old) ::SelectObject(dc.get(), old);
	if (!measured) return;
	const int width = bounds.right - bounds.left + 2 * ::GetSystemMetrics(SM_CXEDGE);
	const int height = bounds.bottom - bounds.top + 2 * ::GetSystemMetrics(SM_CYEDGE);
	::SetWindowPos(control, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}
