/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/FileHandle.hpp"

#include <gtest/gtest.h>

#include "charset/charcode.h"
#include "cmd/COpeBlk.h"
#include "mem/CNativeW.h"
#include "doc/CEditDoc.h"
#include "doc/layout/CLayout.h"
#include "doc/logic/CDocLine.h"
#include "util/os.h"
#include "window/EditorTestSuite.hpp"
#include <optional>
#include "workbench/editor/CEditDocWorkingCopyBackend.h"
#include "workbench/editor/EditorWorkingCopyCoordinator.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::editor {
namespace {

using ApplyStatus = EEditorWorkingCopyBackendRevertApplyStatus;
using BackendStatus = EEditorWorkingCopyBackendStatus;

class RevertFile final {
public:
	RevertFile() = default;
	RevertFile(const RevertFile&) = delete;
	RevertFile& operator=(const RevertFile&) = delete;
	~RevertFile()
	{
		if (m_created) {
			EXPECT_TRUE(Remove());
		}
	}

	bool Create()
	{
		wchar_t directory[MAX_PATH]{};
		const auto length = ::GetTempPathW(MAX_PATH, directory);
		m_created = length > 0 && length < MAX_PATH && ::GetTempFileNameW(directory, L"rev", 0, m_name) != 0;
		return m_created;
	}

	bool Write(std::string_view bytes) const
	{
		std::ofstream stream(std::filesystem::path(m_name), std::ios::binary | std::ios::trunc);
		stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		stream.close();
		return stream.good();
	}

	std::string Read() const
	{
		std::ifstream stream(std::filesystem::path(m_name), std::ios::binary);
		return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
	}

	bool Remove()
	{
		if (!::DeleteFileW(m_name)) return false;
		m_created = false;
		return true;
	}

	const wchar_t* Path() const { return m_name; }

private:
	wchar_t m_name[MAX_PATH]{};
	bool m_created = false;
};

enum class SaveStep {
	PickTarget, Check, PreBefore, BeforeEvent, CloseEvent, BeforeWrite, Write, AfterWrite, AfterEvent, Final, OpenEvent
};

class SaveTrace final : public IDocSaveInteraction, public CDocListener {
public:
	SaveTrace(CEditDoc& document, const wchar_t* target) : CDocListener(&document), m_target(target) {}

	bool SelectSaveTarget(const CEditDoc&, SSaveInfo& saveInfo, bool hasSuggestedPath) override
	{
		if (insideFinalCallback) {
			EXPECT_EQ(2, muteDepth);
			++nestedPickers;
			return false;
		}
		EXPECT_EQ(1, muteDepth);
		steps.push_back(SaveStep::PickTarget);
		EXPECT_FALSE(hasSuggestedPath);
		saveInfo.SelectPath(m_target);
		EXPECT_EQ(CODE_UTF8, saveInfo.Encoding());
		EXPECT_EQ(EEolType::none, saveInfo.LineEnding().GetType());
		saveInfo.SelectFormat(CODE_UTF16LE, true, CEol(EEolType::cr_and_lf));
		return acceptTarget;
	}
	void PushFeedbackMute() noexcept override { ++muteDepth; }
	void PopFeedbackMute() noexcept override { --muteDepth; }
	[[nodiscard]] int MuteDepth() const { return muteDepth; }
	void ReportUnmodifiedSave() override { ADD_FAILURE() << "A Save As should not report an unmodified overwrite"; }
	void NotifySaveEvent(const CEditDoc& document, EDocSaveEvent event) override
	{
		EXPECT_EQ(&document, GetListeningSubject());
		switch (event) {
		case EDocSaveEvent::BeforeSave: steps.push_back(SaveStep::BeforeEvent); break;
		case EDocSaveEvent::ClosePreviousDocument: steps.push_back(SaveStep::CloseEvent); break;
		case EDocSaveEvent::AfterSave: steps.push_back(SaveStep::AfterEvent); break;
		case EDocSaveEvent::OpenSavedDocument: steps.push_back(SaveStep::OpenEvent); break;
		}
	}
	ECallbackResult OnCheckSave(SSaveInfo* saveInfo) override
	{
		steps.push_back(SaveStep::Check);
		EXPECT_STREQ(m_target, saveInfo->Path().c_str());
		EXPECT_EQ(CODE_UTF16LE, saveInfo->Encoding());
		EXPECT_EQ(EEolType::cr_and_lf, saveInfo->LineEnding().GetType());
		if (std::exchange(failCheck, false)) throw std::runtime_error("save preflight fault");
		return acceptPreflight ? CALLBACK_CONTINUE : CALLBACK_INTERRUPT;
	}
	ECallbackResult OnPreBeforeSave(SSaveInfo*) override
	{
		steps.push_back(SaveStep::PreBefore);
		return CALLBACK_CONTINUE;
	}
	void OnBeforeSave(const SSaveInfo&) override { steps.push_back(SaveStep::BeforeWrite); }
	void OnSave(const SSaveInfo&) override { steps.push_back(SaveStep::Write); }
	void OnAfterSave(const SSaveInfo&) override { steps.push_back(SaveStep::AfterWrite); }
	void OnFinalSave(ESaveResult result) override
	{
		steps.push_back(SaveStep::Final);
		terminal = result;
		if (std::exchange(failFinalization, false)) throw std::logic_error("save finalization fault");
		if (result == SAVED_OK && afterCommit) {
			insideFinalCallback = true;
			afterCommit();
			insideFinalCallback = false;
		}
	}

	void FailCheck() { failCheck = true; steps.clear(); }
	void FailFinalization() { failFinalization = true; steps.clear(); }
	void ReenterAfterCommit(std::function<void()> action) { afterCommit = std::move(action); }
	[[nodiscard]] int NestedPickers() const { return nestedPickers; }
	void AllowTarget() { acceptTarget = true; steps.clear(); }
	void AllowWrite() { acceptPreflight = true; steps.clear(); }
	[[nodiscard]] ESaveResult Terminal() const { return terminal; }
	[[nodiscard]] const std::vector<SaveStep>& Steps() const { return steps; }

private:
	int muteDepth = 0;
	bool failCheck = false;
	bool failFinalization = false;
	std::function<void()> afterCommit;
	bool insideFinalCallback = false;
	int nestedPickers = 0;
	bool acceptTarget = false;
	bool acceptPreflight = false;
	ESaveResult terminal = SAVED_FAILURE;
	std::vector<SaveStep> steps;
	const wchar_t* m_target;
};

class CEditDocWorkingCopyBackendTest : public ::testing::Test, public ::window::EditorTestSuite {
protected:
	void TearDown() override
	{
		backend.reset();
		TearDownEditor();
	}

	void SetUp() override
	{
		// The native layout's color strategies bind to the first edit view.
		// The editor fixture supplies that view without opening a desktop window.
		ASSERT_NO_FATAL_FAILURE(SetUpEditor());
		doc = pcEditDoc;
		backend.emplace(*doc);
		ASSERT_TRUE(file.Create());
		auto uri = platform::uri::Uri::FromWindowsPath(file.Path());
		ASSERT_TRUE(uri);
		m_identity = EditorDocumentIdentity::FromResource(std::move(uri).TakeValue());

		auto& source = doc->m_cDocFile;
		source.SetFilePath(file.Path());
		source.SetFileTime(oldTime);
		source.SetCodeSet(CODE_UTF8, false);
		source.SetCodeSetChg(CODE_SJIS, false);
		CDocEditAgent(&doc->m_cDocLineMgr).AddLineStrX(L"unsaved", 7);
		auto& editor = doc->m_cDocEditor;
		editor.SetModified(true, false);
		editor.SetNewLineCode(EEolType::cr_and_lf);
		auto& block = editor.EnsureOperation();
		block.AddRef();
		originalUndo = &block;
		ASSERT_TRUE(block.AppendOpe(std::make_unique<CMoveCaretOpe>(CLogicPoint(0, 0))));
		ASSERT_EQ(1, editor.FinishOperation());

		const auto& type = doc->m_cDocType.GetDocumentAttribute();
		auto& layout = doc->m_cLayoutMgr;
		layout.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), type.Layout().TsvMode(),
			CKetaXInt(80), CLayoutXInt(1), nullptr);
		originalLayout = layout.SearchLineByLayoutY(CLayoutInt(0));
		ASSERT_NE(nullptr, originalLayout);
		originalLine = doc->m_cDocLineMgr.GetDocLineTop();
		ASSERT_EQ(originalLine, originalLayout->GetDocLineRef());
		generation = layout.GetLayoutGeneration();
		revision = doc->m_cDocLineMgr.GetTextRevision();
	}

	std::wstring Text() const
	{
		std::wstring text;
		for (auto line = doc->m_cDocLineMgr.GetDocLineTop(); line; line = line->GetNextLine()) {
			text.append(line->GetPtr(), static_cast<std::size_t>(line->GetLengthWithEOL()));
		}
		return text;
	}

	void ExpectOriginal() const
	{
		EXPECT_EQ(L"unsaved", Text());
		EXPECT_EQ(originalLine, doc->m_cDocLineMgr.GetDocLineTop());
		EXPECT_EQ(revision, doc->m_cDocLineMgr.GetTextRevision());
		EXPECT_EQ(originalLayout, doc->m_cLayoutMgr.SearchLineByLayoutY(CLayoutInt(0)));
		EXPECT_EQ(generation, doc->m_cLayoutMgr.GetLayoutGeneration());
		const auto& editor = doc->m_cDocEditor;
		EXPECT_TRUE(editor.IsModified());
		EXPECT_TRUE(editor.IsEnableUndo());
		EXPECT_EQ(EEolType::cr_and_lf, editor.GetNewLineCode().GetType());
		auto& source = doc->m_cDocFile;
		EXPECT_EQ(CODE_SJIS, source.GetCodeSet());
		EXPECT_TRUE(source.IsChgCodeSet());
		EXPECT_FALSE(source.IsBomExist());
		EXPECT_EQ(0, ::CompareFileTime(&oldTime, &source.GetFileTime().GetFILETIME()));
	}

	[[nodiscard]] EditorWorkingCopyBackendRequest Request(std::optional<std::string> decoder = {}) const
	{
		return { .identity = m_identity, .version = 17, .dirty = true, .revertEncodingId = std::move(decoder) };
	}

	void ExpectRejected(std::optional<std::string> decoder = {})
	{
		const auto stage = backend->PrepareRevert(Request(std::move(decoder)));
		EXPECT_EQ(BackendStatus::Failed, stage.Result().status);
		EXPECT_FALSE(stage.Transaction().IsValid());
		ExpectOriginal();
	}

	RevertFile file;
	CEditDoc* doc = nullptr;
	std::optional<CEditDocWorkingCopyBackend> backend;
	EditorDocumentIdentity m_identity;
	FILETIME oldTime{ 1, 1 };
	const CLayout* originalLayout = nullptr;
	const CDocLine* originalLine = nullptr;
	const COpeBlk* originalUndo = nullptr;
	std::uint64_t generation = 0;
	std::uint64_t revision = 0;
};

TEST_F(CEditDocWorkingCopyBackendTest, RejectedHistoryStepPreservesTheCallerStateAndSavePoint)
{
	auto& editor = doc->m_cDocEditor;
	editor.RecordSavedRevision();
	EXPECT_FALSE(editor.IsModified());
	const auto saved = editor.History().GetNoModifiedSeq();
	EXPECT_EQ(editor.History().GetCurrentPointer(), saved);
	bool modified = true;
	EXPECT_EQ(nullptr, editor.StepHistory(CDocEditor::HistoryStep::Redo, modified));
	EXPECT_TRUE(modified);
	EXPECT_EQ(saved, editor.History().GetCurrentPointer());
	EXPECT_EQ(saved, editor.History().GetNoModifiedSeq());

	editor.InvalidateSavedRevision();
	EXPECT_TRUE(editor.IsModified());
	EXPECT_EQ(-1, editor.History().GetNoModifiedSeq());
	EXPECT_EQ(originalUndo, editor.StepHistory(CDocEditor::HistoryStep::Undo, modified));
	EXPECT_TRUE(modified);
	modified = false;
	EXPECT_EQ(originalUndo, editor.StepHistory(CDocEditor::HistoryStep::Redo, modified));
	EXPECT_TRUE(modified);
	ExpectOriginal();
}

TEST_F(CEditDocWorkingCopyBackendTest, ProgressTracksTheInnermostOperationAndRestoresAfterAnException)
{
	CProgressSubject reader;
	CProgressSubject layout;
	auto& listener = static_cast<CProgressListener&>(*pcVisualProgress);
	auto* const before = listener.GetListeningSubject();
	doc->RunWithProgress(reader, [&] {
		EXPECT_EQ(&reader, listener.GetListeningSubject());
		EXPECT_THROW(doc->RunWithProgress(layout, [&] {
			EXPECT_EQ(&layout, listener.GetListeningSubject());
			throw std::runtime_error("layout failed");
		}), std::runtime_error);
		EXPECT_EQ(&reader, listener.GetListeningSubject());
	});
	EXPECT_EQ(before, listener.GetListeningSubject());
	ExpectOriginal();
}

TEST_F(CEditDocWorkingCopyBackendTest, InvalidWindowGrepReleasesOnlyItsOwnOperation)
{
	auto& view = pcEditWnd->GetActiveView();
	auto& editor = doc->m_cDocEditor;
	auto& outer = editor.EnsureOperation();
	outer.AddRef();
	const int references = outer.GetRefCount();
	const bool previousUndo = view.m_bDoing_UndoRedo;
	const CNativeW key(L"needle");
	const CNativeW target(L":HWND:invalid");
	const CNativeW empty(L"");
	const SSearchOption options(false, true, false);
	ASSERT_FALSE(pcGrepAgent->IsRunning());
	EXPECT_EQ(0u, pcGrepAgent->DoGrep(&view, false, &key, &empty, &target, &empty, false,
		FALSE, false, false, options, CODE_AUTODETECT, 1, 1, false, false, false, false, false));
	ASSERT_FALSE(pcGrepAgent->IsRunning());
	EXPECT_EQ(CALLBACK_CONTINUE, pcGrepAgent->OnBeforeClose());
	EXPECT_EQ(previousUndo, view.m_bDoing_UndoRedo);
	ASSERT_EQ(&outer, editor.CurrentOperation());
	EXPECT_EQ(references, outer.GetRefCount());
	EXPECT_EQ(0, editor.FinishOperation());
	EXPECT_EQ(nullptr, editor.CurrentOperation());
	ExpectOriginal();
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertRestoresExactNativeStateOrCommitsDecodedFileOnce)
{
	ASSERT_TRUE(file.Write("\xEF\xBB\xBF\xE6\xA1\x9C\nsecond"));
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	ASSERT_TRUE(::GetFileAttributesExW(file.Path(), GetFileExInfoStandard, &attributes));
	const auto stage = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, stage.Result().status);
	ASSERT_TRUE(stage.Transaction().IsValid());
	EXPECT_EQ(Request().version + 1, stage.Result().successfulVersion);
	ExpectOriginal();
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(
		EditorWorkingCopyRevertTransaction{ stage.Transaction().value + 1 }));
	ExpectOriginal();
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.Transaction()));
	EXPECT_EQ(L"\u685C\nsecond", Text());
	EXPECT_FALSE(doc->m_cDocEditor.IsEnableUndo());
	EXPECT_FALSE(doc->m_cDocEditor.IsModified());
	backend->RollbackPreparedRevert(stage.Transaction());
	ExpectOriginal();
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(stage.Transaction()));

	const auto next = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, next.Result().status);
	ASSERT_NE(stage.Transaction().value, next.Transaction().value);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(next.Transaction()));
	backend->FinalizePreparedRevert(next.Transaction());
	backend->RollbackPreparedRevert(next.Transaction());
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(next.Transaction()));
	EXPECT_EQ(L"\u685C\nsecond", Text());
	EXPECT_EQ(revision + 1, doc->m_cDocLineMgr.GetTextRevision());
	EXPECT_GT(doc->m_cLayoutMgr.GetLayoutGeneration(), generation);
	ASSERT_EQ(CLayoutInt(2), doc->m_cLayoutMgr.GetLineCount());
	const auto last = doc->m_cLayoutMgr.SearchLineByLayoutY(CLayoutInt(1));
	ASSERT_NE(nullptr, last);
	EXPECT_EQ(doc->m_cDocLineMgr.GetDocLineBottom(), last->GetDocLineRef());
	EXPECT_FALSE(doc->m_cDocEditor.IsModified());
	EXPECT_FALSE(doc->m_cDocEditor.IsEnableUndo());
	EXPECT_FALSE(doc->m_cDocEditor.IsEnableRedo());
	EXPECT_EQ(EEolType::line_feed, doc->m_cDocEditor.GetNewLineCode().GetType());
	auto& source = doc->m_cDocFile;
	EXPECT_EQ(CODE_UTF8, source.GetCodeSet());
	EXPECT_TRUE(source.IsBomExist());
	EXPECT_FALSE(source.IsChgCodeSet());
	EXPECT_EQ(0, ::CompareFileTime(&attributes.ftLastWriteTime, &source.GetFileTime().GetFILETIME()));
}

TEST_F(CEditDocWorkingCopyBackendTest, LoadPreflightFinalizesCancellationAndUnexpectedFailureOnce)
{
	class LoadTrace final : public CDocListener {
	public:
		explicit LoadTrace(CEditDoc& document) : CDocListener(&document) {}
		ECallbackResult OnCheckLoad(SLoadInfo*) override
		{
			switch (++m_checks) {
			case 1: return CALLBACK_INTERRUPT;
			case 2: throw CFlowInterruption();
			default: throw std::runtime_error("load preflight fault");
			}
		}
		ELoadFinalizationStatus OnFinalLoad(ELoadResult result) override
		{
			m_terminals.push_back(result);
			return ELoadFinalizationStatus::Succeeded;
		}
		const std::vector<ELoadResult>& Terminals() const noexcept { return m_terminals; }
	private:
		int m_checks = 0;
		std::vector<ELoadResult> m_terminals;
	} trace(*doc);

	SLoadInfo info(file.Path(), CODE_UTF8, false);
	info.bRequestReload = true;
	auto& operations = doc->m_cDocFileOperation;
	EXPECT_FALSE(operations.DoLoadFlow(&info));
	EXPECT_FALSE(operations.DoLoadFlow(&info));
	EXPECT_THROW(operations.DoLoadFlow(&info), std::runtime_error);
	EXPECT_EQ((std::vector{ LOADED_INTERRUPT, LOADED_INTERRUPT, LOADED_FAILURE }), trace.Terminals());
}

TEST_F(CEditDocWorkingCopyBackendTest, FailedSaveReleasesItsOwnFileWatchPauseBeforeFinalization)
{
	RevertFile target;
	ASSERT_TRUE(target.Create());
	ASSERT_TRUE(target.Write("unchanged"));
	SaveTrace trace(*doc, target.Path());
	trace.AllowWrite();
	class FailBeforeWrite final : public CDocListener {
	public:
		explicit FailBeforeWrite(CEditDoc& owner) : CDocListener(&owner), m_watch(owner.m_cAutoReloadAgent) {}
		void OnBeforeSave(const SSaveInfo&) override
		{
			EXPECT_TRUE(m_watch.IsPausing());
			throw std::runtime_error("before-write failure");
		}
		void OnFinalSave(ESaveResult result) override
		{
			EXPECT_EQ(SAVED_FAILURE, result);
			EXPECT_EQ(m_outerPaused, m_watch.IsPausing());
		}
		void ExpectOuterPause() { m_outerPaused = true; }
	private:
		const CAutoReloadAgent& m_watch;
		bool m_outerPaused = false;
	} failure(*doc);

	const auto save = [&] {
		EXPECT_THROW(doc->m_cDocFileOperation.FileSaveAs(trace, target.Path(), CODE_UTF16LE,
			EEolType::cr_and_lf, false), std::runtime_error);
		EXPECT_EQ(SAVED_FAILURE, trace.Terminal());
		EXPECT_EQ("unchanged", target.Read());
	};
	auto& watch = doc->m_cAutoReloadAgent;
	ASSERT_FALSE(watch.IsPausing());
	save();
	EXPECT_FALSE(watch.IsPausing());
	{
		const CAutoReloadAgent::WatchPause outer(watch);
		failure.ExpectOuterPause();
		save();
		EXPECT_TRUE(watch.IsPausing());
	}
	EXPECT_FALSE(watch.IsPausing());
}

TEST_F(CEditDocWorkingCopyBackendTest, SaveAsCancelsOrCommitsSelectedEncodingAndIdentityInNotificationOrder)
{
	// CDocEditor::OnAfterSave follows the file into its directory. Keep the
	// real listener running without changing later tests' fixture lookup root.
	CCurrentDirectoryBackupPoint workingDirectory;
	ASSERT_TRUE(file.Write("\xEF\xBB\xBF\xE6\xA1\x9C\nsecond"));
	const auto next = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, next.Result().status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(next.Transaction()));
	backend->FinalizePreparedRevert(next.Transaction());
	auto& source = doc->m_cDocFile;

	RevertFile target;
	ASSERT_TRUE(target.Create());
	ASSERT_TRUE(target.Write("existing target"));
	// TEMP may contain an 8.3 alias. Keep that spelling in the picker, but
	// derive the expected long path independently before Save As runs.
	wchar_t longTarget[MAX_PATH]{};
	const auto length = ::GetLongPathNameW(target.Path(), longTarget, MAX_PATH);
	ASSERT_GT(length, 0u);
	ASSERT_LT(length, std::size(longTarget));
	auto targetUri = platform::uri::Uri::FromWindowsPath(longTarget);
	ASSERT_TRUE(targetUri);
	const auto targetIdentity = EditorDocumentIdentity::FromResource(std::move(targetUri).TakeValue());
	const EditorWorkingCopySaveAsBackendRequest save{ .source = {
		.identity = m_identity, .version = next.Result().successfulVersion,
		.saveOptions = { .suppressFeedback = true },
	} };
	SaveTrace trace(*doc, target.Path());
	CEditDocWorkingCopyBackend saveBackend(*doc, trace);

	// A malformed suggested name must not reach the picker, change the file,
	// or leave feedback muted for the next attempt.
	const EditorWorkingCopySaveAsBackendRequest malformed{ .source = {
		.identity = save.source.identity, .version = save.source.version,
		.saveOptions = { .suppressFeedback = save.source.saveOptions.suppressFeedback,
			.suggestedTarget = "invalid-\xC3\x28" },
	} };
	const auto rejected = saveBackend.SaveAs(malformed);
	EXPECT_EQ(BackendStatus::Failed, rejected.status);
	EXPECT_FALSE(rejected.ResultingIdentity());
	EXPECT_TRUE(trace.Steps().empty());
	EXPECT_EQ(0, trace.MuteDepth());
	EXPECT_STREQ(file.Path(), source.GetFilePath());
	EXPECT_EQ("existing target", target.Read());

	const auto expectCancelledSave = [&] {
		const auto result = saveBackend.SaveAs(save);
		EXPECT_EQ(0, trace.MuteDepth());
		EXPECT_EQ(BackendStatus::Cancelled, result.status);
		EXPECT_FALSE(result.ResultingIdentity());
		EXPECT_STREQ(file.Path(), source.GetFilePath());
		EXPECT_EQ("existing target", target.Read());
		EXPECT_EQ(L"\u685C\nsecond", Text());
		EXPECT_FALSE(doc->m_cDocEditor.IsModified());
	};

	expectCancelledSave();
	EXPECT_EQ((std::vector{ SaveStep::PickTarget }), trace.Steps());

	trace.AllowTarget();
	expectCancelledSave();
	EXPECT_EQ((std::vector{ SaveStep::PickTarget, SaveStep::Check, SaveStep::Final }), trace.Steps());
	EXPECT_EQ(SAVED_INTERRUPT, trace.Terminal());

	// An exceptional preflight must finalize once as failure. A throwing
	// finalizer is itself terminal and must not recursively finalize again.
	const auto expectFailedSave = [&](ESaveResult terminal) {
		const auto failed = saveBackend.SaveAs(save);
		EXPECT_EQ(BackendStatus::Failed, failed.status);
		EXPECT_EQ(EDocFileOperationResult::Failed, doc->m_cDocFileOperation.GetLastSaveResult());
		EXPECT_EQ(0, trace.MuteDepth());
		EXPECT_EQ((std::vector{ SaveStep::PickTarget, SaveStep::Check, SaveStep::Final }), trace.Steps());
		EXPECT_EQ(terminal, trace.Terminal());
		EXPECT_EQ("existing target", target.Read());
		EXPECT_STREQ(file.Path(), source.GetFilePath());
	};
	trace.FailCheck();
	expectFailedSave(SAVED_FAILURE);
	trace.FailFinalization();
	expectFailedSave(SAVED_INTERRUPT);

	// A second exception during cleanup must not replace the original one.
	trace.FailCheck();
	trace.FailFinalization();
	EXPECT_THROW(doc->m_cDocFileOperation.FileSaveAs(trace, target.Path(), CODE_UTF16LE,
		EEolType::cr_and_lf, false), std::runtime_error);
	EXPECT_EQ((std::vector{ SaveStep::Check, SaveStep::Final }), trace.Steps());
	EXPECT_EQ(SAVED_FAILURE, trace.Terminal());
	EXPECT_EQ("existing target", target.Read());
	EXPECT_STREQ(file.Path(), source.GetFilePath());

	trace.AllowWrite();
	trace.ReenterAfterCommit([&] {
		const auto nested = saveBackend.SaveAs(save);
		EXPECT_EQ(BackendStatus::Cancelled, nested.status);
		EXPECT_EQ(EDocFileOperationResult::Cancelled, doc->m_cDocFileOperation.GetLastSaveResult());
		EXPECT_EQ(1, trace.MuteDepth());
	});
	const auto saved = saveBackend.SaveAs(save);
	EXPECT_EQ(1, trace.NestedPickers());
	EXPECT_EQ(EDocFileOperationResult::Succeeded, doc->m_cDocFileOperation.GetLastSaveResult());
	EXPECT_EQ(0, trace.MuteDepth());
	ASSERT_EQ(BackendStatus::Succeeded, saved.status);
	EXPECT_EQ(save.source.version, saved.successfulVersion);
	ASSERT_TRUE(saved.ResultingIdentity());
	std::wstring expectedKey;
	std::wstring actualKey;
	ASSERT_TRUE(targetIdentity.TryComparisonKey(expectedKey));
	ASSERT_TRUE(saved.ResultingIdentity()->TryComparisonKey(actualKey));
	EXPECT_EQ(expectedKey, actualKey);
	EXPECT_EQ(CODE_UTF16LE, source.GetCodeSet());
	EXPECT_TRUE(source.IsBomExist());
	EXPECT_EQ(EEolType::cr_and_lf, doc->m_cDocEditor.GetNewLineCode().GetType());
	EXPECT_EQ("\xEF\xBB\xBF\xE6\xA1\x9C\nsecond", file.Read());
	EXPECT_EQ(std::string("\xFF\xFE\x5C\x68\r\0\n\0s\0e\0c\0o\0n\0d\0", 20), target.Read());
	EXPECT_EQ((std::vector{ SaveStep::PickTarget, SaveStep::Check, SaveStep::PreBefore,
		SaveStep::BeforeEvent, SaveStep::CloseEvent, SaveStep::BeforeWrite, SaveStep::Write,
		SaveStep::AfterWrite, SaveStep::AfterEvent, SaveStep::Final, SaveStep::OpenEvent }), trace.Steps());
	EXPECT_EQ(SAVED_OK, trace.Terminal());
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertLeavesReeditedNativeTargetAlone)
{
	ASSERT_TRUE(file.Write("disk"));
	const auto stage = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, stage.Result().status);
	// Keep the path, line pointer, text size, layout generation and dirty bit unchanged.
	doc->m_cDocLineMgr.GetDocLineTop()->SetDocLineString(L"another", 7, false);
	doc->m_cDocLineMgr.RecordTextEdit(CLogicInt(0), CLogicInt(1), CLogicInt(1));
	const auto updatedRevision = doc->m_cDocLineMgr.GetTextRevision();
	EXPECT_EQ(ApplyStatus::TargetChanged, backend->ApplyPreparedRevert(stage.Transaction()));
	backend->RollbackPreparedRevert(stage.Transaction());
	EXPECT_EQ(L"another", Text());
	EXPECT_EQ(updatedRevision, doc->m_cDocLineMgr.GetTextRevision());
	EXPECT_TRUE(doc->m_cDocEditor.IsModified());
	EXPECT_TRUE(doc->m_cDocEditor.IsEnableUndo());
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertDiscardsPreparationWhenTheNativeFileChanges)
{
	const auto stage = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, stage.Result().status);
	doc->m_cDocFile.SetFilePath(L"");
	EXPECT_EQ(ApplyStatus::TargetChanged, backend->ApplyPreparedRevert(stage.Transaction()));
	backend->RollbackPreparedRevert(stage.Transaction());
	EXPECT_STREQ(L"", doc->m_cDocFile.GetFilePath());
	ExpectOriginal();
}

TEST_F(CEditDocWorkingCopyBackendTest, ExplicitReopenDecoderAndBomOnlyFileAreSupported)
{
	ASSERT_TRUE(file.Write(std::string_view("\xFF\xFE\x5C\x68\x0A\x00", 6)));
	const auto stage = backend->PrepareRevert(Request("utf-16le"));
	ASSERT_EQ(BackendStatus::Succeeded, stage.Result().status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.Transaction()));
	EXPECT_EQ(L"\u685C\n", Text());
	EXPECT_EQ(CODE_UTF16LE, doc->m_cDocFile.GetCodeSet());
	backend->RollbackPreparedRevert(stage.Transaction());
	ExpectOriginal();

	ASSERT_TRUE(file.Write("\xEF\xBB\xBF"));
	const auto empty = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, empty.Result().status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(empty.Transaction()));
	backend->FinalizePreparedRevert(empty.Transaction());
	EXPECT_TRUE(doc->m_cDocFile.IsBomExist());
	EXPECT_TRUE(Text().empty());
}

TEST_F(CEditDocWorkingCopyBackendTest, TabWiderThanWrapWidthMakesProgressInDetachedLayout)
{
	const auto& type = doc->m_cDocType.GetDocumentAttribute();
	auto& layout = doc->m_cLayoutMgr;
	layout.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), TSV_MODE_TSV,
		CKetaXInt(10), CLayoutXInt(1), nullptr);
	ASSERT_TRUE(file.Write("abcdefghijk\tx\n\ty"));
	const auto stage = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, stage.Result().status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.Transaction()));
	backend->FinalizePreparedRevert(stage.Transaction());
	EXPECT_EQ(L"abcdefghijk\tx\n\ty", Text());
	EXPECT_GT(layout.GetLineCount(), CLayoutInt(2));
	EXPECT_LE(layout.GetLineCount(), CLayoutInt(16));

	// Use the linked rows as the oracle. The cursor moved with the detached
	// layout and must also be invalidated when the same text is wrapped again.
	const auto checkRows = [&] {
		const CLayoutMgr& rows = layout;
		const auto before = rows.GetLayoutGeneration();
		std::vector<const CLayout*> expected;
		auto* current = rows.GetTopLayout();
		for (CLayoutInt i(0); i < rows.GetLineCount(); ++i) {
			ASSERT_NE(nullptr, current);
			expected.push_back(current);
			current = current->GetNextLayout();
		}
		ASSERT_EQ(nullptr, current);
		ASSERT_FALSE(expected.empty());
		for (std::size_t i = 0; i < expected.size(); ++i) {
			const auto reverse = expected.size() - 1 - i;
			EXPECT_EQ(expected[reverse], rows.SearchLineByLayoutY(CLayoutInt(static_cast<int>(reverse))));
			EXPECT_EQ(expected[i], rows.SearchLineByLayoutY(CLayoutInt(static_cast<int>(i))));
		}
		EXPECT_EQ(nullptr, rows.SearchLineByLayoutY(rows.GetLineCount()));
		EXPECT_EQ(expected.back(), rows.SearchLineByLayoutY(rows.GetLineCount() - CLayoutInt(1)));
		EXPECT_EQ(before, rows.GetLayoutGeneration());
	};
	ASSERT_NO_FATAL_FAILURE(checkRows());
	const auto textRevision = doc->m_cDocLineMgr.GetTextRevision();
	layout.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), TSV_MODE_NONE,
		CKetaXInt(80), CLayoutXInt(1), nullptr);
	ASSERT_NO_FATAL_FAILURE(checkRows());
	EXPECT_EQ(textRevision, doc->m_cDocLineMgr.GetTextRevision());
	EXPECT_EQ(L"abcdefghijk\tx\n\ty", Text());
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertRejectsIncompleteUtf8LockedAndMissingFiles)
{
	ASSERT_TRUE(file.Write("valid\ntruncated \xE6\xA1"));
	ExpectRejected();
	ASSERT_TRUE(file.Write("\xFE\xFF\x68"));
	ExpectRejected("utf-16be");
	ASSERT_TRUE(file.Write("disk"));
	auto exclusive = cxx::AdoptFileHandle(::CreateFileW(file.Path(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
	ASSERT_TRUE(exclusive);
	ExpectRejected();
	ASSERT_TRUE(::CloseHandle(exclusive.release()));
	ASSERT_TRUE(file.Remove());
	ExpectRejected();
}

TEST_F(CEditDocWorkingCopyBackendTest, EmptyFileCanBeDiscardedBeforeApplyAndThenReverted)
{
	const auto cancelled = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, cancelled.Result().status);
	backend->RollbackPreparedRevert(cancelled.Transaction());
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(cancelled.Transaction()));
	ExpectOriginal();
	const auto empty = backend->PrepareRevert(Request());
	ASSERT_EQ(BackendStatus::Succeeded, empty.Result().status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(empty.Transaction()));
	backend->FinalizePreparedRevert(empty.Transaction());
	EXPECT_TRUE(Text().empty());
	EXPECT_EQ(CLogicInt(0), doc->m_cDocLineMgr.GetLineCount());
	EXPECT_EQ(CLayoutInt(0), doc->m_cLayoutMgr.GetLineCount());
	EXPECT_FALSE(doc->m_cDocEditor.IsModified());
	EXPECT_FALSE(doc->m_cDocEditor.IsEnableUndo());
	EXPECT_FALSE(doc->m_cDocFile.IsBomExist());
}

// Force an intervening Core revision only after the real native swap succeeds.
class RevertConflict final : public IEditorWorkingCopyBackend {
public:
	RevertConflict(CEditDocWorkingCopyBackend& native, EditorCoreService& core)
		: m_native(native), m_core(core) {}

	EditorWorkingCopyBackendRevertPrepareResult PrepareRevert(const EditorWorkingCopyBackendRequest& request) override
	{
		return m_native.PrepareRevert(request);
	}
	ApplyStatus ApplyPreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		const auto result = m_native.ApplyPreparedRevert(transaction);
		if (result == ApplyStatus::Applied) {
			injected = m_core.SetDocumentState({
				.operation = { .operationId = "intervening-edit" }, .inputId = "input",
				.dirty = true, .documentRevision = 19,
			}).status == EEditorOperationStatus::Succeeded;
		}
		return result;
	}
	void FinalizePreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		m_native.FinalizePreparedRevert(transaction);
	}
	void RollbackPreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		m_native.RollbackPreparedRevert(transaction);
	}
	EditorWorkingCopyBackendResult Save(const EditorWorkingCopyBackendRequest&) override { return {}; }
	EditorWorkingCopyBackendResult SaveAs(const EditorWorkingCopySaveAsBackendRequest&) override { return {}; }
	EditorWorkingCopyBackendResult PrepareClose(const EditorWorkingCopyBackendRequest&) override { return {}; }
	void CommitClose(const EditorWorkingCopyBackendRequest&) noexcept override {}

	bool Injected() const noexcept { return injected; }

private:
	bool injected = false;
	CEditDocWorkingCopyBackend& m_native;
	EditorCoreService& m_core;
};

TEST_F(CEditDocWorkingCopyBackendTest, CoreConflictAfterApplyRestoresNativeLayoutHistoryAndFileState)
{
	ASSERT_TRUE(file.Write("replacement\nline"));
	EditorCoreService core;
	RevertConflict conflict(*backend, core);
	EditorWorkingCopyCoordinator coordinator(core, conflict);
	ASSERT_EQ(EEditorOperationStatus::Succeeded, core.OpenResolvedInput({
		.operation = { .operationId = "open" },
		.input = { .inputId = "input", .documentIdentity = m_identity },
		.resolvedDocument = ResolvedEditorDocument{ .identity = m_identity },
	}).status);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.SetDirty({
		.operation = { .operationId = "edit" }, .inputId = "input", .version = Request().version,
	}).status);
	const auto result = coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" });
	ASSERT_TRUE(conflict.Injected());
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, result.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::RevisionConflict, result.reason);
	const auto snapshot = core.Snapshot();
	ASSERT_EQ(1U, snapshot.documents.size());
	EXPECT_TRUE(snapshot.documents.front().dirty);
	EXPECT_EQ(19U, snapshot.documents.front().documentRevision);
	ExpectOriginal();
	bool modified = true;
	EXPECT_EQ(originalUndo, doc->m_cDocEditor.StepHistory(CDocEditor::HistoryStep::Undo, modified));
	EXPECT_FALSE(modified);
	doc->m_cDocFile.CancelChgCodeSet();
	EXPECT_EQ(CODE_UTF8, doc->m_cDocFile.GetCodeSet());
	EXPECT_FALSE(doc->m_cDocFile.IsBomExist());
}

} // namespace
} // namespace workbench::editor
