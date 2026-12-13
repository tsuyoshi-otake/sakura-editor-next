/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "charset/charcode.h"
#include "cmd/COpeBlk.h"
#include "doc/CEditDoc.h"
#include "doc/layout/CLayout.h"
#include "doc/logic/CDocLine.h"
#include "window/EditorTestSuite.hpp"
#include <optional>
#include "workbench/editor/CEditDocWorkingCopyBackend.h"
#include "workbench/editor/EditorWorkingCopyCoordinator.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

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
		request = { .identity = { .resource = std::move(*uri.value) }, .version = 17, .dirty = true };

		auto& source = doc->m_cDocFile;
		source.SetFilePath(file.Path());
		source.SetFileTime(oldTime);
		source.SetCodeSet(CODE_UTF8, false);
		source.SetCodeSetChg(CODE_SJIS, false);
		CDocEditAgent(&doc->m_cDocLineMgr).AddLineStrX(L"unsaved", 7);
		auto& editor = doc->m_cDocEditor;
		editor.SetModified(true, false);
		editor.SetNewLineCode(EEolType::cr_and_lf);
		auto block = std::make_unique<COpeBlk>();
		ASSERT_TRUE(editor.m_cOpeBuf.AppendOpeBlk(block.get()));
		originalUndo = block.release();

		const auto& type = doc->m_cDocType.GetDocumentAttribute();
		auto& layout = doc->m_cLayoutMgr;
		layout.SetLayoutInfo(true, false, type, type.m_nTabSpace, type.m_nTsvMode,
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

	void ExpectRejected()
	{
		const auto stage = backend->PrepareRevert(request);
		EXPECT_EQ(BackendStatus::Failed, stage.result.status);
		EXPECT_FALSE(stage.transaction.IsValid());
		ExpectOriginal();
	}

	RevertFile file;
	CEditDoc* doc = nullptr;
	std::optional<CEditDocWorkingCopyBackend> backend;
	EditorWorkingCopyBackendRequest request;
	FILETIME oldTime{ 1, 1 };
	const CLayout* originalLayout = nullptr;
	const CDocLine* originalLine = nullptr;
	const COpeBlk* originalUndo = nullptr;
	std::uint64_t generation = 0;
	std::uint64_t revision = 0;
};

TEST_F(CEditDocWorkingCopyBackendTest, RevertRestoresExactNativeStateOrCommitsDecodedFileOnce)
{
	ASSERT_TRUE(file.Write("\xEF\xBB\xBF\xE6\xA1\x9C\nsecond"));
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	ASSERT_TRUE(::GetFileAttributesExW(file.Path(), GetFileExInfoStandard, &attributes));
	const auto stage = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, stage.result.status);
	ASSERT_TRUE(stage.transaction.IsValid());
	EXPECT_EQ(request.version + 1, stage.result.successfulVersion);
	ExpectOriginal();
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert({ stage.transaction.value + 1 }));
	ExpectOriginal();
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.transaction));
	EXPECT_EQ(L"\u685C\nsecond", Text());
	EXPECT_FALSE(doc->m_cDocEditor.IsEnableUndo());
	EXPECT_FALSE(doc->m_cDocEditor.IsModified());
	backend->RollbackPreparedRevert(stage.transaction);
	ExpectOriginal();
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(stage.transaction));

	const auto next = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, next.result.status);
	ASSERT_NE(stage.transaction.value, next.transaction.value);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(next.transaction));
	backend->FinalizePreparedRevert(next.transaction);
	backend->RollbackPreparedRevert(next.transaction);
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(next.transaction));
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

TEST_F(CEditDocWorkingCopyBackendTest, RevertLeavesReeditedNativeTargetAlone)
{
	ASSERT_TRUE(file.Write("disk"));
	const auto stage = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, stage.result.status);
	// Keep the path, line pointer, text size, layout generation and dirty bit unchanged.
	doc->m_cDocLineMgr.GetDocLineTop()->SetDocLineString(L"another", 7, false);
	doc->m_cDocLineMgr.RecordTextEdit(CLogicInt(0), CLogicInt(1), CLogicInt(1));
	const auto updatedRevision = doc->m_cDocLineMgr.GetTextRevision();
	EXPECT_EQ(ApplyStatus::TargetChanged, backend->ApplyPreparedRevert(stage.transaction));
	backend->RollbackPreparedRevert(stage.transaction);
	EXPECT_EQ(L"another", Text());
	EXPECT_EQ(updatedRevision, doc->m_cDocLineMgr.GetTextRevision());
	EXPECT_TRUE(doc->m_cDocEditor.IsModified());
	EXPECT_TRUE(doc->m_cDocEditor.IsEnableUndo());
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertDiscardsPreparationWhenTheNativeFileChanges)
{
	const auto stage = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, stage.result.status);
	doc->m_cDocFile.SetFilePath(L"");
	EXPECT_EQ(ApplyStatus::TargetChanged, backend->ApplyPreparedRevert(stage.transaction));
	backend->RollbackPreparedRevert(stage.transaction);
	EXPECT_STREQ(L"", doc->m_cDocFile.GetFilePath());
	ExpectOriginal();
}

TEST_F(CEditDocWorkingCopyBackendTest, ExplicitReopenDecoderAndBomOnlyFileAreSupported)
{
	ASSERT_TRUE(file.Write(std::string_view("\xFF\xFE\x5C\x68\x0A\x00", 6)));
	request.revertEncodingId = "utf-16le";
	const auto stage = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, stage.result.status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.transaction));
	EXPECT_EQ(L"\u685C\n", Text());
	EXPECT_EQ(CODE_UTF16LE, doc->m_cDocFile.GetCodeSet());
	backend->RollbackPreparedRevert(stage.transaction);
	ExpectOriginal();

	request.revertEncodingId.reset();
	ASSERT_TRUE(file.Write("\xEF\xBB\xBF"));
	const auto empty = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, empty.result.status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(empty.transaction));
	backend->FinalizePreparedRevert(empty.transaction);
	EXPECT_TRUE(doc->m_cDocFile.IsBomExist());
	EXPECT_TRUE(Text().empty());
}

TEST_F(CEditDocWorkingCopyBackendTest, TabWiderThanWrapWidthMakesProgressInDetachedLayout)
{
	const auto& type = doc->m_cDocType.GetDocumentAttribute();
	auto& layout = doc->m_cLayoutMgr;
	layout.SetLayoutInfo(true, false, type, type.m_nTabSpace, TSV_MODE_TSV,
		CKetaXInt(10), CLayoutXInt(1), nullptr);
	ASSERT_TRUE(file.Write("abcdefghijk\tx\n\ty"));
	const auto stage = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, stage.result.status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(stage.transaction));
	backend->FinalizePreparedRevert(stage.transaction);
	EXPECT_EQ(L"abcdefghijk\tx\n\ty", Text());
	EXPECT_GT(layout.GetLineCount(), CLayoutInt(2));
	EXPECT_LE(layout.GetLineCount(), CLayoutInt(16));
}

TEST_F(CEditDocWorkingCopyBackendTest, RevertRejectsIncompleteUtf8LockedAndMissingFiles)
{
	ASSERT_TRUE(file.Write("valid\ntruncated \xE6\xA1"));
	ExpectRejected();
	request.revertEncodingId = "utf-16be";
	ASSERT_TRUE(file.Write("\xFE\xFF\x68"));
	ExpectRejected();
	request.revertEncodingId.reset();
	ASSERT_TRUE(file.Write("disk"));
	const auto handle = ::CreateFileW(file.Path(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	ASSERT_NE(INVALID_HANDLE_VALUE, handle);
	ExpectRejected();
	ASSERT_TRUE(::CloseHandle(handle));
	ASSERT_TRUE(file.Remove());
	ExpectRejected();
}

TEST_F(CEditDocWorkingCopyBackendTest, EmptyFileCanBeDiscardedBeforeApplyAndThenReverted)
{
	const auto cancelled = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, cancelled.result.status);
	backend->RollbackPreparedRevert(cancelled.transaction);
	EXPECT_EQ(ApplyStatus::NotPrepared, backend->ApplyPreparedRevert(cancelled.transaction));
	ExpectOriginal();
	const auto empty = backend->PrepareRevert(request);
	ASSERT_EQ(BackendStatus::Succeeded, empty.result.status);
	ASSERT_EQ(ApplyStatus::Applied, backend->ApplyPreparedRevert(empty.transaction));
	backend->FinalizePreparedRevert(empty.transaction);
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
		.input = { .inputId = "input", .documentIdentity = request.identity },
		.resolvedDocument = ResolvedEditorDocument{ .identity = request.identity },
	}).status);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.SetDirty({
		.operation = { .operationId = "edit" }, .inputId = "input", .version = request.version,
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
	EXPECT_EQ(originalUndo, doc->m_cDocEditor.m_cOpeBuf.DoUndo(&modified));
	EXPECT_FALSE(modified);
	doc->m_cDocFile.CancelChgCodeSet();
	EXPECT_EQ(CODE_UTF8, doc->m_cDocFile.GetCodeSet());
	EXPECT_FALSE(doc->m_cDocFile.IsBomExist());
}

} // namespace
} // namespace workbench::editor
