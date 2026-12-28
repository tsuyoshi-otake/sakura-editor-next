/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib */
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/editor/persistence/EditorWorkingCopyLifecycle.h"
#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace workbench::editor::persistence {
namespace {

WorkingCopyPersistenceScope Scope(std::string profile = "profile.test")
{
	return { std::move(profile), "workspace.test" };
}

WorkingCopyPersistenceIdentity UntitledIdentity(std::string opaqueId = "untitled.test")
{
	return { "workbench.editor.text", std::nullopt, std::move(opaqueId) };
}

WorkingCopyPersistenceIdentity FileIdentity(std::string resource = "file:///c%3A/test/new.txt")
{
	return { "workbench.editor.text", std::move(resource), std::nullopt };
}

EditorWorkingCopyPersistenceSnapshot Snapshot(
	std::uint64_t version = 1, bool dirty = true,
	WorkingCopyPersistenceIdentity identity = UntitledIdentity())
{
	return { std::move(identity), "input.test", std::string(kWorkingCopyTextInputTypeId),
		version, dirty, EWorkingCopyTextEncoding::Utf8, EWorkingCopyEol::Lf, "text" };
}

EditorWorkingCopyCleanEvent Clean(
	std::uint64_t version = 1, WorkingCopyPersistenceIdentity identity = UntitledIdentity())
{
	return { std::move(identity), version };
}

class MemoryStore final : public IWorkingCopyBackupStore, public IEditorSessionStore {
	std::shared_ptr<const WorkingCopyBackup> m_backup;
	std::shared_ptr<const EditorSessionManifest> m_session;
	std::string lastBackupOperation;
	int backupSaveCalls = 0;
	bool m_throwBeforeSessionSave = false;
	bool m_failSessionSaves = false;
	bool m_failNextDelete = false;
	std::function<void()> m_onBackupSave;
	std::function<void()> m_onBackupDelete;
	std::optional<WorkingCopyPersistenceIdentity> m_lastDeletedIdentity;
	int backupLoadCalls = 0;
	int sessionLoadCalls = 0;
	int backupDeleteCalls = 0;
	int sessionSaveCalls = 0;

public:
	[[nodiscard]] const auto& Backup() const { return m_backup; }
	[[nodiscard]] const auto& Session() const { return m_session; }
	void Seed(const WorkingCopyBackup& record, const EditorSessionManifest& manifest)
	{
		m_backup = std::make_shared<const WorkingCopyBackup>(record);
		m_session = std::make_shared<const EditorSessionManifest>(manifest);
	}
	void OverrideActiveInput(std::optional<std::string> active)
	{
		ASSERT_TRUE(m_session);
		m_session = std::make_shared<const EditorSessionManifest>(m_session->scope, m_session->generation,
			m_session->logicalGroupId, std::move(active), m_session->inputs);
	}
	void CorruptChecksum()
	{
		ASSERT_TRUE(m_backup);
		m_backup = std::make_shared<const WorkingCopyBackup>(m_backup->scope, m_backup->identity,
			m_backup->generation, m_backup->contentVersion, "0000000000000000", m_backup->encoding,
			m_backup->eol, m_backup->dirty, m_backup->content);
	}
	void FailSessionSaves(bool fail) noexcept { m_failSessionSaves = fail; }
	void FailNextBackupDelete() noexcept { m_failNextDelete = true; }
	void AfterNextBackupSave(std::function<void()> callback) { m_onBackupSave = std::move(callback); }
	void AfterNextBackupDelete(std::function<void()> callback) { m_onBackupDelete = std::move(callback); }
	void ThrowBeforeNextSessionSave() noexcept { m_throwBeforeSessionSave = true; }
	[[nodiscard]] const auto& LastDeletedIdentity() const noexcept { return m_lastDeletedIdentity; }
	[[nodiscard]] const std::string& LastBackupOperation() const { return lastBackupOperation; }
	[[nodiscard]] int BackupSaveCalls() const { return backupSaveCalls; }
	[[nodiscard]] int BackupLoadCalls() const noexcept { return backupLoadCalls; }
	[[nodiscard]] int SessionLoadCalls() const noexcept { return sessionLoadCalls; }
	[[nodiscard]] int BackupDeleteCalls() const noexcept { return backupDeleteCalls; }
	[[nodiscard]] int SessionSaveCalls() const noexcept { return sessionSaveCalls; }

	WorkingCopyBackupLoadResult Load(
		const WorkingCopyPersistenceScope& scope,
		const WorkingCopyPersistenceIdentity& identity) override
	{
		++backupLoadCalls;
		if (!m_backup || m_backup->scope != scope || m_backup->identity != identity) {
			return { EWorkingCopyPersistenceLoadStatus::NotFound };
		}
		return { EWorkingCopyPersistenceLoadStatus::Loaded, m_backup };
	}

	WorkingCopyPersistenceWriteResult Save(
		const WorkingCopyBackup& value,
		std::optional<std::uint64_t> expected,
		const std::string& operationId) override
	{
		lastBackupOperation = operationId;
		++backupSaveCalls;
		if ((m_backup && (!expected || *expected != m_backup->generation)) || (!m_backup && expected)) {
			return { EWorkingCopyPersistenceWriteStatus::Conflict, m_backup ? m_backup->generation : 0 };
		}
		m_backup = std::make_shared<const WorkingCopyBackup>(value);
		if (auto callback = std::exchange(m_onBackupSave, {})) callback();
		return { EWorkingCopyPersistenceWriteStatus::Persisted, value.generation };
	}

	WorkingCopyPersistenceWriteResult Delete(
		const WorkingCopyPersistenceScope& scope,
		const WorkingCopyPersistenceIdentity& identity,
		std::uint64_t expected,
		const std::string&) override
	{
		++backupDeleteCalls;
		m_lastDeletedIdentity = identity;
		if (std::exchange(m_failNextDelete, false)) {
			return { EWorkingCopyPersistenceWriteStatus::Failed, m_backup ? m_backup->generation : 0 };
		}
		if (!m_backup || m_backup->scope != scope || m_backup->identity != identity || m_backup->generation != expected) {
			return { EWorkingCopyPersistenceWriteStatus::Conflict, m_backup ? m_backup->generation : 0 };
		}
		m_backup.reset();
		if (auto callback = std::exchange(m_onBackupDelete, {})) callback();
		return { EWorkingCopyPersistenceWriteStatus::Deleted, expected };
	}

	EditorSessionLoadResult Load(const WorkingCopyPersistenceScope& scope) override
	{
		++sessionLoadCalls;
		if (!m_session || m_session->scope != scope) return { EWorkingCopyPersistenceLoadStatus::NotFound };
		return { EWorkingCopyPersistenceLoadStatus::Loaded, m_session };
	}

	WorkingCopyPersistenceWriteResult Save(
		const EditorSessionManifest& value,
		std::optional<std::uint64_t> expected,
		const std::string&) override
	{
		++sessionSaveCalls;
		if (m_failSessionSaves) {
			return { EWorkingCopyPersistenceWriteStatus::Failed, m_session ? m_session->generation : 0 };
		}
		if ((m_session && (!expected || *expected != m_session->generation)) || (!m_session && expected)) {
			return { EWorkingCopyPersistenceWriteStatus::Conflict, m_session ? m_session->generation : 0 };
		}
		if (std::exchange(m_throwBeforeSessionSave, false)) throw 17;
		m_session = std::make_shared<const EditorSessionManifest>(value);
		return { EWorkingCopyPersistenceWriteStatus::Persisted, value.generation };
	}

	WorkingCopyPersistenceWriteResult Delete(
		const WorkingCopyPersistenceScope&, std::uint64_t, const std::string&) override
	{
		return { EWorkingCopyPersistenceWriteStatus::Deleted, 0 };
	}
};

class Source final : public IEditorWorkingCopySnapshotSource {
public:
	void Supply(const EditorWorkingCopyPersistenceSnapshot& snapshot)
	{
		m_current = std::make_shared<const EditorWorkingCopyPersistenceSnapshot>(snapshot);
	}
	int CaptureCalls() const noexcept { return m_captureCalls; }
	void OnNextCapture(std::function<void()> action) { m_nextCapture = std::move(action); }

	EditorWorkingCopySnapshotResult Capture() override
	{
		++m_captureCalls;
		if (auto action = std::exchange(m_nextCapture, {})) action();
		return { EEditorWorkingCopySnapshotStatus::Captured, m_current };
	}

private:
	std::shared_ptr<const EditorWorkingCopyPersistenceSnapshot> m_current =
		std::make_shared<const EditorWorkingCopyPersistenceSnapshot>(Snapshot());
	int m_captureCalls = 0;
	std::function<void()> m_nextCapture;
};

class Applier final : public IEditorWorkingCopyRecoveryApplier {
	std::function<void()> m_onAbort;
	int m_prepared = 0;
	int m_aborted = 0;
	int m_committed = 0;
	EEditorWorkingCopyRecoveryCommitStatus commitStatus = EEditorWorkingCopyRecoveryCommitStatus::Committed;
	std::vector<std::string>* order = nullptr;
	std::function<void()> m_onPrepare;
	bool m_throwOnPrepare = false;

public:
	void OnAbort(std::function<void()> callback) { m_onAbort = std::move(callback); }
	[[nodiscard]] int Prepared() const noexcept { return m_prepared; }
	[[nodiscard]] int Aborted() const noexcept { return m_aborted; }
	[[nodiscard]] int Committed() const noexcept { return m_committed; }
	void ThrowOnNextPrepare() noexcept { m_throwOnPrepare = true; }
	void OnNextPrepare(std::function<void()> callback) { m_onPrepare = std::move(callback); }
	void RecordInto(std::vector<std::string>& events) noexcept { order = &events; }
	void ChangeTargetBeforeCommit() noexcept { commitStatus = EEditorWorkingCopyRecoveryCommitStatus::TargetChanged; }

	EditorWorkingCopyRecoveryPrepareResult Prepare(const EditorWorkingCopyRecoveryRequest&) override
	{
		++m_prepared;
		if (order) order->push_back("prepare");
		if (auto callback = std::exchange(m_onPrepare, {})) callback();
		if (std::exchange(m_throwOnPrepare, false)) throw std::runtime_error("prepare");
		return { EEditorWorkingCopyRecoveryStatus::Prepared, EditorDocumentIdentity::FromOpaque("core.recovered") };
	}

	void AbortPrepared() noexcept override
	{
		++m_aborted;
		if (order) order->push_back("abort");
		if (m_onAbort) m_onAbort();
	}

	EEditorWorkingCopyRecoveryCommitStatus Commit(const EditorWorkingCopyRecoveryRequest&) noexcept override
	{
		++m_committed;
		if (order) order->push_back("commit");
		return commitStatus;
	}
};

class Adopter final : public IEditorWorkingCopyRecoveredInputAdopter {
	std::function<void()> m_onAdopt;

	int calls = 0;
	int rollbacks = 0;
	bool accepted = true;
	bool rollbackAccepted = true;
	bool throwOnAdopt = false;
	std::vector<std::string>* order = nullptr;

public:
	void OnAdopt(std::function<void()> callback) { m_onAdopt = std::move(callback); }
	void RecordInto(std::vector<std::string>& events) noexcept { order = &events; }
	void ThrowOnNextAdopt() noexcept { throwOnAdopt = true; }
	void RejectNextAdoption() noexcept { accepted = false; }
	void RejectRollback() noexcept { rollbackAccepted = false; }
	[[nodiscard]] int Calls() const noexcept { return calls; }
	[[nodiscard]] int Rollbacks() const noexcept { return rollbacks; }

	bool AdoptInactive(const EditorSessionInputDescriptor&, const EditorDocumentIdentity&, std::uint64_t) override
	{
		++calls;
		if (order) order->push_back("adopt");
		if (std::exchange(throwOnAdopt, false)) throw std::runtime_error("adopt");
		if (m_onAdopt) m_onAdopt();
		return std::exchange(accepted, true);
	}

	bool RollbackInactive(const EditorSessionInputDescriptor&, const EditorDocumentIdentity&,
		std::uint64_t) noexcept override
	{
		++rollbacks;
		if (order) order->push_back("rollback");
		return rollbackAccepted;
	}
};

EditorWorkingCopyLifecycle Make(MemoryStore& store, Source& source, Applier& applier, Adopter& adopter)
{
	return EditorWorkingCopyLifecycle(store, store, source, applier, adopter,
		{ .debounceTicks = 10, .maximumAgeTicks = 30 });
}

void PublishDirty(EditorWorkingCopyLifecycle& lifecycle, Source& source,
	const WorkingCopyPersistenceScope& scope, const EditorWorkingCopyPersistenceSnapshot& snapshot)
{
	source.Supply(snapshot);
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(scope, snapshot.identity, snapshot.contentVersion, 0).status);
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(scope, 0, true).status);
}

TEST(EditorWorkingCopyLifecycle, RestoreSuppressionNeverLoadsOrApplies)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Suppressed,
		lifecycle.Restore({ Scope(), true, true }).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Suppressed,
		lifecycle.Restore({ Scope(), true, false, true }).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Suppressed,
		lifecycle.Restore({ Scope(), true, false, false, true }).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.Restore({ Scope(), false }).status);
	EXPECT_EQ(0, store.SessionLoadCalls());
	EXPECT_EQ(0, store.BackupLoadCalls());
	EXPECT_EQ(0, applier.Prepared());
}

TEST(EditorWorkingCopyLifecycle, ChangeBoundaryIsLightweightAndDebounceCoalescesLatestVersion)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto first = Snapshot(1);
	const auto second = Snapshot(2);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), first.identity, 1, 0).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), second.identity, 2, 5).status);
	EXPECT_EQ(0, source.CaptureCalls());
	source.Supply(second);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred, lifecycle.Flush(Scope(), 14).status);
	EXPECT_EQ(0, source.CaptureCalls());
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(Scope(), 15).status);
	EXPECT_EQ(1, source.CaptureCalls());
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(2U, store.Backup()->contentVersion);
	EXPECT_EQ(1, store.SessionSaveCalls());
	ASSERT_TRUE(store.Session());
	EXPECT_EQ(std::optional<std::string>("input.test"), store.Session()->activeInputId);
}

TEST(EditorWorkingCopyLifecycle, ThrowingCaptureDefersReentryAndReleasesItsReservationForAForcedFlush)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	using Reason = EEditorWorkingCopyLifecycleReason;
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto snapshot = Snapshot(3);
	source.Supply(snapshot);
	ASSERT_EQ(Status::Deferred, lifecycle.NotifyChanged(Scope(), snapshot.identity, 3, 0).status);
	source.OnNextCapture([&] {
		const auto nested = lifecycle.Flush(Scope(), 10, true);
		EXPECT_EQ(Status::Deferred, nested.status);
		EXPECT_EQ(Reason::OperationInFlight, nested.reason);
		throw 23;
	});
	const auto failed = lifecycle.Flush(Scope(), 10);
	EXPECT_EQ(Status::Failed, failed.status);
	EXPECT_EQ(Reason::InvalidSnapshot, failed.reason);
	EXPECT_FALSE(failed.mutatedDurableState);
	EXPECT_EQ(Status::Failed, lifecycle.Flush(Scope(), 11).status);
	EXPECT_EQ(1, source.CaptureCalls());
	EXPECT_EQ(0, store.BackupSaveCalls());
	ASSERT_EQ(Status::Succeeded, lifecycle.Flush(Scope(), 12, true).status);
	EXPECT_EQ(2, source.CaptureCalls());
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(3U, store.Backup()->contentVersion);
	EXPECT_EQ(1, store.BackupSaveCalls());
	EXPECT_EQ(1, store.SessionSaveCalls());
}

TEST(EditorWorkingCopyLifecycle, RestartDoesNotReuseADurableBackupOperationId)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	{
		auto first = Make(store, source, applier, adopter);
		PublishDirty(first, source, Scope(), Snapshot(1));
	}
	const auto original = store.LastBackupOperation();
	ASSERT_FALSE(original.empty());
	auto second = Make(store, source, applier, adopter);
	PublishDirty(second, source, Scope(), Snapshot(2));
	ASSERT_FALSE(store.LastBackupOperation().empty());
	EXPECT_NE(original, store.LastBackupOperation());
}

TEST(EditorWorkingCopyLifecycle, FailedWriteDoesNotRecaptureOnEveryTimerTick)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	using Status = EEditorWorkingCopyLifecycleStatus;
	const auto first = Snapshot(1);
	source.Supply(first);
	store.FailSessionSaves(true);
	ASSERT_EQ(Status::Deferred, lifecycle.NotifyChanged(Scope(), first.identity, 1, 0).status);
	ASSERT_EQ(Status::Failed, lifecycle.Flush(Scope(), 10).status);
	for (int tick = 11; tick <= 100; ++tick) {
		const auto result = lifecycle.Flush(Scope(), tick);
		ASSERT_EQ(Status::Failed, result.status);
		EXPECT_FALSE(result.mutatedDurableState);
	}
	EXPECT_EQ(1, source.CaptureCalls());
	EXPECT_EQ(1, store.BackupSaveCalls());
	EXPECT_EQ(1, store.SessionSaveCalls());
	source.Supply(Snapshot(2));
	ASSERT_EQ(Status::Deferred, lifecycle.NotifyChanged(Scope(), first.identity, 2, 101).status);
	EXPECT_EQ(Status::Deferred, lifecycle.Flush(Scope(), 102).status);
	EXPECT_EQ(Status::Failed, lifecycle.Flush(Scope(), 111).status);
	store.FailSessionSaves(false);
	EXPECT_EQ(Status::Succeeded, lifecycle.Flush(Scope(), 112, true).status);
	EXPECT_EQ(3, source.CaptureCalls());
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(2u, store.Backup()->contentVersion);
}

TEST(EditorWorkingCopyLifecycle, RetainsAcknowledgedBackupWhenSessionPublicationThrows)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto fence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(fence);
	ASSERT_EQ(Status::Deferred, lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 1, 0).status);
	store.ThrowBeforeNextSessionSave();
	const auto failed = lifecycle.Flush(Scope(), 10);
	EXPECT_EQ(Status::Failed, failed.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::StoreFailed, failed.reason);
	EXPECT_TRUE(failed.mutatedDurableState);
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(1U, store.Backup()->generation);
	EXPECT_FALSE(store.Session());
	EXPECT_EQ(fence, lifecycle.CaptureCompletionFence(Scope()));

	const auto idle = lifecycle.Flush(Scope(), 50);
	EXPECT_EQ(Status::Failed, idle.status);
	EXPECT_FALSE(idle.mutatedDurableState);
	EXPECT_EQ(1, source.CaptureCalls());
	EXPECT_EQ(1, store.BackupSaveCalls());
	EXPECT_EQ(1, store.SessionSaveCalls());

	ASSERT_EQ(Status::Succeeded, lifecycle.Flush(Scope(), 51, true).status);
	ASSERT_TRUE(store.Backup());
	ASSERT_TRUE(store.Session());
	ASSERT_EQ(1U, store.Session()->inputs.size());
	EXPECT_EQ(2U, store.Backup()->generation);
	EXPECT_EQ(store.Backup()->generation, store.Session()->inputs.front().backupGeneration);
	EXPECT_EQ(*fence + 1, lifecycle.CaptureCompletionFence(Scope()));
	EXPECT_EQ(2, source.CaptureCalls());
}

TEST(EditorWorkingCopyLifecycle, MaximumAgeForcesProgressDespiteContinuedEdits)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto identity = UntitledIdentity();
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), identity, 1, 0).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), identity, 2, 25).status);
	source.Supply(Snapshot(2));
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(Scope(), 30).status);
}

TEST(EditorWorkingCopyLifecycle, RestoreAdoptsInactiveBeforeNoThrowNativeCommit)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot(3));

	Source restoreSource;
	Applier restoreApplier;
	Adopter restoreAdopter;
	std::vector<std::string> order;
	restoreApplier.RecordInto(order);
	restoreAdopter.RecordInto(order);
	auto lifecycle = Make(store, restoreSource, restoreApplier, restoreAdopter);
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, result.status);
	EXPECT_EQ(std::optional<std::string>("input.test"), result.RestoredInputId());
	EXPECT_EQ(std::optional<std::string>("input.test"), result.EffectiveActiveInputId());
	EXPECT_EQ((std::vector<std::string>{ "prepare", "adopt", "commit" }), order);
	EXPECT_EQ(1, restoreApplier.Committed());
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::NotApplicable,
		lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 3, 10).status);
}

TEST(EditorWorkingCopyLifecycle, AdoptionFailureNeverCommitsPreparedNativeDocument)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());
	Applier restoreApplier;
	Adopter rejected;
	rejected.RejectNextAdoption();
	auto lifecycle = Make(store, source, restoreApplier, rejected);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed,
		lifecycle.Restore({ Scope(), true }).status);
	EXPECT_EQ(1, rejected.Calls());
	EXPECT_EQ(0, restoreApplier.Committed());
	EXPECT_EQ(1, restoreApplier.Aborted());
}

TEST(EditorWorkingCopyLifecycle, LegacySingletonWithoutActiveInputMigratesItsEffectivePlacementOnly)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());
	ASSERT_TRUE(store.Session());
	store.OverrideActiveInput(std::nullopt);

	Applier restoreApplier;
	Adopter restoreAdopter;
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, result.status);
	EXPECT_EQ(std::optional<std::string>("input.test"), result.RestoredInputId());
	EXPECT_EQ(std::optional<std::string>("input.test"), result.EffectiveActiveInputId());
	ASSERT_TRUE(store.Session());
	EXPECT_FALSE(store.Session()->activeInputId);
}

TEST(EditorWorkingCopyLifecycle, RestoreRejectsAStoredActiveInputThatIsNotTheRecoveredInput)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());
	ASSERT_TRUE(store.Session());
	store.OverrideActiveInput("input.other");

	Applier restoreApplier;
	Adopter restoreAdopter;
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, result.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::InvalidStoredRecord, result.reason);
	EXPECT_EQ(0, restoreApplier.Prepared());
}

TEST(EditorWorkingCopyLifecycle, StoppedAfterPrepareAbortsStagedNativeRecovery)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());

	Applier restoreApplier;
	Adopter restoreAdopter;
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	restoreApplier.OnNextPrepare([&] { lifecycle.Stop(); });
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Stopped, result.status);
	EXPECT_EQ(1, restoreApplier.Prepared());
	EXPECT_EQ(1, restoreApplier.Aborted());
	EXPECT_EQ(0, restoreApplier.Committed());
	EXPECT_EQ(0, restoreAdopter.Calls());
}

TEST(EditorWorkingCopyLifecycle, ThrowingAdoptionAbortsAndDoesNotLeaveRestoreInFlight)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());

	Applier restoreApplier;
	Adopter restoreAdopter;
	restoreAdopter.ThrowOnNextAdopt();
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	const auto first = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, first.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::CoreAdoptionFailed, first.reason);
	EXPECT_EQ(1, restoreApplier.Aborted());

	const auto retry = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, retry.status);
	EXPECT_EQ(2, restoreApplier.Prepared());
	EXPECT_EQ(1, restoreApplier.Aborted());
	EXPECT_EQ(1, restoreApplier.Committed());
}

TEST(EditorWorkingCopyLifecycle, DefersReentryUntilAbortAndReportsStoppedRollbackFailure)
{
	using Status = EEditorWorkingCopyLifecycleStatus;
	using Reason = EEditorWorkingCopyLifecycleReason;
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());

	auto lifecycle = Make(store, source, applier, adopter);
	applier.ThrowOnNextPrepare();
	EXPECT_EQ(Reason::ApplierFailed, lifecycle.Restore({ Scope(), true }).reason);
	EXPECT_EQ(0, applier.Aborted());
	adopter.RejectNextAdoption();
	std::optional<EditorWorkingCopyLifecycleResult> nested;
	applier.OnAbort([&] {
		if (applier.Aborted() == 1) nested.emplace(lifecycle.Restore({ Scope(), true }));
	});
	EXPECT_EQ(Reason::CoreAdoptionFailed, lifecycle.Restore({ Scope(), true }).reason);
	ASSERT_TRUE(nested);
	EXPECT_EQ(Status::Deferred, nested->status);
	EXPECT_EQ(Reason::OperationInFlight, nested->reason);
	EXPECT_EQ(1, applier.Aborted());

	adopter.RejectRollback();
	adopter.OnAdopt([&] { lifecycle.Stop(); });
	const auto incomplete = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(Status::Failed, incomplete.status);
	EXPECT_EQ(Reason::CoreRollbackFailed, incomplete.reason);
	EXPECT_FALSE(incomplete.RestoredInputId());
	EXPECT_EQ(1, adopter.Rollbacks());
	EXPECT_EQ(2, applier.Aborted());
	EXPECT_EQ(0, applier.Committed());
	EXPECT_EQ(EEditorWorkingCopyShutdownState::Stopped, lifecycle.ShutdownState());
	EXPECT_EQ(Status::Stopped, lifecycle.Restore({ Scope(), true }).status);
	EXPECT_TRUE(store.Backup());
	EXPECT_TRUE(store.Session());
}

TEST(EditorWorkingCopyLifecycle, ChangedNativeTargetCompensatesInactiveCoreAdoption)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());

	Applier restoreApplier;
	restoreApplier.ChangeTargetBeforeCommit();
	Adopter restoreAdopter;
	std::vector<std::string> order;
	restoreApplier.RecordInto(order);
	restoreAdopter.RecordInto(order);
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, result.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::ApplierFailed, result.reason);
	EXPECT_EQ((std::vector<std::string>{ "prepare", "adopt", "commit", "rollback" }), order);
	EXPECT_EQ(1, restoreAdopter.Rollbacks());
}

TEST(EditorWorkingCopyLifecycle, FailedCompensationIsExplicitlyTerminal)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());

	Applier restoreApplier;
	restoreApplier.ChangeTargetBeforeCommit();
	Adopter restoreAdopter;
	restoreAdopter.RejectRollback();
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	const auto result = lifecycle.Restore({ Scope(), true });
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, result.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::CoreRollbackFailed, result.reason);
	EXPECT_EQ(1, restoreAdopter.Rollbacks());
}

TEST(EditorWorkingCopyLifecycle, CorruptBackupNeverInvokesRecoveryApplier)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto publisher = Make(store, source, applier, adopter);
	PublishDirty(publisher, source, Scope(), Snapshot());
	ASSERT_TRUE(store.Backup());
	store.CorruptChecksum();
	Applier restoreApplier;
	Adopter restoreAdopter;
	auto lifecycle = Make(store, source, restoreApplier, restoreAdopter);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed,
		lifecycle.Restore({ Scope(), true }).status);
	EXPECT_EQ(0, restoreApplier.Prepared());
	EXPECT_EQ(0, restoreAdopter.Calls());
}

TEST(EditorWorkingCopyLifecycle, SaveAsUnpublishesSessionBeforeDeletingOldIdentity)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto oldIdentity = UntitledIdentity();
	PublishDirty(lifecycle, source, Scope(), Snapshot(1, true, oldIdentity));
	bool sessionWasEmptyAtDelete = false;
	store.AfterNextBackupDelete([&] {
		sessionWasEmptyAtDelete = store.Session() && store.Session()->inputs.empty();
	});
	const auto clean = Clean(1, FileIdentity());
	const auto fence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(fence);
	const auto result = lifecycle.OnSavedOrClosed(Scope(), clean, *fence, true);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, result.status);
	EXPECT_TRUE(result.mutatedDurableState);
	EXPECT_TRUE(sessionWasEmptyAtDelete);
	ASSERT_TRUE(store.LastDeletedIdentity());
	EXPECT_EQ(oldIdentity, *store.LastDeletedIdentity());
	EXPECT_FALSE(store.Backup());
	ASSERT_TRUE(store.Session());
	EXPECT_TRUE(store.Session()->inputs.empty());
}

TEST(EditorWorkingCopyLifecycle, FailedSessionUnpublishRetainsRecoverableBackupAndReference)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	PublishDirty(lifecycle, source, Scope(), Snapshot());
	store.FailSessionSaves(true);
	const auto fence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(fence);
	const auto result = lifecycle.OnSavedOrClosed(Scope(), Clean(), *fence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, result.status);
	EXPECT_FALSE(result.mutatedDurableState);
	EXPECT_TRUE(store.Backup());
	ASSERT_TRUE(store.Session());
	EXPECT_EQ(1U, store.Session()->inputs.size());
	EXPECT_EQ(0, store.BackupDeleteCalls());
}

TEST(EditorWorkingCopyLifecycle, FailedBackupDeleteLeavesOnlyAnUnreferencedRetryableBackup)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	PublishDirty(lifecycle, source, Scope(), Snapshot());
	store.FailNextBackupDelete();
	const auto fence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(fence);
	const auto first = lifecycle.OnSavedOrClosed(Scope(), Clean(), *fence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Failed, first.status);
	EXPECT_TRUE(first.mutatedDurableState);
	EXPECT_TRUE(store.Backup());
	ASSERT_TRUE(store.Session());
	EXPECT_TRUE(store.Session()->inputs.empty());
	const auto retry = lifecycle.OnSavedOrClosed(Scope(), Clean(), *fence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, retry.status);
	EXPECT_FALSE(store.Backup());
}

TEST(EditorWorkingCopyLifecycle, ReentrantNewerChangeSurvivesOlderBackupPublication)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto identity = UntitledIdentity();
	source.Supply(Snapshot(1));
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), identity, 1, 0).status);
	std::optional<EditorWorkingCopyLifecycleResult> reentrant;
	store.AfterNextBackupSave([&] {
		source.Supply(Snapshot(2));
		reentrant.emplace(lifecycle.NotifyChanged(Scope(), identity, 2, 20));
	});
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(Scope(), 0, true).status);
	ASSERT_TRUE(reentrant);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred, reentrant->status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::OperationInFlight, reentrant->reason);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(Scope(), 20, true).status);
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(2U, store.Backup()->contentVersion);
	EXPECT_EQ(2, store.BackupSaveCalls());
}

TEST(EditorWorkingCopyLifecycle, StopDuringBackupSavePreventsSessionPublication)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	ASSERT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 1, 0).status);
	store.AfterNextBackupSave([&] { lifecycle.Stop(); });
	const auto result = lifecycle.Flush(Scope(), 0, true);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Stopped, result.status);
	EXPECT_TRUE(result.mutatedDurableState);
	EXPECT_TRUE(store.Backup());
	EXPECT_EQ(0, store.SessionSaveCalls());
}

TEST(EditorWorkingCopyLifecycle, IdentityScopeAndVersionMismatchesAreExplicitConflicts)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	const auto identity = UntitledIdentity();
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), identity, 3, 0).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		lifecycle.NotifyChanged(Scope(), FileIdentity(), 4, 1).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		lifecycle.NotifyChanged(Scope("other.profile"), identity, 4, 1).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		lifecycle.NotifyChanged(Scope(), identity, 2, 1).status);
	source.Supply(Snapshot(3));
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded, lifecycle.Flush(Scope(), 1, true).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::NotApplicable,
		lifecycle.NotifyChanged(Scope(), identity, 3, 2).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict,
		lifecycle.NotifyChanged(Scope(), identity, 2, 2).status);
}

TEST(EditorWorkingCopyLifecycle, MultiInputSessionIsExplicitlyUnsupportedAndPreserved)
{
	MemoryStore store;
	const auto backup = Snapshot();
	const WorkingCopyBackup persisted{ Scope(), backup.identity, 1, 1,
		CWorkingCopyPersistenceCodec::ComputeContentChecksum(backup.content), backup.encoding,
		backup.eol, true, backup.content };
	EditorSessionInputDescriptor first{ "input.one", std::string(kWorkingCopyTextInputTypeId),
		backup.identity, 1, {}, 1 };
	const EditorSessionInputDescriptor second{ "input.two", first.inputTypeId,
		first.workingCopyIdentity, first.stateVersion, first.state, first.backupGeneration };
	store.Seed(persisted, EditorSessionManifest{ Scope(), 1, "workbench.editorGroup.primary",
		std::nullopt, { first, second } });
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Unsupported,
		lifecycle.Restore({ Scope(), true }).status);
	EXPECT_EQ(0, applier.Prepared());
	EXPECT_EQ(0, store.BackupDeleteCalls());
}

TEST(EditorWorkingCopyLifecycle, ShutdownTransitionsAreMonotonicAndStoppedIsTerminal)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred,
		lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 1, 0).status);
	lifecycle.WillShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::Running, lifecycle.ShutdownState());
	lifecycle.BeginShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::BeforeShutdown, lifecycle.ShutdownState());
	const auto duringShutdown = lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 2, 1);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Deferred, duringShutdown.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::ShutdownInProgress, duringShutdown.reason);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Suppressed,
		lifecycle.Restore({ Scope(), true }).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Succeeded,
		lifecycle.Flush(Scope(), 1, true).status);
	lifecycle.WillShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::WillShutdown, lifecycle.ShutdownState());
	lifecycle.BeginShutdown();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::WillShutdown, lifecycle.ShutdownState());
	lifecycle.Stop();
	EXPECT_EQ(EEditorWorkingCopyShutdownState::Stopped, lifecycle.ShutdownState());
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Stopped,
		lifecycle.NotifyChanged(Scope(), UntitledIdentity(), 2, 2).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Stopped,
		lifecycle.Flush(Scope(), 2, true).status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Stopped,
		lifecycle.OnSavedOrClosed(Scope(), Clean(2), 1).status);
}

TEST(EditorWorkingCopyLifecycle, StaleCompletionFencePreservesNewerBackupAndSessionPublication)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	PublishDirty(lifecycle, source, Scope(), Snapshot(1));
	const auto oldFence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(oldFence);

	PublishDirty(lifecycle, source, Scope(), Snapshot(2));
	const auto result = lifecycle.OnSavedOrClosed(Scope(), Clean(1), *oldFence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict, result.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::StaleSnapshot, result.reason);
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(2U, store.Backup()->contentVersion);
	ASSERT_TRUE(store.Session());
	ASSERT_EQ(1U, store.Session()->inputs.size());
	EXPECT_EQ(2U, *store.Session()->inputs.front().backupGeneration);
	EXPECT_EQ(0, store.BackupDeleteCalls());
}

TEST(EditorWorkingCopyLifecycle, CompletionNeverCleansAStoreGenerationReplacedAfterItsFence)
{
	MemoryStore store;
	Source source;
	Applier applier;
	Adopter adopter;
	auto lifecycle = Make(store, source, applier, adopter);
	PublishDirty(lifecycle, source, Scope(), Snapshot(1));
	const auto fence = lifecycle.CaptureCompletionFence(Scope());
	ASSERT_TRUE(fence);

	const auto replacement = Snapshot(2);
	const WorkingCopyBackup persisted{ Scope(), replacement.identity, 2, replacement.contentVersion,
		CWorkingCopyPersistenceCodec::ComputeContentChecksum(replacement.content), replacement.encoding,
		replacement.eol, true, replacement.content };
	store.Seed(persisted, EditorSessionManifest{ Scope(), 2, "workbench.editorGroup.primary", std::nullopt,
		{ { replacement.inputId, replacement.inputTypeId, replacement.identity, 1, {}, 2 } } });

	const auto result = lifecycle.OnSavedOrClosed(Scope(), Clean(), *fence);
	EXPECT_EQ(EEditorWorkingCopyLifecycleStatus::Conflict, result.status);
	EXPECT_EQ(EEditorWorkingCopyLifecycleReason::StaleSnapshot, result.reason);
	ASSERT_TRUE(store.Backup());
	EXPECT_EQ(2U, store.Backup()->generation);
	ASSERT_TRUE(store.Session());
	EXPECT_EQ(2U, store.Session()->generation);
	ASSERT_EQ(1U, store.Session()->inputs.size());
	EXPECT_EQ(2U, *store.Session()->inputs.front().backupGeneration);
	EXPECT_EQ(0, store.BackupDeleteCalls());
}

} // namespace
} // namespace workbench::editor::persistence
