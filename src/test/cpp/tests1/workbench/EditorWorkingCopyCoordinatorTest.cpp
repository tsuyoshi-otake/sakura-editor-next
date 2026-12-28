/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "workbench/editor/EditorWorkingCopyCoordinator.h"

namespace workbench::editor {
namespace {

EditorDocumentIdentity ResourceIdentity(const wchar_t* value)
{
	auto uri = platform::uri::Uri::Parse(value);
	if (!uri) {
		ADD_FAILURE() << "Invalid working-copy test URI";
		return {};
	}
	return EditorDocumentIdentity::FromResource(std::move(uri).TakeValue());
}

enum class Effect { Save, SaveAs, PrepareRevert, ApplyRevert, FinalizeRevert, RollbackRevert, PrepareClose, CommitClose, Count };

class FakeWorkingCopyBackend final : public IEditorWorkingCopyBackend {
public:
	void ReplyToSave(EditorWorkingCopyBackendResult reply) { m_save.emplace(std::move(reply)); }
	void ReplyToSaveAs(EditorWorkingCopyBackendResult reply) { m_saveAs.emplace(std::move(reply)); }
	void ReplyToRevert(EditorWorkingCopyBackendRevertPrepareResult reply) { m_revert.emplace(std::move(reply)); }
	void ReplyToClose(EditorWorkingCopyBackendResult reply) { m_close.emplace(std::move(reply)); }
	std::function<void(const EditorWorkingCopyBackendRequest&)> onSave;
	std::function<void(const EditorWorkingCopyBackendRequest&)> onPrepareRevert;
	std::function<void(EditorWorkingCopyRevertTransaction)> onApplyRevert;
	void FailNext(Effect effect) { m_fault = effect; }
	void RejectApply() { m_applyStatus = EEditorWorkingCopyBackendRevertApplyStatus::TargetChanged; }
	int Calls(Effect effect) const { return m_calls.at(static_cast<std::size_t>(effect)); }
	bool Applied() const noexcept { return m_stage == Stage::Applied || m_stage == Stage::Finalized; }
	bool Finalized() const noexcept { return m_stage == Stage::Finalized; }
	const auto& LastSaveRequest() const { return m_lastSaveRequest; }
	const auto& LastSaveAsRequest() const { return m_lastSaveAsRequest; }
	const auto& LastApplyRevertTransaction() const { return m_lastApplyRevertTransaction; }
	const auto& LastFinalizeRevertTransaction() const { return m_lastFinalizeRevertTransaction; }
	const auto& LastRollbackRevertTransaction() const { return m_lastRollbackRevertTransaction; }
	const auto& LastPrepareCloseRequest() const { return m_lastPrepareCloseRequest; }
	const auto& LastCommitCloseRequest() const { return m_lastCommitCloseRequest; }

	EditorWorkingCopyBackendResult Save(const EditorWorkingCopyBackendRequest& request) override
	{
		Record(Effect::Save);
		m_lastSaveRequest.emplace(request);
		if (onSave) onSave(request);
		return *m_save;
	}
	EditorWorkingCopyBackendResult SaveAs(const EditorWorkingCopySaveAsBackendRequest& request) override
	{
		Record(Effect::SaveAs);
		m_lastSaveAsRequest.emplace(request);
		return *m_saveAs;
	}
	EditorWorkingCopyBackendRevertPrepareResult PrepareRevert(const EditorWorkingCopyBackendRequest& request) override
	{
		Record(Effect::PrepareRevert);
		if (onPrepareRevert) onPrepareRevert(request);
		if (m_revert->Result().status == EEditorWorkingCopyBackendStatus::Succeeded && !m_revert->Transaction().IsValid()) {
			return { m_revert->Result(), EditorWorkingCopyRevertTransaction{ m_nextRevertTransaction++ } };
		}
		return *m_revert;
	}
	EEditorWorkingCopyBackendRevertApplyStatus ApplyPreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		++m_calls[static_cast<std::size_t>(Effect::ApplyRevert)];
		m_lastApplyRevertTransaction.emplace(transaction);
		if (onApplyRevert) onApplyRevert(transaction);
		if (m_applyStatus == EEditorWorkingCopyBackendRevertApplyStatus::Applied) m_stage = Stage::Applied;
		return m_applyStatus;
	}
	void FinalizePreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		++m_calls[static_cast<std::size_t>(Effect::FinalizeRevert)];
		m_lastFinalizeRevertTransaction.emplace(transaction);
		m_stage = Stage::Finalized;
	}
	void RollbackPreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept override
	{
		++m_calls[static_cast<std::size_t>(Effect::RollbackRevert)];
		m_lastRollbackRevertTransaction.emplace(transaction);
		m_stage = Stage::Empty;
	}
	EditorWorkingCopyBackendResult PrepareClose(const EditorWorkingCopyBackendRequest& request) override
	{
		Record(Effect::PrepareClose);
		m_lastPrepareCloseRequest.emplace(request);
		return *m_close;
	}
	void CommitClose(const EditorWorkingCopyBackendRequest& request) noexcept override
	{
		++m_calls[static_cast<std::size_t>(Effect::CommitClose)];
		m_lastCommitCloseRequest.emplace(request);
	}

private:
	void Record(Effect effect)
	{
		++m_calls.at(static_cast<std::size_t>(effect));
		if (m_fault == effect) {
			m_fault.reset();
			throw effect;
		}
	}

	static constexpr auto Succeeded = EEditorWorkingCopyBackendStatus::Succeeded;
	std::optional<EditorWorkingCopyBackendResult> m_save{ std::in_place, Succeeded, 0 };
	std::optional<EditorWorkingCopyBackendResult> m_saveAs{ std::in_place, Succeeded, 0 };
	std::optional<EditorWorkingCopyBackendResult> m_close{ std::in_place, Succeeded, 0 };
	std::optional<EditorWorkingCopyBackendRevertPrepareResult> m_revert{
		std::in_place, EditorWorkingCopyBackendResult{ Succeeded, 0 }, EditorWorkingCopyRevertTransaction{} };

	enum class Stage { Empty, Applied, Finalized };
	Stage m_stage = Stage::Empty;
	std::array<int, static_cast<std::size_t>(Effect::Count)> m_calls{};
	std::optional<Effect> m_fault;
	EEditorWorkingCopyBackendRevertApplyStatus m_applyStatus = EEditorWorkingCopyBackendRevertApplyStatus::Applied;
	std::uint64_t m_nextRevertTransaction = 1;
	std::optional<EditorWorkingCopyBackendRequest> m_lastSaveRequest;
	std::optional<EditorWorkingCopySaveAsBackendRequest> m_lastSaveAsRequest;
	std::optional<EditorWorkingCopyRevertTransaction> m_lastApplyRevertTransaction;
	std::optional<EditorWorkingCopyRevertTransaction> m_lastFinalizeRevertTransaction;
	std::optional<EditorWorkingCopyRevertTransaction> m_lastRollbackRevertTransaction;
	std::optional<EditorWorkingCopyBackendRequest> m_lastPrepareCloseRequest;
	std::optional<EditorWorkingCopyBackendRequest> m_lastCommitCloseRequest;
};

void Open(EditorCoreService& core, const EditorDocumentIdentity& identity, std::string inputId = "input")
{
	ASSERT_EQ(EEditorOperationStatus::Succeeded, core.OpenResolvedInput({
		.operation = { .operationId = "open-" + inputId },
		.input = { .inputId = std::move(inputId), .documentIdentity = identity },
		.resolvedDocument = ResolvedEditorDocument{ .identity = identity },
	}).status);
}

EditorDocumentSnapshot OnlyDocument(const EditorCoreService& core)
{
	const auto snapshot = core.Snapshot();
	EXPECT_EQ(1U, snapshot.documents.size());
	return snapshot.documents.empty() ? EditorDocumentSnapshot{} : snapshot.documents.front();
}

TEST(EditorWorkingCopyCoordinator, DirtySavePublishesCleanOnlyAfterBackendSuccess)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/save.txt"));
	Open(core, ResourceIdentity(L"file:///C:/workspace/save.txt"), "second");
	backend.onSave = [&coordinator](const EditorWorkingCopyBackendRequest&) {
		const auto snapshot = coordinator.Snapshot();
		ASSERT_EQ(1U, snapshot.workingCopies.size());
		EXPECT_EQ(EEditorWorkingCopyState::PendingSave, snapshot.workingCopies.front().state);
		EXPECT_EQ((std::vector<std::string>{ "input", "second" }), snapshot.workingCopies.front().inputIds);
	};

	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 3 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 3 });
	const auto saved = coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, saved.status);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	EXPECT_FALSE(OnlyDocument(core).dirty);
	EXPECT_EQ(3U, OnlyDocument(core).documentRevision);
	ASSERT_TRUE(saved.workingCopy);
	EXPECT_EQ(EEditorWorkingCopyState::Saved, saved.workingCopy->state);
	EXPECT_EQ((std::vector<std::string>{ "input", "second" }), saved.workingCopy->inputIds);
}

TEST(EditorWorkingCopyCoordinator, ReplayingSavedVersionDoesNotReplaceNewerDirtyProjection)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/immutable-save.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit-one" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 1 });
	const SaveWorkingCopyRequest request{ .operation = { .operationId = "save" }, .inputId = "input" };
	const auto saved = coordinator.Save(request);
	ASSERT_TRUE(saved.workingCopy);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit-two" }, .inputId = "input", .version = 2 }).status);
	const auto replay = coordinator.Save(request);
	EXPECT_TRUE(replay.replayed);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	EXPECT_EQ(saved.coreRevision, replay.coreRevision);
	ASSERT_EQ(saved.workingCopy, replay.workingCopy);
	EXPECT_EQ(1U, replay.workingCopy->version);
	EXPECT_EQ(EEditorWorkingCopyState::Saved, replay.workingCopy->state);
	const auto current = coordinator.Snapshot();
	ASSERT_EQ(1U, current.workingCopies.size());
	EXPECT_GT(current.coreRevision, replay.coreRevision);
	EXPECT_EQ(2U, current.workingCopies.front().version);
	EXPECT_EQ(EEditorWorkingCopyState::Dirty, current.workingCopies.front().state);
}

TEST(EditorWorkingCopyCoordinator, LateSaveCompletionCannotCleanANewerEdit)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/stale-save.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit-one" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 1 });
	backend.onSave = [&coordinator](const EditorWorkingCopyBackendRequest&) {
		EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
			coordinator.SetDirty({ .operation = { .operationId = "edit-two" }, .inputId = "input", .version = 2 }).status);
	};

	const auto saved = coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, saved.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::DocumentStateConflict, saved.reason);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(2U, OnlyDocument(core).documentRevision);
	ASSERT_EQ(1U, coordinator.Snapshot().workingCopies.size());
	EXPECT_EQ(EEditorWorkingCopyState::Conflict, coordinator.Snapshot().workingCopies.front().state);
}

TEST(EditorWorkingCopyCoordinator, CancelledAndFailedSaveLeaveCoreUntouched)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/cancel-save.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 4 }).status);
	const auto before = core.Snapshot();

	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Cancelled, 0 });
	const auto cancelled = coordinator.Save({ .operation = { .operationId = "save-cancel" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Cancelled, cancelled.status);
	EXPECT_EQ(before.revision, core.Snapshot().revision);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(EEditorWorkingCopyState::Dirty, coordinator.Snapshot().workingCopies.front().state);

	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Failed, 0 });
	const auto failed = coordinator.Save({ .operation = { .operationId = "save-fail" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, failed.status);
	EXPECT_EQ(before.revision, core.Snapshot().revision);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(EEditorWorkingCopyState::Error, coordinator.Snapshot().workingCopies.front().state);
}

TEST(EditorWorkingCopyCoordinator, ThrowingBackendCompletesOnceAndReleasesTheWorkingCopyForRetry)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/backend-exception.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 4 }).status);
	const auto before = core.Snapshot().revision;
	const auto expectFailure = [&](Effect effect, auto invoke) {
		backend.FailNext(effect);
		const auto result = invoke();
		EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, result.status);
		EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendFailed, result.reason);
		EXPECT_FALSE(result.replayed);
		const auto replay = invoke();
		EXPECT_TRUE(replay.replayed);
		EXPECT_EQ(result.status, replay.status);
		EXPECT_EQ(result.reason, replay.reason);
		EXPECT_EQ(1, backend.Calls(effect));
		EXPECT_EQ(before, core.Snapshot().revision);
		EXPECT_TRUE(OnlyDocument(core).dirty);
		const auto snapshot = coordinator.Snapshot();
		ASSERT_EQ(1U, snapshot.workingCopies.size());
		EXPECT_EQ(EEditorWorkingCopyState::Error, snapshot.workingCopies.front().state);
	};
	expectFailure(Effect::Save, [&] { return coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" }); });
	expectFailure(Effect::SaveAs, [&] {
		return coordinator.SaveAs({ .operation = { .operationId = "save-as" }, .inputId = "input" });
	});
	expectFailure(Effect::PrepareRevert, [&] {
		return coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" });
	});
	expectFailure(Effect::PrepareClose, [&] {
		return coordinator.Close({ .operation = { .operationId = "close" }, .inputId = "input" });
	});
	EXPECT_EQ(0, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(0, backend.Calls(Effect::RollbackRevert));
	EXPECT_EQ(0, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(0, backend.Calls(Effect::CommitClose));
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 4 });
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.Save({ .operation = { .operationId = "retry-save" }, .inputId = "input" }).status);
	EXPECT_EQ(2, backend.Calls(Effect::Save));
	EXPECT_FALSE(OnlyDocument(core).dirty);
}

TEST(EditorWorkingCopyCoordinator, DiscardsUnexpectedRevertTokenExactlyOnceOnPreparationFailure)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/unexpected-stage.txt"));
	const auto before = core.Snapshot().revision;
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Failed, 0 }, EditorWorkingCopyRevertTransaction{ 31 } });
	const RevertWorkingCopyRequest request{ .operation = { .operationId = "revert" }, .inputId = "input" };
	EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendFailed, coordinator.Revert(request).reason);
	EXPECT_TRUE(coordinator.Revert(request).replayed);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(0, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(0, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(1, backend.Calls(Effect::RollbackRevert));
	ASSERT_TRUE(backend.LastRollbackRevertTransaction());
	EXPECT_EQ(31U, backend.LastRollbackRevertTransaction()->value);
	EXPECT_EQ(before, core.Snapshot().revision);
}

TEST(EditorWorkingCopyCoordinator, SaveAsPublishesTheBackendIdentityThroughOneAtomicCoreReplacement)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	const auto source = ResourceIdentity(L"file:///C:/workspace/source.txt");
	Open(core, source);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 5 }).status);
	const auto target = ResourceIdentity(L"file:///C:/workspace/target.txt");
	backend.ReplyToSaveAs({ EEditorWorkingCopyBackendStatus::Succeeded, 5, target });
	const auto result = coordinator.SaveAs({ .operation = { .operationId = "save-as" }, .inputId = "input",
		.targetIdentity = target });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, result.status);
	EXPECT_EQ(1, backend.Calls(Effect::SaveAs));
	ASSERT_EQ(1U, core.Snapshot().group.inputs.size());
	EXPECT_EQ("input", core.Snapshot().group.inputs.front().descriptor.inputId);
	std::wstring currentKey;
	std::wstring targetKey;
	ASSERT_TRUE(target.TryComparisonKey(targetKey));
	ASSERT_TRUE(core.Snapshot().group.inputs.front().descriptor.documentIdentity.TryComparisonKey(currentKey));
	EXPECT_EQ(targetKey, currentKey);
	EXPECT_FALSE(OnlyDocument(core).dirty);
	EXPECT_EQ(5U, OnlyDocument(core).documentRevision);
}

TEST(EditorWorkingCopyCoordinator, OrdinarySaveCanRetargetAnUntitledInputToTheSavedResource)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	const auto untitled = EditorDocumentIdentity::FromOpaque("untitled.working-copy");
	const auto savedResource = ResourceIdentity(L"file:///C:/workspace/from-untitled.txt");
	Open(core, untitled);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 5 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 5, savedResource });

	const auto result = coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, result.status);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	ASSERT_EQ(1U, core.Snapshot().group.inputs.size());
	std::wstring expectedKey;
	std::wstring actualKey;
	ASSERT_TRUE(savedResource.TryComparisonKey(expectedKey));
	ASSERT_TRUE(core.Snapshot().group.inputs.front().descriptor.documentIdentity.TryComparisonKey(actualKey));
	EXPECT_EQ(expectedKey, actualKey);
	EXPECT_FALSE(OnlyDocument(core).dirty);
}

TEST(EditorWorkingCopyCoordinator, SaveAsRejectsBackendIdentityAndVersionMismatchesWithoutCoreReplacement)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	const auto source = ResourceIdentity(L"file:///C:/workspace/source.txt");
	const auto target = ResourceIdentity(L"file:///C:/workspace/target.txt");
	Open(core, source);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 5 }).status);

	backend.ReplyToSaveAs({ EEditorWorkingCopyBackendStatus::Succeeded, 4, target });
	const auto wrongVersion = coordinator.SaveAs({ .operation = { .operationId = "save-as-version" },
		.inputId = "input", .targetIdentity = target });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, wrongVersion.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendVersionMismatch, wrongVersion.reason);

	backend.ReplyToSaveAs({ EEditorWorkingCopyBackendStatus::Succeeded, 5, ResourceIdentity(L"file:///C:/workspace/other.txt") });
	const auto wrongIdentity = coordinator.SaveAs({ .operation = { .operationId = "save-as-identity" },
		.inputId = "input", .targetIdentity = target });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, wrongIdentity.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendIdentityMismatch, wrongIdentity.reason);
	std::wstring sourceKey;
	std::wstring currentKey;
	ASSERT_TRUE(source.TryComparisonKey(sourceKey));
	ASSERT_TRUE(core.Snapshot().group.inputs.front().descriptor.documentIdentity.TryComparisonKey(currentKey));
	EXPECT_EQ(sourceKey, currentKey);
}

TEST(EditorWorkingCopyCoordinator, CleanSaveIsNotApplicableAndDoesNotInvokeTheBackend)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/clean.txt"));
	const auto result = coordinator.Save({ .operation = { .operationId = "save-clean" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::NotApplicable, result.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::NoWorkingCopyStateChange, result.reason);
	EXPECT_EQ(0, backend.Calls(Effect::Save));
}

TEST(EditorWorkingCopyCoordinator, ForceWritePersistsACleanDocumentAndParticipatesInReplayIdentity)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/force-clean.txt"));
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, OnlyDocument(core).documentRevision });
	const SaveWorkingCopyRequest original{
		.operation = { .operationId = "save-clean-force" },
		.inputId = "input",
		.options = { .forceWrite = true },
	};
	// An ordinary save would be a no-op on this clean input. It must still respect the active ID.
	backend.onSave = [&](const EditorWorkingCopyBackendRequest&) {
		const auto nested = coordinator.Save({ .operation = original.operation, .inputId = original.inputId });
		EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationInProgress, nested.reason);
	};
	const auto forced = coordinator.Save(original);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, forced.status);
	EXPECT_TRUE(coordinator.Save(original).replayed);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	ASSERT_TRUE(backend.LastSaveRequest());
	EXPECT_TRUE(backend.LastSaveRequest()->saveOptions.forceWrite);

	const auto differentIntent = coordinator.Save({
		.operation = { .operationId = "save-clean-force" },
		.inputId = "input",
	});
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, differentIntent.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, differentIntent.reason);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
}

TEST(EditorWorkingCopyCoordinator, SaveOptionsAreForwardedAndParticipateInReplayIdentity)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/options.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 1 });
	const EditorWorkingCopySaveOptions saveOptions{
		.targetPolicy = EEditorWorkingCopySaveTargetPolicy::AcquireIfMissing,
		.suppressFeedback = true,
		.suggestedTarget = "C:/workspace/seed.txt",
		.encodingId = "utf-8",
		.lineEnding = EEditorWorkingCopyLineEnding::Lf,
	};
	const SaveWorkingCopyRequest request{ .operation = { .operationId = "save-options" }, .inputId = "input", .options = saveOptions };
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.Save(request).status);
	ASSERT_TRUE(backend.LastSaveRequest());
	EXPECT_TRUE(backend.LastSaveRequest()->saveOptions.suppressFeedback);
	EXPECT_EQ("C:/workspace/seed.txt", backend.LastSaveRequest()->saveOptions.suggestedTarget);
	ASSERT_TRUE(backend.LastSaveRequest()->saveOptions.encodingId);
	EXPECT_EQ("utf-8", *backend.LastSaveRequest()->saveOptions.encodingId);
	EXPECT_EQ(EEditorWorkingCopyLineEnding::Lf, backend.LastSaveRequest()->saveOptions.lineEnding);

	const EditorWorkingCopySaveOptions changedOptions{
		.targetPolicy = saveOptions.targetPolicy, .suppressFeedback = saveOptions.suppressFeedback,
		.forceWrite = saveOptions.forceWrite, .suggestedTarget = saveOptions.suggestedTarget,
		.encodingId = saveOptions.encodingId, .lineEnding = EEditorWorkingCopyLineEnding::CrLf,
	};
	const auto conflict = coordinator.Save({ .operation = { .operationId = "save-options" }, .inputId = "input", .options = changedOptions });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, conflict.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, conflict.reason);
}

TEST(EditorWorkingCopyCoordinator, SaveAsForwardsTypedOptionsToTheBackend)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	const auto source = ResourceIdentity(L"file:///C:/workspace/save-as-options.txt");
	Open(core, source);
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSaveAs({ EEditorWorkingCopyBackendStatus::Succeeded, 1, source });
	const auto result = coordinator.SaveAs({ .operation = { .operationId = "save-as-options" }, .inputId = "input",
		.options = { .suppressFeedback = true, .suggestedTarget = "C:/workspace/suggested.txt",
			.encodingId = "windows-1252", .lineEnding = EEditorWorkingCopyLineEnding::Cr } });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, result.status);
	ASSERT_TRUE(backend.LastSaveAsRequest());
	EXPECT_TRUE(backend.LastSaveAsRequest()->source.saveOptions.suppressFeedback);
	EXPECT_EQ("C:/workspace/suggested.txt", backend.LastSaveAsRequest()->source.saveOptions.suggestedTarget);
	ASSERT_TRUE(backend.LastSaveAsRequest()->source.saveOptions.encodingId);
	EXPECT_EQ("windows-1252", *backend.LastSaveAsRequest()->source.saveOptions.encodingId);
	EXPECT_EQ(EEditorWorkingCopyLineEnding::Cr, backend.LastSaveAsRequest()->source.saveOptions.lineEnding);
}

TEST(EditorWorkingCopyCoordinator, InvalidSaveOptionBoundsAreTerminalBeforeBackendEffects)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/invalid-options.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 }).status);
	const auto overlongSuggested = coordinator.Save({ .operation = { .operationId = "long-suggestion" }, .inputId = "input",
		.options = { .suggestedTarget = std::string(4097, 'x') } });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, overlongSuggested.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::InvalidInput, overlongSuggested.reason);
	const auto emptyEncoding = coordinator.SaveAs({ .operation = { .operationId = "empty-encoding" }, .inputId = "input",
		.options = { .encodingId = std::string{} } });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, emptyEncoding.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::InvalidInput, emptyEncoding.reason);
	EXPECT_EQ(0, backend.Calls(Effect::Save));
	EXPECT_EQ(0, backend.Calls(Effect::SaveAs));
}

TEST(EditorWorkingCopyCoordinator, ExistingOnlySaveOfAnUntitledInputDoesNotInvokeTheBackend)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, EditorDocumentIdentity::FromOpaque("untitled.save-existing-only"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 }).status);
	const auto result = coordinator.Save({ .operation = { .operationId = "save-existing-only" }, .inputId = "input",
		.options = { .targetPolicy = EEditorWorkingCopySaveTargetPolicy::ExistingOnly } });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::NotApplicable, result.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::NoWorkingCopyStateChange, result.reason);
	EXPECT_EQ(0, backend.Calls(Effect::Save));
	EXPECT_TRUE(OnlyDocument(core).dirty);
	const auto replay = coordinator.Save({ .operation = { .operationId = "save-existing-only" }, .inputId = "input",
		.options = { .targetPolicy = EEditorWorkingCopySaveTargetPolicy::ExistingOnly } });
	EXPECT_TRUE(replay.replayed);
}

TEST(EditorWorkingCopyCoordinator, ReopenDecoderIsPartOfTheRevertOperationIdentity)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/reopen.txt"));
	backend.onPrepareRevert = [](const EditorWorkingCopyBackendRequest& request) {
		EXPECT_EQ("utf-16le", request.revertEncodingId);
	};
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 7 }, {} });
	RevertWorkingCopyRequest request{ .operation = { .operationId = "reopen" },
		.inputId = "input", .encodingId = "utf-16le" };
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.Revert(request).status);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.Revert(request).status);
	const RevertWorkingCopyRequest differentDecoder{ request.operation, request.inputId, "utf-8" };
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, coordinator.Revert(differentDecoder).reason);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
}

TEST(EditorWorkingCopyCoordinator, RevertSuccessFinalizesTheNativeTransactionOnlyAfterCoreCommit)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/revert.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 6 }).status);
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 7 }, {} });
	const auto succeeded = coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, succeeded.status);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(1, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(1, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(0, backend.Calls(Effect::RollbackRevert));
	EXPECT_TRUE(backend.Applied());
	EXPECT_TRUE(backend.Finalized());
	ASSERT_TRUE(backend.LastApplyRevertTransaction() && backend.LastFinalizeRevertTransaction());
	EXPECT_EQ(backend.LastApplyRevertTransaction()->value, backend.LastFinalizeRevertTransaction()->value);
	EXPECT_FALSE(OnlyDocument(core).dirty);
	EXPECT_EQ(7U, OnlyDocument(core).documentRevision);

	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit-again" }, .inputId = "input", .version = 8 }).status);
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 7 }, {} });
	const auto rewind = coordinator.Revert({ .operation = { .operationId = "revert-rewind" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, rewind.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendVersionMismatch, rewind.reason);
	EXPECT_EQ(2, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(1, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(1, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(1, backend.Calls(Effect::RollbackRevert));
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(8U, OnlyDocument(core).documentRevision);
}

TEST(EditorWorkingCopyCoordinator, RevertPrepareFailureLeavesCoreAndNativeUntouchedWithoutATerminalTransaction)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/revert-prepare-failure.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 3 }).status);
	const auto before = core.Snapshot();
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Failed, 0 }, {} });

	const auto failed = coordinator.Revert({ .operation = { .operationId = "revert-prepare-fail" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, failed.status);
	EXPECT_EQ(before.revision, core.Snapshot().revision);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(0, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(0, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(0, backend.Calls(Effect::RollbackRevert));
	EXPECT_FALSE(backend.Applied());
}

TEST(EditorWorkingCopyCoordinator, RevertNativeApplyFailureDiscardsTheStageWithoutChangingCoreOrNative)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/revert-apply-failure.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 3 }).status);
	const auto before = core.Snapshot();
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 4 }, {} });
	backend.RejectApply();

	const auto failed = coordinator.Revert({ .operation = { .operationId = "revert-apply-fail" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed, failed.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::BackendApplyFailed, failed.reason);
	EXPECT_EQ(before.revision, core.Snapshot().revision);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(1, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(0, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(1, backend.Calls(Effect::RollbackRevert));
	EXPECT_FALSE(backend.Applied());
}

TEST(EditorWorkingCopyCoordinator, RevertCoreStaleConflictRollsBackTheExactAppliedNativeTransaction)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/revert-core-conflict.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 3 }).status);
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 4 }, {} });
	backend.onApplyRevert = [&coordinator](EditorWorkingCopyRevertTransaction) {
		EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
			coordinator.SetDirty({ .operation = { .operationId = "edit-during-revert" }, .inputId = "input", .version = 5 }).status);
	};

	const auto conflict = coordinator.Revert({ .operation = { .operationId = "revert-core-conflict" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, conflict.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::RevisionConflict, conflict.reason);
	EXPECT_TRUE(OnlyDocument(core).dirty);
	EXPECT_EQ(5U, OnlyDocument(core).documentRevision);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(1, backend.Calls(Effect::ApplyRevert));
	EXPECT_EQ(0, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(1, backend.Calls(Effect::RollbackRevert));
	EXPECT_FALSE(backend.Applied());
	ASSERT_TRUE(backend.LastApplyRevertTransaction() && backend.LastRollbackRevertTransaction());
	EXPECT_EQ(backend.LastApplyRevertTransaction()->value, backend.LastRollbackRevertTransaction()->value);
	EXPECT_EQ(EEditorWorkingCopyState::Conflict, coordinator.Snapshot().workingCopies.front().state);
}

TEST(EditorWorkingCopyCoordinator, RevertPreparationCannotReenterAndTheOwningOperationPublishesTheOnlyReplay)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/revert-reentrant.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 3 }).status);
	backend.ReplyToRevert({ { EEditorWorkingCopyBackendStatus::Succeeded, 4 }, {} });
	std::optional<EditorWorkingCopyOperationResult> reentrant;
	backend.onPrepareRevert = [&coordinator, &reentrant](const EditorWorkingCopyBackendRequest&) {
		reentrant.emplace(coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" }));
	};

	const auto succeeded = coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, succeeded.status);
	ASSERT_TRUE(reentrant);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, reentrant->status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationInProgress, reentrant->reason);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	const auto replay = coordinator.Revert({ .operation = { .operationId = "revert" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, replay.status);
	EXPECT_TRUE(replay.replayed);
	EXPECT_EQ(1, backend.Calls(Effect::PrepareRevert));
	EXPECT_EQ(1, backend.Calls(Effect::FinalizeRevert));
	EXPECT_EQ(0, backend.Calls(Effect::RollbackRevert));
}

TEST(EditorWorkingCopyCoordinator, EffectfulBackendCallbacksCannotReenterTheSameWorkingCopy)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/reentrant.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 1 });
	std::optional<EditorWorkingCopyOperationResult> reentrant, competing, staleRetry, missingRetry, nestedEdit;
	backend.onSave = [&](const EditorWorkingCopyBackendRequest&) {
		reentrant.emplace(coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" }));
		competing.emplace(coordinator.Close({ .operation = { .operationId = "close" }, .inputId = "input" }));
		staleRetry.emplace(coordinator.Save({ .operation = { .operationId = "save", .expectedModelRevision = 0 }, .inputId = "input" }));
		missingRetry.emplace(coordinator.Close({ .operation = { .operationId = "save" }, .inputId = "missing" }));
		nestedEdit.emplace(coordinator.SetDirty({ .operation = { .operationId = "save" }, .inputId = "input", .version = 2 }));
	};

	const auto saved = coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, saved.status);
	for (const auto* retry : { &reentrant, &staleRetry, &missingRetry, &nestedEdit, &competing }) {
		ASSERT_TRUE(retry->has_value());
		EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, retry->value().status);
		EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationInProgress, retry->value().reason);
		EXPECT_FALSE(retry->value().replayed);
	}
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	EXPECT_EQ(0, backend.Calls(Effect::PrepareClose));
	EXPECT_TRUE(coordinator.Close({ .operation = { .operationId = "close" }, .inputId = "input" }).replayed);
	EXPECT_FALSE(OnlyDocument(core).dirty);
	const auto replay = coordinator.Save({ .operation = { .operationId = "save" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, replay.status);
	EXPECT_TRUE(replay.replayed);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
}

TEST(EditorWorkingCopyCoordinator, ClosePreparationIsAtomicAndLastCloseProducesTheLegitimateZeroInputState)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/close.txt"));
	backend.ReplyToClose({ EEditorWorkingCopyBackendStatus::Failed, 0 });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed,
		coordinator.Close({ .operation = { .operationId = "close-fail" }, .inputId = "input" }).status);
	EXPECT_EQ(EEditorWorkingCopyState::Error, coordinator.Snapshot().workingCopies.front().state);
	backend.ReplyToClose({ EEditorWorkingCopyBackendStatus::Cancelled, 0 });
	const auto cancelled = coordinator.Close({ .operation = { .operationId = "close-cancel" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Cancelled, cancelled.status);
	EXPECT_EQ(1U, core.Snapshot().group.inputs.size());
	EXPECT_EQ(0, backend.Calls(Effect::CommitClose));
	EXPECT_EQ(EEditorWorkingCopyState::Saved, coordinator.Snapshot().workingCopies.front().state);

	backend.ReplyToClose({ EEditorWorkingCopyBackendStatus::Succeeded, 0 });
	const auto closed = coordinator.Close({ .operation = { .operationId = "close" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, closed.status);
	EXPECT_TRUE(core.Snapshot().group.inputs.empty());
	EXPECT_FALSE(core.Snapshot().group.activeInputId);
	EXPECT_EQ(1, backend.Calls(Effect::CommitClose));
}

TEST(EditorWorkingCopyCoordinator, CloseDispositionIsForwardedAndPartOfTheReplayFingerprint)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	Open(core, ResourceIdentity(L"file:///C:/workspace/window-close.txt"));

	const CloseWorkingCopyRequest closeWindow{ .operation = { .operationId = "close-window" }, .inputId = "input",
		.disposition = EEditorWorkingCopyCloseDisposition::DisposeWindow };
	const auto closed = coordinator.Close(closeWindow);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, closed.status);
	ASSERT_TRUE(backend.LastPrepareCloseRequest());
	ASSERT_TRUE(backend.LastCommitCloseRequest());
	EXPECT_EQ(EEditorWorkingCopyCloseDisposition::DisposeWindow, backend.LastPrepareCloseRequest()->closeDisposition);
	EXPECT_EQ(EEditorWorkingCopyCloseDisposition::DisposeWindow, backend.LastCommitCloseRequest()->closeDisposition);

	const auto conflictingReplay = coordinator.Close({ .operation = { .operationId = "close-window" }, .inputId = "input",
		.disposition = EEditorWorkingCopyCloseDisposition::InitializeEmptyDocument });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, conflictingReplay.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, conflictingReplay.reason);
}

TEST(EditorWorkingCopyCoordinator, ReplaysExactOperationsAndConflictsOnOperationIdReuse)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend, 2);
	Open(core, ResourceIdentity(L"file:///C:/workspace/replay.txt"));
	const SetWorkingCopyDirtyRequest edit{ .operation = { .operationId = "edit" }, .inputId = "input", .version = 1 };
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, coordinator.SetDirty(edit).status);
	EXPECT_TRUE(coordinator.SetDirty(edit).replayed);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Succeeded, 1 });
	const SaveWorkingCopyRequest request{ .operation = { .operationId = "same" }, .inputId = "input" };
	const auto first = coordinator.Save(request);
	const auto replay = coordinator.Save(request);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Succeeded, first.status);
	EXPECT_TRUE(replay.replayed);
	EXPECT_EQ(1, backend.Calls(Effect::Save));
	const SaveWorkingCopyRequest differentRevision{
		.operation = { request.operation.operationId, (std::numeric_limits<std::uint64_t>::max)() },
		.inputId = request.inputId, .options = request.options,
	};
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, coordinator.Save(differentRevision).reason);
	EXPECT_TRUE(coordinator.SetDirty(edit).replayed);
	const auto conflict = coordinator.Revert({ .operation = { .operationId = "same" }, .inputId = "input" });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict, conflict.status);
	EXPECT_EQ(EEditorWorkingCopyOperationReason::OperationIdConflict, conflict.reason);
}

TEST(EditorWorkingCopyCoordinator, EveryPublicFailureBranchIsTerminalWithoutAVisibleEditor)
{
	EditorCoreService core;
	FakeWorkingCopyBackend backend;
	EditorWorkingCopyCoordinator coordinator(core, backend);
	EXPECT_TRUE(coordinator.Snapshot().workingCopies.empty());
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Failed,
		coordinator.Save({ .operation = { .operationId = "" }, .inputId = "input" }).status);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::NotApplicable,
		coordinator.Save({ .operation = { .operationId = "missing" }, .inputId = "input" }).status);

	Open(core, ResourceIdentity(L"file:///C:/workspace/terminal.txt"));
	ASSERT_EQ(EEditorWorkingCopyOperationStatus::Succeeded,
		coordinator.SetDirty({ .operation = { .operationId = "terminal-edit" }, .inputId = "input", .version = 1 }).status);
	backend.ReplyToSave({ EEditorWorkingCopyBackendStatus::Unsupported, 0 });
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Unsupported,
		coordinator.Save({ .operation = { .operationId = "unsupported" }, .inputId = "input" }).status);
	EXPECT_EQ(EEditorWorkingCopyOperationStatus::Conflict,
		coordinator.Save({ .operation = { .operationId = "stale", .expectedModelRevision = 0 }, .inputId = "input" }).status);
}

} // namespace
} // namespace workbench::editor
