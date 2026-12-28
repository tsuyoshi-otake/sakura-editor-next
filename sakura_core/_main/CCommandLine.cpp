/*!	@file
	@brief コマンドラインパーサ

	@author aroka
	@date	2002/01/08 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta
	Copyright (C) 2002, aroka CControlTrayより分離
	Copyright (C) 2002, genta, Moca
	Copyright (C) 2005, D.S.Koba, genta, susu
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CCommandLine.h"
#include "mem/CMemory.h"
#include <tchar.h>
#include <string.h>
#include <string_view>
#include "debug/CRunningTimer.h"
#include "charset/charcode.h"  // 2006.06.28 rastiv
#include "io/CTextStream.h"
#include "util/shell.h"
#include "util/file.h"
#include "env/CSakuraEnvironment.h"
#include "CSelectLang.h"
#include "util/string_ex.h"
#include <algorithm>
#include <cwchar>

/* コマンドラインオプション用定数 */
#define CMDLINEOPT_R			1002 //!< ビューモード
#define CMDLINEOPT_NOWIN		1003 //!< タスクトレイのみ起動
#define CMDLINEOPT_GREPMODE		1100 //!< Grep実行モードで起動
#define CMDLINEOPT_GREPDLG		1101 //!< サクラエディタが起動すると同時にGrepダイアログを表示
#define CMDLINEOPT_DEBUGMODE	1999 //!< アウトプット用のウィンドウとして起動
#define CMDLINEOPT_NOMOREOPT	1998 //!< これ以降引数無効
#define CMDLINEOPT_AT			11   //!< レスポンスファイルを指定
#define CMDLINEOPT_X			1    //!< ファイルを開いたときのカーソルの桁位置を指定
#define CMDLINEOPT_Y			2    //!< ファイルを開いたときのカーソルの行位置を指定
#define CMDLINEOPT_VX			3    //!< スクロール：ウィンドウ左端の桁位置
#define CMDLINEOPT_VY			4    //!< スクロール：ウィンドウ上端の行位置
#define CMDLINEOPT_TYPE			5    //!< タイプ別設定
#define CMDLINEOPT_CODE			6    //!< 文字コード種別
#define CMDLINEOPT_SX			7    //!< ウィンドウの幅
#define CMDLINEOPT_SY			8    //!< ウィンドウの高さ
#define CMDLINEOPT_WX			9    //!< ウィンドウ左上のX座標
#define CMDLINEOPT_WY			10   //!< ウィンドウ左上のY座標
#define CMDLINEOPT_GKEY			101  //!< Grepの検索文字列
#define CMDLINEOPT_GFILE		102  //!< Grepの検索対象のファイル
#define CMDLINEOPT_GFOLDER		103  //!< Grepの検索対象のフォルダー
#define CMDLINEOPT_GOPT			104  //!< Grepの条件
#define CMDLINEOPT_GCODE		105  //!< Grepでの文字コードを指定
#define CMDLINEOPT_M			106  //!< 起動時に実行するマクロのファイル名を指定
#define CMDLINEOPT_MTYPE		107  //!< マクロの種類を拡張子名で指定
#define CMDLINEOPT_GREPR		108  //!< Grepの置換文字列
#define CMDLINEOPT_GROUP		500  //!< タブモードのグループを指定して開く
#define CMDLINEOPT_PROF			501  //!< プロファイルを選択
#define CMDLINEOPT_PROFMGR		502  //!< プロファイルマネージャを起動時に表示
#define CMDLINEOPT_FOLDER		503  //!< ワークベンチの作業フォルダー
#define CMDLINEOPT_WORKSPACE	504  //!< ワークベンチのワークスペース構成ファイル
#define CMDLINEOPT_EXPLORERPREVIEW 505 //!< Explorerの置換可能なプレビュー入力
#define CMDLINEOPT_PROJECTWINDOW 507 //!< Receive a specific registration through the authenticated Control channel.
#define CMDLINEOPT_NEWUNTITLED 506 //!< Explicit New Text File in a new editor process

/*!
	コマンドラインのチェックを行って、オプション番号と
	引数がある場合はその先頭アドレスを返す。
	CCommandLine::ParseCommandLine()で使われる。

	@return オプションの番号。どれにも該当しないときは0を返す。

	@author genta
	@date Apr. 6, 2001
	@date 2006.10.25 ryoji オプション文字列の大文字小文字を区別しない
*/
int CCommandLine::CheckCommandLine(
	LPWSTR	str,		//!< [in] 検証する文字列（先頭の-は含まない）
	WCHAR** arg,		//!< [out] 引数がある場合はその先頭へのポインタ
	int*	arglen		//!< [out] 引数の長さ
)
{
	/*!
		コマンドラインオプション解析用構造体配列
	*/
	struct Option {
		const std::wstring_view name;
		const int code = 0;
		const bool allowEmpty = false;
	};

	/*!
		コマンドラインオプション
		後ろに引数を取らないもの
	*/
	static constexpr Option flags[] = {
		{L"R", CMDLINEOPT_R},
		{L"-", CMDLINEOPT_NOMOREOPT},
		{L"NOWIN", CMDLINEOPT_NOWIN},
		{L"GREPMODE", CMDLINEOPT_GREPMODE},
		{L"GREPDLG", CMDLINEOPT_GREPDLG},
		{L"DEBUGMODE", CMDLINEOPT_DEBUGMODE},
		{L"PROFMGR", CMDLINEOPT_PROFMGR},
		{L"EXPLORERPREVIEW", CMDLINEOPT_EXPLORERPREVIEW},
		{L"NEWUNTITLED", CMDLINEOPT_NEWUNTITLED},
		{L"PROJECTWINDOW", CMDLINEOPT_PROJECTWINDOW},
	};

	/*!
		コマンドラインオプション
		後ろに引数を取るもの
	*/
	static constexpr Option options[] = {
		{L"@", CMDLINEOPT_AT},
		{L"X", CMDLINEOPT_X},
		{L"Y", CMDLINEOPT_Y},
		{L"VX", CMDLINEOPT_VX},
		{L"VY", CMDLINEOPT_VY},
		{L"SX", CMDLINEOPT_SX},
		{L"SY", CMDLINEOPT_SY},
		{L"WX", CMDLINEOPT_WX},
		{L"WY", CMDLINEOPT_WY},
		{L"CODE", CMDLINEOPT_CODE},	// 2002/09/20 Moca _COptWoAから移動
		{L"TYPE", CMDLINEOPT_TYPE},	//!< タイプ別設定 Mar. 7, 2002 genta
		{L"GKEY", CMDLINEOPT_GKEY},
		{L"GREPR", CMDLINEOPT_GREPR, true},
		{L"GFILE", CMDLINEOPT_GFILE},
		{L"GFOLDER", CMDLINEOPT_GFOLDER},
		{L"GOPT", CMDLINEOPT_GOPT},
		{L"GCODE", CMDLINEOPT_GCODE},	// 2002/09/21 Moca 追加
		{L"GROUP", CMDLINEOPT_GROUP},	// 2007.06.26 ryoji
		{L"M", CMDLINEOPT_M},		// 2009.06.14 syat
		{L"MTYPE", CMDLINEOPT_MTYPE},	// 2009.06.14 syat
		{L"PROF", CMDLINEOPT_PROF, true},	// 2013.12.20 Moca
		{L"FOLDER", CMDLINEOPT_FOLDER},
		{L"WORKSPACE", CMDLINEOPT_WORKSPACE},
	};

	const std::wstring_view token(str);
	const auto separator = token.find_first_of(L"=:");
	const auto name = token.substr(0, separator);
	const auto matches = [name](const Option& item) {
		return name.size() == item.name.size() && wmemicmp(name.data(), item.name.data(), name.size()) == 0;
	};

	if (separator == std::wstring_view::npos) {
		const auto flag = std::find_if(std::begin(flags), std::end(flags), matches);
		if (flag == std::end(flags)) return 0;
		*arglen = 0;
		return flag->code;
	}

	for (const auto& item : options) {
		if (!matches(item)) {
			continue;
		}
		*arg = str + separator + 1;
		*arglen = static_cast<int>(token.size() - separator - 1);
		if (**arg == L'"') { // 引数先頭と末尾の引用符を取り除く
			(*arg)++;
			(*arglen)--;
			if (*arglen > 0 && (*arg)[*arglen - 1] == L'"') {
				(*arg)[*arglen - 1] = L'\0';
				(*arglen)--;
			}
		}
		return *arglen > 0 || item.allowEmpty ? item.code : 0;
	}
	return 0;	//	該当無し
}

/*! 
 * コンストラクタ
 *
 * @date 2005/08/24 D.S.Koba ParseCommandLine()変更によりメンバ変数に初期値代入
 * @date 2007/06/26 ryoji m_nGroupの初期値に -1 を指定
 */
CCommandLine::CCommandLine() noexcept
	: m_bGrepMode(false)
	, m_bGrepDlg(false)
	, m_bDebugMode(false)
	, m_bNoWindow(false)
	, m_bProfileMgr(false)
	, m_bSetProfile(false)
	, m_bSetWorkspaceFolder(false)
	, m_bSetWorkspaceConfig(false)
	, m_bExplorerPreview(false)
	, m_bParsed(false)
	, m_fi()
	, m_gi()
	, m_bViewMode(false)
	, m_nGroup(-1)
	, m_cmMacro()
	, m_cmMacroType()
	, m_cmProfile(L"")
	, m_cmWorkspaceFolder(L"")
	, m_cmWorkspaceConfig(L"")
	, m_vFiles()
{
}

/*!
 * 実行ファイル名に含まれる数値により文字コードを決定する．
 *
 * @param pszExeFileName 実行ファイル名
 * @param cchExeFileName 実行ファイル名の長さ
 */
void CCommandLine::ParseKanjiCodeFromFileName(LPWSTR pszExeFileName, int cchExeFileName)
{
	for (int i = cchExeFileName - 1; 0 <= i; i--) {
		if (pszExeFileName[i] == L'.') {
			pszExeFileName[i] = L'\0';
			int k = i - 1;
			for (; 0 < k && WCODE::Is09(pszExeFileName[k]); k--) {}
			if (k < 0 || !WCODE::Is09(pszExeFileName[k])) {
				k++;
			}
			if (WCODE::Is09(pszExeFileName[k])) {
				ECodeType n = (ECodeType)_wtoi(&pszExeFileName[k]);
				if (IsValidCodeOrCPType(n)) {
					m_fi.SetEncoding(n, false);
				}
			}
			break;
		}
	}
}

/*! コマンドラインの解析

	WinMain()から呼び出される。
	
	@date 2005-08-24 D.S.Koba 関数のstaticをやめ，メンバ変数を引数で渡すのをやめる
	@date 2007.09.09 genta Visual Studioが各々の引数をお節介にも""で囲む問題に対応．
		オプションが""で囲まれた場合に対応する．
		そうすると-で始まるファイル名を指定できなくなるので，
		それ以降オプション解析をしないという "--" オプションを新設する．
	@date 2012.02.25 novice 複数ファイル読み込み

	@note
	これが呼び出された時点では共有メモリの初期化が完了していないため，
	共有メモリにアクセスしてはならない．
*/
void CCommandLine::ParseCommandLine( LPCWSTR pszCmdLineSrc, bool bResponse )
{
	m_bParsed = true;
	MY_RUNNINGTIMER( cRunningTimer, L"CCommandLine::Parse" );

	WCHAR	szPath[_MAX_PATH];
	bool	bFind = false;				// ファイル名発見フラグ
	bool	bParseOptDisabled = false;	// 2007.09.09 genta オプション解析を行わなず，ファイル名として扱う
	int		nPos;
	int		i = 0;
	if( pszCmdLineSrc[0] != L'-' ){
		for( i = 0; i < int(std::size(szPath)); ++i ){
			if( pszCmdLineSrc[i] == L' ' || pszCmdLineSrc[i] == L'\0' ){
				/* ファイルの存在をチェック */
				szPath[i] = L'\0';	// 終端文字
				if( fexist(szPath) ){
					bFind = true;
					break;
				}
				if( pszCmdLineSrc[i] == L'\0' ){
					break;
				}
			}
			szPath[i] = pszCmdLineSrc[i];
		}
	}
	if( bFind ){
		CSakuraEnvironment::ResolvePath(szPath);
		if (!m_fi.TrySetPath(szPath)) return;	/* ファイル名 */
		nPos = i + 1;
	}else{
		(void)m_fi.TrySetPath({});
		nPos = 0;
	}

	CNativeW cmResponseFile{ L"" };
	std::wstring commandLine(pszCmdLineSrc);
	LPWSTR pszCmdLineWork = commandLine.data();
	const int nCmdLineWorkLen = static_cast<int>(commandLine.size());
	LPWSTR pszToken = my_strtok<WCHAR>( pszCmdLineWork, nCmdLineWorkLen, &nPos, L" " );
	while( pszToken != nullptr )
	{
		DEBUG_TRACE( L"OPT=[%s]\n", pszToken );

		//	2007.09.09 genta オプション判定ルール変更．オプション解析停止と""で囲まれたオプションを考慮
		if( ( bParseOptDisabled ||
			! (pszToken[0] == '-' || (pszToken[0] == '"' && pszToken[1] == '-')) )){

			if( pszToken[0] == L'\"' ){
				CNativeW cmWork;
				//	Nov. 3, 2005 genta
				//	末尾のクォーテーションが無い場合を考慮して，
				//	最後がダブルクォートの場合のみ取り除く
				//	ファイル名には使えない文字なのでファイル名に含まれている場合は考慮不要
				//	またSHIFT-JISの2バイト目の考慮も不要
				//	Nov. 27, 2005 genta
				//	引数がダブルクォート1つの場合に，その1つを最初と最後の1つずつと
				//	見間違えて，インデックス-1にアクセスしてしまうのを防ぐために長さをチェックする
				//	ファイル名の後ろにあるOptionを解析するため，ループは継続
				const int len = static_cast<int>(std::wcslen(pszToken + 1));
				if( len > 0 ){
					cmWork.SetString( &pszToken[1], len - ( pszToken[len] == L'"' ? 1 : 0 ));
					cmWork.Replace( L"\"\"", L"\"" );
					if( STRUNCATE == ::wcsncpy_s( szPath, cmWork.GetStringPtr(), _TRUNCATE ) ){
						std::wstring msg;
						// "%ls\nというファイルを開けません。\nファイルのパスが長すぎます。"
						strprintf( msg, LS(STR_ERR_FILEPATH_TOO_LONG), cmWork.GetStringPtr() );
						const WCHAR* msg_str = msg.c_str();
						MessageBox( nullptr, msg_str, L"FileNameError", MB_OK );
						szPath[0] = L'\0';
					}
				}
				else {
					szPath[0] = L'\0';
				}
			}
			else{
				if( STRUNCATE == ::wcsncpy_s( szPath, pszToken, _TRUNCATE ) ){
					std::wstring msg;
					// "%ls\nというファイルを開けません。\nファイルのパスが長すぎます。"
					strprintf( msg, LS(STR_ERR_FILEPATH_TOO_LONG), pszToken );
					const WCHAR* msg_str = msg.c_str();
					MessageBox( nullptr, msg_str, L"FileNameError", MB_OK );
					szPath[0] = L'\0';
				}
			}

			// Nov. 11, 2005 susu
			// 不正なファイル名のままだとファイル保存時ダイアログが出なくなるので
			// 簡単なファイルチェックを行うように修正
			if (wcsncmp_literal(szPath, L"file:///")==0) {
				wcscpy(szPath, &(szPath[8]));
			}

			if ( IsInvalidFilenameChars( szPath ) ){
				std::wstring msg;
				// "%ls\r\n上記のファイル名は不正です。ファイル名に \\ / : * ? "" < > | の文字は使えません。 "
				strprintf( msg, LS(STR_CMDLINE_PARSECMD1), szPath );
				const WCHAR* msg_str = msg.c_str();
				MessageBox( nullptr, msg_str, L"FileNameError", MB_OK);
				szPath[0] = L'\0';
			}

			if (szPath[0] != L'\0') {
				CSakuraEnvironment::ResolvePath(szPath);
				if (m_fi.Path()[0] == L'\0') {
					if (!m_fi.TrySetPath(szPath)) return;
				}
				else {
					m_vFiles.push_back( szPath );
				}
			}
		}
		else{
			if( *pszToken == '"' ){
				++pszToken;	// 2007.09.09 genta 先頭の"はスキップ
				auto tokenlen = int(wcslen(pszToken));
				if( pszToken[ tokenlen-1 ] == '"' ){	// 2009.06.14 syat 末尾の"を取り除く
					pszToken[ tokenlen-1 ] = '\0';
				}
			}
			++pszToken;	//	先頭の'-'はskip
			WCHAR *arg = nullptr;
			int nArgLen;
			switch( CheckCommandLine( pszToken, &arg, &nArgLen ) ){
			case CMDLINEOPT_AT:
				cmResponseFile.SetString( arg, nArgLen );
				break;
			case CMDLINEOPT_X: //	X
				/* 行桁指定を1開始にした */
				m_fi.SetCaret({ CLogicInt(AtoiOptionInt(arg) - 1), m_fi.Caret().y });
				break;
			case CMDLINEOPT_Y:	//	Y
				m_fi.SetCaret({ m_fi.Caret().x, CLogicInt(AtoiOptionInt(arg) - 1) });
				break;
			case CMDLINEOPT_VX:	// VX
				/* 行桁指定を1開始にした */
				m_fi.SetViewOrigin({ CLayoutInt(AtoiOptionInt(arg) - 1), m_fi.ViewOrigin().y });
				break;
			case CMDLINEOPT_VY:	//	VY
				/* 行桁指定を1開始にした */
				m_fi.SetViewOrigin({ m_fi.ViewOrigin().x, CLayoutInt(AtoiOptionInt(arg) - 1) });
				break;
			case CMDLINEOPT_SX: //	SX
				m_fi.SetWindowSize({ AtoiOptionInt(arg) - 1, m_fi.WindowSize().cy });
				break;
			case CMDLINEOPT_SY:	//	SY
				m_fi.SetWindowSize({ m_fi.WindowSize().cx, AtoiOptionInt(arg) - 1 });
				break;
			case CMDLINEOPT_WX: //	WX
				m_fi.SetWindowOrigin({ AtoiOptionInt(arg), m_fi.WindowOrigin().y });
				break;
			case CMDLINEOPT_WY:	//	WY
				m_fi.SetWindowOrigin({ m_fi.WindowOrigin().x, AtoiOptionInt(arg) });
				break;
			case CMDLINEOPT_TYPE:	//	TYPE
				m_fi.SetDocType(arg);
				break;
			case CMDLINEOPT_CODE:	//	CODE
				m_fi.SetEncoding(static_cast<ECodeType>(AtoiOptionInt(arg)), false);
				break;
			case CMDLINEOPT_R:	//	R
				m_bViewMode = true;
				break;
			case CMDLINEOPT_NOWIN:	//	NOWIN
				m_bNoWindow = true;
				break;
			case CMDLINEOPT_GREPMODE:	//	GREPMODE
				m_bGrepMode = true;
				if( L'\0' == m_fi.DocType()[0] ){
					m_fi.SetDocType(L"grepout");
				}
				break;
			case CMDLINEOPT_GREPDLG:	//	GREPDLG
				m_bGrepDlg = true;
				break;
			case CMDLINEOPT_GKEY:
				m_gi.SetArgument(GrepInfo::Argument::Key, {arg, static_cast<size_t>(nArgLen)});
				break;
			case CMDLINEOPT_GREPR:
				m_gi.SetArgument(GrepInfo::Argument::Replacement, {arg, static_cast<size_t>(nArgLen)});
				break;
			case CMDLINEOPT_GFILE:
				m_gi.SetArgument(GrepInfo::Argument::Files, {arg, static_cast<size_t>(nArgLen)});
				break;
			case CMDLINEOPT_GFOLDER:
				m_gi.SetArgument(GrepInfo::Argument::Folder, {arg, static_cast<size_t>(nArgLen)});
				break;
			case CMDLINEOPT_GOPT:
				m_gi.ApplyFlags({arg, static_cast<size_t>(nArgLen)});
				break;
			case CMDLINEOPT_GCODE:
				m_gi.SetEncoding(static_cast<ECodeType>(AtoiOptionInt(arg)));
				break;
			case CMDLINEOPT_GROUP:	// GROUP	// 2007.06.26 ryoji
				m_nGroup = AtoiOptionInt( arg );
				break;
			case CMDLINEOPT_DEBUGMODE:
				m_bDebugMode = true;
				// 2010.06.16 Moca -TYPE=output 扱いとする
				if( L'\0' == m_fi.DocType()[0] ){
					m_fi.SetDocType(L"output");
				}
				break;
			case CMDLINEOPT_NOMOREOPT:	// 2007.09.09 genta これ以降引数無効
				bParseOptDisabled = true;
				break;
			case CMDLINEOPT_M:			// 2009.06.14 syat 追加
				m_cmMacro.SetString( arg, nArgLen );
				m_cmMacro.Replace( L"\"\"", L"\"" );
				break;
			case CMDLINEOPT_MTYPE:		// 2009.06.14 syat 追加
				m_cmMacroType.SetString( arg, nArgLen );
				break;
			case CMDLINEOPT_PROF:		// 2013.12.20 Moca 追加
				m_cmProfile.SetString( arg, nArgLen );
				m_bSetProfile = true;
				break;
			case CMDLINEOPT_PROFMGR:
				m_bProfileMgr = true;
				break;
			case CMDLINEOPT_FOLDER:
				m_cmWorkspaceFolder.SetString(arg, nArgLen);
				m_cmWorkspaceFolder.Replace(L"\"\"", L"\"");
				m_bSetWorkspaceFolder = true;
				break;
			case CMDLINEOPT_WORKSPACE:
				m_cmWorkspaceConfig.SetString(arg, nArgLen);
				m_cmWorkspaceConfig.Replace(L"\"\"", L"\"");
				m_bSetWorkspaceConfig = true;
				break;
			case CMDLINEOPT_EXPLORERPREVIEW:
				m_bExplorerPreview = true;
				break;
			case CMDLINEOPT_PROJECTWINDOW:
				m_projectWindow = true;
				break;
			case CMDLINEOPT_NEWUNTITLED:
				m_bNewUntitled = true;
				break;
			default:
				break;
			}
		}
		pszToken = my_strtok<WCHAR>( pszCmdLineWork, nCmdLineWorkLen, &nPos, L" " );
	}

	// レスポンスファイル解析
	if( cmResponseFile.GetStringLength() && bResponse ){
		CTextInputStream input(cmResponseFile.GetStringPtr());
		if( !input.Good() ){
			return;
		}
		std::wstring responseData;
		while(input){
			responseData += input.ReadLineW();
		}
		ParseCommandLine( responseData.c_str(), false );
	}

	return;
}

bool CCommandLine::CanReceiveProject() const noexcept
{
	return IsProjectWindow() && !IsSetWorkspaceFolder() && !IsSetWorkspaceConfig()
		&& !IsNewUntitled() && !IsDebugMode() && !IsGrepMode() && !IsGrepDlg()
		&& !IsViewMode() && !IsExplorerPreview() && !IsProfileMgr() && !IsNoWindow()
		&& GetFileNum() == 0 && GetEditInfoRef().Path()[0] == L'\0'
		&& (!GetMacro() || !*GetMacro()) && (!GetMacroType() || !*GetMacroType());
}
