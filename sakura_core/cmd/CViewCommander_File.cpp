/*!	@file
@brief CViewCommanderクラスのコマンド(ファイル操作系)関数群

	2012/12/20	CViewCommander.cppから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, jepro
	Copyright (C) 2002, YAZAKI, genta
	Copyright (C) 2003, MIK, genta, かろと, Moca
	Copyright (C) 2004, genta
	Copyright (C) 2005, genta
	Copyright (C) 2006, ryoji, maru
	Copyright (C) 2007, ryoji, maru, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <algorithm>
#include "CViewCommander.h"
#include "cxx/WindowMessage.hpp"
#include "CViewCommander_inline.h"

#include <Shlwapi.h>
#include "_main/CControlTray.h"
#include "uiparts/CWaitCursor.h"
#include "dlg/CDlgProperty.h"
#include "dlg/CDlgCancel.h"// 2002/2/8 hor
#include "dlg/CDlgProfileMgr.h"
#include "doc/CDocReader.h"	//  Command_PROPERTY_FILE for _DEBUG
#include "print/CPrintPreview.h"
#include "io/CBinaryStream.h"
#include "io/CFileLoad.h"
#include "env/CWriteManager.h"
#include "CEditApp.h"
#include "recent/CMRUFile.h"
#include "util/shell.h"
#include "util/window.h"
#include "charset/CCodeFactory.h"
#include "plugin/CPlugin.h"
#include "plugin/CJackManager.h"
#include "env/CSakuraEnvironment.h"
#include "debug/CRunningTimer.h"
#include "util/os.h"
#include "apiwrap/CommonControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "config/app_constants.h"

/* 新規作成 */
bool CViewCommander::Command_FILENEW( void )
{
	/* 新たな編集ウィンドウを起動 */
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = L"";
	sLoadInfo.eCharCode = CODE_NONE;
	sLoadInfo.bViewMode = false;
	std::wstring curDir = CSakuraEnvironment::GetDlgInitialDir();
	return CControlTray::OpenNewEditor( G_AppInstance(), m_pCommanderView->GetHwnd(), sLoadInfo,
		L"-NEWUNTITLED", false, curDir.c_str(), false );
}

/* 新規作成（新しいウインドウで開く） */
void CViewCommander::Command_FILENEW_NEWWINDOW( void )
{
	/* 新たな編集ウィンドウを起動 */
	SLoadInfo sLoadInfo;
	sLoadInfo.cFilePath = L"";
	sLoadInfo.eCharCode = CODE_DEFAULT;
	sLoadInfo.bViewMode = false;
	std::wstring curDir = CSakuraEnvironment::GetDlgInitialDir();
	CControlTray::OpenNewEditor( G_AppInstance(), m_pCommanderView->GetHwnd(), sLoadInfo,
		nullptr,
		false,
		curDir.c_str(),
		true
		);
	return;
}

/*! @brief ファイルを開く

	@date 2003.03.30 genta 「閉じて開く」から利用するために引数追加
	@date 2004.10.09 genta 実装をCEditDocへ移動
*/
CViewCommander::FileOpenResult CViewCommander::Command_FILEOPEN( const WCHAR* filename, ECodeType nCharCode, bool bViewMode, const WCHAR* defaultName )
{
	// CFilePath has a fixed capacity. Never open a truncated explicit path.
	if (filename && wcslen(filename) >= _MAX_PATH) return FileOpenResult::Failed;
	if( !IsValidCodeType(nCharCode) && nCharCode != CODE_AUTODETECT ){
		nCharCode = CODE_AUTODETECT;
	}
	//ロード情報
	SLoadInfo sLoadInfo(filename?filename:L"", nCharCode, bViewMode);
	std::vector<std::wstring> files;
	bool allDelegated = true;

	//必要であれば「ファイルを開く」ダイアログ
	if(!sLoadInfo.cFilePath.IsValidPath()){
		std::wstring defName = (defaultName ? defaultName : L"");
		if( !defName.empty() ){
			WCHAR szPath[_MAX_PATH];
			WCHAR szDir[_MAX_DIR];
			WCHAR szName[_MAX_FNAME];
			WCHAR szExt  [_MAX_EXT];
			my_splitpath_w(defName.c_str(), szPath, szDir, szName, szExt);
			wcscat(szPath, szDir);
			if( 0 == wmemicmp(defName.c_str(), szPath) ){
				// defNameはフォルダー名だった
			}else{
				CFilePath path(defName.c_str());
				if( 0 == wmemicmp(path.GetDirPath().c_str(), szPath) ){
					// フォルダー名までは実在している
					sLoadInfo.cFilePath = defName.c_str();
				}
			}
		}
		bool bDlgResult = GetDocument()->m_cDocFileOperation.OpenFileDialog(
			defName.length()==0 ? nullptr : defName.c_str(),	//[in]  フォルダー
			&sLoadInfo,							//[out] ロード情報受け取り
			files								//[out] ファイル名
		);
		if (!bDlgResult) return FileOpenResult::Cancelled;
		if (files.empty()) return FileOpenResult::Failed;
		const auto& frame = m_pCommanderView->Frame();

		const auto oversized = std::find_if(files.begin(), files.end(), [](const auto& path) {
			return path.length() >= _MAX_PATH;
		});
		if (oversized != files.end()) {
			ErrorMessage(frame.GetHwnd(), LS(STR_ERR_FILEPATH_TOO_LONG), oversized->c_str());
			return FileOpenResult::Failed;
		}
		sLoadInfo.cFilePath = files[0].c_str();
		// 他のファイルは新規ウィンドウ
		int nSize = (int)files.size();
		for( int i = 1; i < nSize; i++ ){
			SLoadInfo sFilesLoadInfo = sLoadInfo;
			sFilesLoadInfo.cFilePath = files[i].c_str();
			if (!CControlTray::OpenNewEditor(
				G_AppInstance(),
				frame.GetHwnd(),
				sFilesLoadInfo,
				nullptr,
				true
			)) allDelegated = false;
		}
	}

	//開く
	// FileLoad reports local completion only. Activation and hand-off both
	// interrupt the local load, but a failed child launch must remain visible.
	const bool loaded = GetDocument()->m_cDocFileOperation.FileLoad( &sLoadInfo );
	return allDelegated && (loaded || sLoadInfo.bOpened || sLoadInfo.bDelegated)
		? FileOpenResult::Succeeded : FileOpenResult::Failed;
}

/*! 上書き保存

	F_FILESAVEALLとの組み合わせのみで使われるコマンド．
	@param warnbeep [in] true: 保存不要 or 保存禁止のときに警告を出す
	@param askname	[in] true: ファイル名未設定の時に入力を促す

	@date 2004.02.28 genta 引数warnbeep追加
	@date 2005.01.24 genta 引数askname追加

*/
bool CViewCommander::Command_FILESAVE( bool warnbeep, bool askname )
{
	CEditDoc* pcDoc = GetDocument();

	//ファイル名が指定されていない場合は「名前を付けて保存」のフローへ遷移
	if( !GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ){
		if( !askname )
			return false;	// 保存しない
		return pcDoc->m_cDocFileOperation.FileSaveAs();
	}

	//セーブ情報
	auto sSaveInfo = pcDoc->SaveRequest(SSaveInfo::Target::Overwrite);

	//上書き処理
	return pcDoc->m_cDocFileOperation.DoSaveFlow(&sSaveInfo, !warnbeep);
}

/* 名前を付けて保存ダイアログ */
bool CViewCommander::Command_FILESAVEAS_DIALOG(const WCHAR* fileNameDef,ECodeType eCodeType, EEolType eEolType)
{
	return 	GetDocument()->m_cDocFileOperation.FileSaveAs(fileNameDef, eCodeType, eEolType, true);
}

/* 名前を付けて保存
	filenameで保存。NULLは厳禁。
*/
BOOL CViewCommander::Command_FILESAVEAS( const WCHAR* filename, EEolType eEolType )
{
	return 	GetDocument()->m_cDocFileOperation.FileSaveAs(filename, CODE_NONE, eEolType, false);
}

/*!	全て上書き保存

	編集中の全てのウィンドウで上書き保存を行う．
	ただし，上書き保存の指示を出すのみで実行結果の確認は行わない．

	上書き禁止及びファイル名未設定のウィンドウでは何も行わない．

	@date 2005.01.24 genta 新規作成
*/
BOOL CViewCommander::Command_FILESAVEALL( void )
{
	CAppNodeGroupHandle(0).SendMessageToAllEditors(
		WM_COMMAND,
		MAKELONG( F_FILESAVE_QUIET, 0 ),
		0,
		nullptr
	);
	return TRUE;
}

/* 閉じて(無題) */	//Oct. 17, 2000 jepro 「ファイルを閉じる」というキャプションを変更
void CViewCommander::Command_FILECLOSE( void )
{
	GetDocument()->m_cDocFileOperation.FileClose();
}

/*! @brief 閉じて開く

	@date 2003.03.30 genta 開くダイアログでキャンセルしたとき元のファイルが残るように。
*/
void CViewCommander::Command_FILECLOSE_OPEN()
{
	(void)GetDocument()->m_cDocFileOperation.FileCloseOpen( SLoadInfo(nullptr, CODE_AUTODETECT, false) );
}

//! ファイルの再オープン
bool CViewCommander::Command_FILE_REOPEN(
	ECodeType	nCharCode,	//!< [in] 開き直す際の文字コード
	bool		bNoConfirm	//!< [in] ファイルが更新された場合に確認を行わ「ない」かどうか。true:確認しない false:確認する
)
{
	CEditDoc* pcDoc = GetDocument();
	const auto revision = pcDoc->m_cDocLineMgr.GetTextRevision();
	const std::wstring path = pcDoc->m_cDocFile.GetFilePath();
	if( !bNoConfirm && fexist(pcDoc->m_cDocFile.GetFilePath()) && pcDoc->m_cDocEditor.IsModified() ){
		int nDlgResult = MYMESSAGEBOX(
			m_pCommanderView->GetHwnd(),
			MB_OKCANCEL | MB_ICONQUESTION | MB_TOPMOST,
			GSTR_APPNAME,
			LS(STR_ERR_CEDITVIEW_CMD29),
			pcDoc->m_cDocFile.GetFilePath()
		);
		if (nDlgResult != IDOK || revision != pcDoc->m_cDocLineMgr.GetTextRevision() ||
			path != pcDoc->m_cDocFile.GetFilePath()) return false;
	}
	return pcDoc->m_cDocFileOperation.ReloadCurrentFile(nCharCode);
}

/* 印刷 */
void CViewCommander::Command_PRINT( void )
{
	// 使っていない処理を削除 2003.05.04 かろと
	Command_PRINT_PREVIEW();

	/* 印刷実行 */
	GetEditWindow()->m_pPrintPreview->OnPrint();
}

/* 印刷プレビュー */
void CViewCommander::Command_PRINT_PREVIEW( void )
{
	/* 印刷プレビューモードのオン/オフ */
	GetEditWindow()->PrintPreviewModeONOFF();
	return;
}

/* 印刷のページレイアウトの設定 */
void CViewCommander::Command_PRINT_PAGESETUP( void )
{
	/* 印刷ページ設定 */
	GetEditWindow()->OnPrintPageSetting();
	return;
}

//From Here Feb. 10, 2001 JEPRO 追加
/* C/C++ヘッダーファイルまたはソースファイル オープン機能 */
BOOL CViewCommander::Command_OPEN_HfromtoC( BOOL bCheckOnly )
{
	if ( Command_OPEN_HHPP( bCheckOnly, FALSE ) )	return TRUE;
	if ( Command_OPEN_CCPP( bCheckOnly, FALSE ) )	return TRUE;
	if (!bCheckOnly) ErrorBeep();
	return FALSE;
// 2002/03/24 YAZAKI コードの重複を削減
// 2003.06.28 Moca コメントとして残っていたコードを削除
}

/* C/C++ヘッダーファイル オープン機能 */		//Feb. 10, 2001 jepro	説明を「インクルードファイル」から変更
//BOOL CViewCommander::Command_OPENINCLUDEFILE( BOOL bCheckOnly )
BOOL CViewCommander::Command_OPEN_HHPP( BOOL bCheckOnly, BOOL bBeepWhenMiss )
{
	// 2003.06.28 Moca ヘッダー・ソースのコードを統合＆削除
	static const WCHAR* source_ext[] = { L"c", L"cpp", L"cxx", L"cc", L"cp", L"c++" };
	static const WCHAR* header_ext[] = { L"h", L"hpp", L"hxx", L"hh", L"hp", L"h++" };
	return m_pCommanderView->OPEN_ExtFromtoExt(
		bCheckOnly, bBeepWhenMiss, source_ext, header_ext,
		int(std::size(source_ext)), int(std::size(header_ext)),
		LS(STR_ERR_CEDITVIEW_CMD08) );
}

/* C/C++ソースファイル オープン機能 */
//BOOL CViewCommander::Command_OPENCCPP( BOOL bCheckOnly )	//Feb. 10, 2001 JEPRO	コマンド名を若干変更
BOOL CViewCommander::Command_OPEN_CCPP( BOOL bCheckOnly, BOOL bBeepWhenMiss )
{
	// 2003.06.28 Moca ヘッダー・ソースのコードを統合＆削除
	static const WCHAR* source_ext[] = { L"c", L"cpp", L"cxx", L"cc", L"cp", L"c++" };
	static const WCHAR* header_ext[] = { L"h", L"hpp", L"hxx", L"hh", L"hp", L"h++" };
	return m_pCommanderView->OPEN_ExtFromtoExt(
		bCheckOnly, bBeepWhenMiss, header_ext, source_ext,
		int(std::size(header_ext)), int(std::size(source_ext)),
		LS(STR_ERR_CEDITVIEW_CMD09));
}

/* Oracle SQL*Plusをアクティブ表示 */
void CViewCommander::Command_ACTIVATE_SQLPLUS( void )
{
	const auto hwndSQLPLUS = ::FindWindow( L"SqlplusWClass", L"Oracle SQL*Plus" );
	if( nullptr == hwndSQLPLUS ){
		ErrorMessage( m_pCommanderView->GetHwnd(), LS( STR_SQLERR_ACTV_BUT_NOT_RUN ) );	//"Oracle SQL*Plusをアクティブ表示します。\n\n\nOracle SQL*Plusが起動されていません。\n"
		return;
	}
	/* Oracle SQL*Plusをアクティブにする */
	/* アクティブにする */
	ActivateFrameWindow( hwndSQLPLUS );
	return;
}

/* Oracle SQL*Plusで実行 */
void CViewCommander::Command_PLSQL_COMPILE_ON_SQLPLUS( void )
{
//	HGLOBAL		hgClip;
//	char*		pszClip;

	const auto hwndSQLPLUS = ::FindWindow( L"SqlplusWClass", L"Oracle SQL*Plus" );
	if( nullptr == hwndSQLPLUS ){
		ErrorMessage( m_pCommanderView->GetHwnd(), LS( STR_SQLERR_EXEC_BUT_NOT_RUN ) );	//"Oracle SQL*Plusで実行します。\n\n\nOracle SQL*Plusが起動されていません。\n"
		return;
	}
	/* テキストが変更されている場合 */
	if( GetDocument()->m_cDocEditor.IsModified() ){
		const int nRet = ::MYMESSAGEBOX(
			m_pCommanderView->GetHwnd(),
			MB_YESNOCANCEL | MB_ICONEXCLAMATION,
			GSTR_APPNAME,
			LS(STR_ERR_CEDITVIEW_CMD18),
			GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ? GetDocument()->m_cDocFile.GetFilePath() : LS(STR_NO_TITLE1)
		);
		switch( nRet ){
		case IDYES: {
			BOOL nBool;
			if( GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ){
				//nBool = HandleCommand( F_FILESAVE, true, 0, 0, 0, 0 );
				nBool = Command_FILESAVE();
			}else{
				//nBool = HandleCommand( F_FILESAVEAS_DIALOG, true, 0, 0, 0, 0 );
				nBool = Command_FILESAVEAS_DIALOG(nullptr, CODE_NONE, EEolType::none);
			}
			if( !nBool ){
				return;
			}
			break;
		}
		case IDNO:
			return;
		case IDCANCEL:
		default:
			return;
		}
	}
	if( GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ){
		/* ファイルパスに空白が含まれている場合はダブルクォーテーションで囲む */
		//	2003.10.20 MIK コード簡略化
		WCHAR szPath[MAX_PATH + 6];
		if (wcschr(GetDocument()->m_cDocFile.GetFilePath(), WCODE::SPACE)) {
			auto_sprintf( szPath, L"@\"%s\"\r\n", GetDocument()->m_cDocFile.GetFilePath() );
		}else{
			auto_sprintf( szPath, L"@%s\r\n", GetDocument()->m_cDocFile.GetFilePath() );
		}
		/* クリップボードにデータを設定 */
		m_pCommanderView->MySetClipboardData( szPath, wcslen( szPath ), false );

		/* Oracle SQL*Plusをアクティブにする */
		/* アクティブにする */
		ActivateFrameWindow( hwndSQLPLUS );

		/* Oracle SQL*Plusにペーストのコマンドを送る */
		DWORD_PTR	dwResult;
		const auto bResult = ::SendMessageTimeoutW(
			hwndSQLPLUS,
			WM_COMMAND,
			MAKELONG( 201, 0 ),
			0,
			SMTO_ABORTIFHUNG | SMTO_NORMAL,
			3000,
			&dwResult
		);
		if( !bResult ){
			TopErrorMessage( m_pCommanderView->GetHwnd(), LS(STR_ERR_CEDITVIEW_CMD20) );
		}
	}else{
		ErrorBeep();
		ErrorMessage( m_pCommanderView->GetHwnd(), LS(STR_ERR_CEDITVIEW_CMD21) );
		return;
	}
	return;
}

/* ブラウズ */
void CViewCommander::Command_BROWSE( void )
{
	if( !GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ){
		ErrorBeep();
		return;
	}
//	char	szURL[MAX_PATH + 64];
//	auto_sprintf( szURL, L"%ls", GetDocument()->m_cDocFile.GetFilePath() );
	/* URLを開く */
//	::ShellExecuteEx( NULL, L"open", szURL, NULL, NULL, SW_SHOW );

    SHELLEXECUTEINFO info; 
    info.cbSize =sizeof(info);
    info.fMask = 0;
    info.hwnd = nullptr;
    info.lpVerb = nullptr;
    info.lpFile = GetDocument()->m_cDocFile.GetFilePath();
    info.lpParameters = nullptr;
    info.lpDirectory = nullptr;
    info.nShow = SW_SHOWNORMAL;
    info.hInstApp = nullptr;
    info.lpIDList = nullptr;
    info.lpClass = nullptr;
    info.hkeyClass = nullptr;
    info.dwHotKey = 0;
    info.hIcon = nullptr;

	::ShellExecuteEx(&info);

	return;
}

/* ビューモード */
void CViewCommander::Command_VIEWMODE( void )
{
	//ビューモードを反転
	CAppMode::getInstance()->SetViewMode(!CAppMode::getInstance()->IsViewMode());

	// 排他制御の切り替え
	// ※ビューモード ON 時は排他制御 OFF、ビューモード OFF 時は排他制御 ON の仕様（>>data:5262）を即時反映する
	GetDocument()->m_cDocFileOperation.DoFileUnlock();	// ファイルの排他ロック解除
	GetDocument()->m_cDocLocker.CheckWritable(!CAppMode::getInstance()->IsViewMode());	// ファイル書込可能のチェック
	if( GetDocument()->m_cDocLocker.IsDocWritable() ){
		GetDocument()->m_cDocFileOperation.DoFileLock();	// ファイルの排他ロック
	}

	// 親ウィンドウのタイトルを更新
	GetEditWindow()->UpdateCaption();
}

/* ファイルのプロパティ */
void CViewCommander::Command_PROPERTY_FILE( void )
{
#ifdef _DEBUG
	{
		/* 全行データを返すテスト */
		wchar_t*	pDataAll;
		int		nDataAllLen;
		CRunningTimer cRunningTimer( L"CViewCommander::Command_PROPERTY_FILE 全行データを返すテスト" );
		cRunningTimer.Reset();
		pDataAll = CDocReader(GetDocument()->m_cDocLineMgr).GetAllData( &nDataAllLen );
//		MYTRACE( L"全データ取得             (%dバイト) 所要時間(ミリ秒) = %d\n", nDataAllLen, cRunningTimer.Read() );
		free( pDataAll );
		pDataAll = nullptr;
//		MYTRACE( L"全データ取得のメモリ解放 (%dバイト) 所要時間(ミリ秒) = %d\n", nDataAllLen, cRunningTimer.Read() );
	}
#endif

	CDlgProperty cDlgProperty(*GetDocument());
//	cDlgProperty.Create( G_AppInstance(), m_pCommanderView->GetHwnd(), GetDocument() );
	cDlgProperty.DoModal(G_AppInstance(), m_pCommanderView->GetHwnd());
	return;
}

void CViewCommander::Command_PROFILEMGR( void )
{
	CDlgProfileMgr profMgr;
	if( profMgr.DoModal(G_AppInstance(), m_pCommanderView->GetHwnd()) ){
		WCHAR szOpt[MAX_PATH+10];
		auto_sprintf( szOpt, L"-PROF=\"%s\"", profMgr.SelectedName() );
		SLoadInfo sLoadInfo;
		sLoadInfo.cFilePath = L"";
		sLoadInfo.eCharCode = CODE_DEFAULT;
		sLoadInfo.bViewMode = false;
		CControlTray::OpenNewEditor( G_AppInstance(), m_pCommanderView->GetHwnd(), sLoadInfo, szOpt, false, nullptr, false );
	}
}

/* ファイルの場所を開く */
void CViewCommander::Command_OPEN_FOLDER_IN_EXPLORER(void)
{
	if (!GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath()) {
		ErrorBeep();
		return;
	}

	// ドキュメントパスを変数に入れる
	LPCWSTR pszDocPath = GetDocument()->m_cDocFile.GetFilePath();

	// Windows Explorerの引数を作る
	CNativeW explorerCommand;
	explorerCommand.AppendStringF(L"/select,\"%s\"", pszDocPath);
	LPCWSTR pszExplorerCommand = explorerCommand.GetStringPtr();

	auto hInstance = ::ShellExecute(GetMainWindow(), L"open", L"explorer.exe", pszExplorerCommand, nullptr, SW_SHOWNORMAL);
	// If the function succeeds, it returns a value greater than 32. 
	if (hInstance <= (decltype(hInstance))32) {
		ErrorBeep();
		return;
	}

	return;
}

/* コマンドプロンプトを開く */
void CViewCommander::Command_OPEN_COMMAND_PROMPT(BOOL isAdmin)
{
	if (!GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath()) {
		ErrorBeep();
		return;
	}
	
	/* UNC パスに対してコマンドプロンプトを開けないので弾く */
	if (PathIsUNCW(GetDocument()->m_cDocFile.GetFilePath())) {
		ErrorBeep();
		return;
	}

	std::wstring strFolder(GetDocument()->m_cDocFile.GetFilePathClass().GetDirPath());

	/*
		以下のコマンドを実行する
		cmd.exe /k cd /d "<ディレクトリパス>"
		
		ShellExecuteW の第四引数に、ディレクトリパスを渡して、引数を空にしても実現できるが
		その場合、管理者用のコマンドプロンプトに対しては動作しない。
		
		/k で cd コマンドを実行する方法なら、管理者用のコマンドプロンプトでも動作する
	*/
	CNativeW cmdExeParam;
	cmdExeParam.AppendStringF(L"/k cd /d \"%s\"", strFolder.c_str());
	LPCWSTR pszcmdExeParam = cmdExeParam.GetStringPtr();

	/* 環境変数 COMSPEC から cmd.exe のパスを取得する */
	WCHAR szCmdExePathBuf[MAX_PATH];
	if (::GetEnvironmentVariableW(L"COMSPEC", szCmdExePathBuf, int(std::size(szCmdExePathBuf))) == 0) {
		ErrorBeep();
		return;
	}

	LPCWSTR pVerb = L"open";
	if (isAdmin)
	{
		pVerb = L"runas";
	}

#ifndef _WIN64
	/*
		64bit OS で 32bit アプリからコマンドプロンプトを起動する場合
		通常は 32bit 版のコマンドプロンプトが開かれる。

		Wow64 の FileSystem Redirection を一時的にオフにすることにより 64bit 版の
		コマンドプロンプトを起動する
	*/
	CDisableWow64FsRedirect wow64Redirect(TRUE);
#endif
	auto hInstance = ::ShellExecuteW(nullptr, pVerb, szCmdExePathBuf, pszcmdExeParam, strFolder.c_str(), SW_SHOWNORMAL);
	// If the function succeeds, it returns a value greater than 32. 
	if (hInstance <= (decltype(hInstance))32) {
		ErrorBeep();
		return;
	}
}

/* PowerShellを開く */
void CViewCommander::Command_OPEN_POWERSHELL(BOOL isAdmin)
{
	if (!GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath()) {
		ErrorBeep();
		return;
	}

	std::wstring strFolder(GetDocument()->m_cDocFile.GetFilePathClass().GetDirPath());

	/*
		PowerShell でコマンドレットを実行するために -Command を使用する
		Set-Location -Path 'ディレクトリ' で指定したディレクトリに移動する
		-Command を使用する際は -NoExit を指定して PowerShell が終了しないようにする
		(-NoExit がない場合は -Command で指定したコマンドレットが終了すると PowerShellも終了する)
	*/

	// PowerShell の単一引用符文字列内でシングルクォートを '' にエスケープする (OS コマンドインジェクション対策)
	std::wstring strFolderEscaped = strFolder;
	for (size_t pos = 0; (pos = strFolderEscaped.find(L'\'', pos)) != std::wstring::npos; pos += 2)
	{
		strFolderEscaped.replace(pos, 1, L"''");
	}

	CNativeW cmdExeParam;
	cmdExeParam.AppendStringF(L"-NoExit -Command \"Set-Location -Path '%s'\"", strFolderEscaped.c_str());
	LPCWSTR pszcmdExeParam = cmdExeParam.GetStringPtr();

	LPCWSTR pVerb = L"open";
	if (isAdmin)
	{
		pVerb = L"runas";
	}

#ifndef _WIN64
	/*
		64bit OS で 32bit アプリから PowerShell を起動する場合
		通常は 32bit 版の PowerShell が開かれる。

		Wow64 の FileSystem Redirection を一時的にオフにすることにより 64bit 版の
		PowerShell を起動する
	*/
	CDisableWow64FsRedirect wow64Redirect(TRUE);
#endif
	auto hInstance = ::ShellExecuteW(nullptr, pVerb, L"powershell.exe", pszcmdExeParam, strFolder.c_str(), SW_SHOWNORMAL);
	// If the function succeeds, it returns a value greater than 32. 
	if (hInstance <= (decltype(hInstance))32) {
		ErrorBeep();
		return;
	}
}

/* 編集の全終了 */	// 2007.02.13 ryoji 追加
void CViewCommander::Command_EXITALLEDITORS( void )
{
	CControlTray::CloseAllEditor( TRUE, GetMainWindow(), TRUE, 0 );
	return;
}

/* サクラエディタの全終了 */	//Dec. 27, 2000 JEPRO 追加
void CViewCommander::Command_EXITALL( void )
{
	CControlTray::TerminateApplication( GetMainWindow() );	// 2006.12.25 ryoji 引数追加
	return;
}

/*!	@brief 編集中の内容を別名保存

	主に編集中の一時ファイル出力などの目的に使用する．
	現在開いているファイル(m_szFilePath)には影響しない．

	@retval	TRUE 正常終了
	@retval	FALSE ファイル作成に失敗

	@author	maru
	@date	2006.12.10 maru 新規作成
*/
BOOL CViewCommander::Command_PUTFILE(
	LPCWSTR		filename,	//!< [in] filename 出力ファイル名
	ECodeType	nCharCode,	//!< [in] nCharCode 文字コード指定
							//!<  @li CODE_xxxxxxxxxx:各種文字コード
							//!<  @li CODE_AUTODETECT:現在の文字コードを維持
	int			nFlgOpt		//!< [in] nFlgOpt 動作オプション
							//!<  @li 0x01:選択範囲を出力 (非選択状態でも空ファイルを出力する)
)
{
	BOOL		bResult = TRUE;
	ECodeType	nSaveCharCode = nCharCode;
	if(filename[0] == L'\0') {
		return FALSE;
	}

	if(nSaveCharCode == CODE_AUTODETECT) nSaveCharCode = GetDocument()->GetDocumentEncoding();

	//	2007.09.08 genta CEditDoc::FileWrite()にならって砂時計カーソル
	CWaitCursor cWaitCursor( m_pCommanderView->GetHwnd() );

	std::unique_ptr<CCodeBase> pcSaveCode( CCodeFactory::CreateCodeBase(nSaveCharCode,0) );

	bool bBom = false;
	if (CCodeTypeName(nSaveCharCode).UseBom()) {
		bBom = GetDocument()->GetDocumentBomExist();
	}

	if(nFlgOpt & 0x01)
	{	/* 選択範囲を出力 */
		try
		{
			// 選択範囲の取得 -> cMem
			CNativeW cMem;
			m_pCommanderView->GetSelectedDataSimple(cMem);

			// BOM追加
			CNativeW cMem2;
			const CNativeW* pConvBuffer;
			if( bBom ){
				CNativeW cmemBom;
				std::unique_ptr<CCodeBase> pcUtf16( CCodeFactory::CreateCodeBase(CODE_UNICODE,0) );
				pcUtf16->GetBom(cmemBom._GetMemory());
				cMem2.AppendNativeData(cmemBom);
				cMem2.AppendNativeData(cMem);
				cMem.Clear();
				pConvBuffer = &cMem2;
			}else{
				pConvBuffer = &cMem;
			}

			// 書き込み時のコード変換 -> cDst
			CMemory cDst;
			pcSaveCode->UnicodeToCode(*pConvBuffer, &cDst);

			//書込
			if( 0 < cDst.GetRawLength() ){
				CBinaryOutputStream out(filename, true);
				out.Write(cDst.GetRawPtr(), cDst.GetRawLength());
			}
		}
		catch(const CError_FileOpen&)
		{
			WarningMessage(
				nullptr,
				LS(STR_SAVEAGENT_OTHER_APP),
				filename
			);
			bResult = FALSE;
		}
		catch(const CError_FileWrite&)
		{
			WarningMessage(
				nullptr,
				LS(STR_ERR_DLGEDITVWCMDNW11)
			);
			bResult = FALSE;
		}
	}
	else {	/* ファイル全体を出力 */
		const auto hwndProgress = GetEditWindow()->m_cStatusBar.GetProgressHwnd();
		if( nullptr != hwndProgress ){
			::ShowWindow( hwndProgress, SW_SHOW );
		}

		// 一時ファイル出力
		EConvertResult eRet = CWriteManager().WriteFile_From_CDocLineMgr(
			GetDocument()->m_cDocLineMgr,
			SSaveInfo(
				filename,
				nSaveCharCode,
				CEol(EEolType::none),
				bBom
			)
		);
		bResult = (eRet != RESULT_FAILURE);

		if(hwndProgress) ::ShowWindow( hwndProgress, SW_HIDE );
	}
	return bResult;
}

/*!	@brief カーソル位置にファイルを挿入

	現在のカーソル位置に指定のファイルを読み込む．

	@param[in] filename 入力ファイル名
	@param[in] nCharCode 文字コード指定
		@li	CODE_xxxxxxxxxx:各種文字コード
		@li	CODE_AUTODETECT:前回文字コードもしくは自動判別の結果による
	@param[in] nFlgOpt 動作オプション（現在は未定義．0を指定のこと）

	@retval	TRUE 正常終了
	@retval	FALSE ファイルオープンに失敗

	@author	maru
	@date	2006.12.10 maru 新規作成
*/
BOOL CViewCommander::Command_INSFILE( LPCWSTR filename, ECodeType nCharCode, [[maybe_unused]] int nFlgOpt )
{
	CFileLoad	cfl(m_pCommanderView->m_pTypeData->Encoding());
	CEol cEol;
	int			nLineNum = 0;

	std::unique_ptr<CDlgCancel> pcDlgCancel;
	int			nOldPercent = -1;
	BOOL		bResult = TRUE;

	if(filename[0] == L'\0') {
		return FALSE;
	}

	//	2007.09.08 genta CEditDoc::FileLoad()にならって砂時計カーソル
	CWaitCursor cWaitCursor( m_pCommanderView->GetHwnd() );

	// 範囲選択中なら挿入後も選択状態にするため	/* 2007.04.29 maru */
	BOOL	bBeforeTextSelected = m_pCommanderView->GetSelectionInfo().IsTextSelected();
	CLayoutPoint ptFrom;
	if (bBeforeTextSelected){
		ptFrom = m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom();
	}

	ECodeType	nSaveCharCode = nCharCode;
	if(nSaveCharCode == CODE_AUTODETECT) {
		EditInfo    fi;
		const CMRUFile  cMRU;
		if ( cMRU.GetEditInfo( filename, &fi ) ){
				nSaveCharCode = fi.Encoding();
		} else {
			nSaveCharCode = GetDocument()->GetDocumentEncoding();
		}
	}

	/* ここまできて文字コードが決定しないならどこかおかしい */
	if( !IsValidCodeOrCPType(nSaveCharCode) ) nSaveCharCode = CODE_SJIS;

	try{
		bool bBigFile;
#ifdef _WIN64
		bBigFile = true;
#else
		bBigFile = false;
#endif
		// ファイルを開く
		cfl.FileOpen( filename, bBigFile, nSaveCharCode, 0 );

		/* ファイルサイズが65KBを越えたら進捗ダイアログ表示 */
		if ( 0x10000 < cfl.GetFileSize() ) {
			pcDlgCancel = std::make_unique<CDlgCancel>();
			if (const auto dialog = pcDlgCancel->DoModeless(::GetModuleHandle(nullptr), nullptr, IDD_OPERATIONRUNNING)) {
				const auto hwndProgress = ::GetDlgItem(dialog, IDC_PROGRESS);
				ApiWrap::Progress_SetRange( hwndProgress, 0, 101 );
				ApiWrap::Progress_SetPos( hwndProgress, 0);
			}
		}

		// ReadLineはファイルから 文字コード変換された1行を読み出します
		// エラー時はthrow CError_FileRead を投げます
		CNativeW cBuf;
		while( RESULT_FAILURE != cfl.ReadLine( &cBuf, &cEol ) ){

			const wchar_t*	pLine = cBuf.GetStringPtr();
			int			nLineLen = cBuf.GetStringLength();

			++nLineNum;
			Command_INSTEXT(false, { pLine, CLogicInt(nLineLen) });

			/* 進捗ダイアログ有無 */
			if( nullptr == pcDlgCancel ){
				continue;
			}
			/* 処理中のユーザー操作を可能にする */
			if( !::BlockingHook( pcDlgCancel->GetHwnd() ) ){
				break;
			}
			/* 中断ボタン押下チェック */
			if( pcDlgCancel->IsCanceled() ){
				break;
			}
			if( 0 == ( nLineNum & 0xFF ) ){
				const int percent = cfl.GetPercent();
				if (nOldPercent != percent) {
					// BlockingHook pumps messages. Borrow the child again after dispatch.
					if (const auto progress = ::GetDlgItem(pcDlgCancel->GetHwnd(), IDC_PROGRESS)) {
						ApiWrap::Progress_SetPos(progress, percent + 1);
						ApiWrap::Progress_SetPos(progress, percent);
					}
					nOldPercent = percent;
				}
				m_pCommanderView->Redraw();
			}
		}
		// ファイルを明示的に閉じるが、ここで閉じないときはデストラクタで閉じている
		cfl.FileClose();
	} // try
	catch( const CError_FileOpen& ){
		WarningMessage( nullptr, LS(STR_GREP_ERR_FILEOPEN), filename );
		bResult = FALSE;
	}
	catch( const CError_FileRead& ){
		WarningMessage( nullptr, LS(STR_ERR_DLGEDITVWCMDNW12) );
		bResult = FALSE;
	} // 例外処理終わり

	pcDlgCancel.reset();

	if (bBeforeTextSelected){	// 挿入された部分を選択状態に
		m_pCommanderView->GetSelectionInfo().SetSelectArea(
			CLayoutRange(
				ptFrom,
				GetCaret().GetCaretLayoutPos()
				/*
				m_nCaretPosY, m_nCaretPosX
				*/
			)
		);
		m_pCommanderView->GetSelectionInfo().DrawSelectArea();
	}
	m_pCommanderView->Redraw();
	return bResult;
}
