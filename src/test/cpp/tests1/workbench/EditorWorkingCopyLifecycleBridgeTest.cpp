/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/editor/persistence/EditorWorkingCopyLifecycleBridge.h"
#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace workbench::editor::persistence {
namespace {

WorkingCopyPersistenceScope Scope()
{
	return { "profile.bridge", "workspace.bridge" };
}

WorkingCopyPersistenceIdentity Identity()
{
	return {
		std::string(kWorkingCopyTextInputTypeId), std::nullopt, "untitled.bridge",
	};
}

WorkingCopyPersistenceIdentity NamedIdentity()
{
	return {
		std::string(kWorkingCopyTextInputTypeId), "file:///C:/workspace/saved.txt",
	};
}

EditorWorkingCopyPersistenceSnapshot Snapshot(std::uint64_t version = 3)
{
	return {
		.identity = Identity(),
		.inputId = "input.bridge",
		.inputTypeId = std::string(kWorkingCopyTextInputTypeId),
		.contentVersion = version,
		.dirty = true,
		.encoding = EWorkingCopyTextEncoding::Utf8,
		.eol = EWorkingCopyEol::Lf,
		.content = "bridge content",
	};
}

class Store final : public IWorkingCopyBackupStore, public IEditorSessionStore {
public:
	[[nodiscard]] const auto& Backup() const { return m_backup; }
	[[nodiscard]] const auto& Session() const { return m_session; }
	[[nodiscard]] int SessionLoadCalls() const { return m_sessionLoadCalls; }
	[[nodiscard]] int BackupSaveCalls() const { return m_backupSaveCalls; }
	void AdvanceGeneration()
	{
		ASSERT_TRUE(m_backup);
		m_backup = std::make_shared<const WorkingCopyBackup>(m_backup->scope, m_backup->identity,
			m_backup->generation + 1, m_backup->contentVersion, m_backup->checksum,
			m_backup->encoding, m_backup->eol, m_backup->dirty, m_backup->content);
	}
	[[nodiscard]] int BackupDeleteCalls() const { return backupDeleteCalls; }
	void FailNextDeletes(int count) { failDeletes = count; }
	void ThrowOnNextDelete() { throwOnDelete = true; }
	[[nodiscard]] int SessionSaveCalls() const { return sessionSaveCalls; }

	WorkingCopyBackupLoadResult Load(const WorkingCopyPersistenceScope& scope,
		const WorkingCopyPersistenceIdentity& identity) override
	{
		if (!m_backup || m_backup->scope != scope || m_backup->identity != identity) {
			return { .status = EWorkingCopyPersistenceLoadStatus::NotFound };
		}
		return { .status = EWorkingCopyPersistenceLoadStatus::Loaded, .backup = m_backup };
	}

	WorkingCopyPersistenceWriteResult Save(const WorkingCopyBackup& value,
		std::optional<std::uint64_t>, const std::string&) override
	{
		++m_backupSaveCalls;
		m_backup = std::make_shared<const WorkingCopyBackup>(value);
		return { EWorkingCopyPersistenceWriteStatus::Persisted, value.generation };
	}

	WorkingCopyPersistenceWriteResult Delete(const WorkingCopyPersistenceScope&,
		const WorkingCopyPersistenceIdentity&, std::uint64_t expectedGeneration, const std::string&) override
	{
		++backupDeleteCalls;
		if (throwOnDelete) {
			throwOnDelete = false;
			throw std::runtime_error("delete unavailable");
		}
		if (failDeletes > 0) {
			--failDeletes;
			return { EWorkingCopyPersistenceWriteStatus::Unavailable, 0 };
		}
		m_backup.reset();
		return { EWorkingCopyPersistenceWriteStatus::Deleted, expectedGeneration };
	}

	EditorSessionLoadResult Load(const WorkingCopyPersistenceScope& scope) override
	{
		++m_sessionLoadCalls;
		if (!m_session || m_session->scope != scope) {
			return { .status = EWorkingCopyPersistenceLoadStatus::NotFound };
		}
		return { .status = EWorkingCopyPersistenceLoadStatus::Loaded, .manifest = m_session };
	}

	WorkingCopyPersistenceWriteResult Save(const EditorSessionManifest& value,
		std::optional<std::uint64_t>, const std::string&) override
	{
		++sessionSaveCalls;
		m_session = std::make_shared<const EditorSessionManifest>(value);
		return { EWorkingCopyPersistenceWriteStatus::Persisted, value.generation };
	}

	WorkingCopyPersistenceWriteResult Delete(const WorkingCopyPersistenceScope&,
		std::uint64_t expectedGeneration, const std::string&) override
	{
		m_session.reset();
		return { EWorkingCopyPersistenceWriteStatus::Deleted, expectedGeneration };
	}

private:
	std::shared_ptr<const WorkingCopyBackup> m_backup;
	std::shared_ptr<const EditorSessionManifest> m_session;
	int m_sessionLoadCalls = 0;
	int m_backupSaveCalls = 0;
	bool throwOnDelete = false;
	int failDeletes = 0;
	int sessionSaveCalls = 0;
	int backupDeleteCalls = 0;
};

class SnapshotSource final : public IEditorWorkingCopySnapshotSource {
public:
	void SetVersion(std::uint64_t version) { m_version = version; }
	[[nodiscard]] int CaptureCalls() const noexcept { return m_captureCalls; }

	EditorWorkingCopySnapshotResult Capture() override
	{
		++m_captureCalls;
		return { EEditorWorkingCopySnapshotStatus::Captured,
			std::make_shared<const EditorWorkingCopyPersistenceSnapshot>(Snapshot(m_version)) };
	}
private:
	std::uint64_t m_version = 3;
	int m_captureCalls = 0;
};

class Applier final : public IEditorWorkingCopyRecoveryApplier {
public:
	EditorWorkingCopyRecoveryPrepareResult Prepare(const EditorWorkingCopyRecoveryRequest&) override
	{
		return { EEditorWorkingCopyRecoveryStatus::Failed, std::nullopt };
	}
	EEditorWorkingCopyRecoveryCommitStatus Commit(
		const EditorWorkingCopyRecoveryRequest&) noexcept override
	{
		return EEditorWorkingCopyRecoveryCommitStatus::NotPrepared;
	}
};

class Adopter final : public IEditorWorkingCopyRecoveredInputAdopter {
public:
	bool AdoptInactive(const EditorSessionInputDescriptor&, const EditorDocumentIdentity&, std::uint64_t) override
	{
		return false;
	}
	bool RollbackInactive(const EditorSessionInputDescriptor&, const EditorDocumentIdentity&,
		std::uint64_t) noexcept override
	{
		return false;
	}
};

class CurrentChangeSource final : public IEditorWorkingCopyCurrentChangeSource {
public:
	explicit CurrentChangeSource(int& calls) noexcept : m_calls(calls) {}
	void OnRead(std::function<void()> callback) { m_onRead = std::move(callback); }
	void Clear() { m_current.reset(); }
	void Change(std::uint64_t version) { m_current.emplace(Identity(), version); }
	void Retarget()
	{
		ASSERT_TRUE(m_current);
		m_current.emplace(NamedIdentity(), m_current->ContentVersion());
	}

	std::optional<EditorWorkingCopyCurrentChange> CurrentChange() const override
	{
		++m_calls;
		const auto sampled = m_current;
		if (m_onRead) m_onRead();
		return sampled;
	}

private:
	int& m_calls;
	std::optional<EditorWorkingCopyCurrentChange> m_current{ std::in_place, Identity(), 3 };
	std::function<void()> m_onRead;
};

class Fixture final {
	int m_changeReads = 0;
	Store store;
	SnapshotSource snapshots;
	Applier applier;
	Adopter adopter;
	CurrentChangeSource current{ m_changeReads };
	EditorWorkingCopyLifecycle lifecycle{ store, store, snapshots, applier, adopter,
		{ .debounceTicks = 10, .maximumAgeTicks = 30 } };
	EditorWorkingCopyLifecycleBridge bridge{ Scope(), lifecycle, current };

public:
	[[nodiscard]] int ChangeReads() const noexcept { return m_changeReads; }
	[[nodiscard]] int CaptureCalls() const noexcept { return snapshots.CaptureCalls(); }
	[[nodiscard]] const Store& Records() const noexcept { return store; }
	[[nodiscard]] auto Fence() { return lifecycle.CaptureCompletionFence(Scope()); }
	[[nodiscard]] auto& Bridge() noexcept { return bridge; }
	[[nodiscard]] auto& Changes() noexcept { return current; }
	void SupplyVersion(std::uint64_t version) { snapshots.SetVersion(version); }
	void ThrowOnNextDelete() { store.ThrowOnNextDelete(); }
	void FailNextDeletes(int count) { store.FailNextDeletes(count); }
	void AdvanceGeneration() { store.AdvanceGeneration(); }
};

TEST(EditorWorkingCopyLifecycleBridge, RestoreForwardsPolicyAndLayoutReadinessWithoutReadingCurrentChange)
{
	Fixture fixture;
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		fixture.Bridge().Restore({}, false).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Suppressed,
		fixture.Bridge().Restore({ .explicitCommandLine = true }, true).status);
	EXPECT_EQ(0, fixture.Records().SessionLoadCalls());
	EXPECT_EQ(0, fixture.ChangeReads());
}

TEST(EditorWorkingCopyLifecycleBridge, ChangeAndCompletionBoundariesNeverCaptureTextAndFlushDoes)
{
	Fixture fixture;
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		fixture.Bridge().NotifyCurrentChanged(0).status);
	EXPECT_EQ(0, fixture.CaptureCalls());

	const auto token = fixture.Bridge().CaptureCurrentCompletionToken();
	ASSERT_TRUE(token);
	EXPECT_EQ(0, fixture.CaptureCalls());
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded,
		fixture.Bridge().Flush(0, true).status);
	EXPECT_EQ(1, fixture.CaptureCalls());
	EXPECT_EQ(1, fixture.Records().BackupSaveCalls());

	fixture.Changes().Change(4);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		fixture.Bridge().CompleteCurrentSave(*token).status);
	EXPECT_EQ(1, fixture.CaptureCalls());
	EXPECT_TRUE(fixture.Records().Backup());

	// Version 4 is scheduled, but the snapshot source still returns version 3.
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred, fixture.Bridge().NotifyCurrentChanged(1).status);
	EXPECT_FALSE(fixture.Bridge().PrepareForClose(1));
	ASSERT_TRUE(fixture.Records().Backup());
	EXPECT_EQ(3U, fixture.Records().Backup()->contentVersion);
	EXPECT_EQ(0, fixture.Records().BackupDeleteCalls());
}

TEST(EditorWorkingCopyLifecycleBridge, RejectsMixedFenceAndThrowingMetadataWithoutCleaningTheBackup)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	using Reason = EEditorWorkingCopyLifecycleReason;
	Fixture fixture;
	ASSERT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(0).status);
	const auto before = fixture.Fence();
	ASSERT_TRUE(before);
	fixture.Changes().OnRead([&] { EXPECT_EQ(Status::Succeeded, fixture.Bridge().Flush(1, true).status); });
	const auto mixed = fixture.Bridge().CaptureCurrentCompletionToken();
	EXPECT_EQ(*before + 1, fixture.Fence());
	EXPECT_FALSE(mixed);
	ASSERT_TRUE(fixture.Records().Backup());
	ASSERT_TRUE(fixture.Records().Session());
	EXPECT_EQ(1, fixture.CaptureCalls());
	fixture.Changes().OnRead({});
	const auto token = fixture.Bridge().CaptureCurrentCompletionToken();
	ASSERT_TRUE(token);

	fixture.Changes().OnRead([] { throw 17; });
	EXPECT_FALSE(fixture.Bridge().CaptureCurrentCompletionToken());
	EXPECT_EQ(Reason::InvalidSnapshot, fixture.Bridge().NotifyCurrentChanged(2).reason);
	const auto unavailable = fixture.Bridge().CompleteCurrentSave(*token);
	EXPECT_EQ(Status::Failed, unavailable.status);
	EXPECT_EQ(Reason::InvalidSnapshot, unavailable.reason);
	EXPECT_EQ(0, fixture.Records().BackupDeleteCalls());
	EXPECT_EQ(1, fixture.CaptureCalls());

	fixture.Changes().OnRead({});
	EXPECT_EQ(Status::Succeeded, fixture.Bridge().CompleteCurrentSave(*token).status);
	EXPECT_EQ(1, fixture.Records().BackupDeleteCalls());
	EXPECT_FALSE(fixture.Records().Backup());
}

TEST(EditorWorkingCopyLifecycleBridge, SaveAsExplicitlyAllowsIdentityReplacementAtTheSameVersion)
{
	Fixture fixture;
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		fixture.Bridge().NotifyCurrentChanged(0).status);
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded,
		fixture.Bridge().Flush(0, true).status);
	const auto token = fixture.Bridge().CaptureCurrentCompletionToken();
	ASSERT_TRUE(token);
	fixture.Changes().Retarget();

	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		fixture.Bridge().CompleteCurrentSave(*token).status);
	EXPECT_TRUE(fixture.Records().Backup());

	const auto completed = fixture.Bridge().CompleteCurrentSave(*token,
		EEditorWorkingCopySaveCompletionMode::AllowIdentityReplacement);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, completed.status);
	EXPECT_TRUE(completed.mutatedDurableState);
	EXPECT_FALSE(fixture.Records().Backup());
}

TEST(EditorWorkingCopyLifecycleBridge, CompletedPreCloseUsesThePreCloseTokenAfterCoreRemovesCurrentInput)
{
	Fixture fixture;
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		fixture.Bridge().NotifyCurrentChanged(0).status);
	const auto beforeFlush = fixture.Bridge().CaptureCurrentCompletionToken();
	ASSERT_TRUE(beforeFlush);
	const auto firstAttempt = fixture.Bridge().PrepareForClose(0);
	ASSERT_TRUE(firstAttempt);
	ASSERT_TRUE(fixture.Records().Backup());
	ASSERT_TRUE(fixture.Records().Session());
	ASSERT_EQ(1U, fixture.Records().Session()->inputs.size());
	EXPECT_NE(beforeFlush->persistenceFence, firstAttempt->persistenceFence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict, fixture.Bridge().CompletePreClose(*beforeFlush).status);

	// A cancelled prompt never completes. A second attempt has nothing left to flush.
	const auto token = fixture.Bridge().PrepareForClose(1);
	ASSERT_TRUE(token);
	EXPECT_EQ(firstAttempt->persistenceFence, token->persistenceFence);
	EXPECT_EQ(0, fixture.Records().BackupDeleteCalls());
	ASSERT_TRUE(fixture.Records().Backup());
	fixture.Changes().Clear(); // Core close has already committed and removed the active input.

	const auto completed = fixture.Bridge().CompletePreClose(*token);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, completed.status);
	EXPECT_TRUE(completed.mutatedDurableState);
	EXPECT_EQ(1, fixture.CaptureCalls());
	EXPECT_EQ(1, fixture.Records().BackupDeleteCalls());
	EXPECT_FALSE(fixture.Records().Backup());
	ASSERT_TRUE(fixture.Records().Session());
	EXPECT_TRUE(fixture.Records().Session()->inputs.empty());
}

TEST(EditorWorkingCopyLifecycleBridge, DuplicateCompletionTokenIsAnExactNoMutationReplay)
{
	Fixture fixture;
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		fixture.Bridge().NotifyCurrentChanged(0).status);
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded,
		fixture.Bridge().Flush(0, true).status);
	const auto token = fixture.Bridge().CaptureCurrentCompletionToken();
	ASSERT_TRUE(token);

	const auto first = fixture.Bridge().CompleteCurrentSave(*token);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, first.status);
	EXPECT_TRUE(first.mutatedDurableState);
	const auto duplicate = fixture.Bridge().CompleteCurrentSave(*token);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, duplicate.status);
	EXPECT_FALSE(duplicate.mutatedDurableState);
	EXPECT_EQ(1, fixture.Records().BackupDeleteCalls());
}

TEST(EditorWorkingCopyLifecycleBridge, SaveAsRetriesCleanupOnceWithoutSavingOrRecapturingTheDocument)
{
	Fixture fixture;
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred, fixture.Bridge().NotifyCurrentChanged(0).status);
	const auto token = fixture.Bridge().PrepareForClose(0);
	ASSERT_TRUE(token);
	fixture.Changes().Retarget();
	fixture.ThrowOnNextDelete();
	const auto calls = fixture.ChangeReads();
	int decisions = 0;
	const auto result = fixture.Bridge().CompleteCurrentSave(*token,
		EEditorWorkingCopySaveCompletionMode::AllowIdentityReplacement, [&] {
			++decisions;
			EXPECT_TRUE(fixture.Records().Session() && fixture.Records().Session()->inputs.empty());
			EXPECT_TRUE(fixture.Records().Backup());
			EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
				fixture.Bridge().CompletePreClose(*token).status);
			return true;
		});
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, result.status);
	EXPECT_TRUE(result.mutatedDurableState);
	EXPECT_EQ(1, decisions);
	EXPECT_EQ(calls + 1, fixture.ChangeReads());
	EXPECT_EQ(1, fixture.CaptureCalls());
	EXPECT_EQ(1, fixture.Records().BackupSaveCalls());
	EXPECT_EQ(2, fixture.Records().SessionSaveCalls());
	EXPECT_EQ(2, fixture.Records().BackupDeleteCalls());
	EXPECT_FALSE(fixture.Records().Backup());
}

TEST(EditorWorkingCopyLifecycleBridge, CleanupDecisionPreservesUnpublishedBackupOnDeclineFailureOrNewerGeneration)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	enum class Decision { Decline, FailAgain, NewBackup, NewEdit, Conflict, Throw };
	for (const auto decision : { Decision::Decline, Decision::FailAgain, Decision::NewBackup,
		Decision::NewEdit, Decision::Conflict, Decision::Throw }) {
		SCOPED_TRACE(static_cast<int>(decision));
		Fixture fixture;
		ASSERT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(0).status);
		const auto token = fixture.Bridge().PrepareForClose(0);
		ASSERT_TRUE(token);
		ASSERT_TRUE(fixture.Records().Backup());
		const auto previous = fixture.Records().Backup();
		fixture.Changes().Clear();
		fixture.FailNextDeletes(2);
		if (decision == Decision::Conflict) fixture.AdvanceGeneration();
		int decisions = 0;
		const auto result = fixture.Bridge().CompletePreClose(*token, [&] {
			++decisions;
			if (decision == Decision::Throw) throw std::runtime_error("failed to request a decision");
			if (decision == Decision::NewBackup) fixture.AdvanceGeneration();
			if (decision == Decision::NewEdit) {
				fixture.Changes().Change(4);
				EXPECT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(1).status);
			}
			return decision != Decision::Decline;
		});
		const bool conflict = decision == Decision::Conflict;
		EXPECT_EQ(conflict || decision == Decision::NewBackup || decision == Decision::NewEdit
			? Status::Conflict : Status::Failed, result.status);
		EXPECT_EQ(!conflict, result.mutatedDurableState);
		EXPECT_EQ(conflict ? 0 : 1, decisions);
		EXPECT_EQ(conflict ? 0 : decision == Decision::FailAgain ? 2 : 1, fixture.Records().BackupDeleteCalls());
		EXPECT_EQ(1, fixture.CaptureCalls());
		ASSERT_TRUE(fixture.Records().Backup());
		const bool newerGeneration = conflict || decision == Decision::NewBackup;
		EXPECT_EQ(previous->generation + (newerGeneration ? 1 : 0), fixture.Records().Backup()->generation);
		ASSERT_TRUE(fixture.Records().Session());
		EXPECT_EQ(!conflict, fixture.Records().Session()->inputs.empty());
	}
}

TEST(EditorWorkingCopyLifecycleBridge, SaveDuringDebounceRetiresOnlyThePublishedPredecessor)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	for (const bool decline : { false, true }) {
		Fixture fixture;
		ASSERT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(0).status);
		ASSERT_EQ(Status::Succeeded, fixture.Bridge().Flush(11).status);
		ASSERT_TRUE(fixture.Records().Backup());
		ASSERT_EQ(3u, fixture.Records().Backup()->contentVersion);
		fixture.Changes().Change(4);
		const auto unannounced = fixture.Bridge().CaptureCurrentCompletionToken();
		ASSERT_TRUE(unannounced);
		EXPECT_EQ(Status::Conflict, fixture.Bridge().CompleteCurrentSave(*unannounced).status);
		ASSERT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(12).status);
		const auto token = fixture.Bridge().CaptureCurrentCompletionToken();
		ASSERT_TRUE(token);
		fixture.FailNextDeletes(1);
		int decisions = 0;
		const auto result = fixture.Bridge().CompleteCurrentSave(*token,
			EEditorWorkingCopySaveCompletionMode::PreserveIdentity, [&] { ++decisions; return !decline; });
		EXPECT_EQ(decline ? Status::Failed : Status::Succeeded, result.status);
		EXPECT_EQ(1, decisions);
		EXPECT_EQ(Status::NotApplicable, fixture.Bridge().Flush(100, true).status);
		EXPECT_EQ(1, fixture.CaptureCalls());
		EXPECT_EQ(decline ? 1 : 2, fixture.Records().BackupDeleteCalls());
		EXPECT_EQ(decline, static_cast<bool>(fixture.Records().Backup()));
		EXPECT_EQ(!decline, fixture.Bridge().PrepareForClose(101).has_value());
		fixture.Changes().Change(5);
		ASSERT_EQ(Status::Deferred, fixture.Bridge().NotifyCurrentChanged(102).status);
		fixture.SupplyVersion(5);
		EXPECT_TRUE(fixture.Bridge().PrepareForClose(103));
	}
}

TEST(EditorWorkingCopyLifecycleBridge, DelegatesTheExplicitShutdownSequence)
{
	Fixture fixture;
	EXPECT_EQ(EEditorWorkingCopyShutdownState::Running, fixture.Bridge().ShutdownState());
	fixture.Bridge().BeginShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::BeforeShutdown, fixture.Bridge().ShutdownState());
	fixture.Bridge().WillShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::WillShutdown, fixture.Bridge().ShutdownState());
	fixture.Bridge().Stop();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::Stopped, fixture.Bridge().ShutdownState());
}

} // namespace
} // namespace workbench::editor::persistence
