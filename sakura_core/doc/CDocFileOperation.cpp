/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "CDocFileOperation.h"
#include "CEditDoc.h"

#include "_main/CAppMode.h"
#include "window/CEditWnd.h"
#include "util/file.h"
#include "env/SharedDataWin32Adapter.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "debug/StartupTrace.h"

namespace
{
using platform::foundation::CallbackBoundary;

// Interruption is a normal terminal for both native flows. Unexpected exceptions
// must reach the caller after failure notification. A failing finalizer must
// never be invoked a second time. Each synchronous re-entry owns its own result.
template<class Result, class Perform, class Finalize>
Result RunFileOperation(Result interrupted, Result failure, Perform perform, Finalize finalize)
{
	class Completion final {
	public:
		Completion(Finalize& action, Result failed) noexcept : m_action(action), m_failed(failed) {}
		Completion(const Completion&) = delete;
		Completion& operator=(const Completion&) = delete;
		~Completion() noexcept
		{
			// While unwinding, the original operation error is authoritative.
			// A second failure from a listener must not terminate the process.
			if (m_pending) (void)CallbackBoundary::Try([this] { m_action(m_failed); });
		}

		void Finish(Result terminal)
		{
			m_pending = false;
			m_action(terminal);
		}

	private:
		Finalize& m_action;
		const Result m_failed;
		bool m_pending = true;
	} completion(finalize, failure);

	Result result;
	try {
		result = perform();
	}
	catch (const CFlowInterruption&) {
		result = interrupted;
	}
	completion.Finish(result);
	return result;
}

class ReloadTarget final
{
public:
	explicit ReloadTarget(const CEditDoc& document)
		: m_revision(document.m_cDocLineMgr.GetTextRevision())
		, m_path(document.m_cDocFile.GetFilePath())
	{
	}

	[[nodiscard]] bool IsCurrent(const CEditDoc& document) const
	{
		return m_revision == document.m_cDocLineMgr.GetTextRevision()
			&& m_path == document.m_cDocFile.GetFilePath();
	}

private:
	const std::uint64_t m_revision;
	const std::wstring m_path;
};

class CStartupPostLoadTimer final
{
public:
	CStartupPostLoadTimer() noexcept
		: m_enabled(CStartupTrace::IsCollectingStartupDocumentMetrics())
	{
		if (m_enabled) {
			::QueryPerformanceCounter(&m_start);
		}
	}

	~CStartupPostLoadTimer()
	{
		if (m_enabled) {
			LARGE_INTEGER end{};
			::QueryPerformanceCounter(&end);
			CStartupTrace::AccumulateStartupDocumentSubphase(
				CStartupTrace::StartupDocumentSubphase::PostLoadFinalize,
				end.QuadPart - m_start.QuadPart);
		}
	}

	CStartupPostLoadTimer(const CStartupPostLoadTimer&) = delete;
	CStartupPostLoadTimer& operator=(const CStartupPostLoadTimer&) = delete;

private:
	LARGE_INTEGER m_start{};
	bool m_enabled{};
};
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          ロック                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CDocFileOperation::DoFileLock(bool bMsg)
{
	auto& file = m_pcDocRef->m_cDocFile;
	if (!file.GetFilePathClass().IsValidPath() || CAppMode::getInstance()->IsViewMode()) return;

	// One settings read determines both admission and the actual lock mode.
	const auto mode = legacy::shareddata::win32::RequiredFileShareMode();
	if (mode != SHAREMODE_NOT_EXCLUSIVE) file.FileLock(mode, bMsg);
}

void CDocFileOperation::DoFileUnlock()
{
	m_pcDocRef->m_cDocFile.FileUnlock();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       ロードフロー                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

bool CDocFileOperation::DoLoadFlow(SLoadInfo* pLoadInfo)
{
	return DoLoadFlow(pLoadInfo, false);
}

bool CDocFileOperation::DoLoadFlow(SLoadInfo* pLoadInfo, bool checkAlreadyCompleted)
{
	if (m_pcDocRef->IsRemoteDocument()) return false;
	auto finalization = ELoadFinalizationStatus::Failed;
	const auto eLoadResult = RunFileOperation(LOADED_INTERRUPT, LOADED_FAILURE, [&] {
		if (!checkAlreadyCompleted && m_pcDocRef->NotifyCheckLoad(pLoadInfo) == CALLBACK_INTERRUPT) {
			return LOADED_INTERRUPT;
		}
		m_pcDocRef->NotifyBeforeLoad(pLoadInfo);
		const auto result = m_pcDocRef->NotifyLoad(*pLoadInfo);
		const CStartupPostLoadTimer startupPostLoadTimer;
		m_pcDocRef->NotifyAfterLoad(*pLoadInfo);
		return result;
	}, [&](ELoadResult result) noexcept {
		// Native I/O commits only after every listener completes its projection.
		const CStartupPostLoadTimer startupFinalLoadTimer;
		finalization = m_pcDocRef->NotifyFinalLoad(result);
	});

	const bool nativeLoaded = eLoadResult == LOADED_OK || eLoadResult == LOADED_LOSESOME;
	return nativeLoaded && finalization == ELoadFinalizationStatus::Succeeded;
}

//! ファイルを開く
bool CDocFileOperation::FileLoad(
	SLoadInfo*	pLoadInfo		//!< [in,out]
)
{
	if (!DoLoadFlow(pLoadInfo)) return false;
	PublishDocumentOpen();
	return true;
}

void CDocFileOperation::RunOpenedMacro()
{
	// Settings can change during a synchronous listener or plugin callback.
	// Acquire only the macro number at the point of use.
	m_pcDocRef->RunAutoMacro(legacy::shareddata::RequireSharedDataCapabilities().Macro().OnOpened());
}

void CDocFileOperation::PublishDocumentOpen()
{
	RunOpenedMacro();
	NotifyOpenPlugin();
}

//! ファイルを開く（自動実行マクロを実行しない）
//	2009.08.11 ryoji FileLoadへのパラメータ追加にしてもいいがANSI版と整合がとりやすいので当面は別関数にしておく
bool CDocFileOperation::FileLoadWithoutAutoMacro(
	SLoadInfo*	pLoadInfo		//!< [in,out]
)
{
	return DoLoadFlow(pLoadInfo);
}

//! 同一ファイルの再オープン
bool CDocFileOperation::ReloadCurrentFile(ECodeType encoding)
{
	auto& file = m_pcDocRef->m_cDocFile;
	// An unsaved new file has no bytes to reload. Preserve the legacy
	// encoding selection, but never treat a vanished saved file as new.
	if (file.IsFileTimeZero() && !fexist(file.GetFilePath())) {
		file.SetCodeSet(encoding, CCodeTypeName(encoding).IsBomDefOn());
		m_pcDocRef->RequireEditorWindow().GetActiveView().GetCaret().ShowCaretPosInfo();
		return true;
	}

	// A close listener can edit the text or save it under a different name.
	const ReloadTarget target(*m_pcDocRef);
	NotifyClosePlugin();
	if (!target.IsCurrent(*m_pcDocRef)) return false;
	if (!m_pcDocRef->RequireEditorWindow().ReopenWorkingCopy(encoding)) return false;

	PublishDocumentOpen();
	return true;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       セーブフロー                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

bool CDocFileOperation::DoSaveFlow(SSaveInfo* pSaveInfo, IDocSaveInteraction& interaction)
{
	m_lastSaveResult = EDocFileOperationResult::Failed;
	if (m_pcDocRef->IsRemoteDocument()) return false;

	const auto eSaveResult = RunFileOperation(SAVED_INTERRUPT, SAVED_FAILURE, [&] {
		//オプション：無変更でも上書きするか
		// 2009.04.12 ryoji CSaveAgent::OnCheckSave()から移動
		// ### 無変更なら上書きしないで抜ける処理はどの CDocListener の OnCheckSave() よりも前に
		// ### （保存するかどうか問い合わせたりするよりも前に）やるぺきことなので、
		// ### スマートじゃない？かもしれないけど、とりあえずここに配置しておく
		if (!legacy::shareddata::RequireSharedDataCapabilities().Settings().AllowUnmodifiedOverwrite()
			&& pSaveInfo->IsUnmodifiedOverwrite(m_pcDocRef->m_cDocEditor.IsModified())) {
			interaction.ReportUnmodifiedSave();
			return SAVED_INTERRUPT;
		}

		//セーブ前チェック
		if(CALLBACK_INTERRUPT==m_pcDocRef->NotifyCheckSave(pSaveInfo))return SAVED_INTERRUPT;

		//セーブ前おまけ処理
		if(CALLBACK_INTERRUPT==m_pcDocRef->NotifyPreBeforeSave(pSaveInfo))return SAVED_INTERRUPT;

		// 2006.09.01 ryoji 保存前自動実行マクロを実行する
		m_pcDocRef->RunAutoMacro( legacy::shareddata::RequireSharedDataCapabilities().Macro().OnSave(), pSaveInfo->Path() );

		//プラグイン：DocumentBeforeSaveイベント実行
		interaction.NotifySaveEvent(*m_pcDocRef, EDocSaveEvent::BeforeSave);

		if(!pSaveInfo->IsOverwrite()){	//上書きでなければ前文書のクローズイベントを呼ぶ
			//プラグイン：DocumentCloseイベント実行
			interaction.NotifySaveEvent(*m_pcDocRef, EDocSaveEvent::ClosePreviousDocument);
		}

		// An interrupted write skips NotifyAfterSave. The operation owns
		// resuming timestamp checks on every exit.
		{
			const CAutoReloadAgent::WatchPause pause(m_pcDocRef->m_cAutoReloadAgent);
			m_pcDocRef->NotifyBeforeSave(*pSaveInfo);
			m_pcDocRef->NotifySave(*pSaveInfo);
			m_pcDocRef->NotifyAfterSave(*pSaveInfo);
		}

		//プラグイン：DocumentAfterSaveイベント実行
		interaction.NotifySaveEvent(*m_pcDocRef, EDocSaveEvent::AfterSave);

		return SAVED_OK;
	}, [&](ESaveResult result) {
		m_pcDocRef->NotifyFinalSave(result);
	});
	m_lastSaveResult = eSaveResult == SAVED_OK
		? EDocFileOperationResult::Succeeded
		: (eSaveResult == SAVED_INTERRUPT
			? EDocFileOperationResult::Cancelled
			: EDocFileOperationResult::Failed);

	return eSaveResult==SAVED_OK;
}

/*! 上書き保存

	@return 保存が行われたor保存不要のため何も行わなかったときにtrueを返す

	@date 2004.06.05 genta  ビューモードのチェックをCEditDocから上書き保存処理に移動
	@date 2006.12.30 ryoji  CEditView::Command_FILESAVE()から処理本体を切り出し
	@date 2008.03.20 kobake 戻り値の仕様を定義
*/
bool CDocFileOperation::FileSave(IDocSaveInteraction& interaction)
{
	//ファイル名が指定されていない場合は「名前を付けて保存」のフローへ遷移
	if( !m_pcDocRef->m_cDocFile.GetFilePathClass().IsValidPath() ){
		return FileSaveAs(interaction, nullptr, CODE_NONE, EEolType::none, true);
	}

	//セーブ情報
	auto sSaveInfo = m_pcDocRef->SaveRequest(SSaveInfo::Target::Overwrite);

	//上書き処理
	return DoSaveFlow(&sSaveInfo, interaction);
}

/*! 名前を付けて保存フロー

	@date 2006.12.30 ryoji CEditView::Command_FILESAVEAS_DIALOG()から処理本体を切り出し
*/
bool CDocFileOperation::FileSaveAs(IDocSaveInteraction& interaction, const wchar_t* filename,
	ECodeType eCodeType, EEolType eEolType, bool bDialog)
{
	m_lastSaveResult = EDocFileOperationResult::Failed;
	if (m_pcDocRef->IsRemoteDocument()) return false;
	//セーブ情報
	auto sSaveInfo = m_pcDocRef->SaveRequest(SSaveInfo::Target::SaveAs);
	if( filename ){
		// ダイアログなし保存、またはマクロの引数あり
		sSaveInfo.SelectPath(filename);
		if (CEol::IsNoneOrValid(eEolType)) {
			sSaveInfo.ConvertLineEndings(CEol(eEolType));
		}
		if (IsValidCodeType(eCodeType) && eCodeType != sSaveInfo.Encoding()) {
			sSaveInfo.SelectFormat(eCodeType, CCodeTypeName(eCodeType).IsBomDefOn(), sSaveInfo.LineEnding());
		}
	}
	if (bDialog && !interaction.SelectSaveTarget(*m_pcDocRef, sSaveInfo, filename != nullptr)) {
		m_lastSaveResult = EDocFileOperationResult::Cancelled;
		return false;
	}

	//セーブ処理
	if( DoSaveFlow(&sSaveInfo, interaction) ){
		// オープン後自動実行マクロを実行する（ANSI版ではここで再ロード実行→自動実行マクロが実行される）
		// 提案時の Patches#1550557 に、「名前を付けて保存」でオープン後自動実行マクロが実行されることの是非について議論の経緯あり
		//   →”ファイル名に応じて表示を変化させるマクロとかを想定すると、これはこれでいいように思います。”
		RunOpenedMacro();

		//プラグイン：DocumentOpenイベント実行
		interaction.NotifySaveEvent(*m_pcDocRef, EDocSaveEvent::OpenSavedDocument);

		return true;
	}

	return false;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         クローズ                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*
	閉じて(無題)。
	ユーザーキャンセル操作等によりクローズされなかった場合は false を返す。

	@date 2006.12.30 ryoji CEditView::Command_FILESAVEAS()から処理本体を切り出し
*/
bool CDocFileOperation::FileClose()
{
	if (!PrepareFileClose(false)) return false;
	CommitFileClose();
	return true;
}

bool CDocFileOperation::PrepareFileClose(bool bGrepNoConfirm)
{
	// OnFileClose owns only the close veto/save confirmation. It deliberately does not clear the document.
	// Reset the save result so a cancelled prompt cannot inherit a terminal result from an earlier command.
	m_lastSaveResult = EDocFileOperationResult::Cancelled;
	m_lastCloseResult = EDocFileOperationResult::Failed;
	return CallbackBoundary::Invoke([&] {
		if (m_pcDocRef->OnFileClose(bGrepNoConfirm)) {
			m_lastCloseResult = EDocFileOperationResult::Succeeded;
			return true;
		}
		m_lastCloseResult = m_lastSaveResult == EDocFileOperationResult::Failed
			? EDocFileOperationResult::Failed
			: EDocFileOperationResult::Cancelled;
		return false;
	}, [&]() noexcept {
		m_lastCloseResult = EDocFileOperationResult::Failed;
		return false;
	});
}

void CDocFileOperation::CommitFileClose(bool initializeEmptyDocument) noexcept
{
	// This is intentionally best effort. The workbench core has already committed the input close when this
	// entry point is used; a legacy cleanup failure must never resurrect that input or leak an exception.
	(void)CallbackBoundary::Try([this] { NotifyClosePlugin(); });
	if (!initializeEmptyDocument) return;
	(void)CallbackBoundary::Try([this] { m_pcDocRef->InitDoc(); });
	(void)CallbackBoundary::Try([this] { m_pcDocRef->InitAllView(); });
	(void)CallbackBoundary::Try([this] { m_pcDocRef->SetCurDirNotitle(); });
	(void)CallbackBoundary::Try([this] { AssignUntitledNumber(); });
	(void)CallbackBoundary::Try([this] { m_pcDocRef->RequireEditorWindow().UpdateCaption(); });
	(void)CallbackBoundary::Try([this] { RunOpenedMacro(); });
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          その他                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/* 閉じて開く
	@date 2006.12.30 ryoji CEditView::Command_FILESAVEAS()から処理本体を切り出し
*/
bool CDocFileOperation::FileCloseOpen( const SLoadInfo& _sLoadInfo )
{
	// Resolve the replacement target before any close prompt, event, or document mutation.
	// A cancelled picker must leave the original native/core/plugin state untouched.
	SLoadInfo sLoadInfo = _sLoadInfo;
	std::vector<std::wstring> files;
	if( sLoadInfo.cFilePath.Length()==0 ){
		if (!OpenFileDialog(nullptr, &sLoadInfo, files) || files.empty()) {
			return false;
		}
		sLoadInfo.cFilePath = files[0].c_str();
	}
	// Complete every cancellable target/load validation before publishing close or mutating the old document.
	if (CALLBACK_INTERRUPT == m_pcDocRef->NotifyCheckLoad(&sLoadInfo)) return false;

	/* ファイルを閉じるときのMRU登録 & 保存確認 & 保存実行 */
	if( !PrepareFileClose(false) ) return false;
	// Persist/capture the accepted old generation while its native line model still exists.
	m_pcDocRef->RequireEditorWindow().PrepareLegacyLoadReplacement();

	//プラグイン：DocumentCloseイベント実行。target selection/close vetoより後で一度だけ発火する。
	NotifyClosePlugin();

	// 他のファイルは、元文書のcloseが確定した後に新規ウィンドウへ送る。
	if (files.size() > 1) OpenAdditionalDocuments(sLoadInfo, std::span{ files }.subspan(1));

	// Open through the common listener flow. CLoadAgent owns the single native reset;
	// the earlier validation is not repeated after the close event has committed.
	const bool loaded = DoLoadFlow(&sLoadInfo, true);

	if( !m_pcDocRef->m_cDocFile.GetFilePathClass().IsValidPath() ){
		m_pcDocRef->SetCurDirNotitle();
		AssignUntitledNumber();
	}

	/* 親ウィンドウのタイトルを更新 */
	m_pcDocRef->RequireEditorWindow().UpdateCaption();

	// A failed native/Core projection is not an opened document.  Neither macros
	// nor plugin observers may see a speculative or pathless replacement.
	if (loaded) PublishDocumentOpen();
	return loaded;
}
