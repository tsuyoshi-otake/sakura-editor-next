/*!	@file
	@brief DIFF差分表示

	@author MIK
	@date	2002/05/25 ExecCmd を参考にDIFF実行結果を取り込む処理作成
 	@date	2005/10/29	maru Diff差分表示処理を分離し、ダイアログあり版・ダイアログなし版の両方からコール
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, GAE, YAZAKI, hor
	Copyright (C) 2002, hor, MIK
	Copyright (C) 2003, MIK, ryoji, genta
	Copyright (C) 2004, genta
	Copyright (C) 2005, maru
	Copyright (C) 2007, ryoji, kobake
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include <algorithm>
#include <climits>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include "view/CEditView.h"
#include "_main/global.h"
#include "_main/CMutex.h"
#include "dlg/CDlgDiff.h"
#include "doc/CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "doc/logic/CDocLineMgr.h"
#include "uiparts/CWaitCursor.h"
#include "env/CShareData.h"
#include "env/CSakuraEnvironment.h"
#include "util/module.h"
#include "util/file.h"
#include "window/CEditWnd.h"
#include "io/CTextStream.h"
#include "io/CFileLoad.h"
#include "env/CWriteManager.h"
#include "apiwrap/StdApi.h"
#include "sakura_rc.h"
#include "config/system_constants.h"

#define	SAKURA_DIFF_TEMP_PREFIX	L"sakura_diff_"

class COutputAdapterDiff final : public COutputAdapter
{
public:
	COutputAdapterDiff(CEditView* view, int nFlgFile12_){
		m_view = view;
		bLineHead = true;
		bDiffInfo = false;
		nDiffLen = 0;
		bFirst = true;
		nFlgFile12 = nFlgFile12_;
		szDiffData[0] = 0;
	}
	~COutputAdapterDiff() override = default;

	bool OutputW([[maybe_unused]] const WCHAR* pBuf, [[maybe_unused]] int size = -1) override { return true; };
	bool OutputA(const ACHAR* pBuf, int size = -1) override;
	bool IsEnableRunningDlg() override{ return false; }
	bool IsActiveDebugWindow() override{ return false; }

public:
	bool	bDiffInfo;	//DIFF情報か
	int		nDiffLen;		//DIFF情報長
	char	szDiffData[100];	//DIFF情報
protected:
	CEditView* m_view;
	bool	bLineHead;	//行頭か
	bool	bFirst;	//先頭か？	//@@@ 2003.05.31 MIK
	int		nFlgFile12;
};

/*!	差分表示
	@param	pszFile1	[in]	自ファイル名
	@param	pszFile2	[in]	相手ファイル名
    @param  nFlgOpt     [in]    0b000000000
                                    ||||||+--- -i ignore-case         大文字小文字同一視
                                    |||||+---- -w ignore-all-space    空白無視
                                    ||||+----- -b ignore-space-change 空白変更無視
                                    |||+------ -B ignore-blank-lines  空行無視
                                    ||+------- -t expand-tabs         TAB-SPACE変換
                                    |+--------    (編集中のファイルが旧ファイル)
                                    +---------    (DIFF差分がないときにメッセージ表示)
	@note	HandleCommandからの呼び出し対応(ダイアログなし版)
	@author	MIK
	@date	2002/05/25
	@date	2005/10/28	旧Command_Diffから関数名の変更。
						GetCommander().Command_Diff_Dialogだけでなく新Command_Diff
						からも呼ばれる関数。maru
	@date	2013/06/21	ExecCmdを利用するように
*/
void CEditView::ViewDiffInfo( 
	const WCHAR*	pszFile1,
	const WCHAR*	pszFile2,
	int				nFlgOpt,
	bool 			bUTF8
)
/*
	bool	bFlgCase,		//大文字小文字同一視
	bool	bFlgBlank,		//空白無視
	bool	bFlgWhite,		//空白変更無視
	bool	bFlgBLine,		//空行無視
	bool	bFlgTabSpc,		//TAB-SPACE変換
	bool	bFlgFile12,		//編集中のファイルが旧ファイル
*/
{
	CWaitCursor	cWaitCursor( this->GetHwnd() );
	int		nFlgFile12 = 1;

	/* exeのあるフォルダー */
	WCHAR	szExeFolder[_MAX_PATH + 1];

	WCHAR	cmdline[1024];
	GetExedir( cmdline, L"diff.exe" );
	SplitPath_FolderAndFile( cmdline, szExeFolder, nullptr );

	//	From Here Dec. 28, 2002 MIK
	//	diff.exeの存在チェック
	if( !IsFileExists( cmdline, true ) )
	{
		WarningMessage( GetHwnd(), LS(STR_ERR_DLGEDITVWDIFF2) );
		return;
	}
	cmdline[0] = L'\0';

	//今あるDIFF差分を消去する。
	if( CDiffManager::getInstance()->IsDiffUse() )
		GetCommander().Command_Diff_Reset();
		//m_pcEditDoc->m_cDocLineMgr.ResetAllDiffMark();

	//オプションを作成する
	WCHAR	szOption[16];	// "-cwbBt"
	wcscpy_s( szOption, L"-" );
	if( nFlgOpt & 0x0001 ) wcscat_s( szOption, L"i" );	//-i ignore-case         大文字小文字同一視
	if( nFlgOpt & 0x0002 ) wcscat_s( szOption, L"w" );	//-w ignore-all-space    空白無視
	if( nFlgOpt & 0x0004 ) wcscat_s( szOption, L"b" );	//-b ignore-space-change 空白変更無視
	if( nFlgOpt & 0x0008 ) wcscat_s( szOption, L"B" );	//-B ignore-blank-lines  空行無視
	if( nFlgOpt & 0x0010 ) wcscat_s( szOption, L"t" );	//-t expand-tabs         TAB-SPACE変換
	if( wcscmp( szOption, L"-" ) == 0 ) szOption[0] = L'\0';	//オプションなし
	if( nFlgOpt & 0x0020 ) nFlgFile12 = 0;
	else                   nFlgFile12 = 1;

	//	To Here Dec. 28, 2002 MIK

	{
		//コマンドライン文字列作成(MAX:1024)
		auto_sprintf_s(
			cmdline, std::size(cmdline),
			L"\"%s\\%s\" %s \"%s\" \"%s\"",
			szExeFolder,	//sakura.exeパス
			L"diff.exe",		//diff.exe
			szOption,		//diffオプション
			( nFlgFile12 ? pszFile2 : pszFile1 ),
			( nFlgFile12 ? pszFile1 : pszFile2 )
		);
	}

	{
		nFlgOpt = 0;
		nFlgOpt |= 0x01;  // GetStdOut
		if( bUTF8 ){
			nFlgOpt |= 0x80;  // UTF-8 out (SJISと違ってASCIIセーフなので)
			nFlgOpt |= 0x100; // UTF-8 in
		}
		nFlgOpt |= 0x40;  // 拡張情報出力無効
		COutputAdapterDiff oa(this, nFlgFile12);
		bool ret = ExecCmd( cmdline, nFlgOpt, nullptr, &oa );

		if( ret ){
			if( oa.bDiffInfo == true && oa.nDiffLen > 0 )
			{
				oa.szDiffData[oa.nDiffLen] = '\0';
				AnalyzeDiffInfo( oa.szDiffData, nFlgFile12 );
			}
		}
	}

	//DIFF差分が見つからなかったときにメッセージ表示
	if( nFlgOpt & 0x0040 )
	{
		if( !CDiffManager::getInstance()->IsDiffUse() )
		{
			InfoMessage( this->GetHwnd(), LS(STR_ERR_DLGEDITVWDIFF5) );
		}
	}

	//分割したビューも更新
	Frame().Views_Redraw();

	return;
}

bool COutputAdapterDiff::OutputA(const ACHAR* pBuf, int size)
{
	if( size == -1 ){
		size = (int)strlen(pBuf);
	}
	//@@@ 2003.05.31 MIK
	//	先頭がBinary filesならバイナリファイルのため意味のある差分が取られなかった
	if( bFirst )
	{
		bFirst = false;
		if( strncmp_literal( pBuf, "Binary files " ) == 0 )
		{
			WarningMessage( nullptr, LS(STR_ERR_DLGEDITVWDIFF4) );
			return false;
		}
	}

	//読み出した文字列をチェックする
	int j;
	for( j = 0; j < (int)size/*-1*/; j++ )
	{
		if( bLineHead )
		{
			if( pBuf[j] != '\n' && pBuf[j] != '\r' )
			{
				bLineHead = false;
			
				//DIFF情報の始まりか？
				if( pBuf[j] >= '0' && pBuf[j] <= '9' )
				{
					bDiffInfo = true;
					nDiffLen = 0;
					szDiffData[nDiffLen++] = pBuf[j];
				}
				/*
				else if( pBuf[j] == '<' || pBuf[j] == '>' || pBuf[j] == '-' )
				{
					bDiffInfo = false;
					nDiffLen = 0;
				}
				*/
			}
		}
		else
		{
			//行末に達したか？
			if( pBuf[j] == '\n' || pBuf[j] == '\r' )
			{
				//DIFF情報があれば解析する
				if( bDiffInfo == true && nDiffLen > 0 )
				{
					szDiffData[nDiffLen] = '\0';
					m_view->AnalyzeDiffInfo( szDiffData, nFlgFile12 );
					nDiffLen = 0;
				}
				
				bDiffInfo = false;
				bLineHead = true;
			}
			else if( bDiffInfo == true )
			{
				//DIFF情報に追加する
				szDiffData[nDiffLen++] = pBuf[j];
				if( nDiffLen >= 99 )
				{
					nDiffLen = 0;
					bDiffInfo = false;
				}
			}
		}
	}
	return true;
}

/*!	DIFF差分情報を解析しマーク登録
	@param	pszDiffInfo	[in]	新ファイル名
	@param	nFlgFile12	[in]	編集中ファイルは...
									0	ファイル1(旧ファイル)
									1	ファイル2(新ファイル)
	@author	MIK
	@date	2002/05/25
*/
void CEditView::AnalyzeDiffInfo( 
	const char*	pszDiffInfo,
	int			nFlgFile12
)
{
	/*
	 * 99a99		旧ファイル99行の次行に新ファイル99行が追加された。
	 * 99a99,99		旧ファイル99行の次行に新ファイル99～99行が追加された。
	 * 99c99		旧ファイル99行が新ファイル99行に変更された。
	 * 99,99c99,99	旧ファイル99～99行が新ファイル99～99行に変更された。
	 * 99d99		旧ファイル99行が新ファイル99行の次行から削除された。
	 * 99,99d99		旧ファイル99～99行が新ファイル99行の次行から削除された。
	 * s1,e1 mode s2,e2
	 * 先頭の場合0の次行となることもある
	 */
	const char	*q;
	int		s1, e1, s2, e2;
	char	mode;

	//前半ファイルの開始行
	s1 = 0;
	for( q = pszDiffInfo; *q; q++ )
	{
		if( *q == ',' ) break;
		if( *q == 'a' || *q == 'c' || *q == 'd' ) break;
		//行番号を抽出
		if( *q >= '0' && *q <= '9' ) s1 = s1 * 10 + (*q - '0');
		else return;
	}
	if( ! *q ) return;

	//前半ファイルの終了行
	if( *q != ',' )
	{
		//開始・終了行番号は同じ
		e1 = s1;
	}
	else
	{
		e1 = 0;
		for( q++; *q; q++ )
		{
			if( *q == 'a' || *q == 'c' || *q == 'd' ) break;
			//行番号を抽出
			if( *q >= '0' && *q <= '9' ) e1 = e1 * 10 + (*q - '0');
			else return;
		}
	}
	if( ! *q ) return;

	//DIFFモードを取得
	mode = *q;

	//後半ファイルの開始行
	s2 = 0;
	for( q++; *q; q++ )
	{
		if( *q == ',' ) break;
		//行番号を抽出
		if( *q >= '0' && *q <= '9' ) s2 = s2 * 10 + (*q - '0');
		else return;
	}

	//後半ファイルの終了行
	if( *q != ',' )
	{
		//開始・終了行番号は同じ
		e2 = s2;
	}
	else
	{
		e2 = 0;
		for( q++; *q; q++ )
		{
			//行番号を抽出
			if( *q >= '0' && *q <= '9' ) e2 = e2 * 10 + (*q - '0');
			else return;
		}
	}

	//行末に達してなければエラー
	if( *q ) return;

	//抽出したDIFF情報から行番号に差分マークを付ける
	if( 0 == nFlgFile12 )	//編集中ファイルは旧ファイル
	{
		if     ( mode == 'a' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_DELETE, CLogicInt(s1    ), CLogicInt(e1    ) );
		else if( mode == 'c' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_CHANGE, CLogicInt(s1 - 1), CLogicInt(e1 - 1) );
		else if( mode == 'd' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_APPEND, CLogicInt(s1 - 1), CLogicInt(e1 - 1) );
	}
	else	//編集中ファイルは新ファイル
	{
		if     ( mode == 'a' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_APPEND, CLogicInt(s2 - 1), CLogicInt(e2 - 1) );
		else if( mode == 'c' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_CHANGE, CLogicInt(s2 - 1), CLogicInt(e2 - 1) );
		else if( mode == 'd' ) CDiffLineMgr(&m_pcEditDoc->m_cDocLineMgr).SetDiffMarkRange( MARK_DIFF_DELETE, CLogicInt(s2    ), CLogicInt(e2    ) );
	}

	return;
}

namespace {

enum class DiffWriteResult { Ready, Failed, ReportedByDocumentWriter };

// The caller owns only a successfully written file. Keep ownership here until
// the writer has closed its streams, including on early return and exceptions.
template<class Writer>
BOOL CreateDiffFile(std::span<WCHAR> outputPath, Writer write)
{
	const std::unique_ptr<WCHAR, decltype(&std::free)> name(
		::_wtempnam(nullptr, SAKURA_DIFF_TEMP_PREFIX), &std::free);
	if (!name || std::wcslen(name.get()) >= outputPath.size()) {
		WarningMessage(nullptr, LS(STR_DIFF_FAILED));
		return FALSE;
	}

	// _wtempnam suggests a path without reserving it. Never open an existing
	// file for truncation or include someone else's file in rollback.
	const auto reserved = ::CreateFileW(name.get(), GENERIC_WRITE, 0, nullptr,
		CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (reserved == INVALID_HANDLE_VALUE) {
		WarningMessage(nullptr, LS(STR_DIFF_FAILED_TEMP));
		return FALSE;
	}
	::CloseHandle(reserved);
	cxx::ResourceHolder<&::DeleteFileW> rollback{ name.get() };
	auto_strcpy_s(outputPath, name.get());

	const auto fail = [&]() -> BOOL {
		rollback.reset(nullptr);
		WarningMessage(nullptr, LS(STR_DIFF_FAILED_TEMP));
		return FALSE;
	};
	try {
		const auto result = write(name.get());
		if (result == DiffWriteResult::ReportedByDocumentWriter) return FALSE;
		if (result == DiffWriteResult::Ready) {
			(void)rollback.release();
			return TRUE;
		}
	}
	catch (const CError_FileOpen&) { return fail(); }
	catch (const CError_FileRead&) { return fail(); }
	catch (const CError_FileWrite&) { return fail(); }
	catch (const std::exception&) { return fail(); }
	return fail();
}

void WriteDiffChunk(CTextOutputStream& out, const wchar_t* text, int length, bool& bom)
{
	if (bom) {
		CNativeW first(L"\ufeff");
		first.AppendString(text, length);
		out.WriteString(first.GetStringPtr(), first.GetStringLength());
		bom = false;
	} else {
		out.WriteString(text, length);
	}
}

DiffWriteResult WriteDiffFromWindow(CTextOutputStream& out, cxx::WindowMessage::Handle source,
	CEditView& view, bool bom)
{
	if (!IsSakuraMainWindow(source)) return DiffWriteResult::Failed;
	auto& work = view.Frame().GetShareData()->Exchange();
	auto& mutex = CShareData::GetMutexShareWork();
	CNativeW chunk;
	for (int line = 0; line < INT_MAX; ++line) {
		int offset = 0;
		for (;;) {
			int remaining;
			{
				// MYWM_GETLINEDATA shares this slot with external commands and
				// TraceOut. Keep the lock through the copy, never through encoding.
				if (!mutex.Lock()) return DiffWriteResult::Failed;
				cxx::ResourceHolder<&::ReleaseMutex> unlock{static_cast<HANDLE>(mutex)};
				const auto reply = ::SendMessageW(source, MYWM_GETLINEDATA, line, offset);
				if (reply == 0) return DiffWriteResult::Ready;
				if (reply < 0 || reply > INT_MAX) return DiffWriteResult::Failed;
				remaining = static_cast<int>(reply);
				const auto buffer = work.GetBuffer<const EDIT_CHAR>();
				const auto copied = (std::min)(buffer.size(), static_cast<size_t>(remaining));
				chunk.SetString(buffer.data(), copied);
			}
			const int size = chunk.GetStringLength();
			if (size <= 0 || size > INT_MAX - offset) return DiffWriteResult::Failed;
			WriteDiffChunk(out, chunk.GetStringPtr(), size, bom);
			if (std::ferror(out.GetFp())) return DiffWriteResult::Failed;
			if (remaining <= size) break;
			offset += size;
		}
	}
	return DiffWriteResult::Failed;
}

} // namespace

/*!	一時ファイルを作成する
	@author	MIK
	@date	2002/05/26
	@date	2005/10/29	引数変更const char* → char*
						一時ファイル名の取得処理もここでおこなう。maru
	@date	2007/08/??	kobake 機械的にUNICODE化
	@date	2008/01/26	kobake 出力形式修正
	@date	2013/06/21 エンコードをASCII系にする(SJIS固定をやめる)
*/
BOOL CEditView::MakeDiffTmpFile(std::span<WCHAR> outputPath, cxx::WindowMessage::Handle hWnd, ECodeType code, bool bBom)
{
	return CreateDiffFile(outputPath, [&](const WCHAR* filename) {
		if (!hWnd) {
			const auto result = CWriteManager().WriteFile_From_CDocLineMgr(
				m_pcEditDoc->m_cDocLineMgr, SSaveInfo(filename, code, CEol(EEolType::none), bBom));
			return result == RESULT_FAILURE ? DiffWriteResult::ReportedByDocumentWriter : DiffWriteResult::Ready;
		}
		CTextOutputStream out(filename, code, true, false);
		if (!out) return DiffWriteResult::Failed;
		return WriteDiffFromWindow(out, hWnd, *this, bBom);
	});
}

/*!	外部ファイルを指定でのファイルを表示
*/
BOOL CEditView::MakeDiffTmpFile2(std::span<WCHAR> outputPath, const WCHAR* orgName, ECodeType code, ECodeType saveCode)
{
	const STypeConfigMini* type = nullptr;
	if (!CDocTypeManager().GetTypeConfigMini(CDocTypeManager().GetDocumentTypeOfPath(orgName), &type)) {
		return FALSE;
	}
	return CreateDiffFile(outputPath, [&](const WCHAR* filename) {
		CFileLoad source(type->Encoding());
		CTextOutputStream out(filename, saveCode, true, false);
		if (!out) return DiffWriteResult::Failed;
		bool bom = false;
#ifdef _WIN64
		constexpr bool bigFile = true;
#else
		constexpr bool bigFile = false;
#endif
		source.FileOpen(orgName, bigFile, code, ViewSettings().m_sFile.GetAutoMIMEdecode(), &bom);
		CNativeW line;
		CEol eol;
		while (source.ReadLine(&line, &eol) != RESULT_FAILURE) {
			if (line.GetStringLength() == 0 || !line.GetStringPtr()) break;
			WriteDiffChunk(out, line.GetStringPtr(), line.GetStringLength(), bom);
			if (std::ferror(out.GetFp())) return DiffWriteResult::Failed;
		}
		if (bom) out.WriteString(L"\ufeff", 1);
		return std::ferror(out.GetFp()) ? DiffWriteResult::Failed : DiffWriteResult::Ready;
	});
}
