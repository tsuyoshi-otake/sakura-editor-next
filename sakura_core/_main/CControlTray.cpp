/*!	@file
	@brief 常駐部
	
	タスクトレイアイコンの管理，タスクトレイメニューのアクション，
	MRU、キー割り当て、共通設定、編集ウィンドウの管理など

	@author Norio Nakatani
	@date 1998/05/13 新規作成
	@date 2001/06/03 N.Nakatani grep単語単位で検索を実装するときのためにコマンドラインオプションの処理追加
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro, genta
	Copyright (C) 2001, Stonee, jepro, genta, aroka, hor, YAZAKI
	Copyright (C) 2002, MIK, Moca, genta, YAZAKI, towest
	Copyright (C) 2003, MIK, Moca, KEITA, genta, aroka
	Copyright (C) 2004, Moca
	Copyright (C) 2005, genta
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2008, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "platform/process/ChildProcessLaunch.h"
#include <HtmlHelp.h>
#include "CControlTray.h"
#include "ProjectWindowLaunch.h"
#include "_main/FailedEditorProcessShutdown.h"
#include "env/CPropertyManager.h"
#include "typeprop/CDlgTypeList.h"
#include "debug/CRunningTimer.h"
#include "debug/StartupTrace.h"
#include "dlg/CDlgOpenFile.h"
#include "dlg/CDlgAbout.h"		//Nov. 21, 2000 JEPROtest
#include "dlg/CDlgFavorite.h"
#include "dlg/CDlgWindowList.h"
#include "plugin/CPluginManager.h"
#include "plugin/CJackManager.h"
#include "io/CTextStream.h"
#include "util/module.h"
#include "util/shell.h"
#include "util/window.h"
#include "util/string_ex.h"
#include "util/string_ex2.h"
#include "env/CShareData.h"
#include "env/DLLSHAREDATA.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include <bit>
#include <cstdlib>
#include <stdexcept>
#include "env/CShareData_IO.h"
#include "env/CSakuraEnvironment.h"
#include "env/CHelpManager.h"
#include "doc/CDocListener.h" // SLoadInfo,EditInfo
#include "recent/CMRUFile.h"
#include "recent/CMRUFolder.h"
#include "_main/CCommandLine.h"
#include "grep/CGrepEnumKeys.h"
#include "apiwrap/StdApi.h"
#include "sakura_rc.h"
#include "config/system_constants.h"
#include "config/app_constants.h"
#include "apiwrap/DarkMode.h"

#define ID_HOTKEY_TRAYMENU	0x1234

#define IDT_EDITCHECK 2
// 3秒
#define IDT_EDITCHECK_INTERVAL 3000
/////////////////////////////////////////////////////////////////////////

namespace cxx {

/*!
 * @brief トップレベルウインドウを検索する
 */
cxx::WindowMessage::Handle FindWindowW(std::wstring_view className, const std::optional<std::wstring>& optWindowName = std::nullopt)
{
	return ::FindWindowW(std::data(std::wstring(className)), optWindowName.has_value() ? std::data(*optWindowName) : nullptr);
}

} // namespace cxx

template <class T>
concept PszRange =
	std::ranges::range<T> &&
	std::convertible_to<
		std::ranges::range_reference_t<T>,
		LPCWSTR>;

template <PszRange T>
void SelectOpenFileFromFolder(
	cxx::WindowMessage::Handle hWnd,
	std::wstring_view defaultPath,
	T vMRU,
	T vOPENFOLDER,
	bool bNewWindow
)
{
	const HINSTANCE unusedArg1 = G_AppInstance();	// 不要な引数。（いずれ削除する）

	// ファイルオープンダイアログの初期化
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = L"";
	sLoadInfo.eCharCode = CODE_AUTODETECT;	// 文字コード自動判別
	sLoadInfo.bViewMode = false;

	CDlgOpenFile cDlgOpenFile;
	cDlgOpenFile.Create(
		nullptr,
		L"*.*",
		std::data(defaultPath),
		vMRU,
		vOPENFOLDER
	);

	// ファイルオープンダイアログの表示
	std::vector<std::wstring> files;
	if (!cDlgOpenFile.DoModalOpenDlg(&sLoadInfo, &files)) {
		return;
	}

	// 新たな編集ウィンドウを起動
	for (const auto& file : files) {
		sLoadInfo.cFilePath = std::data(file);

		CControlTray::OpenNewEditor(unusedArg1, hWnd, sLoadInfo, nullptr, true, nullptr, bNewWindow);
	}
}

//Stonee, 2001/03/21
//Stonee, 2001/07/01  多重起動された場合は前回のダイアログを前面に出すようにした。
void CControlTray::DoGrep()
{
	m_cDlgGrep.m_bEnableThisText = false;

	//Stonee, 2001/06/30
	//前回のダイアログがあれば前面に (suggested by genta)
	if ( ::IsWindow(m_cDlgGrep.GetHwnd()) ){
		::OpenIcon(m_cDlgGrep.GetHwnd());
		::BringWindowToTop(m_cDlgGrep.GetHwnd());
		return;
	}

	if( 0 < m_pShareData->SearchHistory().m_aSearchKeys.size()
		&& m_nCurSearchKeySequence < m_pShareData->CommonSettings().m_sSearch.m_nSearchKeySequence ){
		m_cDlgGrep.m_strText = m_pShareData->SearchHistory().m_aSearchKeys[0];
	}
	if( 0 < m_pShareData->SearchHistory().m_aGrepFiles.size() ){
		m_cDlgGrep.m_szFile = m_pShareData->SearchHistory().m_aGrepFiles[0];		/* 検索ファイル */
	}
	if( 0 < m_pShareData->SearchHistory().m_aGrepFolders.size() ){
		m_cDlgGrep.m_szFolder = m_pShareData->SearchHistory().m_aGrepFolders[0];	/* 検索フォルダー */
	}
	if (0 < m_pShareData->SearchHistory().m_aExcludeFiles.size()) {
		m_cDlgGrep.m_szExcludeFile = m_pShareData->SearchHistory().m_aExcludeFiles[0];	/* 除外ファイル */
	}
	if (0 < m_pShareData->SearchHistory().m_aExcludeFolders.size()) {
		m_cDlgGrep.m_szExcludeFolder = m_pShareData->SearchHistory().m_aExcludeFolders[0];	/* 除外フォルダー */
	}

	/* Grepダイアログの表示 */
	if (const auto nRet = m_cDlgGrep.DoModal(m_hInstance, nullptr, L"");
		!nRet) {
		return;
	}

	m_nCurSearchKeySequence = m_pShareData->CommonSettings().m_sSearch.m_nSearchKeySequence;
	DoGrepCreateWindow(m_hInstance, GetTrayHwnd(), m_cDlgGrep);
}

void CControlTray::DoGrepCreateWindow(HINSTANCE hinst, cxx::WindowMessage::Handle msgParent, CDlgGrep& cDlgGrep)
{
	/*======= Grepの実行 =============*/
	/* Grep結果ウィンドウの表示 */

	CNativeW		cmWork1;
	CNativeW		cmWork2;
	CNativeW		cmWork3;

	cmWork1.SetString( cDlgGrep.m_strText.c_str() );
	cmWork2 = cDlgGrep.GetPackedGFileString();
	cmWork3.SetString( cDlgGrep.m_szFolder );

	cmWork1.Replace( L"\"", L"\"\"" );
	cmWork2.Replace( L"\"", L"\"\"" );
	cmWork3.Replace( L"\"", L"\"\"" );

	// -GREPMODE -GKEY="1" -GFILE="*.*;*.c;*.h" -GFOLDER="c:\" -GCODE=0 -GOPT=S
	CNativeW cCmdLine;
	WCHAR szTemp[20];

	cCmdLine.AppendString(L"-GREPMODE -GKEY=\"");
	cCmdLine.AppendString(cmWork1.GetStringPtr());
	cCmdLine.AppendString(L"\" -GFILE=\"");
	cCmdLine.AppendString(cmWork2.GetStringPtr());
	cCmdLine.AppendString(L"\" -GFOLDER=\"");
	cCmdLine.AppendString(cmWork3.GetStringPtr());
	cCmdLine.AppendString(L"\" -GCODE=");
	auto_sprintf( szTemp, L"%d", cDlgGrep.m_nGrepCharSet );
	cCmdLine.AppendString(szTemp);

	//GOPTオプション
	WCHAR pOpt[64] = L"";
	if( cDlgGrep.m_bSubFolder					)wcscat( pOpt, L"S" );	// サブフォルダーからも検索する
	if( cDlgGrep.m_sSearchOption.MatchCase()		)wcscat( pOpt, L"L" );	// 英大文字と英小文字を区別する
	if( cDlgGrep.m_sSearchOption.UsesRegex()	)wcscat( pOpt, L"R" );	// 正規表現
	if( cDlgGrep.m_nGrepOutputLineType == 1     )wcscat( pOpt, L"P" );	// 行を出力する
	if( cDlgGrep.m_nGrepOutputLineType == 2     )wcscat( pOpt, L"N" );	// 否ヒット行を出力する 2014.09.23
	if( cDlgGrep.m_sSearchOption.WholeWords()		)wcscat( pOpt, L"W" );	// 単語単位で探す
	if( 1 == cDlgGrep.m_nGrepOutputStyle		)wcscat( pOpt, L"1" );	// Grep: 出力形式
	if( 2 == cDlgGrep.m_nGrepOutputStyle		)wcscat( pOpt, L"2" );	// Grep: 出力形式
	if( 3 == cDlgGrep.m_nGrepOutputStyle		)wcscat( pOpt, L"3" );
	if( cDlgGrep.m_bGrepOutputFileOnly		)wcscat( pOpt, L"F" );
	if( cDlgGrep.m_bGrepOutputBaseFolder		)wcscat( pOpt, L"B" );
	if( cDlgGrep.m_bGrepSeparateFolder		)wcscat( pOpt, L"D" );
	if( pOpt[0] != L'\0' ){
		cCmdLine.AppendString( L" -GOPT=" );
		cCmdLine.AppendString( pOpt );
	}

	/* 新規編集ウィンドウの追加 ver 0 */
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = L"";
	sLoadInfo.eCharCode = CODE_NONE;
	sLoadInfo.bViewMode = false;
	OpenNewEditor( hinst, msgParent, sLoadInfo, cCmdLine.GetStringPtr(),
		false, nullptr, legacy::shareddata::RequireSharedDataCapabilities().Settings().OpenInNewWindow() );
}

// The window borrows the control-process tray only while its native handle
// is attached. A failed creation must not leave a pointer behind.
static LRESULT CALLBACK CControlTrayWndProc(cxx::WindowMessage::Handle hwnd, UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	if (message == WM_CREATE) {
		const auto* create = std::bit_cast<const CREATESTRUCTW*>(param);
		auto* tray = create ? static_cast<CControlTray*>(create->lpCreateParams) : nullptr;
		return tray ? tray->DispatchEvent(hwnd, message, word, param) : -1;
	}
	auto* tray = std::bit_cast<CControlTray*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (!tray) return ::DefWindowProcW(hwnd, message, word, param);
	if (message == WM_NCDESTROY) ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
	return tray->DispatchEvent(hwnd, message, word, param);
}

//! 終了中ダイアログは初期フォーカス以外のメッセージを既定の処理に任せる。
static INT_PTR CALLBACK ExitingDlgProc(cxx::WindowMessage::Handle, UINT message, cxx::WindowMessage::Word, cxx::WindowMessage::Long)
{
	return message == WM_INITDIALOG ? TRUE : FALSE;
}

/////////////////////////////////////////////////////////////////////////////
// CControlTray
//	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
static DLLSHAREDATA* RequireTrayMapping(CShareData& owner)
{
	// Only the creator has the parallel, process-local type settings. Reject an
	// editor's attached view before constructing any dialogs that borrow it.
	auto* const mapping = owner.GetDllShareDataPtr();
	if (!mapping || !owner.CreatedSharedMemory()) {
		throw std::domain_error("CControlTray requires a control-owned settings mapping");
	}
	return mapping;
}

CControlTray::CControlTray(CShareData& owner)
	: m_owner(owner)
	, m_pShareData(RequireTrayMapping(owner))
{}

CControlTray::~CControlTray() = default;

/////////////////////////////////////////////////////////////////////////////
// CControlTray メンバ関数

/* 作成 */
cxx::WindowMessage::Handle CControlTray::Create( HINSTANCE hInstance )
{
	MY_RUNNINGTIMER( cRunningTimer, L"CControlTray::Create" );

	//同名同クラスのウィンドウが既に存在していたら、失敗
	m_hInstance = hInstance;
	const auto pszProfileName = GetProfileName();
	std::wstring strCEditAppName = GSTR_CEDITAPP;
	strCEditAppName += pszProfileName;
	if (const auto hWndTray = cxx::FindWindowW(strCEditAppName, strCEditAppName); hWndTray){
		return nullptr;
	}

	//ウィンドウクラス登録
	WNDCLASS	wc;
	{
		wc.style			=	CS_HREDRAW |
								CS_VREDRAW |
								CS_DBLCLKS |
								CS_BYTEALIGNCLIENT |
								CS_BYTEALIGNWINDOW;
		wc.lpfnWndProc		= CControlTrayWndProc;
		wc.cbClsExtra		= 0;
		wc.cbWndExtra		= 0;
		wc.hInstance		= m_hInstance;
		wc.hIcon			= LoadIcon( nullptr, IDI_APPLICATION );
		wc.hCursor			= LoadCursor( nullptr, IDC_ARROW );
		wc.hbrBackground	= (HBRUSH)(COLOR_WINDOW + 1);
		wc.lpszMenuName		= nullptr;
		wc.lpszClassName	= strCEditAppName.c_str();
		ATOM	atom = RegisterClass( &wc );
		if( 0 == atom ){
			ErrorMessage( nullptr, LS(STR_TRAY_CREATE) );
		}
	}

	// ウィンドウ作成 (WM_CREATEで、GetHwnd() に cxx::WindowMessage::Handle が格納される)
	if( !::CreateWindow(
		strCEditAppName.c_str(),			// pointer to registered class name
		strCEditAppName.c_str(),			// pointer to window name
		WS_OVERLAPPEDWINDOW/*WS_VISIBLE *//*| WS_CHILD *//* | WS_CLIPCHILDREN*/	,	// window style
		CW_USEDEFAULT,						// horizontal position of window
		0,									// vertical position of window
		100,								// window width
		100,								// window height
		nullptr,								// handle to parent or owner window
		nullptr,								// handle to menu or child-window identifier
		m_hInstance,						// handle to application instance
		this						// pointer to window-creation data(lpCreateParams)
	) ) return nullptr;

	// 最前面にする（トレイからのポップアップウィンドウが最前面になるように）
	::SetWindowPos( GetTrayHwnd(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
	
	// タスクトレイアイコン作成
	m_hIcons.Create( m_hInstance );	//	Oct. 16, 2000 genta
	m_cMenuDrawer.Create(CSelectLang::getLangRsrcInstance(), m_hIcons);
	if( GetTrayHwnd() ){
		CreateTrayIcon();
	}

	m_pcPropertyManager = std::make_unique<CPropertyManager>();
	m_pcPropertyManager->Create( GetTrayHwnd(), &m_hIcons, &m_cMenuDrawer );
	m_szLanguageDll = m_pShareData->CommonSettings().m_sWindow.m_szLanguageDll;

	return GetTrayHwnd();
}

//! タスクトレイにアイコンを登録する
bool CControlTray::CreateTrayIcon()
{
	// タスクトレイのアイコンを作る
	if( m_pShareData->CommonSettings().m_sGeneral.m_bUseTaskTray ){	/* タスクトレイのアイコンを使う */
		//	Dec. 02, 2002 genta
		HICON hIcon = GetAppIcon( m_hInstance, ICON_DEFAULT_APP, FN_APP_ICON, true );
//From Here Jan. 12, 2001 JEPRO トレイアイコンにポイントするとバージョンno.が表示されるように修正
//			TrayMessage( NIM_ADD, hIcon, GSTR_APPNAME );
		/* バージョン情報 */
		//	UR version no.を設定 (cf. cDlgAbout.cpp)
		WCHAR	pszTips[64 + _MAX_PATH];
		//	2004.05.13 Moca バージョン番号は、プロセスごとに取得する
		DWORD dwVersionMS, dwVersionLS;
		GetAppVersionInfo( nullptr, VS_VERSION_INFO,
			&dwVersionMS, &dwVersionLS );

		std::wstring profname;
		if (const auto pszProfileName = GetProfileName(); *pszProfileName) {
			profname = L" ";
			profname += pszProfileName;
		}
		auto_snprintf_s(pszTips, std::size(pszTips), L"%s %d.%d.%d.%d%ls",		//Jul. 06, 2001 jepro UR はもう付けなくなったのを忘れていた
			GSTR_APPNAME,
			HIWORD( dwVersionMS ),
			LOWORD( dwVersionMS ),
			HIWORD( dwVersionLS ),
			LOWORD( dwVersionLS ),
			profname.c_str()
		);
		TrayMessage( NIM_ADD, hIcon, pszTips );
//To Here Jan. 12, 2001
		m_bCreatedTrayIcon = TRUE;	/* トレイにアイコンを作った */
	}
	return true;
}

/*!
 * @brief コマンドを実行する
 */
void CControlTray::ExecCommand(cxx::WindowMessage::Handle hWnd, EFunctionCode id)
{
	const auto unusedArg1 = m_hInstance;	// 不要な引数。（いずれ削除する）

	switch (id) {
	case F_FILENEW:	// 新規作成
		OnNewEditor(false);	//既存タブグループがあればまとめる
		break;

	case F_FILEOPEN:	// 開く
		SelectOpenFileFromFolder(
			hWnd,
			CSakuraEnvironment::GetDlgInitialDir(true),
			CMRUFile().GetPathList(),
			CMRUFolder().GetPathList(),
			m_pShareData->CommonSettings().m_sTabBar.m_bNewWindow
		);
		break;

	case F_GREP_DIALOG:	// Grepダイアログの表示
		DoGrep();
		break;

	case F_FAVORITE:	// 履歴とお気に入りの管理ダイアログの表示
		CDlgFavorite().DoModal(unusedArg1, hWnd);
		break;

	case F_FILESAVEALL:	// 全て上書き保存
		CAppNodeGroupHandle(0).PostMessageToAllEditors(
			WM_COMMAND,
			MAKELONG(F_FILESAVE_QUIET, 0),
			0L,
			nullptr
		);
		break;

	case F_TYPE_LIST:	// タイプ別設定一覧
		{
			CDlgTypeList dialog;
			if (const auto selected = dialog.DoModal(unusedArg1, hWnd, CTypeConfig(0), false)) {
				// タイプ別設定
				CPluginManager::getInstance()->LoadAllPlugin();
				m_pcPropertyManager->OpenPropertySheetTypes(hWnd, -1, selected->Type());
				CPluginManager::getInstance()->UnloadAllPlugin();
			}
		}
		break;

	case F_OPTION:	// 共通設定
		CPluginManager::getInstance()->LoadAllPlugin();
		// アイコンの登録
		m_cMenuDrawer.ResetPluginIcons();
		for (const auto plug : CJackManager::getInstance()->GetPlugs(PP_COMMAND)) {
			m_cMenuDrawer.AddPluginToolButton(plug->GetFunctionCode(), plug->m_sIcon.empty()
				? nullptr : plug->m_cPlugin.GetFilePath(plug->m_sIcon).c_str());
		}
		m_pcPropertyManager->OpenPropertySheet(hWnd, -1, true);
		CPluginManager::getInstance()->UnloadAllPlugin();
		break;

	case F_ABOUT:	// バージョン情報
		CDlgAbout().DoModal(unusedArg1, hWnd);
		break;

	case F_EXITALLEDITORS:	// 編集の全終了
		CloseAllEditor(TRUE, hWnd, TRUE, 0);
		break;

	case F_EXITALL:	// サクラエディタの全終了
		TerminateApplication(hWnd);
		break;

	default:
		if (const auto* selected = m_pShareData->WindowNodes().At(id - IDM_SELWINDOW)) {
			const auto hwndWork = selected->GetHwnd();

			/* アクティブにする */
			ActivateFrameWindow(hwndWork);

		} else if (0 <= id - IDM_SELMRU && id - IDM_SELMRU < MAX_MRU) {

			/* 新しい編集ウィンドウを開く */
			const CMRUFile cMRU;

			EditInfo openEditInfo;
			cMRU.GetEditInfo(id - IDM_SELMRU, &openEditInfo);

			if (m_pShareData->CommonSettings().m_sFile.GetRestoreCurPosition()) {
				const auto bViewMode = false;
				CControlTray::OpenNewEditor2(unusedArg1, hWnd, &openEditInfo, bViewMode);
			} else {
				SLoadInfo sLoadInfo;
				sLoadInfo.cFilePath = openEditInfo.Path();
				sLoadInfo.eCharCode = openEditInfo.Encoding();
				sLoadInfo.bViewMode = false;

				LPCWSTR pszCmdOption = nullptr;
				const auto sync = true;
				LPCWSTR pszCurDir = nullptr;

				OpenNewEditor(unusedArg1, hWnd, sLoadInfo, pszCmdOption, sync, pszCurDir, m_pShareData->CommonSettings().m_sTabBar.m_bNewWindow);
			}
		} else if (0 <= id - IDM_SELOPENFOLDER && id - IDM_SELOPENFOLDER < MAX_OPENFOLDER) {
			/* OPENFOLDERリストのファイルのリスト */
			const CMRUFolder cMRUFolder;
			const auto vOPENFOLDER = cMRUFolder.GetPathList();

			//Stonee, 2001/12/21 UNCであれば接続を試みる
			NetConnect(cMRUFolder.GetPath(id - IDM_SELOPENFOLDER));

			SelectOpenFileFromFolder(
				hWnd,
				vOPENFOLDER[id - IDM_SELOPENFOLDER],
				CMRUFile().GetPathList(),
				vOPENFOLDER,
				m_pShareData->CommonSettings().m_sTabBar.m_bNewWindow
			);
		}
		break;
	}
}

/* メッセージループ */
void CControlTray::MessageLoop() const
{
//複数プロセス版
	MSG	msg;
	int ret;
	
	//2004.02.17 Moca GetMessageのエラーチェック
	while ( GetTrayHwnd() != nullptr && (ret = ::GetMessage(&msg, nullptr, 0, 0 )) != 0 ){
		if( ret == -1 ){
			break;
		}
		::TranslateMessage( &msg );
		::DispatchMessage( &msg );
	}
	return;
}

/* タスクトレイのアイコンに関する処理 */
BOOL CControlTray::TrayMessage(DWORD dwMessage, HICON hIcon, const WCHAR* pszTip) const
{
	cxx::ResourceHolder<&::DestroyIcon> icon{ hIcon };
	NOTIFYICONDATA tnd{};
	tnd.cbSize				= sizeof_raw( tnd );
	tnd.hWnd				= GetTrayHwnd();
	tnd.uID					= 0;
	tnd.uFlags				= NIF_MESSAGE|NIF_ICON|NIF_TIP;
	tnd.uCallbackMessage	= MYWM_NOTIFYICON;
	tnd.hIcon				= icon.get();
	if( pszTip ){
		::wcsncpy_s(tnd.szTip, pszTip, _TRUNCATE);
	}else{
		tnd.szTip[0] = L'\0';
	}
	return Shell_NotifyIcon(dwMessage, &tnd);
}

int CControlTray::CleanupInvalidEditWindows(bool requestShutdownWhenEmpty)
{
	auto& nodes = m_pShareData->WindowNodes();
	const int removed = CAppNodeManager::RemoveInvalidEditWindows(nodes);
	if (requestShutdownWhenEmpty && removed > 0 && nodes.Count() == 0) {
		PostMessageAny(m_hWnd, MYWM_DELETE_ME, 0, 0);
	}
	return removed;
}

/* メッセージ処理 */
//@@@ 2001.12.26 YAZAKI MRUリストは、CMRUに依頼する
LRESULT CControlTray::DispatchEvent(
	cxx::WindowMessage::Handle	hwnd,	// handle of window
	UINT	uMsg,	// message identifier
	cxx::WindowMessage::Word	wParam,	// first message parameter
	cxx::WindowMessage::Long	lParam 	// second message parameter
)
{
	// 生成できなかったトレイから終了処理や他の編集ウィンドウの破棄を開始しない。
	if (!hwnd) {
		switch (uMsg) {
		case WM_CREATE: return -1;
		case WM_QUERYENDSESSION: return TRUE;
		case WM_DESTROY:
		case WM_CLOSE:
			return 0;
		}
	}
	const auto hWnd = hwnd;

	int				nId;

	switch ( uMsg ){
	case WM_MENUCHAR:
		/* メニューアクセスキー押下時の処理(WM_MENUCHAR処理) */
		return m_cMenuDrawer.OnMenuChar(reinterpret_cast<HMENU>(lParam), LOWORD(wParam));
	case WM_EXITMENULOOP:
		break;

	/* タスクトレイ左クリックメニューへのショートカットキー登録 */
	case WM_HOTKEY:
		{
			int		idHotKey = (int) wParam;				// identifier of hot key
			UINT	fuModifiers = (UINT) LOWORD(lParam);	// key-modifier flags
			UINT	uVirtKey = (UINT) HIWORD(lParam);		// virtual-key code
			WCHAR szText[256]{};

			const auto hwndWork = ::GetForegroundWindow();
			::GetWindowText( hwndWork, szText, int(std::size(szText)) - 1 );
			if( 0 == wcscmp( szText, LS(STR_PROPCOMMON) ) ){
				return -1;
			}

			if( ID_HOTKEY_TRAYMENU == idHotKey
			 &&	( m_hotKeyMods )  == fuModifiers
			 && m_hotKeyCode == uVirtKey
			){
				// Jan. 1, 2003 AROKA
				// タスクトレイメニューの表示タイミングをLBUTTONDOWN→LBUTTONUPに変更したことによる
				::PostMessageAny( GetTrayHwnd(), MYWM_NOTIFYICON, 0, WM_LBUTTONUP );
			}
		}
		return 0;

	case WM_TIMER:
		// タイマメッセージ
		if( m_editCheckTimer.Matches(wParam) ){
			// 2010.08.26 ウィンドウ存在確認。消えたウィンドウを抹消する
			CleanupInvalidEditWindows(true);
		}
		return 0;

	case MYWM_UIPI_CHECK:
		/* エディタ－トレイ間でのUI特権分離の確認メッセージ */	// 2007.06.07 ryoji
		CStartupTrace::Mark(CStartupTrace::Event::UipiCheckBegin);
		cxx::WindowMessage::Send<void>(cxx::WindowMessage::Sender(lParam), MYWM_UIPI_CHECK, 0, hWnd);	// 返事を返す
		CStartupTrace::Mark(CStartupTrace::Event::UipiCheckEnd);
		return lParam;

	case MYWM_RECOVER_APPNODE:
		// The requesting editor owns the startup mutex, so no other editor can
		// inspect or append AppNode entries until this repair completes.
		return CleanupInvalidEditWindows(false) >= 0 ? 1 : 0;

	case MYWM_HTMLHELP:
		{
			auto &sWorkBuffer = m_pShareData->Exchange();
			const auto pWork = sWorkBuffer.GetWorkBuffer<WCHAR>();

			// pszHelpFile取得
			const WCHAR* pszHelpFile = pWork;
			const size_t cchHelpFile = wcsnlen( pWork, sWorkBuffer.GetWorkBufferCount<WCHAR>() );

			// pszKeywords取得
			const WCHAR* pszKeywords = &pWork[cchHelpFile + 1];

			if (!*pszHelpFile) return 0L;

			//	Jul. 6, 2001 genta HtmlHelpの呼び出し方法変更
			OpenHtmlHelp(
				nullptr,
				pszHelpFile,
				HH_DISPLAY_TOPIC,
				(DWORD_PTR)0,
				true
			);

			HH_AKLINK	link;
			link.cbStruct		= sizeof_raw(link);
			link.fReserved		= FALSE;
			link.pszKeywords	= pszKeywords;
			link.pszUrl			= nullptr;
			link.pszMsgText		= nullptr;
			link.pszMsgTitle	= nullptr;
			link.pszWindow		= nullptr;
			link.fIndexOnFail	= TRUE;

			//	Jul. 6, 2001 genta HtmlHelpの呼び出し方法変更
			const auto help = OpenHtmlHelp(
				nullptr,
				pszHelpFile,
				HH_KEYWORD_LOOKUP,
				(DWORD_PTR)&link,
				false
			);
			return cxx::WindowMessage::ToLong(help);
		}

	/* 編集ウィンドウオブジェクトからのオブジェクト削除要求 */
	case MYWM_DELETE_ME:
		// タスクトレイのアイコンを常駐しない、または、トレイにアイコンを作っていない
		if( !(m_pShareData->CommonSettings().m_sGeneral.m_bStayTaskTray && m_pShareData->CommonSettings().m_sGeneral.m_bUseTaskTray) || !m_bCreatedTrayIcon ){
			// Closing the tray is reentrant. Do not retain a borrowed slot here.
			if (CAppNodeManager::getInstance()->GetOpenedWindowArr(false).empty()) {
				cxx::WindowMessage::Send<void>(hwnd, WM_CLOSE);
			}
		}
		return 0;

	case MYWM_DLGWINLIST:
		{
			static CDlgWindowList dlg;
			if (dlg.GetHwnd() == nullptr) {
				dlg.DoModal(m_hInstance, hwnd);
			}else{
				::SetForegroundWindow(dlg.GetHwnd());
				::BringWindowToTop(dlg.GetHwnd());
			}
		}
		return 0;

	case WM_CREATE:
		// 2010.08.26 ウィンドウ存在確認
		if( !m_editCheckTimer.Arm(hwnd, IDT_EDITCHECK, IDT_EDITCHECK_INTERVAL) ) return -1;
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtrW(hwnd, GWLP_USERDATA, std::bit_cast<LONG_PTR>(this))
			&& ::GetLastError() != ERROR_SUCCESS) {
			m_editCheckTimer.Stop();
			return -1;
		}
		m_hWnd = hwnd;
		m_leftDoubleClick = false;

		RegisterTrayHotKey();

		// 2006.07.09 ryoji 最後の方でシャットダウンするアプリケーションにする
		::SetProcessShutdownParameters(0x180, 0);

		return 0L;

//	case WM_QUERYENDSESSION:
	case WM_HELP:
		if (const auto lphi = std::bit_cast<const HELPINFO*>(lParam); lphi && HELPINFO_MENUITEM == lphi->iContextType) {
			MyWinHelp( hwnd, HELP_CONTEXT, FuncID_To_HelpContextID( (EFunctionCode)lphi->iCtrlId ) );
		}
		return TRUE;
	case WM_COMMAND:
		// Popup choices are returned directly by TrackPopupMenu.
		return 0L;

//	case MYWM_SETFILEINFO:
//		return 0L;
	case MYWM_CHANGESETTING:
		switch( (e_PM_CHANGESETTING_SELECT)lParam ){
		case PM_CHANGESETTING_ALL:
			/* ダークモード設定を反映する（変更時のみ適用） */
			if( (m_pShareData->CommonSettings().m_sWindow.m_bDarkMode != FALSE) != IsDarkModeActive() ){
				ApplyDarkModeSetting(m_pShareData->CommonSettings().m_sWindow.m_bDarkMode);
			}
			{
				bool bChangeLang = wcscmp( m_pShareData->CommonSettings().m_sWindow.m_szLanguageDll, m_szLanguageDll ) != 0;
				m_szLanguageDll = m_pShareData->CommonSettings().m_sWindow.m_szLanguageDll;
				std::vector<std::wstring> values;
				if( bChangeLang ){
					m_owner.ConvertLangValues(values, true);
				}
				/* 言語を選択する */
				CSelectLang::ChangeLang( m_pShareData->CommonSettings().m_sWindow.m_szLanguageDll );
				if( bChangeLang ){
					m_owner.ConvertLangValues(values, false);
				}
			}

			::UnregisterHotKey( GetTrayHwnd(), ID_HOTKEY_TRAYMENU );
			RegisterTrayHotKey();
			break;
		default:
			break;
		}
		return 0L;

	case MYWM_NOTIFYICON:
//		MYTRACE( L"MYWM_NOTIFYICON\n" );
		switch (lParam){
//キーワード：トレイ右クリックメニュー設定
//	From Here Oct. 12, 2000 JEPRO 左右とも同一処理になっていたのを別々に処理するように変更
		case WM_RBUTTONUP:	// Dec. 24, 2002 towest UPに変更
			::SetActiveWindow( GetTrayHwnd() );
			::SetForegroundWindow( GetTrayHwnd() );
			/* ポップアップメニュー(トレイ右ボタン) */
			nId = CreatePopUpMenu_R();
			switch( nId ){
			case F_HELP_CONTENTS:
				/* ヘルプ目次 */
				ShowWinHelpContents( GetTrayHwnd() );	//	目次を表示する
				break;
			case F_HELP_SEARCH:
				/* ヘルプキーワード検索 */
				MyWinHelp( GetTrayHwnd(), HELP_KEY, (ULONG_PTR)L"" );	// 2006.10.10 ryoji MyWinHelpに変更に変更
				break;
			case F_EXTHELP1:
				/* 外部ヘルプ１ */
				do{
					if( CHelpManager().ExtWinHelpIsSet() ) {	//	共通設定のみ確認
						break;
					}
					else{
						ErrorBeep();
					}
				}while(IDYES == ::MYMESSAGEBOX(
						nullptr, MB_YESNOCANCEL | MB_ICONEXCLAMATION | MB_APPLMODAL | MB_TOPMOST,
						GSTR_APPNAME,
						LS(STR_TRAY_EXTHELP1))
				);/*do-while*/

				break;
			case F_EXTHTMLHELP:
				/* 外部HTMLヘルプ */
				{
//					CEditView::Command_EXTHTMLHELP();
				}
				break;

			default:
				ExecCommand(hWnd, (EFunctionCode)nId);
				break;
			}
			return 0L;
//	To Here Oct. 12, 2000

		case WM_LBUTTONDOWN:
			//	Mar. 29, 2003 genta 念のためフラグクリア
			m_leftDoubleClick = false;
			return 0L;
		case WM_LBUTTONUP:	// Dec. 24, 2002 towest UPに変更
//			MYTRACE( L"WM_LBUTTONDOWN\n" );
			/* 03/02/20 左ダブルクリック後はメニューを表示しない ai Start */
			if( m_leftDoubleClick ){
				m_leftDoubleClick = false;
				return 0L;
			}
			/* 03/02/20 ai End */
			::SetActiveWindow( GetTrayHwnd() );
			::SetForegroundWindow( GetTrayHwnd() );
			/* ポップアップメニュー(トレイ左ボタン) */
			nId = CreatePopUpMenu_L();
			ExecCommand(hWnd, (EFunctionCode)nId);
			return 0L;

		case WM_LBUTTONDBLCLK:
			m_leftDoubleClick = true;		/* 03/02/20 ai */
			/* 新規編集ウィンドウの追加 */
			OnNewEditor( m_pShareData->CommonSettings().m_sTabBar.m_bNewWindow != FALSE );
			// Apr. 1, 2003 genta この後で表示されたメニューは閉じる
			::PostMessageAny( GetTrayHwnd(), WM_CANCELMODE, 0, 0 );
			return 0L;
		case WM_RBUTTONDBLCLK:
			return 0L;
		default:
			break;
		}
		break;

	case WM_QUERYENDSESSION:
		/* すべてのウィンドウを閉じる */	//Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更
		if( CloseAllEditor( FALSE, GetTrayHwnd(), TRUE, 0 ) ){	// 2006.12.25, 2007.02.13 ryoji 引数追加
			//	Jan. 31, 2000 genta
			//	この時点ではWindowsの終了が確定していないので常駐解除すべきではない．
			//	::DestroyWindow( hwnd );
			return TRUE;
		}else{
			return FALSE;
		}
	case WM_CLOSE:
		/* すべてのウィンドウを閉じる */	//Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更
		if( CloseAllEditor( FALSE, GetTrayHwnd(), TRUE, 0 ) ){	// 2006.12.25, 2007.02.13 ryoji 引数追加
			::DestroyWindow( hwnd );
		}
		return 0L;

	//	From Here Jan. 31, 2000 genta	Windows終了時の後処理．
	//	Windows終了時はWM_CLOSEが呼ばれない上，DestroyWindowを
	//	呼び出す必要もない．また，メッセージループに戻らないので
	//	メッセージループの後ろの処理をここで完了させる必要がある．
	case WM_ENDSESSION:
		//	もしWindowsの終了が中断されたのなら何もしない
		if( wParam != FALSE )
			OnDestroy();	// 2006.07.09 ryoji WM_DESTROY と同じ処理をする（トレイアイコンの破棄などもNT系では必要）

		return 0;	//	もうこのプロセスに制御が戻ることはない
	//	To Here Jan. 31, 2000 genta
	case WM_DESTROY:
		OnDestroy();

		/* Windows にスレッドの終了を要求します。*/
		::PostQuitMessage( 0 );
		return 0L;
	case MYWM_ALLOWACTIVATE:
		::AllowSetForegroundWindow(DWORD(wParam));
		return 0L;

	case MYWM_SET_TYPESETTING:
		return OnSetTypeSetting(wParam);

	case MYWM_GET_TYPESETTING:
		return OnGetTypeSetting(wParam);

	case MYWM_ADD_TYPESETTING:
		return OnAddTypeSetting(wParam);

	case MYWM_DEL_TYPESETTING:
		return OnDelTypeSetting(wParam);

	default:
		// タスクバーが再作成されたときは、トレイアイコンを再登録する
		if (gm_uMsgTaskbarCreated == uMsg) {
			CreateTrayIcon();
			break;	//あとはデフォルトに任せる
		}
		break;	/* default */
	}

	//あとはデフォルトに任せる
	return DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

void CControlTray::RegisterTrayHotKey()
{
	const auto& settings = m_pShareData->CommonSettings().m_sGeneral;
	const auto flags = settings.m_wTrayMenuHotKeyMods;
	m_hotKeyMods = 0;
	if (flags & HOTKEYF_SHIFT) m_hotKeyMods |= MOD_SHIFT;
	if (flags & HOTKEYF_CONTROL) m_hotKeyMods |= MOD_CONTROL;
	if (flags & HOTKEYF_ALT) m_hotKeyMods |= MOD_ALT;
	m_hotKeyCode = settings.m_wTrayMenuHotKeyCode;
	if (m_hotKeyCode) ::RegisterHotKey(GetTrayHwnd(), ID_HOTKEY_TRAYMENU, m_hotKeyMods, m_hotKeyCode);
}

bool CControlTray::OnSetTypeSetting(size_t index)
{
	if (m_pShareData->TypeCount() <= 0 || m_pShareData->TypeCount() <= index) {
		return false;
	}

	const auto& type = m_pShareData->Exchange().DocumentType();
	if (0 == index) {
		m_pShareData->BaseType() = type;
		m_pShareData->BaseType().SetIndex(0);
	}

	auto& types = m_owner.GetTypeSettings();
	*types[index] = type;
	types[index]->SetIndex(int(index));

	m_pShareData->TypeSummaries()[index].UpdateFrom(type);

	return true;
}

bool CControlTray::OnGetTypeSetting(size_t index)
{
	if (m_pShareData->TypeCount() <= 0 || m_pShareData->TypeCount() <= index) {
		return false;
	}

	m_pShareData->Exchange().DocumentType() = *(m_owner.GetTypeSettings()[index]);

	return true;
}

bool CControlTray::OnAddTypeSetting(size_t index)
{
	if (m_pShareData->TypeCount() < 0 || int(MAX_TYPES) <= m_pShareData->TypeCount() || m_pShareData->TypeCount() < index) {
		return false;
	}

	// 0:"共通" の前には入れない
	if (0 == index) {
		return false;
	}

	const auto nInsert = (int)index;
	auto& types = m_owner.GetTypeSettings();
	auto type = std::make_unique<STypeConfig>(*types[0]);	// 基本をコピー
	type->SetIdentity(nInsert, static_cast<int>(::GetTickCount64() & 0x3fffffff) + nInsert * 0x10000);

	// 同じ名前のものがあったらその次にする
	WCHAR proposed[MAX_TYPES_NAME]{};
	auto nAddNameNum = nInsert + 1;
	::swprintf_s(proposed, LS(STR_TRAY_TYPE_NAME), nAddNameNum);
	for (auto k = 1; k < m_pShareData->TypeCount(); ++k) {
		if (0 == wcscmp(types[k]->Name(), proposed)) {
			nAddNameNum++;
			::swprintf_s(proposed, LS(STR_TRAY_TYPE_NAME), nAddNameNum);
			k = 0;
		}
	}
	type->SetName(proposed);
	type->SetExtensions(L"");
	type->RefreshRegexRevision();
	types.insert(types.begin() + nInsert, std::move(type));

	const auto nTypeSizeOld = m_pShareData->TypeCount();
	legacy::shareddata::OpenSharedDataCapabilities(*m_pShareData).SettingsWriter().SetTypeCount(nTypeSizeOld + 1);
	for (auto i = nTypeSizeOld; nInsert < i; --i) {
		types[i]->SetIndex(i);
		m_pShareData->TypeSummaries()[i] = m_pShareData->TypeSummaries()[i - 1];
	}


	return true;
}

bool CControlTray::OnDelTypeSetting(size_t index)
{
	if (m_pShareData->TypeCount() <= 0 || m_pShareData->TypeCount() <= index) {
		return false;
	}

	const auto nDelPos = (int)index;
	if (nDelPos <= 0) {
		return false;
	}

	const auto nTypeSizeOld = m_pShareData->TypeCount();
	auto& types = m_owner.GetTypeSettings();

	types.erase(types.begin() + nDelPos);

	for (auto i = nDelPos; i < nTypeSizeOld - 1; ++i) {
		types[i]->SetIndex(i);
		m_pShareData->TypeSummaries()[i] = m_pShareData->TypeSummaries()[i + 1];
	}
	legacy::shareddata::OpenSharedDataCapabilities(*m_pShareData).SettingsWriter().SetTypeCount(nTypeSizeOld - 1);

	m_pShareData->TypeSummaries()[nTypeSizeOld - 1].Retire();

	return true;
}

/*!
	@brief 新規ウィンドウを作成する

	@author genta
	@date 2003.05.30 新規作成
	@date 2013.03.21 novice MRUは使用しない
*/
void CControlTray::OnNewEditor( bool bNewWindow )
{
	// 新規ウィンドウで開くオプションは、タブバー＆グループ化を前提とする
	bNewWindow = bNewWindow
				 && m_pShareData->CommonSettings().m_sTabBar.m_bDispTabWnd != FALSE
				 && m_pShareData->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin == FALSE;

	// 編集ウインドウを開く
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = L"";
	sLoadInfo.eCharCode = CODE_NONE;
	sLoadInfo.bViewMode = false;
	std::wstring strCurDir = CSakuraEnvironment::GetDlgInitialDir(true);
	OpenNewEditor( m_hInstance, GetTrayHwnd(), sLoadInfo, nullptr, false, strCurDir.c_str(), bNewWindow );
}

/*!
	新規編集ウィンドウの追加 ver 0

	@date 2000.10.24 genta WinExec -> CreateProcess．同期機能を付加
	@date 2002.02.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
	@date 2003.05.30 genta 外部プロセス起動時のカレントディレクトリ指定を可能に．
	@date 2007.06.26 ryoji 新規編集ウィンドウは hWndParent と同じグループを指定して起動する
	@date 2008.04.19 ryoji MYWM_FIRST_IDLE 待ちを追加
	@date 2008.05.05 novice GetModuleHandle(NULL)→NULLに変更
*/
bool CControlTray::OpenNewEditor(
	HINSTANCE hInstance,
	cxx::WindowMessage::Handle hWndParent,
	const SLoadInfo& sLoadInfo,
	const WCHAR* szCmdLineOption,
	bool sync,
	const WCHAR* pszCurDir,
	bool bNewWindow,
	bool terminateOnSyncFailure)
{
	return OpenNewEditorWithResult(hInstance, hWndParent, sLoadInfo, szCmdLineOption,
		sync, pszCurDir, bNewWindow, terminateOnSyncFailure).Succeeded();
}

void OpenNewEditorResult::RetainOnExit::operator()(HANDLE process) const noexcept
{
	CFailedEditorProcessOwner::Retain(process);
}

OpenNewEditorResult CControlTray::OpenNewEditorWithResult(
	[[maybe_unused]] HINSTANCE			hInstance,			//!< [in] インスタンスID (実は未使用)
	cxx::WindowMessage::Handle				hWndParent,			//!< [in] 親ウィンドウハンドル．エラーメッセージ表示用
	const SLoadInfo&	sLoadInfo,			//!< [in]
	const WCHAR*		szCmdLineOption,	//!< [in] 追加のコマンドラインオプション
	bool				sync,				//!< [in] trueなら新規エディタの起動まで待機する
	const WCHAR*		pszCurDir,			//!< [in] 新規エディタのカレントディレクトリ(NULL可)
	bool				bNewWindow,			//!< [in] 新規エディタを新しいウインドウで開く
	bool				terminateOnSyncFailure,
	CProjectWindowLaunch* project
)
{
	if (project && (!sync || !bNewWindow || !terminateOnSyncFailure || szCmdLineOption
		|| sLoadInfo.cFilePath.c_str()[0] || sLoadInfo.bViewMode)) return {};
	const auto shared = legacy::shareddata::RequireSharedDataCapabilities();

	// OpenNewEditor2 からの要求もここで判定し、呼び出し元をエラーの表示先にする。
	if (MAX_EDITWINDOWS <= shared.WindowNodes().Snapshot().EditWindowCount()) {
		OkMessage( hWndParent, LS(STR_MAXWINDOW), MAX_EDITWINDOWS );
		return {};
	}

	// -- -- -- -- コマンドライン文字列を生成 -- -- -- -- //
	CCommandLineString cCmdLineBuf;

	//アプリケーションパス
	WCHAR szEXE[MAX_PATH + 1];
	::GetModuleFileName( nullptr, szEXE, int(std::size(szEXE)) );
	cCmdLineBuf.AppendF( L"\"%s\"", szEXE );

	// ファイル名
	if( sLoadInfo.cFilePath.c_str()[0] != L'\0' )	cCmdLineBuf.AppendF( L" \"%s\"", sLoadInfo.cFilePath.c_str() );

	// コード指定
	if( IsValidCodeOrCPType(sLoadInfo.eCharCode) )cCmdLineBuf.AppendF( L" -CODE=%d", sLoadInfo.eCharCode );

	// ビューモード指定
	if( sLoadInfo.bViewMode )cCmdLineBuf.AppendF( L" -R" );

	// グループID
	if( false == bNewWindow ){	// 新規エディタをウインドウで開く
		// グループIDを親ウィンドウから取得
		const auto hwndAncestor = MyGetAncestor( hWndParent, GA_ROOTOWNER2 );	// 2007.10.22 ryoji GA_ROOTOWNER -> GA_ROOTOWNER2
		int nGroup = CAppNodeGroupHandle( hwndAncestor );
		if( nGroup > 0 ){
			cCmdLineBuf.AppendF( L" -GROUP=%d", nGroup );
		}
	}else{
		// 空いているグループIDを使用する
		cCmdLineBuf.AppendF( L" -GROUP=%d", CAppNodeManager::getInstance()->GetFreeGroupId() );
	}

	if( CCommandLine::getInstance()->IsSetProfile() ){
		cCmdLineBuf.AppendF( L" -PROF=\"%ls\"", CCommandLine::getInstance()->GetProfileName() );
	}

	// 追加のコマンドラインオプション
	// Both guards live through the child handshake. Delete the file before
	// releasing the name allocated by the CRT, including on a failed launch.
	std::unique_ptr<WCHAR, decltype(&std::free)> responseName{ nullptr, &std::free };
	cxx::ResourceHolder<&::DeleteFileW> responseFile;
	if (project) cCmdLineBuf.AppendF(L" -PROJECTWINDOW");
	if( szCmdLineOption ){
		// Grepなどで入りきらない場合はレスポンスファイルを利用する
		if( cCmdLineBuf.max_size() < cCmdLineBuf.size() + wcslen(szCmdLineOption) ){
			WCHAR szIniDir[_MAX_PATH];
			GetInidir(szIniDir);
			responseName.reset(_wtempnam(szIniDir, L"skr_resp"));
			if (!responseName) {
				ErrorMessage(hWndParent, LS(STR_TRAY_RESPONSEFILE));
				return {};
			}
			CTextOutputStream output(responseName.get());
			if( !output ){
				ErrorMessage(hWndParent, LS(STR_TRAY_RESPONSEFILE));
				return {};
			}
			responseFile.reset(responseName.get());
			// 出力
			output.WriteString(szCmdLineOption);
			output.Close();
			sync = true;
			cCmdLineBuf.AppendF(L" -@=\"%s\"", responseName.get());
		}else{
			cCmdLineBuf.AppendF(L" %s", szCmdLineOption);
		}
	}
	// -- -- -- -- プロセス生成 -- -- -- -- //

	// 無効なディレクトリのときはNULLに変更
	if( pszCurDir ){
		DWORD attr = GetFileAttributes( pszCurDir );
		if( ( attr != -1) && ( attr & FILE_ATTRIBUTE_DIRECTORY ) != 0 ){
		} else {
			pszCurDir = nullptr;
		}
	}

	// タブまとめ時は起動したプロセスが立ち上がるまでしばらくタイトルバーをアクティブに保つため、強制的に同期モードにする。（プロセスの起動前に変更する必要がある。）
	if (!sync && shared.Settings().GroupsTabsInOneWindow()) {
		sync = true;
	}

	//	プロセスの起動
	platform::process::ChildProcessLaunch child;
	STARTUPINFOW s{};

	s.cb = sizeof_raw( s );
	s.dwFlags = STARTF_USESHOWWINDOW;
	s.wShowWindow = SW_SHOWDEFAULT;

	//	May 30, 2003 genta カレントディレクトリ指定を可能に
	//エディタプロセスを起動
	DWORD dwCreationFlag = CREATE_DEFAULT_ERROR_MODE;

	if (sync) dwCreationFlag |= CREATE_SUSPENDED;

#ifdef _DEBUG
//	dwCreationFlag |= DEBUG_PROCESS; //2007.09.22 kobake デバッグ用フラグ
#endif
	WCHAR szCmdLine[1024]; wcscpy_s(szCmdLine, std::size(szCmdLine), cCmdLineBuf.c_str());
	CStartupTrace::Mark(CStartupTrace::Event::EditorSpawnBegin);

	const auto launchError = child.Start(szEXE, szCmdLine, s, dwCreationFlag, pszCurDir);
	if (launchError != ERROR_SUCCESS) {
		CStartupTrace::Mark(CStartupTrace::Event::EditorSpawnEnd);
		//	失敗
		WCHAR* pMsg = nullptr;
		FormatMessage( FORMAT_MESSAGE_ALLOCATE_BUFFER |
						FORMAT_MESSAGE_IGNORE_INSERTS |
						FORMAT_MESSAGE_FROM_SYSTEM,
						nullptr,
						launchError,
						MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
						reinterpret_cast<LPWSTR>(&pMsg),
						0,
						nullptr
		);
		const cxx::ResourceHolder<&::LocalFree> releaseMessage{ reinterpret_cast<HLOCAL>(pMsg) };
		ErrorMessage(
			hWndParent,
			LS(STR_TRAY_CREATEPROC1),
			szEXE,
			pMsg ? pMsg : L""
		);
		return {};
	}
	const auto& p = child.Info();
	CStartupTrace::Mark(CStartupTrace::Event::EditorSpawnEnd, p.dwProcessId);

	// MYWM_FIRST_IDLE が届くまでちょっとだけ余分に待つ	// 2008.04.19 ryoji
	// Note. 起動先プロセスが初期化処理中に COM 関数（SHGetFileInfo API なども含む）を実行すると、
	//       その時点で COM の同期機構が動いて WaitForInputIdle は終了してしまう可能性がある（らしい）。
	OpenNewEditorResult result;
	result.m_outcome = EOpenNewEditorOutcome::Succeeded;
	if (sync)
	{
		// エディター初期化完了イベントを作成する
		SFilePath initEventName{ std::format(GSTR_EVENT_SAKURA_EP_INITIALIZED, p.dwThreadId) };
		::SetLastError(ERROR_SUCCESS);
		const auto event = ::CreateEventW(nullptr, TRUE, FALSE, initEventName);
		const bool freshEvent = event && ::GetLastError() != ERROR_ALREADY_EXISTS;
		platform::process::ChildProcessLaunch::Handle hEvent{ event };

		// エディターのメインスレッドを再開する
		// Binding has to be published before the suspended child can start
		// its profile selection. A failed publication must not launch a blank
		// editor or release a still-suspended process without an owner.
		const bool canResume = !project || (freshEvent && project->Publish(p));
		const DWORD priorSuspendCount = canResume ? ::ResumeThread(p.hThread) : DWORD(-1);
		if (project && priorSuspendCount != 1) {
			result.m_outcome = EOpenNewEditorOutcome::FailedChildStopped;
			if (CFailedEditorProcessShutdown::TerminateAndWait(p.hProcess, ERROR_CANCELLED)
				!= EFailedEditorProcessShutdownResult::Stopped) {
				result.m_outcome = EOpenNewEditorOutcome::FailedChildOwnershipTransferred;
				result.m_unresolved.reset(child.ReleaseProcess());
			}
			return result;
		}

		// エディター初期化完了を待つ
		std::array handles{ hEvent.get(), p.hProcess };
		const auto count = DWORD(std::size(handles));

		const auto startTick = ::GetTickCount64();
		const ULONGLONG timeoutMillis = 15000;	// タイムアウト時間

		CStartupTrace::Mark(CStartupTrace::Event::EditorWaitBegin);
		DWORD dwRet = 0;
		do {
			// 残り時間を考慮して待機する
			const auto elapsed = ::GetTickCount64() - startTick;	// 経過時間
			const auto remaining = DWORD(elapsed < timeoutMillis ? timeoutMillis - elapsed : 0);	// 残り時間
			dwRet = ::MsgWaitForMultipleObjects(count, std::data(handles), FALSE, remaining, QS_SENDMESSAGE);

			// 自スレッドにメッセージが送られてきた場合
			if (count == dwRet) {
				BlockingHook(nullptr);	// 溜まったメッセージを処理する
			}
		}
		while (::GetTickCount64() - startTick < timeoutMillis && // タイムアウト発生
			WAIT_OBJECT_0 != dwRet && // エディター初期化完了
			WAIT_OBJECT_0 + 1 != dwRet // エディタープロセス終了
		);
		CStartupTrace::Mark(CStartupTrace::Event::EditorWaitEnd);
		CStartupTrace::Mark(CStartupTrace::Event::EditorWaitResult, dwRet);

		if (WAIT_OBJECT_0 != dwRet) {
			result.m_outcome = EOpenNewEditorOutcome::Failed;
			bool childStopped = dwRet == WAIT_OBJECT_0 + 1 || ::WaitForSingleObject(p.hProcess, 0) == WAIT_OBJECT_0;
			if (!childStopped && terminateOnSyncFailure) {
				// Workspace transitions cannot return with an unowned successor.
				// TerminateAndWait is intentionally unbounded after the bounded ready
				// handshake: the caller may delete a managed workspace target only
				// after the child process object is signalled.
				childStopped = CFailedEditorProcessShutdown::TerminateAndWait(p.hProcess, ERROR_TIMEOUT)
					== EFailedEditorProcessShutdownResult::Stopped;
				result.m_outcome = childStopped
					? EOpenNewEditorOutcome::FailedChildStopped
					: EOpenNewEditorOutcome::FailedChildOwnershipTransferred;
				if (!childStopped) result.m_unresolved.reset(child.ReleaseProcess());
			} else if (childStopped) {
				result.m_outcome = EOpenNewEditorOutcome::FailedChildStopped;
			}
			// Establish final child ownership before displaying a modal error.  A
			// late-ready child must not race the failure cleanup while this dialog
			// is open.
			ErrorMessage(
				hWndParent,
				LS(STR_TRAY_CREATEPROC2),
				szEXE
			);
		}
	}

	return result;
}

/*!	新規編集ウィンドウの追加 ver 2:

	@date Oct. 24, 2000 genta create.
	@date Feb. 25, 2012 novice -CODE/-RはOpenNewEditor側で処理するので削除
*/
bool CControlTray::OpenNewEditor2(
	HINSTANCE		hInstance,
	cxx::WindowMessage::Handle			hWndParent,
	const EditInfo*	pfi,
	bool			bViewMode,
	bool			sync,
	bool			bNewWindow			//!< [in] 新規エディタを新しいウインドウで開く
)
{
	// 追加のコマンドラインオプション
	CCommandLineString cCmdLine;
	if( pfi != nullptr ){
		if( pfi->Caret().x >= 0					)cCmdLine.AppendF( L" -X=%d", int(pfi->Caret().x) + 1 );
		if( pfi->Caret().y >= 0					)cCmdLine.AppendF( L" -Y=%d", int(pfi->Caret().y) + 1 );
		if( pfi->ViewOrigin().x >= CLayoutInt(0)	)cCmdLine.AppendF( L" -VX=%d", (Int)pfi->ViewOrigin().x + 1 );
		if( pfi->ViewOrigin().y >= CLayoutInt(0)	)cCmdLine.AppendF( L" -VY=%d", (Int)pfi->ViewOrigin().y + 1 );
	}
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = pfi ? pfi->Path() : L"";
	sLoadInfo.eCharCode = pfi ? pfi->Encoding() : CODE_NONE;
	sLoadInfo.bViewMode = bViewMode;
	return OpenNewEditor( hInstance, hWndParent, sLoadInfo, cCmdLine.c_str(), sync, nullptr, bNewWindow );
}
//	To Here Oct. 24, 2000 genta

void CControlTray::ActiveNextWindow(cxx::WindowMessage::Handle hwndParent)
{
	/* 現在開いている編集窓のリストを得る */
	auto pEditNodeArr = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
	int			nRowNum = static_cast<int>(pEditNodeArr.size());
	if(  nRowNum > 0 ){
		/* 自分のウィンドウを調べる */
		int				nGroup = 0;
		int				i;
		for( i = 0; i < nRowNum; ++i ){
			if( hwndParent == pEditNodeArr[i].GetHwnd() )
			{
				nGroup = pEditNodeArr[i].GroupId();
				break;
			}
		}
		if( i < nRowNum ){
			// 前のウィンドウ
			int		j;
			for( j = i - 1; j >= 0; --j ){
				if( nGroup == pEditNodeArr[j].GroupId() )
					break;
			}
			if( j < 0 ){
				for( j = nRowNum - 1; j > i; --j ){
					if( nGroup == pEditNodeArr[j].GroupId() )
						break;
				}
			}
			/* 前のウィンドウをアクティブにする */
			const auto hwndWork = pEditNodeArr[j].GetHwnd();
			ActivateFrameWindow( hwndWork );
			/* 最後のペインをアクティブにする */
			::PostMessage( hwndWork, MYWM_SETACTIVEPANE, cxx::WindowMessage::ToWord(-1), 1 );
		}
	}
}

void CControlTray::ActivePrevWindow(cxx::WindowMessage::Handle hwndParent)
{
	/* 現在開いている編集窓のリストを得る */
	auto pEditNodeArr = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
	int			nRowNum = static_cast<int>(pEditNodeArr.size());
	if(  nRowNum > 0 ){
		/* 自分のウィンドウを調べる */
		int				nGroup = 0;
		int				i;
		for( i = 0; i < nRowNum; ++i ){
			if( hwndParent == pEditNodeArr[i].GetHwnd() ){
				nGroup = pEditNodeArr[i].GroupId();
				break;
			}
		}
		if( i < nRowNum ){
			// 次のウィンドウ
			int		j;
			for( j = i + 1; j < nRowNum; ++j ){
				if( nGroup == pEditNodeArr[j].GroupId() )
					break;
			}
			if( j >= nRowNum ){
				for( j = 0; j < i; ++j ){
					if( nGroup == pEditNodeArr[j].GroupId() )
						break;
				}
			}
			/* 次のウィンドウをアクティブにする */
			const auto hwndWork = pEditNodeArr[j].GetHwnd();
			ActivateFrameWindow( hwndWork );
			/* 最初のペインをアクティブにする */
			::PostMessage( hwndWork, MYWM_SETACTIVEPANE, cxx::WindowMessage::ToWord(-1), 0 );
		}
	}
}

/*!	サクラエディタの全終了

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
	@date 2006.12.25 ryoji 複数の編集ウィンドウを閉じるときの確認（引数追加）
*/
void CControlTray::TerminateApplication(
	cxx::WindowMessage::Handle hWndFrom	//!< [in] 呼び出し元のウィンドウハンドル
)
{
	const auto shared = legacy::shareddata::RequireSharedDataCapabilities();

	/* 現在の編集ウィンドウの数を調べる */
	if (shared.Settings().ConfirmExit() &&	//終了時の確認
		0 < CAppNodeGroupHandle(0).GetEditorWindowsNum() &&
		IDYES != ::MessageBoxF(
				hWndFrom,
				MB_YESNO | MB_APPLMODAL | MB_ICONQUESTION,
				GSTR_APPNAME,
				LS(STR_TRAY_EXITALL)
			) ){
				return;
	}

	/* 「すべてのウィンドウを閉じる」要求 */	//Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更
	if (const auto bCheckConfirm = shared.Settings().ConfirmExit();	// 2006.12.25 ryoji 終了確認済みならそれ以上は確認しない
		CloseAllEditor(bCheckConfirm, hWndFrom, TRUE, 0)) {	// 2006.12.25, 2007.02.13 ryoji 引数追加
		// Closing the last editor may already have withdrawn the tray endpoint.
		// A null destination would post WM_CLOSE to this thread instead.
		if (const auto tray = cxx::WindowMessage::Sender(shared.WindowEndpoints().Snapshot().TrayWindow())) {
			::PostMessageAny(tray, WM_CLOSE, 0, 0);
		}
	}
	return;
}

/*!	すべてのウィンドウを閉じる

	@date Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更
	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
	@date 2006.12.25 ryoji 複数の編集ウィンドウを閉じるときの確認（引数追加）
	@date 2007.02.13 ryoji 「編集の全終了」を示す引数(bExit)を追加
	@date 2007.06.20 ryoji nGroup引数を追加
*/
BOOL CControlTray::CloseAllEditor(
	BOOL	bCheckConfirm,	//!< [in] [すべて閉じる]確認オプションに従って問い合わせをするかどうか
	cxx::WindowMessage::Handle	hWndFrom,		//!< [in] 呼び出し元のウィンドウハンドル
	BOOL	bExit,			//!< [in] TRUE: 編集の全終了 / FALSE: すべて閉じる
	int		nGroup			//!< [in] グループID
)
{
	const auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(false);
	if (editors.empty()) return TRUE;
	return CAppNodeGroupHandle(nGroup).RequestCloseEditor(editors, bExit, bCheckConfirm, hWndFrom);
}

/*! ポップアップメニュー(トレイ左ボタン) */
int	CControlTray::CreatePopUpMenu_L( void )
{
	int			i;
	int			j;
	int			nId;
	HMENU		hMenuTop;
	HMENU		hMenu;
	HMENU		hMenuPopUp;
	POINT		po;
	RECT		rc;

	//本当はセマフォにしないとだめ
	if( m_bUseTrayMenu ) return -1;
	m_bUseTrayMenu = true;

	m_cMenuDrawer.ResetContents();
	CFileNameManager::getInstance()->TransformFileName_MakeCache();

	// リソースを使わないように
	hMenuTop = ::CreatePopupMenu();
	hMenu = ::CreatePopupMenu();
	m_cMenuDrawer.MyAppendMenu( hMenuTop, MF_BYPOSITION | MF_STRING | MF_POPUP, (UINT_PTR)hMenu, L"TrayL", L"" );

	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_FILENEW, L"", L"N", FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_FILEOPEN, L"", L"O", FALSE );

	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_GREP_DIALOG, L"", L"G", FALSE );
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );

	/* MRUリストのファイルのリストをメニューにする */
//@@@ 2001.12.26 YAZAKI MRUリストは、CMRUに依頼する
	const CMRUFile cMRU;
	hMenuPopUp = cMRU.CreateMenu( &m_cMenuDrawer );	//	ファイルメニュー
	int nEnable = (cMRU.MenuLength() > 0 ? 0 : MF_GRAYED);
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING | MF_POPUP | nEnable, (UINT_PTR)hMenuPopUp , LS( F_FILE_RCNTFILE_SUBMENU ), L"F" );

	/* 最近使ったフォルダーのメニューを作成 */
//@@@ 2001.12.26 YAZAKI OPENFOLDERリストは、CMRUFolderにすべて依頼する
	const CMRUFolder cMRUFolder;
	hMenuPopUp = cMRUFolder.CreateMenu( &m_cMenuDrawer );
	nEnable = (cMRUFolder.MenuLength() > 0 ? 0 : MF_GRAYED);
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING | MF_POPUP| nEnable, (UINT_PTR)hMenuPopUp, LS( F_FILE_RCNTFLDR_SUBMENU ), L"D" );

	/* 履歴の管理のメニューを作成 */
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_FAVORITE, L"", L"M", FALSE );

	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_FILESAVEALL, L"", L"Z", FALSE );	// Jan. 24, 2005 genta

	/* 現在開いている編集窓のリストをメニューにする */
	j = 0;
	for (i = 0; const auto* node = m_pShareData->WindowNodes().At(i); ++i) {
		if (IsSakuraMainWindow(node->GetHwnd())) {
			++j;
			break;
		}
	}

	if( j > 0 ){
		m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );

		NONCLIENTMETRICS met;
		met.cbSize = CCSIZEOF_STRUCT(NONCLIENTMETRICS, lfMessageFont);
		::SystemParametersInfo(SPI_GETNONCLIENTMETRICS, met.cbSize, &met, met.cbSize);
		CDCFont dcFont(met.lfMenuFont);

		j = 0;
		for (i = 0; const auto* windowNode = m_pShareData->WindowNodes().At(i); ++i) {
			const auto window = windowNode->GetHwnd();
			const int untitledNumber = windowNode->GetId();
			if (IsSakuraMainWindow(window)) {
				// The receiver may reorder the shared list during the lookup.
				cxx::WindowMessage::Send<void>(window, MYWM_GETFILEINFO);
				const auto pfi = &m_pShareData->Exchange().FileInfo();

				// メニューラベル。1からアクセスキーを振る
				WCHAR		szMenu[100 + MAX_PATH * 2];	//	Jan. 19, 2001 genta
				CFileNameManager::getInstance()->GetMenuFullLabel_WinList( szMenu, int(std::size(szMenu)), pfi, untitledNumber, i, dcFont.GetHDC() );
				m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, IDM_SELWINDOW + i, szMenu, L"", FALSE );
				++j;
			}
		}
	}
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_EXITALLEDITORS, L"", L"Q", FALSE );	//Oct. 17, 2000 JEPRO 名前を変更(F_FILECLOSEALL→F_WIN_CLOSEALL)	//Feb. 18, 2001 JEPRO アクセスキー変更(L→Q)	// 2006.10.21 ryoji 表示文字列変更	// 2007.02.13 ryoji →F_EXITALLEDITORS
	if( j == 0 ){
		::EnableMenuItem( hMenu, F_EXITALLEDITORS, MF_BYCOMMAND | MF_GRAYED );	//Oct. 17, 2000 JEPRO 名前を変更(F_FILECLOSEALL→F_WIN_CLOSEALL)	// 2007.02.13 ryoji →F_EXITALLEDITORS
		::EnableMenuItem( hMenu, F_FILESAVEALL, MF_BYCOMMAND | MF_GRAYED );	// Jan. 24, 2005 genta
	}

	//	Jun. 9, 2001 genta ソフトウェア名改称
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_EXITALL, L"", L"X", FALSE );	//Dec. 26, 2000 JEPRO F_に変更

	po.x = 0;
	po.y = 0;
	::GetCursorPos( &po );
	po.y -= 4;

	rc.left = 0;
	rc.right = 0;
	rc.top = 0;
	rc.bottom = 0;

	::SetForegroundWindow( GetTrayHwnd() );
	nId = ::TrackPopupMenu(
		hMenu,
		TPM_BOTTOMALIGN
		| TPM_RIGHTALIGN
		| TPM_RETURNCMD
		| TPM_LEFTBUTTON
		/*| TPM_RIGHTBUTTON*/
		,
		po.x,
		po.y,
		0,
		GetTrayHwnd(),
		&rc
	);
	::PostMessageAny( GetTrayHwnd(), WM_USER + 1, 0, 0 );
	::DestroyMenu( hMenuTop );
//	MYTRACE( L"nId=%d\n", nId );

	m_bUseTrayMenu = false;

	return nId;
}

//キーワード：トレイ右クリックメニュー順序
//	Oct. 12, 2000 JEPRO ポップアップメニュー(トレイ左ボタン) を参考にして新たに追加した部分

/*! ポップアップメニュー(トレイ右ボタン) */
int	CControlTray::CreatePopUpMenu_R( void )
{
	int		nId;
	HMENU	hMenuTop;
	HMENU	hMenu;
	POINT	po;
	RECT	rc;

	//本当はセマフォにしないとだめ
	if( m_bUseTrayMenu ) return -1;
	m_bUseTrayMenu = true;

	m_cMenuDrawer.ResetContents();

	// リソースを使わないように
	hMenuTop = ::CreatePopupMenu();
	hMenu = ::CreatePopupMenu();
	m_cMenuDrawer.MyAppendMenu( hMenuTop, MF_BYPOSITION | MF_STRING | MF_POPUP, (UINT_PTR)hMenu, L"TrayR", L"" );

	/* トレイ右クリックの「ヘルプ」メニュー */
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_HELP_CONTENTS , L"", L"O", FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_HELP_SEARCH , L"", L"S", FALSE );	//Nov. 25, 2000 JEPRO 「トピックの」→「キーワード」に変更
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_TYPE_LIST, L"", L"L", FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_OPTION, L"", L"C", FALSE );
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_ABOUT, L"", L"A", FALSE );	//Dec. 25, 2000 JEPRO F_に変更
	m_cMenuDrawer.MyAppendMenuSep( hMenu, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr, FALSE );
	//	Jun. 18, 2001 genta ソフトウェア名改称
	m_cMenuDrawer.MyAppendMenu( hMenu, MF_BYPOSITION | MF_STRING, F_EXITALL, L"", L"X", FALSE );

	po.x = 0;
	po.y = 0;
	::GetCursorPos( &po );
	po.y -= 4;

	rc.left = 0;
	rc.right = 0;
	rc.top = 0;
	rc.bottom = 0;

	::SetForegroundWindow( GetTrayHwnd() );
	nId = ::TrackPopupMenu(
		hMenu,
		TPM_BOTTOMALIGN
		| TPM_RIGHTALIGN
		| TPM_RETURNCMD
		| TPM_LEFTBUTTON
		/*| TPM_RIGHTBUTTON*/
		,
		po.x,
		po.y,
		0,
		GetTrayHwnd(),
		&rc
	);
	::PostMessageAny( GetTrayHwnd(), WM_USER + 1, 0, 0 );
	::DestroyMenu( hMenuTop );
//	MYTRACE( L"nId=%d\n", nId );

	m_bUseTrayMenu = false;

	return nId;
}

/*!
	@brief WM_DESTROY 処理
	@date 2006.07.09 ryoji 新規作成
*/
void CControlTray::OnDestroy()
{
	m_editCheckTimer.Stop();
	cxx::WindowMessage::Handle hwndExitingDlg = nullptr;

	if (GetTrayHwnd() == nullptr)
		return;	// 既に破棄されている

	// ホットキーの破棄
	::UnregisterHotKey( GetTrayHwnd(), ID_HOTKEY_TRAYMENU );

	// 2006.07.09 ryoji 共有データ保存を CControlProcess::Terminate() から移動
	//
	// 「タスクトレイに常駐しない」設定でエディタ画面（Normal Process）を立ち上げたまま
	// セッション終了するような場合でも共有データ保存が行われなかったり中断されることが
	// 無いよう、ここでウィンドウが破棄される前に保存する
	//

	/* 終了ダイアログを表示する */
	if( m_pShareData->CommonSettings().m_sGeneral.m_bDispExitingDialog ){
		/* 終了中ダイアログの表示 */
		hwndExitingDlg = ::CreateDialog(
			m_hInstance,
			MAKEINTRESOURCE( IDD_EXITING ),
			GetTrayHwnd()/*::GetDesktopWindow()*/,
			ExitingDlgProc
		);
		::ShowWindow( hwndExitingDlg, SW_SHOW );
	}

	/* 共有データの保存 */
	CShareData_IO::SaveShareData();

	/* 終了ダイアログを表示する */
	if( m_pShareData->CommonSettings().m_sGeneral.m_bDispExitingDialog ){
		/* 終了中ダイアログの破棄 */
		::DestroyWindow( hwndExitingDlg );
	}

	if( m_bCreatedTrayIcon ){	/* トレイにアイコンを作った */
		TrayMessage(NIM_DELETE, nullptr, nullptr);
	}

	m_hWnd = nullptr;
}
