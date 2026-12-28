/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDOCFILEOPERATION_EE1C0546_8985_4FB1_941F_3BCC29BB3997_H_
#define SAKURA_CDOCFILEOPERATION_EE1C0546_8985_4FB1_941F_3BCC29BB3997_H_
#pragma once

#include "doc/CDocListener.h" // SLoadInfo
#include "basis/CEol.h"
#include <span>
#include <string>
#include <vector>

class CEditDoc;

//! Terminal result retained by the legacy file-operation boundary for adapters that must not collapse cancel and failure.
enum class EDocFileOperationResult : unsigned char {
	Succeeded,
	Cancelled,
	Failed,
};

//! Native presentation and extension callbacks at the legacy save boundary.
enum class EDocSaveEvent : unsigned char {
	BeforeSave,
	ClosePreviousDocument,
	AfterSave,
	OpenSavedDocument,
};

class IDocSaveInteraction {
public:
	virtual ~IDocSaveInteraction() = default;
	//! Resolve and confirm a destination, updating path, encoding, BOM and EOL on acceptance.
	virtual bool SelectSaveTarget(const CEditDoc& document, SSaveInfo& saveInfo, bool hasSuggestedPath) = 0;
	//! Nestable for synchronous plugin callbacks. Every push requires one pop, including on cancellation.
	virtual void PushFeedbackMute() noexcept = 0;
	virtual void PopFeedbackMute() noexcept = 0;
	virtual void ReportUnmodifiedSave() = 0;
	virtual void NotifySaveEvent(const CEditDoc& document, EDocSaveEvent event) = 0;
};

//! Balance the interaction's mute depth across native and working-copy
//! saves, including nested saves, cancellation and exceptional exits.
class ScopedSaveFeedback final {
public:
	ScopedSaveFeedback(IDocSaveInteraction& interaction, bool suppress) noexcept
		: m_muted(suppress ? &interaction : nullptr)
	{
		if (m_muted) m_muted->PushFeedbackMute();
	}
	~ScopedSaveFeedback()
	{
		if (m_muted) m_muted->PopFeedbackMute();
	}
	ScopedSaveFeedback(const ScopedSaveFeedback&) = delete;
	ScopedSaveFeedback& operator=(const ScopedSaveFeedback&) = delete;

private:
	IDocSaveInteraction* const m_muted;
};

class CDocFileOperation{
public:
	//! One synchronous file-operation boundary belongs to its backing document.
	explicit CDocFileOperation(CEditDoc* pcDoc) noexcept : m_pcDocRef(pcDoc) { }
	CDocFileOperation(const CDocFileOperation&) = delete;
	CDocFileOperation& operator=(const CDocFileOperation&) = delete;

	//ロック
	void DoFileLock(bool bMsg = true);
	void DoFileUnlock();
	
	//ロードUI
	bool OpenFileDialog(
		const wchar_t*		pszOpenFolder,	//!< [in]  NULL以外を指定すると初期フォルダーを指定できる
		SLoadInfo*			pLoadInfo,		//!< [in,out] ロード情報
		std::vector<std::wstring>&	files
	);

	//ロードフロー
	bool DoLoadFlow(SLoadInfo* pLoadInfo);
	bool FileLoad(
		SLoadInfo*	pLoadInfo			//!< [in,out]
	);
	bool FileLoadWithoutAutoMacro(
		SLoadInfo*	pLoadInfo			//!< [in,out]
	);
	bool ReloadCurrentFile(				//!< 同一ファイルの再オープン Jul. 26, 2003 ryoji BOMオプション追加
		ECodeType	nCharCode			//!< [in] 文字コード種別
	);

	//セーブUI
	bool SaveFileDialog(SSaveInfo* pSaveInfo);	//!<「ファイル名を付けて保存」ダイアログ
	bool SaveFileDialog(wchar_t* szPath);			//!<「ファイル名を付けて保存」ダイアログ

	//セーブフロー
	bool DoSaveFlow(SSaveInfo* pSaveInfo, bool suppressFeedback);
	bool FileSaveAs( const wchar_t* filename = nullptr,ECodeType eCodeType = CODE_NONE, EEolType eEolType = EEolType::none, bool bDialog = true);	//!< ダイアログでファイル名を入力させ、保存。	// 2006.12.30 ryoji
	bool FileSave();			//!< 上書き保存。ファイル名が指定されていなかったらダイアログで入力を促す。	// 2006.12.30 ryoji
	//! Save with a caller-owned, synchronous interaction adapter.
	bool FileSave(IDocSaveInteraction& interaction);
	bool FileSaveAs(IDocSaveInteraction& interaction, const wchar_t* filename,
		ECodeType eCodeType, EEolType eEolType, bool bDialog);
	//! Last result for the immediately preceding Save/Save As flow.  The bool APIs above remain source-compatible.
	[[nodiscard]] EDocFileOperationResult GetLastSaveResult() const noexcept { return m_lastSaveResult; }

	//クローズ
	//! Prompt/save only. A false result leaves the document and every view intact.
	bool PrepareFileClose(bool bGrepNoConfirm = false);
	//! Runs the legacy close finalization after the workbench has committed its core close. Never throws.
	//! @param initializeEmptyDocument true for File Close; false for final window teardown.
	void CommitFileClose(bool initializeEmptyDocument = true) noexcept;
	[[nodiscard]] EDocFileOperationResult GetLastCloseResult() const noexcept { return m_lastCloseResult; }
	bool FileClose();			//!< 閉じて(無題)	// 2006.12.30 ryoji

	//その他
	[[nodiscard]] bool FileCloseOpen(	//!< 閉じて開く。対象選択・close・load がすべて完了した場合だけ true。
		const SLoadInfo& sLoadInfo = SLoadInfo(L"", CODE_AUTODETECT, false)
	);

private:
	bool DoSaveFlow(SSaveInfo* pSaveInfo, IDocSaveInteraction& interaction);
	//! Common terminal load flow after a caller has already completed NotifyCheckLoad.
	bool DoLoadFlow(SLoadInfo* pLoadInfo, bool checkAlreadyCompleted);
	void RunOpenedMacro();
	void PublishDocumentOpen();

	//! Native interaction resolves the document's current frame at each call.
	//! Never retain an active view or parent window across an extension callback.
	void NotifyOpenPlugin();
	void NotifyClosePlugin();
	void AssignUntitledNumber();
	void OpenAdditionalDocuments(const SLoadInfo& primary, std::span<const std::wstring> additional);

	CEditDoc* const m_pcDocRef;
	EDocFileOperationResult m_lastSaveResult = EDocFileOperationResult::Failed;
	EDocFileOperationResult m_lastCloseResult = EDocFileOperationResult::Failed;
};
#endif /* SAKURA_CDOCFILEOPERATION_EE1C0546_8985_4FB1_941F_3BCC29BB3997_H_ */
