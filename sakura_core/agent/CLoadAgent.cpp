/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "agent/CLoadAgent.h"
#include "env/CReadManager.h"
#include "_main/CAppMode.h"
#include "_main/CControlTray.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "cxx/WindowMessage.hpp"
#include "env/CDocTypeManager.h"
#include "env/CShareData.h"
#include "doc/CEditDoc.h"
#include "view/CEditView.h"
#include "window/CEditWnd.h"
#include "util/file.h"
#include "io/CFileLoad.h"
#include "apiwrap/StdApi.h"
#include "config/app_constants.h"
#include "debug/StartupTrace.h"

namespace
{
class CStartupTracePhase final
{
public:
	CStartupTracePhase(bool enabled, CStartupTrace::Event begin, CStartupTrace::Event end)
		: m_enabled(enabled)
		, m_end(end)
	{
		if (m_enabled) {
			CStartupTrace::Mark(begin);
		}
	}

	~CStartupTracePhase()
	{
		if (m_enabled) {
			CStartupTrace::Mark(m_end);
		}
	}

	CStartupTracePhase(const CStartupTracePhase&) = delete;
	CStartupTracePhase& operator=(const CStartupTracePhase&) = delete;

private:
	bool m_enabled;
	CStartupTrace::Event m_end;
};

class CStartupDocumentMetricsPhase final
{
public:
	explicit CStartupDocumentMetricsPhase(CStartupTrace::StartupDocumentSubphase subphase) noexcept
		: m_subphase(subphase)
		, m_enabled(CStartupTrace::IsCollectingStartupDocumentMetrics())
	{
		if (m_enabled) {
			::QueryPerformanceCounter(&m_start);
		}
	}

	~CStartupDocumentMetricsPhase()
	{
		if (m_enabled) {
			LARGE_INTEGER end{};
			::QueryPerformanceCounter(&end);
			CStartupTrace::AccumulateStartupDocumentSubphase(
				m_subphase, end.QuadPart - m_start.QuadPart);
		}
	}

	CStartupDocumentMetricsPhase(const CStartupDocumentMetricsPhase&) = delete;
	CStartupDocumentMetricsPhase& operator=(const CStartupDocumentMetricsPhase&) = delete;

private:
	CStartupTrace::StartupDocumentSubphase m_subphase;
	LARGE_INTEGER m_start{};
	bool m_enabled{};
};
}

ECallbackResult CLoadAgent::OnCheckLoad(SLoadInfo* pLoadInfo)
{
	CEditDoc* pcDoc = GetListeningDoc();

	cxx::WindowMessage::Handle hWndOwner = nullptr;
	// リロード要求の場合は、継続。
	if(pLoadInfo->bRequestReload)goto next;

	//フォルダーが指定された場合は「ファイルを開く」ダイアログを表示し、実際のファイル入力を促す
	if( IsDirectory(pLoadInfo->cFilePath) ){
		std::vector<std::wstring> files;
		SLoadInfo sLoadInfo(L"", CODE_AUTODETECT, false);
		bool bDlgResult = pcDoc->m_cDocFileOperation.OpenFileDialog(
			pLoadInfo->cFilePath,	//指定されたフォルダー
			&sLoadInfo,
			files
		);
		if( !bDlgResult ){
			return CALLBACK_INTERRUPT; //キャンセルされた場合は中断
		}
		size_t nSize = files.size();
		if( 0 < nSize ){
			sLoadInfo.cFilePath = files[0].c_str();
			// 他のファイルは新規ウィンドウ
			for( size_t i = 1; i < nSize; i++ ){
				SLoadInfo sFilesLoadInfo = sLoadInfo;
				sFilesLoadInfo.cFilePath = files[i].c_str();
				CControlTray::OpenNewEditor(
					G_AppInstance(),
					pcDoc->RequireEditorWindow().GetHwnd(),
					sFilesLoadInfo,
					nullptr,
					true
				);
			}
		}
		*pLoadInfo = sLoadInfo;
	}

	// 他のウィンドウで既に開かれている場合は、それをアクティブにする
	if( CShareData::getInstance()->ActiveAlreadyOpenedWindow(pLoadInfo->cFilePath, &hWndOwner, pLoadInfo->eCharCode) ){
		pLoadInfo->bOpened = true;
		return CALLBACK_INTERRUPT;
	}

	// 現在のウィンドウに対してファイルを読み込めない場合は、新たなウィンドウを開き、そこにファイルを読み込ませる
	if(!pcDoc->IsAcceptLoad()
		&& pLoadInfo->eWindowDisposition != ELoadWindowDisposition::ReplaceCurrentEditor){
		pLoadInfo->bDelegated = CControlTray::OpenNewEditor(
			G_AppInstance(),
			pcDoc->RequireEditorWindow().GetHwnd(),
			*pLoadInfo
		);
		return CALLBACK_INTERRUPT;
	}

next:
	const auto settings = legacy::shareddata::RequireSharedDataCapabilities().Settings();
	const auto largeFileMiB = settings.LargeFileWarningMiB();
	// オプション：開こうとしたファイルが存在しないとき警告する
	if( settings.WarnIfMissing() ){
		if(!fexist(pLoadInfo->cFilePath)){
			InfoBeep();
			//	Feb. 15, 2003 genta Popupウィンドウを表示しないように．
			//	ここでステータスメッセージを使っても画面に表示されない．
			TopInfoMessage(
				pcDoc->RequireEditorWindow().GetHwnd(),
				LS(STR_NOT_EXSIST_SAVE),	//Mar. 24, 2001 jepro 若干修正
				pLoadInfo->cFilePath.GetBufferPointer()
			);
		}
	}

	// 読み取り可能チェック
	do{
		CFile cFile(pLoadInfo->cFilePath.c_str());

		//ファイルが存在しない場合はチェック省略
		if(!cFile.IsFileExist())break;

		// ロックは一時的に解除してチェックする（チェックせずに後戻りできないところまで進めるより安全）
		// ※ ロックしていてもアクセス許可の変更によって読み取れなくなっていることもある
		bool bLock = (pLoadInfo->IsSamePath(pcDoc->m_cDocFile.GetFilePath()) && pcDoc->m_cDocFile.IsFileLocking());
		if( bLock ) pcDoc->m_cDocFileOperation.DoFileUnlock();

		//チェック
		if(!cFile.IsFileReadable()){
			if( bLock ) pcDoc->m_cDocFileOperation.DoFileLock(false);
			ErrorMessage(
				pcDoc->RequireEditorWindow().GetHwnd(),
				LS(STR_LOADAGENT_ERR_OPEN),
				pLoadInfo->cFilePath.c_str()
			);
			return CALLBACK_INTERRUPT; //ファイルが存在しているのに読み取れない場合は中断
		}
		if( bLock ) pcDoc->m_cDocFileOperation.DoFileLock(false);
	}
	while(false);	//	1回しか通らない. breakでここまで飛ぶ

	// ファイルサイズチェック
	WIN32_FIND_DATA wfd;
	HANDLE nFind = ::FindFirstFile(pLoadInfo->cFilePath.c_str(), &wfd);
	if (nFind != INVALID_HANDLE_VALUE) {
		::FindClose(nFind);

		LARGE_INTEGER nFileSize;
		nFileSize.HighPart = wfd.nFileSizeHigh;
		nFileSize.LowPart = wfd.nFileSizeLow;

		if (!CFileLoad::IsLoadableSize(nFileSize.QuadPart)) {
			// ファイルサイズがシステム的に大きすぎるため、エラーとしてファイルロードを中断する。
			// ※32bit 版の場合は 2GB あたりを上限とする。
			//   ここでエラーを出さずに OnLoad に突入させてしまうと CFileLoad::FileOpen が例外を吐くので、
			//   この段階でエラーを出して処理を中断させる。
			ErrorMessage(
				pcDoc->RequireEditorWindow().GetHwnd(),
				LS(STR_LOADAGENT_BIG_ERROR),
				pLoadInfo->cFilePath.c_str(),
				CFileLoad::GetSizeStringForHuman(nFileSize.QuadPart).c_str(),
				CFileLoad::GetSizeStringForHuman(CFileLoad::GetLimitSize()).c_str()
			);
			return CALLBACK_INTERRUPT;
		}

		// ファイルサイズがユーザー設定の閾値以上の場合は警告ダイアログを出す
		if (largeFileMiB && (nFileSize.QuadPart >> 20) >= *largeFileMiB) {
			const int answer = MYMESSAGEBOX( pcDoc->RequireEditorWindow().GetHwnd(),
				MB_ICONQUESTION | MB_YESNO | MB_TOPMOST,
				GSTR_APPNAME,
				LS(STR_LOADAGENT_BIG_WARNING),
				pLoadInfo->cFilePath.c_str(),
				*largeFileMiB );
			if (answer != IDYES) return CALLBACK_INTERRUPT;
		}
	}

	return CALLBACK_CONTINUE;
}

void CLoadAgent::OnBeforeLoad([[maybe_unused]] SLoadInfo* pLoadInfo)
{
}

ELoadResult CLoadAgent::OnLoad(const SLoadInfo& sLoadInfo)
{
	ELoadResult eRet = LOADED_OK;
	CEditDoc* pcDoc = GetListeningDoc();

	{
		const CStartupDocumentMetricsPhase startupPreReadTrace{
			CStartupTrace::StartupDocumentSubphase::PreReadSettings };

		/* 既存データのクリア */
		pcDoc->InitDoc(); //$$

		// パスを確定
		pcDoc->SetFilePathAndIcon( sLoadInfo.cFilePath );

		// 文書種別確定
		pcDoc->m_cDocType.SetDocumentType( sLoadInfo.nType, true );
		auto& editWnd = pcDoc->RequireEditorWindow();
		editWnd.m_pcViewFontMiniMap->UpdateFont(&editWnd.GetLogfont());
		InitCharWidthCache( editWnd.m_pcViewFontMiniMap->GetLogfont(), CWM_FONT_MINIMAP );
		SelectCharWidthCache( CWM_FONT_EDIT, editWnd.GetLogfontCacheMode() );
		InitCharWidthCache( editWnd.GetLogfont() );
		editWnd.m_pcViewFont->UpdateFont(&editWnd.GetLogfont());

		// 起動と同時に読む場合は予めアウトライン解析画面を配置しておく
		// （ファイル読み込み開始とともにビューが表示されるので、あとで配置すると画面のちらつきが大きいの）
		if( !editWnd.m_cDlgFuncList.m_bEditWndReady
			&& !editWnd.m_cDlgFuncList.IsWorkbenchMode() ){
			editWnd.m_cDlgFuncList.Refresh();
			auto hEditWnd = editWnd.GetHwnd();
			if( !::IsIconic( hEditWnd ) && editWnd.m_cDlgFuncList.GetHwnd() ){
				RECT rc;
				::GetClientRect( hEditWnd, &rc );
				::SendMessageAny( hEditWnd, WM_SIZE, ::IsZoomed( hEditWnd )? SIZE_MAXIMIZED: SIZE_RESTORED, MAKELONG( rc.right - rc.left, rc.bottom - rc.top ) );
			}
		}
	}

	//ファイルが存在する場合はファイルを読む
	{
		const CStartupDocumentMetricsPhase startupReadMetrics{
			CStartupTrace::StartupDocumentSubphase::Read };
		const CStartupTracePhase startupReadTrace{
			CStartupTrace::IsStartupDocumentPending(),
			CStartupTrace::Event::ReadBegin,
			CStartupTrace::Event::ReadEnd,
		};
		if(fexist(sLoadInfo.cFilePath)){
			//CDocLineMgrの構成
			CReadManager cReader;
			pcDoc->RunWithProgress(cReader, [&] {
				eRet = ToLoadResult(cReader.ReadFile_To_CDocLineMgr(
					pcDoc->RequireEditorWindow(),
					pcDoc->m_cDocLineMgr,
					sLoadInfo,
					pcDoc->m_cDocFile
				));
			});
			if (eRet == LOADED_FAILURE) {
				// A cancelled/failed read must never be published as an empty successful
				// document.  Remove any partial native data before the finalization barrier.
				pcDoc->InitDoc();
				return eRet;
			}
		}
		else{
			// 存在しないときもドキュメントに文字コードを反映する
			const STypeConfig& types = pcDoc->m_cDocType.GetDocumentAttribute();
			pcDoc->m_cDocFile.SetCodeSet(sLoadInfo.eCharCode, types.Encoding().BomFor(sLoadInfo.eCharCode));
		}
	}

	/* レイアウト情報の変更 */
	// 2008.06.07 nasukoji	折り返し方法の追加に対応
	// 「指定桁で折り返す」以外の時は折り返し幅をMAXLINEKETASで初期化する
	// 「右端で折り返す」は、この後のOnSize()で再設定される
	const STypeConfig& ref = pcDoc->m_cDocType.GetDocumentAttribute();
	CKetaXInt nMaxLineKetas = ref.Layout().WrapWidth();
	if( ref.Layout().WrapMethod() != WRAP_SETTING_WIDTH )
		nMaxLineKetas = CKetaXInt(MAXLINEKETAS);

	// テキストの折り返し方法
	// CLayoutMgr::CreateLayoutで参照されるのでここで設定
	pcDoc->m_nTextWrapMethodCur = pcDoc->m_cDocType.GetDocumentAttribute().Layout().WrapMethod();

	// A new document invalidates the previous field widths even in the same mode.
	pcDoc->m_cLayoutMgr.RebuildTabStops(ref.Layout().TsvMode());

	pcDoc->RunWithProgress(pcDoc->m_cLayoutMgr, [&] {
		pcDoc->m_cLayoutMgr.SetLayoutInfo( true, true, ref, ref.Layout().TabWidth(), ref.Layout().TsvMode(), nMaxLineKetas, CLayoutXInt(-1), &pcDoc->RequireEditorWindow().GetLogfont() );
		pcDoc->m_cLayoutMgr.MarkFreshLoadLayoutComplete();
		pcDoc->RequireEditorWindow().ClearViewCaretPosInfo();
	});

	return eRet;
}

void CLoadAgent::OnAfterLoad([[maybe_unused]] const SLoadInfo& sLoadInfo)
{
	CEditDoc* pcDoc = GetListeningDoc();

	/* 親ウィンドウのタイトルを更新 */
	pcDoc->RequireEditorWindow().UpdateCaption();

	// -- -- ※ InitAllViewでやってたこと -- -- //	// 2009.08.28 nasukoji	CEditView::OnAfterLoad()からここに移動
	pcDoc->m_nCommandExecNum=0;

	// テキストの折り返し方法を初期化
	pcDoc->m_nTextWrapMethodCur = pcDoc->m_cDocType.GetDocumentAttribute().Layout().WrapMethod();	// 折り返し方法
	pcDoc->m_bTextWrapMethodCurTemp = false;													// 一時設定適用中を解除
	pcDoc->m_blfCurTemp = false;
	pcDoc->m_bTabSpaceCurTemp = false;

	// 2009.08.28 nasukoji	「折り返さない」ならテキスト最大幅を算出、それ以外は変数をクリア
	if( pcDoc->m_nTextWrapMethodCur == WRAP_NO_TEXT_WRAP )
		// CLayoutMgr::_DoLayoutにて長さ算出済みなのでbCalLineLen=FALSE指定
		pcDoc->m_cLayoutMgr.CalculateTextWidth(FALSE);	// テキスト最大幅を算出する
	else if( !pcDoc->m_cLayoutMgr.ConsumeFreshLoadLayoutComplete() )
		pcDoc->m_cLayoutMgr.ClearLayoutLineWidth();		// 各行のレイアウト行長の記憶をクリアする
}

ELoadFinalizationStatus CLoadAgent::OnFinalLoad(ELoadResult eLoadResult)
{
	CEditDoc* pcDoc = GetListeningDoc();

	if(eLoadResult==LOADED_FAILURE){
		pcDoc->SetFilePathAndIcon( L"" );
		pcDoc->m_cDocFile.SetBomDefoult();
	}
	if(eLoadResult==LOADED_LOSESOME){
		CAppMode::getInstance()->SetViewMode(true);
	}

	auto& frame = pcDoc->RequireEditorWindow();
	if (frame.GetActiveView().GetDrawSwitch() && !frame.IsStartupDrawSuppressed()) {
		frame.Views_RedrawAll();
		InvalidateRect(pcDoc->RequireEditorWindow().GetHwnd(), nullptr, TRUE);
	}
	// Redrawing and moving the caret can each change the active pane.
	auto& caret = pcDoc->RequireEditorWindow().GetActiveView().GetCaret();
	caret.MoveCursor(caret.GetCaretLayoutPos(), true);
	pcDoc->RequireEditorWindow().GetActiveView().AdjustScrollBars();
	return ELoadFinalizationStatus::Succeeded;
}

ELoadResult CLoadAgent::ToLoadResult(EConvertResult readResult) noexcept
{
	switch (readResult) {
	case RESULT_COMPLETE:
		return LOADED_OK;
	case RESULT_LOSESOME:
		return LOADED_LOSESOME;
	case RESULT_FAILURE:
	default:
		return LOADED_FAILURE;
	}
}
