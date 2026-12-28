/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/editor/CEditDocWorkingCopyBackend.h"

#include "_main/CAppMode.h"
#include "_main/CControlTray.h"
#include "uiparts/CSoundSet.h"
#include "dlg/CDlgOpenFile.h"
#include "doc/CEditDoc.h"
#include "env/CAppNodeManager.h"
#include "env/CFileNameManager.h"
#include "env/CSakuraEnvironment.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "plugin/CJackManager.h"
#include "recent/CMRUFile.h"
#include "recent/CMRUFolder.h"
#include "util/format.h"
#include "util/window.h"
#include "window/CEditWnd.h"

namespace {

// Open and Save share one owner, directory fallback and pair of recent lists.
// Activation and extension callbacks can switch frames. Resolve the parent
// from this backing document when each native action is actually dispatched.
void ConfigureDocumentPicker(CDlgOpenFile& picker, const CEditDoc& document,
	const wchar_t* filter, const wchar_t* initialDirectory)
{
	picker.Create(
		document.RequireEditorWindow().GetHwnd(), filter,
		initialDirectory ? initialDirectory : CSakuraEnvironment::GetDlgInitialDir().c_str(),
		CMRUFile().GetPathList(), CMRUFolder().GetPathList());
}

void NotifyDocumentPlugin(const CEditDoc& document, EJack event)
{
	CJackManager::getInstance()->InvokePlugins(event, &document.RequireEditorWindow().GetActiveView());
}

class NativeDocumentSave final : public IDocSaveInteraction {
public:
	bool SelectSaveTarget(const CEditDoc& document, SSaveInfo& saveInfo, bool hasSuggestedPath) override;
	void PushFeedbackMute() noexcept override { m_saveFeedback.MuteOn(); }
	void PopFeedbackMute() noexcept override { m_saveFeedback.MuteOff(); }
	void ReportUnmodifiedSave() override
	{
		m_saveFeedback.NeedlessToSaveBeep();
	}
	void NotifySaveEvent(const CEditDoc& document, EDocSaveEvent event) override
	{
		EJack jack;
		switch (event) {
		case EDocSaveEvent::BeforeSave: jack = PP_DOCUMENT_BEFORE_SAVE; break;
		case EDocSaveEvent::ClosePreviousDocument: jack = PP_DOCUMENT_CLOSE; break;
		case EDocSaveEvent::AfterSave: jack = PP_DOCUMENT_AFTER_SAVE; break;
		case EDocSaveEvent::OpenSavedDocument: jack = PP_DOCUMENT_OPEN; break;
		default: return;
		}
		NotifyDocumentPlugin(document, jack);
	}

private:
	CSoundSet m_saveFeedback;
};

/*! 「ファイル名を付けて保存」ダイアログ
	@date 2001.02.09 genta	改行コードを示す引数追加
	@date 2003.03.30 genta	ファイル名未定時の初期ディレクトリをカレントフォルダーに
	@date 2003.07.20 ryoji	BOMの有無を示す引数追加
	@date 2006.11.10 ryoji	ユーザー指定の拡張子を状況依存で変化させる
*/
bool NativeDocumentSave::SelectSaveTarget(const CEditDoc& document, SSaveInfo& saveInfo, bool hasSuggestedPath)
{
	if (!hasSuggestedPath && CAppMode::getInstance()->IsViewMode()) {
		saveInfo.SelectPath(L""); // Read-only documents propose a new name.
	}
	const auto& currentPath = document.m_cDocFile.GetFilePathClass();
	const auto& type = document.m_cDocType.GetDocumentAttribute();
	const auto* extension = currentPath.IsValidPath() ? currentPath.GetExt() : L"";
	std::wstring filter;
	if (type.Index() == 0) {
		filter = extension[0] == L'\0' ? L"*.txt" : std::wstring(L"*") + extension;
	}
	else {
		filter = CDocTypeManager::ConvertTypesExtToDlgExt(type.Extensions(), extension);
	}
	if (legacy::shareddata::RequireSharedDataCapabilities().Settings().IncludeAllFilesOnSave(currentPath.IsValidPath())) {
		filter += L";*.*";
	}
	const auto hwnd = document.RequireEditorWindow().GetHwnd();
	// 無題の時は日時を付ける
	if (!saveInfo.Path().IsValidPath()){
		SYSTEMTIME localTime = {};
		::GetLocalTime( &localTime );
		auto dateTimeString = GetDateTimeFormat( L"_%Y%m%d_%H%M%S", localTime );
		const int nId = EditNode::GetSafeId(CAppNodeManager::getInstance()->GetEditNode(hwnd));
		// The proposed name is the editor's own name -- VS Code offers
		// `Untitled-1` -- with this fork's timestamp suffix appended.
		CFilePath proposal;
		auto_snprintf_s(proposal, proposal.GetBufferCount(), L"%s%s",
			GetUntitledDocumentName(nId).c_str(), dateTimeString.c_str());
		saveInfo.SelectPath(proposal);
	}

	// ダイアログを表示
	CDlgOpenFile cDlgOpenFile;
	ConfigureDocumentPicker(cDlgOpenFile, document, filter.c_str(), nullptr);
	return cDlgOpenFile.DoModalSaveDlg( &saveInfo, saveInfo.Encoding() == CODE_CODEMAX );
}

IDocSaveInteraction& GetNativeDocumentSaveInteraction() noexcept
{
	static NativeDocumentSave interaction;
	return interaction;
}

} // namespace

// Only native composition supplies defaults. The backend itself depends on the interaction contract.
namespace workbench::editor {
CEditDocWorkingCopyBackend::CEditDocWorkingCopyBackend(CEditDoc& document) noexcept
	: CEditDocWorkingCopyBackend(document, GetNativeDocumentSaveInteraction())
{
}
} // namespace workbench::editor

/* 「ファイルを開く」ダイアログ */
//	Mar. 30, 2003 genta	ファイル名未定時の初期ディレクトリをカレントフォルダーに
bool CDocFileOperation::OpenFileDialog(
	const wchar_t*		pszOpenFolder,	//!< [in]     NULL以外を指定すると初期フォルダーを指定できる
	SLoadInfo*			pLoadInfo,		//!< [in,out] ロード情報
	std::vector<std::wstring>&	files
)
{
	ActivateFrameWindow(m_pcDocRef->RequireEditorWindow().GetHwnd());
	CDlgOpenFile picker;
	ConfigureDocumentPicker(picker, *m_pcDocRef, L"*.*", pszOpenFolder);
	return picker.DoModalOpenDlg(pLoadInfo, &files);
}

void CDocFileOperation::OpenAdditionalDocuments(const SLoadInfo& primary, std::span<const std::wstring> additional)
{
	for (const auto& path : additional) {
		SLoadInfo next = primary;
		next.cFilePath = path.c_str();
		// Delegation is best effort. The primary load owns its independent result.
		(void)CControlTray::OpenNewEditor(G_AppInstance(), m_pcDocRef->RequireEditorWindow().GetHwnd(),
			next, nullptr, true);
	}
}

void CDocFileOperation::NotifyOpenPlugin()
{
	NotifyDocumentPlugin(*m_pcDocRef, PP_DOCUMENT_OPEN);
}

void CDocFileOperation::NotifyClosePlugin()
{
	NotifyDocumentPlugin(*m_pcDocRef, PP_DOCUMENT_CLOSE);
}

void CDocFileOperation::AssignUntitledNumber()
{
	CAppNodeManager::getInstance()->GetNoNameNumber(m_pcDocRef->RequireEditorWindow().GetHwnd());
}

bool CDocFileOperation::SaveFileDialog(SSaveInfo* pSaveInfo)
{
	return GetNativeDocumentSaveInteraction().SelectSaveTarget(*m_pcDocRef, *pSaveInfo, true);
}

//!「ファイル名を付けて保存」ダイアログ
bool CDocFileOperation::SaveFileDialog(wchar_t* szPath)
{
	// CODE_CODEMAX requests the path-only picker.
	SSaveInfo sSaveInfo(szPath, CODE_CODEMAX, CEol(EEolType::none), false);
	bool bRet = SaveFileDialog(&sSaveInfo);
	wcscpy_s(szPath, _MAX_PATH, sSaveInfo.Path());
	return bRet;
}

bool CDocFileOperation::DoSaveFlow(SSaveInfo* pSaveInfo, bool suppressFeedback)
{
	auto& interaction = GetNativeDocumentSaveInteraction();
	ScopedSaveFeedback feedback(interaction, suppressFeedback);
	return DoSaveFlow(pSaveInfo, interaction);
}

bool CDocFileOperation::FileSave()
{
	return FileSave(GetNativeDocumentSaveInteraction());
}

bool CDocFileOperation::FileSaveAs(const wchar_t* filename, ECodeType eCodeType, EEolType eEolType, bool bDialog)
{
	return FileSaveAs(GetNativeDocumentSaveInteraction(), filename, eCodeType, eEolType, bDialog);
}
