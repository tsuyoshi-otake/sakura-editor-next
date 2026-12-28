/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "agent/CAutoReloadAgent.h"
#include "doc/CEditDoc.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "window/CEditWnd.h"
#include "dlg/CDlgFileUpdateQuery.h"
#include "CSelectLang.h"
#include "sakura_rc.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//               コンストラクタ・デストラクタ                  //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

CAutoReloadAgent::CAutoReloadAgent()
: m_eWatchUpdate( WU_QUERY )
, m_nPauseCount(0)
, m_nDelayCount(0)
{
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        セーブ前後                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CAutoReloadAgent::OnAfterSave(const SSaveInfo& sSaveInfo)
{
	// 名前を付けて保存から再ロードが除去された分の不足処理を追加（ANSI版との差異）	// 2009.08.12 ryoji
	if(!sSaveInfo.IsOverwrite()){
		ResetWatchMode();	// 「名前を付けて保存」で対象ファイルが変更されたので更新監視方法をデフォルトに戻す
	}
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         各種判定                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
bool CAutoReloadAgent::CanCheckActiveDocument() const
{
	if (IsPausing() || m_eWatchUpdate == WU_NONE) return false;
	const auto active = ::GetActiveWindow();
	if (!active) return false;
	const auto* const doc = GetListeningDoc();
	const auto& frame = doc->RequireEditorWindow();
	return active == frame.GetHwnd() && !frame.m_pPrintPreview
		&& doc->m_cDocFile.GetFilePathClass().IsValidPath() && !doc->m_cDocFile.IsFileTimeZero();
}

bool CAutoReloadAgent::_IsFileUpdatedByOther(FILETIME* pNewFileTime) const
{
	/* ファイルスタンプをチェックする */
	// 2005.10.20 ryoji FindFirstFileを使うように変更（ファイルがロックされていてもタイムスタンプ取得可能）
	CFileTime ftime;
	if( GetLastWriteTimestamp( GetListeningDoc()->m_cDocFile.GetFilePath(), &ftime )){
		if( 0 != ::CompareFileTime( &GetListeningDoc()->m_cDocFile.GetFileTime().GetFILETIME(), &ftime.GetFILETIME() ) )	//	Aug. 13, 2003 wmlhq タイムスタンプが古く変更されている場合も検出対象とする
		{
			*pNewFileTime = ftime.GetFILETIME();
			return true;
		}
	}
	return false;
}

/* ファイルのタイムスタンプのチェック処理 */
void CAutoReloadAgent::CheckFileTimeStamp()
{
	const auto watch = legacy::shareddata::RequireSharedDataCapabilities().Settings().FileWatch();
	// 未編集で再ロード時の遅延
	if (m_eWatchUpdate == WU_AUTOLOAD) {
		if (++m_nDelayCount < watch.DelayTicks())	return;
		m_nDelayCount = 0;
	}

	if (!watch.Enabled() || !CanCheckActiveDocument()) return;

	CEditDoc* pcDoc = GetListeningDoc();

	//タイムスタンプ監視
	FILETIME ftime;
	if(!_IsFileUpdatedByOther(&ftime))return;
	pcDoc->m_cDocFile.SetFileTime( ftime ); //タイムスタンプ更新

	//	From Here Dec. 4, 2002 genta
	switch( m_eWatchUpdate ){
	case WU_NOTIFY:
		{
			//ファイル更新のお知らせ -> ステータスバー
			WCHAR szText[40];
			const auto modified = pcDoc->m_cDocFile.GetFileSysTime();
			auto_sprintf( szText, LS(STR_AUTORELOAD_NOFITY), modified.wHour, modified.wMinute, modified.wSecond );
			pcDoc->RequireEditorWindow().SendStatusMessage( szText );
		}
		break;
	case WU_AUTOLOAD:		//以後未編集で再ロード
		if (!pcDoc->m_cDocEditor.IsModified()) {
			const WatchPause pause(*this);

			/* 同一ファイルの再オープン */
			pcDoc->m_cDocFileOperation.ReloadCurrentFile( pcDoc->m_cDocFile.GetCodeSet() );
			m_eWatchUpdate = WU_AUTOLOAD;

			break;
		}
		// through
	default:
		{
			const WatchPause pause(*this);

			CDlgFileUpdateQuery dlg( pcDoc->m_cDocFile.GetFilePath(), pcDoc->m_cDocEditor.IsModified() );
			EFileUpdateQuery result = (EFileUpdateQuery)dlg.DoModal(
				G_AppInstance(),
				pcDoc->RequireEditorWindow().GetHwnd(),
				IDD_FILEUPDATEQUERY
			);

			switch( result ){
			case EFUQ_RELOAD:	// 再読込
				/* 同一ファイルの再オープン */
				pcDoc->m_cDocFileOperation.ReloadCurrentFile( pcDoc->m_cDocFile.GetCodeSet() );
				m_eWatchUpdate = WU_QUERY;
				break;
			case EFUQ_NOTIFYONLY:	// 以後通知メッセージのみ
				m_eWatchUpdate = WU_NOTIFY;
				break;
			case EFUQ_NOSUPERVISION:	// 以後更新を監視しない
				m_eWatchUpdate = WU_NONE;
				break;
			case EFUQ_AUTOLOAD:	// 以後未編集で再ロード
				/* 同一ファイルの再オープン */
				pcDoc->m_cDocFileOperation.ReloadCurrentFile( pcDoc->m_cDocFile.GetCodeSet() );
				m_eWatchUpdate = WU_AUTOLOAD;
				m_nDelayCount = 0;
				break;
			case EFUQ_CLOSE:	// CLOSE
			default:
				m_eWatchUpdate = WU_QUERY;
				break;
			}

		}
		break;
	}
	//	To Here Dec. 4, 2002 genta
}
