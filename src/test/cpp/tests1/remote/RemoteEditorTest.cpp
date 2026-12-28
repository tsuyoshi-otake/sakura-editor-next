/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/ResourceHolder.hpp"
#include "workbench/outline/COutlineWorkbenchTool.h"
#include "../FixtureTree.h"
#include "outline/CFuncInfo.h"
#include "RemoteFileFixture.h"

#include "cmd/COpeBlk.h"
#include "outline/CFuncInfoArr.h"
#include "sakura_rc.h"
#include "remote/editor/RemoteEditor.h"
#include "remote/editor/RemoteRecovery.h"
#include "remote/identity/RemoteIdentity.h"
#include "window/EditorTestSuite.hpp"
#include "workbench/editor/CEditDocLegacyEditorBackend.h"
#include "workbench/editor/CEditDocWorkingCopyBackend.h"
#include "workbench/editor/persistence/CEditDocWorkingCopyPersistenceAdapter.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace remote::test {
namespace {

using Result = Capture<RemoteFileResult>;
using namespace workbench::editor;
namespace fs = std::filesystem;
constexpr wchar_t kSaveAsPath[] = L"dst/B.txt";
const std::string kSaveAsVersion(64, 'd');

class RemoteEditorTest : public RemoteFileFixture, public ::window::EditorTestSuite {
protected:
	std::optional<RemoteEditor> editor;
	std::optional<platform::uri::Uri> uri;
	std::optional<CEditDocLegacyEditorBackend> adoption;
	fs::path profile;

	void StartEditor()
	{
		ASSERT_NO_FATAL_FAILURE(SetUpEditor());
		const auto& type = pcEditDoc->m_cDocType.GetDocumentAttribute();
		pcEditDoc->m_cLayoutMgr.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), type.Layout().TsvMode(),
			CKetaXInt(80), CLayoutXInt(1), nullptr);
		editor.emplace(*pcEditDoc, session, files);
		adoption.emplace(*pcEditDoc);
	}

	void SetUp() override
	{
		ASSERT_NO_FATAL_FAILURE(StartEditor());
		ASSERT_TRUE(Connect());
		uri = RemoteFileUri(session.Snapshot().options, L"src/A.txt");
		ASSERT_TRUE(uri);
	}

	// The editor accepts an ordinary drive path. Match RemoteRecovery's
	// extended path when inspecting and removing records beneath that root.
	static fs::path DiskPath(const fs::path& directory)
	{
		return fs::path(LR"(\\?\)" + directory.lexically_normal().native());
	}

	void TearDown() override
	{
		editor.reset();
		adoption.reset();
		RemoteFileFixture::TearDown();
		TearDownEditor();
		if (!profile.empty()) {
			const auto error = fixture_tree::Remove(DiskPath(profile));
			EXPECT_FALSE(error) << error.message();
		}
	}

	void EnableRecovery(bool longProfile = false)
	{
		auto directory = fs::temp_directory_path() / (L"sakura-remote-draft-" +
			std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
		if (longProfile) directory += std::wstring(112, L'p');
		ASSERT_TRUE(fs::create_directory(DiskPath(directory)));
		profile = directory;
		ASSERT_TRUE(editor->EnableRecovery(profile));
	}

	void Restart()
	{
		editor.reset();
		adoption.reset();
		TearDownEditor();
		ASSERT_NO_FATAL_FAILURE(StartEditor());
		ASSERT_TRUE(editor->EnableRecovery(profile));
	}

	bool CompleteRecovery(const Result& capture)
	{
		return Until([&] {
			EXPECT_FALSE(editor->PollRecovery());
			return capture.calls->size() == 1;
		});
	}

	void Probe()
	{
		Result probe;
		editor->ProbeRecovery(probe);
		ASSERT_TRUE(CompleteRecovery(probe));
		ASSERT_TRUE(probe.Get().Succeeded()) << probe.Get().errorCode;
	}

	void ProbeOffline(const RemoteProjectIdentity& saved)
	{
		Result probe;
		editor->ProbeOfflineRecovery(saved, probe);
		ASSERT_TRUE(CompleteRecovery(probe));
		ASSERT_TRUE(probe.Get().Succeeded()) << probe.Get().errorCode;
	}

	std::vector<fs::path> Records() const
	{
		std::vector<fs::path> records;
		const auto error = fixture_tree::Visit(DiskPath(profile), [&](const fs::path& file, DWORD attributes) {
			if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) && file.extension() == L".bin") records.push_back(file);
			return std::error_code{};
		});
		EXPECT_FALSE(error) << error.message();
		return records;
	}

	bool Adopt()
	{
		if (!adoption->PrepareFileInput()) return false;
		const auto document = adoption->TryGetCurrentDocument();
		return document && document->identity.Resource() && document->identity.Resource()->ToString() == uri->ToString();
	}

	void Open(std::string base64 = "YWJjCg==", int length = 4)
	{
		script->Expect("read", Content(std::move(base64), length), "src/A.txt");
		Capture<RemoteContent> read;
		ASSERT_NE(0u, files.Read(L"src/A.txt", {}, RemoteEditor::kMaximumBytes, read));
		ASSERT_TRUE(Complete(read));
		const auto opened = editor->Open(L"src/A.txt", *uri, read.Get(), [this] { return Adopt(); });
		ASSERT_TRUE(opened.Succeeded()) << opened.errorCode;
	}

	void Append(std::wstring_view text)
	{
		CDocEditAgent(&pcEditDoc->m_cDocLineMgr).AddLineStrX(text.data(), static_cast<int>(text.size()));
		pcEditDoc->m_cDocEditor.SetModified(true, false);
	}

	void ExpectWrite(std::string base64, int size, bool lost = false)
	{
		script->Expect("writeBegin", kUpload, kVersion);
		script->Expect("writeChunk", R"({"offset":)" + std::to_string(size) + "}", std::move(base64));
		script->Expect("writeCommit", Entry("A.txt", "file", size), {}, lost ? "lost_ack" : "");
	}

	void ExpectRead(std::string base64, int size)
	{
		script->Expect("stat", Entry("A.txt", "file", size), "src/A.txt");
		script->Expect("read", Content(std::move(base64), size), kVersion);
	}

	void StatSaveAsTarget(RemoteVersion& version)
	{
		// Deliberately distinct from the open document's version.
		auto entry = Entry("B.txt");
		entry.replace(entry.find(kVersion), kVersion.size(), kSaveAsVersion);
		script->Expect("stat", std::move(entry), "dst/B.txt");
		Capture<RemoteMetadata> stat;
		ASSERT_NE(0u, files.Stat(kSaveAsPath, stat));
		ASSERT_TRUE(Complete(stat));
		ASSERT_TRUE(stat.Get().Succeeded());
		version = stat.Get().entry.version;
		ASSERT_TRUE(version.Matches(session.Snapshot(), kSaveAsPath));
	}

	void ExpectSaveAsWrite(std::string base64, int size, bool overwrite = false, std::string commitError = {})
	{
		const auto expected = overwrite ? '"' + kSaveAsVersion + '"' : std::string("null");
		script->Expect("writeBegin", kUpload,
			R"("path":"dst/B.txt","size":)" + std::to_string(size) + R"(,"version":)" + expected);
		script->Expect("writeChunk", R"({"offset":)" + std::to_string(size) + "}", std::move(base64));
		script->Expect("writeCommit", Entry("B.txt", "file", size), std::string(64, 'c'), std::move(commitError));
	}

	bool AdoptSaveAsTarget()
	{
		const auto target = RemoteFileUri(session.Snapshot().options, kSaveAsPath);
		if (!target || !adoption->PrepareFileInput()) return false;
		const auto document = adoption->TryGetCurrentDocument();
		return document && document->identity.Resource() && document->identity.Resource()->ToString() == target->ToString();
	}
};

TEST_F(RemoteEditorTest, NestedOperationCommitsOnceAndEmptyBlockPreservesRedo)
{
	auto& nativeEditor = pcEditDoc->m_cDocEditor;
	auto& active = nativeEditor.EnsureOperation();
	active.AddRef();
	nativeEditor.ExcludeOperationFromRedraw();
	nativeEditor.EnsureOperation().AddRef();
	EXPECT_EQ(&active, nativeEditor.CurrentOperation());
	ASSERT_TRUE(active.AppendOpe(std::make_unique<CMoveCaretOpe>(CLogicPoint(0, 0))));
	EXPECT_EQ(0, nativeEditor.FinishOperation());
	EXPECT_FALSE(nativeEditor.IsEnableUndo());
	EXPECT_EQ(1, nativeEditor.RedrawExclusions());
	EXPECT_EQ(1, nativeEditor.FinishOperation());
	EXPECT_EQ(nullptr, nativeEditor.CurrentOperation());
	bool modified = true;
	EXPECT_EQ(&active, nativeEditor.StepHistory(CDocEditor::HistoryStep::Undo, modified));
	EXPECT_FALSE(modified);
	nativeEditor.EnsureOperation().AddRef();
	EXPECT_EQ(0, nativeEditor.RedrawExclusions());
	EXPECT_EQ(0, nativeEditor.FinishOperation());
	EXPECT_EQ(nullptr, nativeEditor.CurrentOperation());
	EXPECT_EQ(&active, nativeEditor.StepHistory(CDocEditor::HistoryStep::Redo, modified));
	EXPECT_TRUE(modified);
}

TEST_F(RemoteEditorTest, PublishesNativeTextAndUriWithNoWin32PathOrLocalSaveFallback)
{
	ASSERT_NO_FATAL_FAILURE(Open("77u/aGVsbG8K5pel5pysDQo=", 17));
	ASSERT_TRUE(editor->IsOpen());
	EXPECT_EQ(uri->ToString(), editor->Uri());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CODE_UTF8, pcEditDoc->GetDocumentEncoding());
	EXPECT_TRUE(pcEditDoc->GetDocumentBomExist());
	EXPECT_EQ(EEolType::line_feed, pcEditDoc->m_cDocEditor.GetNewLineCode().GetType());
	const auto* first = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	ASSERT_NE(nullptr, first);
	EXPECT_EQ(EEolType::line_feed, first->GetEol().GetType());
	const auto* second = first->GetNextLine();
	ASSERT_NE(nullptr, second);
	EXPECT_EQ(L"\u65e5\u672c\r\n", std::wstring(second->GetPtr(), static_cast<int>(second->GetLengthWithEOL())));
	EXPECT_FALSE(adoption->PrepareUntitledInput("local"));
	EXPECT_FALSE(pcEditDoc->m_cDocFileOperation.FileSave());
	EXPECT_FALSE(pcEditDoc->m_cDocFileOperation.FileSaveAs());
	CEditDocWorkingCopyBackend backend(*pcEditDoc);
	EXPECT_EQ(EEditorWorkingCopyBackendStatus::Unsupported, backend.Save({}).status);
	EXPECT_EQ(EEditorWorkingCopyBackendStatus::Unsupported, backend.SaveAs({}).status);
	struct Context final : persistence::ICEditDocWorkingCopyCaptureContextSource {
		std::optional<persistence::CEditDocWorkingCopyCaptureContext> CurrentCaptureContext() const override
		{
			ADD_FAILURE() << "Remote text must not enter the generic backup path.";
			return std::nullopt;
		}
	} context;
	persistence::CEditDocWorkingCopyPersistenceAdapter backup(*pcEditDoc, context);
	EXPECT_EQ(persistence::EEditorWorkingCopySnapshotStatus::Unsupported, backup.Capture().status);
}

TEST_F(RemoteEditorTest, RejectsCrossPathAndRollsBackBothNativeStateAndIdentityOnAdoptionFailure)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	const auto* original = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	const auto other = RemoteFileUri(session.Snapshot().options, L"src/a.txt");
	ASSERT_TRUE(other);
	script->Expect("read", Content("eHl6Cg==", 4));
	Capture<RemoteContent> read;
	ASSERT_NE(0u, files.Read(L"src/a.txt", {}, RemoteEditor::kMaximumBytes, read));
	ASSERT_TRUE(Complete(read));
	EXPECT_EQ(L"stale_version", editor->Open(L"src/A.txt", *uri, read.Get(), [] { return true; }).errorCode);
	EXPECT_EQ(L"adoption_failed", editor->Open(L"src/a.txt", *other, read.Get(), [] { return false; }).errorCode);
	EXPECT_EQ(revision, pcEditDoc->m_cDocLineMgr.GetTextRevision());
	EXPECT_EQ(original, pcEditDoc->m_cDocLineMgr.GetDocLineTop());
	EXPECT_EQ(uri->ToString(), pcEditDoc->GetRemoteResourceUri());
	EXPECT_EQ(L"src/A.txt", editor->Path());
}

TEST_F(RemoteEditorTest, SaveBeforeCloseRequiresTheSameCleanDocumentAndConnectionAtDispatch)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	const auto source = std::wstring(editor->Uri());
	const auto epoch = session.Snapshot().epoch;
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, revision));
	ExpectWrite("YWJjCngK", 6);
	Result saved;
	editor->Save(true, saved);
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, revision));
	ASSERT_TRUE(Complete(saved));
	ASSERT_TRUE(saved.Get().Succeeded());
	EXPECT_TRUE(editor->CanResumeClose(source, epoch, revision));
	EXPECT_FALSE(editor->CanResumeClose(source + L"x", epoch, revision));
	EXPECT_FALSE(editor->CanResumeClose(source, epoch + 1, revision));
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, revision + 1));

	// This can happen after the receipt, before the posted close runs.
	Append(L"y\n");
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, revision));
	const auto newer = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	ExpectWrite("YWJjCngKeQo=", 8);
	Result ordinary;
	editor->Save(true, ordinary);
	ASSERT_TRUE(Complete(ordinary));
	ASSERT_TRUE(ordinary.Get().Succeeded());
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, revision));
	EXPECT_TRUE(editor->CanResumeClose(source, epoch, newer));
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	EXPECT_FALSE(editor->CanResumeClose(source, epoch, newer));
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(editor->CanResumeClose(source, session.Snapshot().epoch, newer));
}

TEST_F(RemoteEditorTest, SaveRequiresConsentAndOnlyCleansTheSubmittedRevision)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	Result denied;
	editor->Save(false, denied);
	ASSERT_EQ(1u, denied.calls->size());
	EXPECT_EQ(L"consent_required", denied.Get().errorCode);
	ExpectWrite("YWJjCngK", 6);
	Result first;
	editor->Save(true, first);
	ASSERT_TRUE(editor->Busy());
	Result duplicate;
	editor->Save(true, duplicate);
	EXPECT_EQ(L"busy", duplicate.Get().errorCode);
	EXPECT_FALSE(pcEditDoc->m_cDocFileOperation.PrepareFileClose(false));
	Append(L"y\n");
	ASSERT_TRUE(Complete(first));
	EXPECT_TRUE(first.Get().Succeeded());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_FALSE(editor->CanResumeClose(editor->Uri(), session.Snapshot().epoch, pcEditDoc->m_cDocLineMgr.GetTextRevision()));
	EXPECT_EQ(-1, pcEditDoc->m_cDocEditor.History().GetNoModifiedSeq());
	ExpectWrite("YWJjCngKeQo=", 8);
	Result second;
	editor->Save(true, second);
	ASSERT_TRUE(Complete(second));
	EXPECT_TRUE(second.Get().Succeeded());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_FALSE(editor->Busy());
}

TEST_F(RemoteEditorTest, SaveAsCreatesOnlyTheDestinationAndMovesTheCleanPointWithoutReloading)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	auto& nativeEditor = pcEditDoc->m_cDocEditor;
	auto& block = nativeEditor.EnsureOperation();
	block.AddRef();
	const auto* originalUndo = &block;
	ASSERT_TRUE(block.AppendOpe(std::make_unique<CMoveCaretOpe>(CLogicPoint(0, 0))));
	ASSERT_EQ(1, nativeEditor.FinishOperation());
	const auto* first = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	const auto target = RemoteFileUri(session.Snapshot().options, kSaveAsPath);
	ASSERT_TRUE(target);
	ExpectSaveAsWrite("YWJjCngK", 6);
	Result created;
	int adoptions = 0;
	editor->SaveAs(kSaveAsPath, std::nullopt, true, [&] { ++adoptions; return AdoptSaveAsTarget(); }, created);
	ASSERT_TRUE(editor->Busy());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_EQ(uri->ToString(), pcEditDoc->GetRemoteResourceUri());
	EXPECT_EQ(0, adoptions);
	EXPECT_FALSE(pcEditDoc->m_cDocFileOperation.PrepareFileClose(false));
	Result overlapping;
	editor->Save(true, overlapping);
	EXPECT_EQ(L"busy", overlapping.Get().errorCode);
	ASSERT_TRUE(Complete(created));
	ASSERT_TRUE(created.Get().Succeeded()) << created.Get().errorCode;
	EXPECT_EQ(1, adoptions);
	EXPECT_EQ(kSaveAsPath, editor->Path());
	EXPECT_EQ(target->ToString(), editor->Uri());
	EXPECT_EQ(target->ToString(), pcEditDoc->GetRemoteResourceUri());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(first, pcEditDoc->m_cDocLineMgr.GetDocLineTop());
	EXPECT_EQ(revision, pcEditDoc->m_cDocLineMgr.GetTextRevision());
	EXPECT_EQ(nativeEditor.History().GetCurrentPointer(), nativeEditor.History().GetNoModifiedSeq());
	bool dirty = false;
	EXPECT_EQ(originalUndo, nativeEditor.StepHistory(CDocEditor::HistoryStep::Undo, dirty));
	EXPECT_TRUE(dirty);
	EXPECT_EQ(originalUndo, nativeEditor.StepHistory(CDocEditor::HistoryStep::Redo, dirty));
	EXPECT_FALSE(dirty);
	// The next ordinary save must use the acknowledged target, never src/A.txt.
	Append(L"y\n");
	script->Expect("writeBegin", kUpload, R"("path":"dst/B.txt","size":8,"version":")" + kVersion);
	script->Expect("writeChunk", R"({"offset":8})", "YWJjCngKeQo=");
	script->Expect("writeCommit", Entry("B.txt", "file", 8));
	Result saved;
	editor->Save(true, saved);
	ASSERT_TRUE(Complete(saved));
	EXPECT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
	EXPECT_EQ(1, adoptions);
}

TEST_F(RemoteEditorTest, SaveAsUsesPinnedDestinationVersionAndKeepsNewerEditsAndHistoryDirty)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	RemoteVersion target;
	ASSERT_NO_FATAL_FAILURE(StatSaveAsTarget(target));
	ExpectSaveAsWrite("YWJjCngK", 6, true);
	Result saved;
	editor->SaveAs(kSaveAsPath, target, true, [this] { return AdoptSaveAsTarget(); }, saved);
	ASSERT_TRUE(editor->Busy());
	Append(L"y\n");
	auto& nativeEditor = pcEditDoc->m_cDocEditor;
	auto& block = nativeEditor.EnsureOperation();
	block.AddRef();
	const auto* newerUndo = &block;
	ASSERT_TRUE(block.AppendOpe(std::make_unique<CMoveCaretOpe>(CLogicPoint(0, 0))));
	ASSERT_EQ(1, nativeEditor.FinishOperation());
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	const auto* first = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	ASSERT_TRUE(Complete(saved));
	ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
	EXPECT_EQ(kSaveAsPath, editor->Path());
	EXPECT_EQ(first, pcEditDoc->m_cDocLineMgr.GetDocLineTop());
	EXPECT_EQ(revision, pcEditDoc->m_cDocLineMgr.GetTextRevision());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(-1, nativeEditor.History().GetNoModifiedSeq());
	bool dirty = false;
	EXPECT_EQ(newerUndo, nativeEditor.StepHistory(CDocEditor::HistoryStep::Undo, dirty));
	EXPECT_TRUE(dirty);
	EXPECT_EQ(newerUndo, nativeEditor.StepHistory(CDocEditor::HistoryStep::Redo, dirty));
	EXPECT_TRUE(dirty);
}

TEST_F(RemoteEditorTest, SaveAsRefusesDenialTraversalAndWrongOrStaleDestinationBeforeUpload)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	RemoteVersion pin;
	ASSERT_NO_FATAL_FAILURE(StatSaveAsTarget(pin));
	int adoptions = 0;
	const auto adopt = [&] { ++adoptions; return true; };
	for (const auto& expected : { std::optional<RemoteVersion>{}, std::optional(pin) }) {
		Result denied;
		editor->SaveAs(kSaveAsPath, expected, false, adopt, denied);
		ASSERT_EQ(1u, denied.calls->size());
		EXPECT_EQ(L"consent_required", denied.Get().errorCode);
	}
	for (const auto* bad : { L"", L"../B.txt", L"/tmp/B.txt", L"dst/../B.txt" }) {
		Result invalid;
		editor->SaveAs(bad, std::nullopt, true, adopt, invalid);
		ASSERT_EQ(1u, invalid.calls->size());
		EXPECT_FALSE(invalid.Get().Succeeded());
	}
	Result mismatch;
	editor->SaveAs(L"dst/b.txt", pin, true, adopt, mismatch);
	EXPECT_EQ(L"stale_version", mismatch.Get().errorCode);
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_TRUE(Connect());
	ExpectRead("YWJjCg==", 4);
	Result current;
	editor->Rebind(current);
	ASSERT_TRUE(Complete(current));
	ASSERT_TRUE(current.Get().Succeeded());
	Result stale;
	editor->SaveAs(kSaveAsPath, pin, true, adopt, stale);
	EXPECT_EQ(L"stale_version", stale.Get().errorCode);
	EXPECT_EQ(0, adoptions);
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_FALSE(editor->Busy());
}

TEST_F(RemoteEditorTest, SaveAsAcknowledgedButNotAdoptedLeavesTheOriginalBindingAndDirtyText)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	const auto* first = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	ExpectSaveAsWrite("YWJjCngK", 6);
	int adoptions = 0;
	Result rejected;
	editor->SaveAs(kSaveAsPath, {}, true, [&] { ++adoptions; return false; }, rejected);
	ASSERT_TRUE(Complete(rejected));
	EXPECT_EQ(L"published_not_adopted", rejected.Get().errorCode);
	EXPECT_EQ(1, adoptions);
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_FALSE(editor->Busy());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_EQ(uri->ToString(), editor->Uri());
	EXPECT_EQ(uri->ToString(), pcEditDoc->GetRemoteResourceUri());
	EXPECT_EQ(first, pcEditDoc->m_cDocLineMgr.GetDocLineTop());
	EXPECT_EQ(revision, pcEditDoc->m_cDocLineMgr.GetTextRevision());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	ExpectWrite("YWJjCngK", 6);
	Result original;
	editor->Save(true, original);
	ASSERT_TRUE(Complete(original));
	EXPECT_TRUE(original.Get().Succeeded()) << original.Get().errorCode;
}

TEST_F(RemoteEditorTest, SaveAsNeverUpgradesAnExclusiveCreateOrRetriesAnOverwriteConflict)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	int adoptions = 0;
	const auto adopt = [&] { ++adoptions; return true; };
	script->Expect("writeBegin", {}, R"("path":"dst/B.txt","size":6,"version":null)", "exists");
	Result exists;
	editor->SaveAs(kSaveAsPath, {}, true, adopt, exists);
	ASSERT_TRUE(Complete(exists));
	EXPECT_EQ(L"exists", exists.Get().errorCode);
	RemoteVersion pin;
	ASSERT_NO_FATAL_FAILURE(StatSaveAsTarget(pin));
	ExpectSaveAsWrite("YWJjCngK", 6, true, "conflict");
	Result conflict;
	editor->SaveAs(kSaveAsPath, pin, true, adopt, conflict);
	ASSERT_TRUE(Complete(conflict));
	EXPECT_EQ(L"conflict", conflict.Get().errorCode);
	EXPECT_EQ(0, adoptions);
	EXPECT_FALSE(editor->Busy());
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_EQ(uri->ToString(), pcEditDoc->GetRemoteResourceUri());
	EXPECT_EQ(CLogicInt(2), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, SearchNavigationUsesThePinnedDecoderEvenForAmbiguousBytes)
{
	// C2 A2 is both a valid two-byte UTF-8 sequence and two separate CP932 characters.
	script->Expect("read", Content("wqI=", 2));
	Capture<RemoteContent> read;
	ASSERT_NE(0u, files.Read(L"src/A.txt", {}, RemoteEditor::kMaximumBytes, read));
	ASSERT_TRUE(Complete(read));
	const auto requested = [this] { return Adopt(); };
	ASSERT_TRUE(editor->Open(L"src/A.txt", *uri, read.Get(), requested, CODE_SJIS).Succeeded());
	EXPECT_EQ(CODE_SJIS, pcEditDoc->GetDocumentEncoding());
	EXPECT_EQ(L"\uff82\uff62", editor->WorkingText());
	const auto rejected = editor->Open(L"src/A.txt", *uri, read.Get(), requested, CODE_UNICODEBE);
	EXPECT_EQ(L"unsupported_content", rejected.errorCode);
	EXPECT_EQ(L"\uff82\uff62", editor->WorkingText());
	ASSERT_TRUE(editor->Open(L"src/A.txt", *uri, read.Get(), requested, CODE_UTF8).Succeeded());
	EXPECT_EQ(CODE_UTF8, pcEditDoc->GetDocumentEncoding());
	EXPECT_EQ(L"\u00a2", editor->WorkingText());
}

TEST_F(RemoteEditorTest, BinaryInputAndImplicitDiscardOfAnEncodingChangeAreRejected)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	const auto revision = pcEditDoc->m_cDocLineMgr.GetTextRevision();
	script->Expect("read", Content("77u/YQBi", 6)); // UTF-8 BOM followed by a NUL within the text.
	Capture<RemoteContent> read;
	ASSERT_NE(0u, files.Read(L"src/A.txt", {}, RemoteEditor::kMaximumBytes, read));
	ASSERT_TRUE(Complete(read));
	EXPECT_EQ(L"unsupported_content", editor->Open(L"src/A.txt", *uri, read.Get(), [] { return true; }).errorCode);
	EXPECT_EQ(revision, pcEditDoc->m_cDocLineMgr.GetTextRevision());
	pcEditDoc->m_cDocFile.SetCodeSetChg(CODE_UTF8, !pcEditDoc->GetDocumentBomExist());
	EXPECT_TRUE(pcEditDoc->m_cDocFile.IsChgCodeSet());
	Result denied;
	editor->Reload(false, [this] { return Adopt(); }, denied);
	EXPECT_EQ(L"dirty", denied.Get().errorCode);
}

TEST_F(RemoteEditorTest, DisconnectInvalidatesVersionAndARejectedWriteNeverClearsEdits)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	EXPECT_TRUE(editor->IsOpen());
	Result offline;
	editor->Save(true, offline);
	EXPECT_EQ(L"disconnected", offline.Get().errorCode);
	ASSERT_TRUE(Connect());
	Result stale;
	editor->Save(true, stale);
	EXPECT_EQ(L"stale_version", stale.Get().errorCode);
	ExpectRead("YWJjCg==", 4);
	Result current;
	editor->Rebind(current);
	ASSERT_TRUE(Complete(current));
	ASSERT_TRUE(current.Get().Succeeded());
	script->Expect("writeBegin", {}, kVersion, "conflict");
	Result rejected;
	editor->Save(true, rejected);
	ASSERT_TRUE(Complete(rejected));
	EXPECT_EQ(L"conflict", rejected.Get().errorCode);
	EXPECT_FALSE(editor->Busy());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(2), pcEditDoc->m_cDocLineMgr.GetLineCount());
}

TEST_F(RemoteEditorTest, ReloadRequiresDiscardAndRejectsEditsMadeDuringRead)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	Result denied;
	editor->Reload(false, [this] { return Adopt(); }, denied);
	EXPECT_EQ(L"dirty", denied.Get().errorCode);
	ExpectRead("eHl6Cg==", 4);
	Result stale;
	editor->Reload(true, [this] { return Adopt(); }, stale);
	Append(L"y\n");
	ASSERT_TRUE(Complete(stale));
	EXPECT_EQ(L"document_changed", stale.Get().errorCode);
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	ExpectRead("eHl6Cg==", 4);
	Result reload;
	editor->Reload(true, [this] { return Adopt(); }, reload);
	ASSERT_TRUE(Complete(reload));
	EXPECT_TRUE(reload.Get().Succeeded());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(1), pcEditDoc->m_cDocLineMgr.GetLineCount());
}

TEST_F(RemoteEditorTest, LostCommitAckBlocksReplayUntilReconnectedReadMatchesSubmittedBytes)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ExpectWrite("YWJjCngK", 6, true);
	Result lost;
	editor->Save(true, lost);
	ASSERT_TRUE(Complete(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	ASSERT_TRUE(editor->OutcomeUnknown());
	EXPECT_FALSE(editor->CanResumeClose(editor->Uri(), session.Snapshot().epoch, pcEditDoc->m_cDocLineMgr.GetTextRevision()));
	Append(L"y\n");
	ASSERT_TRUE(Connect());
	Result blocked;
	editor->Save(true, blocked);
	EXPECT_TRUE(blocked.Get().OutcomeUnknown());
	ExpectRead("eHl6Cg==", 4);
	Result conflict;
	editor->Rebind(conflict);
	ASSERT_TRUE(Complete(conflict));
	EXPECT_EQ(L"conflict", conflict.Get().errorCode);
	EXPECT_TRUE(editor->OutcomeUnknown());
	ExpectRead("YWJjCngK", 6);
	Result rebound;
	editor->Rebind(rebound);
	ASSERT_TRUE(Complete(rebound));
	EXPECT_TRUE(rebound.Get().Succeeded());
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
}

TEST_F(RemoteEditorTest, EncryptedDraftRequiresConsentAndFreshReadAndIsRetiredBySuccessfulSave)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery(true));
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	EXPECT_FALSE(editor->PollRecovery());
	ASSERT_NO_FATAL_FAILURE(Restart());
	const auto records = Records();
	ASSERT_EQ(1u, records.size());
	{
		ASSERT_GT(records.front().native().size(), static_cast<std::size_t>(MAX_PATH));
		std::ifstream file(records.front(), std::ios::binary);
		ASSERT_TRUE(file.is_open());
		const std::string ciphertext(std::istreambuf_iterator<char>{file}, {});
		ASSERT_FALSE(ciphertext.empty());
		for (const std::wstring_view secret : { L"Test-Distro", L"src/A.txt", L"abc\nx\n" }) {
			EXPECT_EQ(std::string::npos, ciphertext.find(reinterpret_cast<const char*>(secret.data()), 0, secret.size() * 2));
		}
		EXPECT_EQ(std::string::npos, ciphertext.find("abc\n"));
	}
	ASSERT_NO_FATAL_FAILURE(Probe());
	ASSERT_EQ(L"src/A.txt", editor->RecoveryPath());
	EXPECT_FALSE(editor->IsOpen());
	Result declined;
	editor->RestoreRecovery(false, [] { return true; }, declined);
	EXPECT_EQ(L"consent_required", declined.Get().errorCode);
	EXPECT_TRUE(editor->RecoveryPath().empty());
	EXPECT_EQ(CLogicInt(0), pcEditDoc->m_cDocLineMgr.GetLineCount());
	ASSERT_NO_FATAL_FAILURE(Probe());
	ExpectRead("YWJjCg==", 4);
	Result applied;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, applied);
	ASSERT_TRUE(CompleteRecovery(applied));
	ASSERT_TRUE(applied.Get().Succeeded()) << applied.Get().errorCode;
	EXPECT_TRUE(editor->IsOpen());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(-1, pcEditDoc->m_cDocEditor.History().GetNoModifiedSeq());
	EXPECT_EQ(CLogicInt(2), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	ExpectWrite("YWJjCngK", 6);
	Result saved;
	editor->Save(true, saved);
	ASSERT_TRUE(CompleteRecovery(saved));
	ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
	ASSERT_NO_FATAL_FAILURE(Restart());
	EXPECT_TRUE(Records().empty());
	ASSERT_NO_FATAL_FAILURE(Probe());
	EXPECT_TRUE(editor->RecoveryPath().empty());
}

TEST_F(RemoteEditorTest, RecoveryKeepsUnacknowledgedEvidenceAndNewerEditsWithoutReplay)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ExpectWrite("YWJjCngK", 6, true);
	Result lost;
	editor->Save(true, lost);
	Append(L"y\n");
	ASSERT_TRUE(CompleteRecovery(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	ASSERT_TRUE(Connect());
	ASSERT_NO_FATAL_FAILURE(Restart());
	ASSERT_NO_FATAL_FAILURE(Probe());
	ExpectRead("eHl6Cg==", 4);
	Result different;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, different);
	ASSERT_TRUE(CompleteRecovery(different));
	EXPECT_EQ(L"conflict", different.Get().errorCode);
	EXPECT_FALSE(editor->IsOpen());
	EXPECT_EQ(1u, Records().size());
	ASSERT_NO_FATAL_FAILURE(Probe());
	ExpectRead("YWJjCngK", 6);
	Result applied;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, applied);
	ASSERT_TRUE(CompleteRecovery(applied));
	ASSERT_TRUE(applied.Get().Succeeded()) << applied.Get().errorCode;
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	editor->DiscardRecovery();
	ASSERT_NO_FATAL_FAILURE(Restart());
	EXPECT_TRUE(Records().empty());
	ASSERT_NO_FATAL_FAILURE(Probe());
	EXPECT_TRUE(editor->RecoveryPath().empty());
}

TEST_F(RemoteEditorTest, RemoteOutlineUsesOnlyInMemoryParsersAndRejectsLocalRuleFilesAndPlugins)
{
	auto& type = pcEditDoc->m_cDocType;
	EXPECT_EQ(OUTLINE_FILE, type.ResolveOutlineType(OUTLINE_FILE));
	EXPECT_EQ(OUTLINE_PLUGIN, type.ResolveOutlineType(OUTLINE_PLUGIN));
	ASSERT_NO_FATAL_FAILURE(Open());
	EXPECT_EQ(L"A.txt", type.LanguageFileName());
	for (const auto kind : { OUTLINE_TEXT, OUTLINE_JAVA, OUTLINE_PYTHON, OUTLINE_BOOKMARK })
		EXPECT_EQ(kind, type.ResolveOutlineType(kind));
	for (const auto kind : { OUTLINE_FILE, OUTLINE_PLUGIN, OUTLINE_FILETREE, OUTLINE_UNKNOWN, OUTLINE_TREE_TAGJUMP })
		EXPECT_FALSE(type.ResolveOutlineType(kind));
	type.GetDocumentAttributeWrite().SetOutlineParser(OUTLINE_FILE);
	EXPECT_FALSE(type.ResolveOutlineType(OUTLINE_DEFAULT));
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
}

TEST_F(RemoteEditorTest, TeXSourceResolvesFromTheLinuxLeafAndIndexesSections)
{
	const std::string body = "XHNlY3Rpb257QWxwaGF9CiUgXHNlY3Rpb257SWdub3JlfQpcc3Vic2VjdGlvbntCZXRhfQpcYntzbGlkZX17SWdub3JlfQpcYmVnaW57c2xpZGV9e0Z1bGx9ClxiZWdpbntzbGlkZX17YnJva2VuClxiZWdpbntzbGlkZX0=";
	ASSERT_NO_FATAL_FAILURE(Open(body, 125));
	script->Expect("writeBegin", kUpload, "dst/notes.tex");
	script->Expect("writeChunk", R"({"offset":125})", body);
	script->Expect("writeCommit", Entry("notes.tex", "file", 125));
	Result saved;
	editor->SaveAs(L"dst/notes.tex", {}, true, [&] { return adoption->PrepareFileInput(); }, saved);
	ASSERT_TRUE(Complete(saved));
	ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
	auto& type = pcEditDoc->m_cDocType;
	EXPECT_EQ(L"notes.tex", type.LanguageFileName());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	EXPECT_EQ(OUTLINE_TEX, type.ResolveOutlineType(OUTLINE_TEX));
	CFuncInfoArr sections;
	pcEditDoc->m_cDocOutline.MakeTopicList_tex(&sections);
	ASSERT_EQ(3, sections.GetNum());
	EXPECT_EQ(0, sections.GetAt(0)->m_nDepth);
	EXPECT_EQ(1, sections.GetAt(1)->m_nDepth);
	EXPECT_EQ(0, sections.GetAt(2)->m_nDepth);
}

TEST_F(RemoteEditorTest, RemoteMarkdownOutlineUsesTheNearestExistingAncestorAcrossSkippedLevels)
{
	const std::string headings = "IyMjIEZpcnN0CiMgQWxwaGEKIyMgT2xkCiMjIyBHcmFuZGNoaWxkCiMgQmV0YQojIyMgU2tpcHBlZAojIyMjIERlZXAKIyMgU2libGluZwojIyMgQ2hpbGQK";
	ASSERT_NO_FATAL_FAILURE(Open(headings, 90));
	script->Expect("writeBegin", kUpload, "dst/notes.md");
	script->Expect("writeChunk", R"({"offset":90})", headings);
	script->Expect("writeCommit", Entry("notes.md", "file", 90));
	Result saved;
	editor->SaveAs(L"dst/notes.md", {}, true, [&] { return adoption->PrepareFileInput(); }, saved);
	ASSERT_TRUE(Complete(saved));
	ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;

	CFuncInfoArr symbols;
	pcEditDoc->m_cDocOutline.MakeTopicList_txt(&symbols);
	ASSERT_EQ(9, symbols.GetNum());
	auto& outline = pcEditWnd->m_cDlgFuncList;
	const auto instance = G_AppInstance();
	cxx::ResourceHolder<&::DestroyWindow> host{::CreateWindowExW(
		0, L"STATIC", nullptr, WS_POPUP, 0, 0, 400, 400, nullptr, nullptr, instance, nullptr)};
	ASSERT_TRUE(host);
	workbench::outline::COutlineWorkbenchTool tool(outline);
	ASSERT_TRUE(tool.Create(host.get()));
	const auto dialog = outline.DoModeless(instance, host.get(), pcEditWnd->GetActiveView(),
		&symbols, CLayoutInt(1), CLayoutInt(1), OUTLINE_TEXT, OUTLINE_TEXT, true);
	ASSERT_NE(nullptr, dialog);
	EXPECT_EQ(dialog, tool.GetHwnd());
	EXPECT_EQ(host.get(), ::GetParent(dialog));
	const auto tree = ::GetDlgItem(dialog, IDC_TREE_FL);
	ASSERT_NE(nullptr, tree);
	ASSERT_EQ(9u, TreeView_GetCount(tree));
	// Use item data to check actual parentage independently of the user's sort order.
	const int expected[] = { -1, -1, 1, 2, -1, 4, 5, 4, 7 };
	const auto check = [&](auto&& self, HTREEITEM node, int parent) -> void {
		for (; node; node = TreeView_GetNextSibling(tree, node)) {
			TVITEMW row{};
			row.mask = TVIF_PARAM;
			row.hItem = node;
			ASSERT_TRUE(TreeView_GetItem(tree, &row));
			ASSERT_GE(row.lParam, 0);
			ASSERT_LT(static_cast<std::size_t>(row.lParam), std::size(expected));
			EXPECT_EQ(expected[row.lParam], parent) << row.lParam;
			self(self, TreeView_GetChild(tree, node), static_cast<int>(row.lParam));
		}
	};
	check(check, TreeView_GetRoot(tree), -1);
	outline.ResetWorkbenchInput();
	EXPECT_FALSE(::IsWindow(dialog));
	EXPECT_FALSE(outline.HasCurrentWorkbenchModel());
}

TEST_F(RemoteEditorTest, RemoteOutlineRetiresTheOldGenerationWithoutOpeningACollapsedView)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	auto& outline = pcEditWnd->m_cDlgFuncList;
	cxx::ResourceHolder<&::DestroyWindow> host{::CreateWindowExW(
		0, L"STATIC", nullptr, WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, G_AppInstance(), nullptr)};
	ASSERT_TRUE(host);
	workbench::outline::COutlineWorkbenchTool tool(outline);
	ASSERT_TRUE(tool.Create(host.get()));
	outline.ChangeView(pcEditWnd->GetActiveView());
	const auto source = outline.GetWorkbenchDocumentVersion();
	ASSERT_TRUE(source.IsValid());
	Append(L"later\n");
	const auto edited = outline.GetWorkbenchDocumentVersion();
	EXPECT_EQ(source.Identity(), edited.Identity());
	// A different Linux resource keeps the same native document and view.
	outline.ResetWorkbenchInput();
	const auto destination = outline.GetWorkbenchDocumentVersion();
	ASSERT_TRUE(destination.IsValid());
	EXPECT_NE(source.Identity(), destination.Identity());
	EXPECT_EQ(nullptr, outline.GetHwnd());
	EXPECT_FALSE(outline.HasCurrentWorkbenchModel());
	EXPECT_EQ(0u, outline.GetWorkbenchReparseCount());
	tool.Close();
	EXPECT_FALSE(outline.IsWorkbenchMode());
}

TEST_F(RemoteEditorTest, LanguageCacheKeyKeepsTheFullRemoteIdentityWhileGrammarSelectionUsesTheLeaf)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	const auto& type = pcEditDoc->m_cDocType;
	std::wstring before(type.LanguageResourceIdentity());
	for (const auto& [relative, utf8] : { std::pair{ L"dst/My #1.toml", "dst/My #1.toml" },
			std::pair{ L"My #1.toml", "My #1.toml" } }) {
		const auto target = RemoteFileUri(session.Snapshot().options, relative);
		ASSERT_TRUE(target);
		script->Expect("writeBegin", kUpload, utf8);
		script->Expect("writeChunk", R"({"offset":4})", "YWJjCg==");
		script->Expect("writeCommit", Entry("My #1.toml", "file", 4));
		Result saved;
		editor->SaveAs(relative, {}, true, [&] { return adoption->PrepareFileInput(); }, saved);
		EXPECT_EQ(before, type.LanguageResourceIdentity());
		ASSERT_TRUE(Complete(saved));
		ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
		EXPECT_NE(before, type.LanguageResourceIdentity());
		EXPECT_EQ(target->ToString(), type.LanguageResourceIdentity());
		EXPECT_EQ(L"My #1.toml", type.LanguageFileName());
		EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
		before = type.LanguageResourceIdentity();
	}
}

TEST_F(RemoteEditorTest, RemoteOutlineDistinguishesCFromCppOnTheSameNativeDocument)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	auto& type = pcEditDoc->m_cDocType;
	type.GetDocumentAttributeWrite().SetOutlineParser(OUTLINE_C_CPP);
	EXPECT_EQ(OUTLINE_C_CPP, type.ResolveOutlineType(OUTLINE_DEFAULT));
	const auto save = [&](const std::wstring& name, const std::string& leaf, EOutlineType expected) {
		script->Expect("writeBegin", kUpload, "dst/" + leaf);
		script->Expect("writeChunk", R"({"offset":4})", "YWJjCg==");
		script->Expect("writeCommit", Entry(leaf, "file", 4));
		Result saved;
		editor->SaveAs(L"dst/" + name, {}, true, [&] { return adoption->PrepareFileInput(); }, saved);
		ASSERT_TRUE(Complete(saved));
		ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
		EXPECT_EQ(name, type.LanguageFileName());
		EXPECT_EQ(expected, type.ResolveOutlineType(OUTLINE_DEFAULT));
		EXPECT_EQ(expected, type.ResolveOutlineType(OUTLINE_C_CPP));
		EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	};
	ASSERT_NO_FATAL_FAILURE(save(L"case #1.c", "case #1.c", OUTLINE_C));
	ASSERT_NO_FATAL_FAILURE(save(L"case #1.CPP", "case #1.CPP", OUTLINE_CPP));
}

TEST_F(RemoteEditorTest, SaveAsInfersSyntaxFromTheNewLinuxNameWithoutAssigningAWindowsPath)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	const auto before = pcEditDoc->m_cDocType.InferDocumentType();
	const auto after = CDocTypeManager().GetDocumentTypeOfPath(L"new name.cpp");
	const auto target = RemoteFileUri(session.Snapshot().options, L"dst/new name.cpp");
	ASSERT_TRUE(target);
	script->Expect("writeBegin", kUpload, "dst/new name.cpp");
	script->Expect("writeChunk", R"({"offset":4})", "YWJjCg==");
	script->Expect("writeCommit", Entry("new name.cpp", "file", 4));
	Result saved;
	editor->SaveAs(L"dst/new name.cpp", {}, true, [&] {
		return adoption->PrepareFileInput() && pcEditDoc->GetRemoteResourceUri() == target->ToString();
	}, saved);
	EXPECT_EQ(before.GetIndex(), pcEditDoc->m_cDocType.InferDocumentType().GetIndex());
	ASSERT_TRUE(Complete(saved));
	ASSERT_TRUE(saved.Get().Succeeded()) << saved.Get().errorCode;
	EXPECT_EQ(after.GetIndex(), pcEditDoc->m_cDocType.InferDocumentType().GetIndex());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
}

TEST_F(RemoteEditorTest, SaveAsSameNameCannotRefreshAwayAnExternalWrite)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	auto external = Entry("A.txt", "file", 4);
	external.replace(external.find(kVersion), kVersion.size(), kSaveAsVersion);
	script->Expect("stat", external, "src/A.txt");
	Capture<RemoteMetadata> stat;
	ASSERT_NE(0U, files.Stat(L"src/A.txt", stat));
	ASSERT_TRUE(Complete(stat));
	ASSERT_TRUE(stat.Get().Succeeded());
	Result conflict;
	editor->SaveAs(L"src/A.txt", stat.Get().entry.version, true, {}, conflict);
	EXPECT_EQ(L"conflict", conflict.Get().errorCode);
	Result missing;
	editor->SaveAs(L"src/A.txt", {}, true, {}, missing);
	EXPECT_EQ(L"conflict", missing.Get().errorCode);

	script->Expect("stat", Entry("A.txt", "file", 4), "src/A.txt");
	Capture<RemoteMetadata> current;
	ASSERT_NE(0U, files.Stat(L"src/A.txt", current));
	ASSERT_TRUE(Complete(current));
	ASSERT_TRUE(current.Get().Succeeded());
	ExpectWrite("YWJjCg==", 4);
	Result saved;
	editor->SaveAs(L"src/A.txt", current.Get().entry.version, true, {}, saved);
	ASSERT_TRUE(Complete(saved));
	EXPECT_TRUE(saved.Get().Succeeded());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, SaveAsLostAckSurvivesRestartAndReadsTheDestinationWithoutReplay)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ExpectSaveAsWrite("YWJjCngK", 6, false, "lost_ack");
	Result lost;
	editor->SaveAs(kSaveAsPath, {}, true, [this] { return AdoptSaveAsTarget(); }, lost);
	Append(L"y\n");
	ASSERT_TRUE(CompleteRecovery(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	EXPECT_EQ(kSaveAsPath, editor->PendingSaveAsPath());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	ASSERT_TRUE(Connect());
	ASSERT_NO_FATAL_FAILURE(Restart());
	ASSERT_NO_FATAL_FAILURE(Probe());
	EXPECT_EQ(L"src/A.txt", editor->RecoveryPath());

	// The source may not adopt submitted bytes intended for another name.
	ExpectRead("YWJjCngK", 6);
	Result foreign;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, foreign);
	ASSERT_TRUE(CompleteRecovery(foreign));
	ASSERT_EQ(L"conflict", foreign.Get().errorCode);
	ASSERT_NO_FATAL_FAILURE(Probe());
	ExpectRead("YWJjCg==", 4);
	Result restored;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, restored);
	ASSERT_TRUE(CompleteRecovery(restored));
	ASSERT_TRUE(restored.Get().Succeeded()) << restored.Get().errorCode;
	ASSERT_EQ(kSaveAsPath, editor->PendingSaveAsPath());
	Result blocked;
	editor->Save(true, blocked);
	EXPECT_TRUE(blocked.Get().OutcomeUnknown());
	Result reload;
	editor->Reload(true, [this] { return Adopt(); }, reload);
	EXPECT_TRUE(reload.Get().OutcomeUnknown());
	const auto verify = [&](std::string base64, int size, Result& observed) {
		script->Expect("stat", Entry("B.txt", "file", size), "dst/B.txt");
		script->Expect("read", Content(std::move(base64), size), "dst/B.txt");
		editor->Rebind(observed, [this] { return AdoptSaveAsTarget(); });
		ASSERT_TRUE(CompleteRecovery(observed));
	};
	Result mismatch;
	ASSERT_NO_FATAL_FAILURE(verify("YWJjCg==", 4, mismatch));
	EXPECT_EQ(L"conflict", mismatch.Get().errorCode);
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_TRUE(editor->OutcomeUnknown());
	Result checked;
	ASSERT_NO_FATAL_FAILURE(verify("YWJjCngK", 6, checked));
	ASSERT_TRUE(checked.Get().Succeeded()) << checked.Get().errorCode;
	EXPECT_EQ(kSaveAsPath, editor->Path());
	EXPECT_TRUE(editor->PendingSaveAsPath().empty());
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	editor->DiscardRecovery();
}

TEST_F(RemoteEditorTest, SaveAsKeepOriginalRequiresConsentAndOriginalBytes)
{
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ExpectSaveAsWrite("YWJjCngK", 6, false, "lost_ack");
	Result lost;
	editor->SaveAs(kSaveAsPath, {}, true, [this] { return AdoptSaveAsTarget(); }, lost);
	ASSERT_TRUE(Complete(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	ASSERT_TRUE(Connect());
	Result denied;
	editor->KeepOriginal(false, denied);
	EXPECT_EQ(L"consent_required", denied.Get().errorCode);
	ExpectRead("YWJjCngK", 6);
	Result changed;
	editor->KeepOriginal(true, changed);
	ASSERT_TRUE(Complete(changed));
	EXPECT_EQ(L"conflict", changed.Get().errorCode);
	EXPECT_EQ(kSaveAsPath, editor->PendingSaveAsPath());
	ExpectRead("YWJjCg==", 4);
	Result retained;
	editor->KeepOriginal(true, retained);
	ASSERT_TRUE(Complete(retained));
	EXPECT_TRUE(retained.Get().Succeeded());
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_TRUE(editor->PendingSaveAsPath().empty());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, RecoveryIsBoundToProfileAccountMachineRootAndUnchangedEditor)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ASSERT_NO_FATAL_FAILURE(Restart());
	const auto identity = BuildRemoteProjectIdentity(session.Snapshot());
	ASSERT_TRUE(identity);
	const auto checkEmpty = [&](const fs::path& profileRoot, const RemoteProjectIdentity& other) {
		RemoteRecovery store(profileRoot);
		Capture<RecoveryResult> probe;
		ASSERT_TRUE(store.Probe(other, probe));
		ASSERT_TRUE(Until([&] { store.Poll(); return !probe.calls->empty(); }));
		EXPECT_TRUE(probe.Get().status.Succeeded());
		EXPECT_FALSE(probe.Get().draft);
	};
	auto changed = *identity;
	++changed.uid;
	checkEmpty(profile, changed);
	changed = *identity;
	++changed.inode;
	checkEmpty(profile, changed);
	changed = *identity;
	changed.machineId.front() = L'2';
	checkEmpty(profile, changed);
	ASSERT_TRUE(fs::create_directory(DiskPath(profile) / L"other"));
	checkEmpty(profile / L"other", *identity);
	ASSERT_NO_FATAL_FAILURE(Probe());
	ASSERT_EQ(L"src/A.txt", editor->RecoveryPath());
	checkEmpty(profile, *identity); // A second editor cannot claim a live offer.
	ExpectRead("YWJjCg==", 4);
	Result stale;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, stale);
	Append(L"local\n");
	ASSERT_TRUE(CompleteRecovery(stale));
	EXPECT_EQ(L"document_changed", stale.Get().errorCode);
	EXPECT_FALSE(editor->IsOpen());
	EXPECT_EQ(CLogicInt(1), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(1u, Records().size());
}

TEST_F(RemoteEditorTest, DamageToCiphertextRetainsTheRecordAndDoesNotOfferTheFile)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ASSERT_NO_FATAL_FAILURE(Restart());
	const auto records = Records();
	ASSERT_EQ(1u, records.size());
	fs::resize_file(records.front(), 11);
	Result damaged;
	editor->ProbeRecovery(damaged);
	ASSERT_TRUE(CompleteRecovery(damaged));
	EXPECT_EQ(L"recovery_failed", damaged.Get().errorCode);
	EXPECT_TRUE(editor->RecoveryPath().empty());
	EXPECT_FALSE(editor->IsOpen());
	EXPECT_EQ(11u, fs::file_size(records.front()));
}

TEST_F(RemoteEditorTest, OfflineUnencodableTextSurvivesAndAnOldGenerationCannotRestoreIt)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	ASSERT_NO_FATAL_FAILURE(Open());
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	pcEditDoc->m_cDocFile.SetCodeSetChg(CODE_SJIS, false);
	pcEditDoc->m_cDocEditor.SetNewLineCode(EEolType::cr_and_lf);
	Append(L"\U0001f600\r\n");
	EXPECT_FALSE(editor->PollRecovery());
	ASSERT_NO_FATAL_FAILURE(Restart());
	ASSERT_TRUE(Connect());
	ASSERT_NO_FATAL_FAILURE(Probe());
	ASSERT_EQ(L"src/A.txt", editor->RecoveryPath());
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_TRUE(Connect());
	Result stale;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, stale);
	ASSERT_EQ(1u, stale.calls->size());
	EXPECT_EQ(L"document_changed", stale.Get().errorCode);
	EXPECT_FALSE(editor->IsOpen());
	ASSERT_NO_FATAL_FAILURE(Probe());
	ExpectRead("YWJjCg==", 4);
	Result restored;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, restored);
	ASSERT_TRUE(CompleteRecovery(restored));
	ASSERT_TRUE(restored.Get().Succeeded()) << restored.Get().errorCode;
	EXPECT_EQ(CODE_SJIS, pcEditDoc->GetDocumentEncoding());
	EXPECT_EQ(EEolType::cr_and_lf, pcEditDoc->m_cDocEditor.GetNewLineCode().GetType());
	const auto* first = pcEditDoc->m_cDocLineMgr.GetDocLineTop();
	ASSERT_NE(nullptr, first);
	const auto* second = first->GetNextLine();
	ASSERT_NE(nullptr, second);
	EXPECT_EQ(L"\U0001f600\r\n", std::wstring(second->GetPtr(), static_cast<int>(second->GetLengthWithEOL())));
	Result save;
	editor->Save(true, save);
	ASSERT_EQ(1u, save.calls->size());
	EXPECT_EQ(L"unsupported_content", save.Get().errorCode);
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, BlockedCheckpointReportsOnceAndPreventsRemoteDispatch)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	std::ofstream(DiskPath(profile) / L"RemoteRecovery") << "occupied";
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	std::optional<RemoteFileResult> failure;
	ASSERT_TRUE(Until([&] { failure = editor->PollRecovery(); return failure.has_value(); }));
	EXPECT_EQ(L"recovery_failed", failure->errorCode);
	EXPECT_FALSE(editor->PollRecovery());
	Result save;
	editor->Save(true, save);
	ASSERT_TRUE(CompleteRecovery(save));
	EXPECT_EQ(L"recovery_failed", save.Get().errorCode);
	EXPECT_FALSE(editor->Busy());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_FALSE(editor->OutcomeUnknown());
}

TEST_F(RemoteEditorTest, OfflineRecoveryRequiresSeparateConsentAndRebindBeforeSaving)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	const auto saved = BuildRemoteProjectIdentity(session.Snapshot());
	ASSERT_TRUE(saved);
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_NO_FATAL_FAILURE(Restart());
	auto invalid = *saved;
	invalid.inode = 0;
	Result rejected;
	editor->ProbeOfflineRecovery(invalid, rejected);
	EXPECT_EQ(L"binding_mismatch", rejected.Get().errorCode);
	auto other = *saved;
	++other.uid;
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(other));
	EXPECT_TRUE(editor->RecoveryPath().empty());
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	ASSERT_EQ(L"src/A.txt", editor->RecoveryPath());
	Result wrongMode;
	editor->RestoreRecovery(true, [this] { return Adopt(); }, wrongMode);
	EXPECT_FALSE(wrongMode.Get().Succeeded());
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	Result declined;
	editor->RestoreOfflineRecovery(false, {}, declined);
	EXPECT_EQ(L"consent_required", declined.Get().errorCode);
	EXPECT_FALSE(editor->IsOpen());
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	Result restored;
	editor->RestoreOfflineRecovery(true, [this] { return Adopt(); }, restored);
	ASSERT_TRUE(restored.Get().Succeeded()) << restored.Get().errorCode;
	EXPECT_EQ(L"src/A.txt", editor->Path());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(2), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_FALSE(pcEditDoc->m_cDocFile.GetFilePathClass().IsValidPath());
	Result offline;
	editor->Save(true, offline);
	EXPECT_EQ(L"disconnected", offline.Get().errorCode);
	Append(L"y\n");
	ASSERT_TRUE(Connect());
	Result unverified;
	editor->Save(true, unverified);
	EXPECT_EQ(L"stale_version", unverified.Get().errorCode);
	ExpectRead("eHl6Cg==", 4);
	Result conflict;
	editor->Rebind(conflict);
	ASSERT_TRUE(CompleteRecovery(conflict));
	EXPECT_EQ(L"conflict", conflict.Get().errorCode);
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	Result blocked;
	editor->Save(true, blocked);
	EXPECT_EQ(L"stale_version", blocked.Get().errorCode);
	ExpectRead("YWJjCg==", 4);
	Result bound;
	editor->Rebind(bound);
	ASSERT_TRUE(CompleteRecovery(bound));
	ASSERT_TRUE(bound.Get().Succeeded());
	ExpectWrite("YWJjCngKeQo=", 8);
	Result uploaded;
	editor->Save(true, uploaded);
	ASSERT_TRUE(CompleteRecovery(uploaded));
	EXPECT_TRUE(uploaded.Get().Succeeded());
	EXPECT_FALSE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, OfflineLostAckEvidenceSurvivesRestartAndNeverReplays)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	const auto saved = BuildRemoteProjectIdentity(session.Snapshot());
	ASSERT_TRUE(saved);
	ASSERT_NO_FATAL_FAILURE(Open());
	Append(L"x\n");
	ExpectWrite("YWJjCngK", 6, true);
	Result lost;
	editor->Save(true, lost);
	ASSERT_TRUE(CompleteRecovery(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Failed; }));
	Append(L"y\n");
	ASSERT_NO_FATAL_FAILURE(Restart());
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	Result recovered;
	editor->RestoreOfflineRecovery(true, [this] { return Adopt(); }, recovered);
	ASSERT_TRUE(recovered.Get().Succeeded());
	EXPECT_TRUE(editor->OutcomeUnknown());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(3), pcEditDoc->m_cDocLineMgr.GetLineCount());
	ASSERT_TRUE(Connect());
	Result denied;
	editor->Save(true, denied);
	EXPECT_TRUE(denied.Get().OutcomeUnknown());
	ExpectRead("YWJjCngK", 6);
	Result rebound;
	editor->Rebind(rebound);
	ASSERT_TRUE(CompleteRecovery(rebound));
	EXPECT_TRUE(rebound.Get().Succeeded());
	EXPECT_FALSE(editor->OutcomeUnknown());
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
}

TEST_F(RemoteEditorTest, SavedOfflineBindingCannotGrantAccessToARecreatedDistro)
{
	ASSERT_NO_FATAL_FAILURE(EnableRecovery());
	auto saved = BuildRemoteProjectIdentity(session.Snapshot());
	ASSERT_TRUE(saved);
	saved->machineId.front() = L'2';
	{
		RemoteRecovery store(profile);
		RecoveryLease lease;
		RemoteDraft draft{ L"src/A.txt", { 'a', 'b', 'c', '\n' }, {}, L"unsaved\n", CODE_UTF8, false,
			static_cast<unsigned>(EEolType::line_feed) };
		Capture<RecoveryResult> written;
		ASSERT_TRUE(store.Write(*saved, lease, std::move(draft), written));
		ASSERT_TRUE(Until([&] { store.Poll(); return !written.calls->empty(); }));
		ASSERT_TRUE(written.Get().status.Succeeded());
	}
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	ASSERT_TRUE(Connect());
	Result stale;
	editor->RestoreOfflineRecovery(true, [this] { return Adopt(); }, stale);
	EXPECT_FALSE(stale.Get().Succeeded());
	EXPECT_FALSE(editor->IsOpen());
	session.Disconnect();
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_NO_FATAL_FAILURE(ProbeOffline(*saved));
	Result local;
	editor->RestoreOfflineRecovery(true, [this] { return Adopt(); }, local);
	ASSERT_TRUE(local.Get().Succeeded());
	ASSERT_TRUE(Connect());
	Result mismatch;
	editor->Rebind(mismatch);
	EXPECT_EQ(L"binding_mismatch", mismatch.Get().errorCode);
	Result blocked;
	editor->Save(true, blocked);
	EXPECT_EQ(L"binding_mismatch", blocked.Get().errorCode);
	EXPECT_TRUE(pcEditDoc->m_cDocEditor.IsModified());
	EXPECT_EQ(1u, Records().size());
}

} // namespace
} // namespace remote::test
