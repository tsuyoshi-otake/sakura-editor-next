/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/profiles/ControlUserDataProfileRegistry.h"
#include "platform/storage/CInMemoryStorageService.h"

#include <memory>
#include <string>
#include <utility>

namespace platform::profiles {
namespace {

UserDataProfileCreateRequest Profile(UserDataProfileId id, std::wstring displayName)
{
	return { std::move(id), std::move(displayName), UserDataProfileKind::Normal, {}, UserDataProfileResourceInheritance::FromFlags(UserDataProfileResourceInheritance::Settings) };
}

WorkspaceUri Workspace(std::wstring_view text)
{
	auto uri = ::platform::uri::Uri::Parse(text);
	if (!uri) throw std::logic_error("test URI is invalid");
	return std::move(uri).TakeValue();
}

ControlUserDataProfileRegistryMutation Mutation(std::string operationId, std::uint64_t revision)
{
	return { std::move(operationId), revision };
}

class FaultingStorage final : public storage::IStorageService {
public:
	enum class Fault { None, Load, BeforeCommit, AfterCommit };
	void FailAt(Fault fault) noexcept { m_fault = fault; }

	storage::StorageMutationResult Apply(const storage::StorageMutationRequest& request) override
	{
		if (m_fault == Fault::BeforeCommit) throw m_fault;
		auto result = m_healthy.Apply(request);
		if (m_fault == Fault::AfterCommit) throw m_fault;
		return result;
	}

	storage::StorageSnapshot Snapshot() const override
	{
		if (m_fault == Fault::Load) throw m_fault;
		return m_healthy.Snapshot();
	}

	storage::StorageChangeWatch WatchChanges(storage::StorageChangeCallback callback) override
	{
		return m_healthy.WatchChanges(std::move(callback));
	}

private:
	Fault m_fault = Fault::None;
	storage::CInMemoryStorageService m_healthy;
};

} // namespace

TEST(ControlUserDataProfileRegistry, DiscardsThrowingEditsAndPreservesTransientState)
{
	using Status = ControlUserDataProfileRegistryStatus;
	using Fault = FaultingStorage::Fault;
	auto store = std::make_shared<FaultingStorage>();
	ControlUserDataProfileRegistry control(store);
	store->FailAt(Fault::Load);
	EXPECT_EQ(Status::LoadFailed, control.Start().Status());
	EXPECT_EQ(Status::NotRunning, control.Snapshot().Status());

	store->FailAt(Fault::None);
	ASSERT_EQ(Status::Started, control.Start().Status());
	ASSERT_EQ(Status::Applied, control.CreateNamed(Profile(L"first", L"First"), Mutation("first", 0)).Status());
	ASSERT_EQ(Status::AppliedTransient,
		control.CreateTransient(Profile(L"temp", L"Temporary"), Mutation("temp", 1)).Status());
	const auto beforeImport = control.Snapshot().Snapshot();
	const auto duplicate = control.ImportPortableDocument(control.ExportPortableDocument(), Mutation("duplicate", 1));
	ASSERT_EQ(Status::ImportRejected, duplicate.Status());
	ASSERT_TRUE(duplicate.Durable().has_value());
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::DuplicateProfileId, duplicate.Durable()->Status());
	EXPECT_EQ(1U, duplicate.StorageRevision());
	EXPECT_EQ(1U, control.StorageRevision());
	EXPECT_EQ(beforeImport, control.Snapshot().Snapshot());

	UserDataProfileRegistry portable;
	ASSERT_TRUE(portable.Create(Profile(L"other", L"Other")).Changed());
	const auto document = EncodeUserDataProfileRegistryDocument(portable.Snapshot());
	ASSERT_FALSE(document.empty());
	store->FailAt(Fault::BeforeCommit);
	const auto imported = control.ImportPortableDocument(document, Mutation("import", 1));
	ASSERT_EQ(Status::ImportRejected, imported.Status());
	ASSERT_TRUE(imported.Durable().has_value());
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::StorageFailure, imported.Durable()->Status());
	EXPECT_EQ(beforeImport, control.Snapshot().Snapshot());
	EXPECT_EQ(1U, store->Snapshot().Revision());

	// The live view can exceed the 256-profile portable limit. Staging an
	// edit must keep all transient entries without importing that view.
	for (int index = 0; index < 255; ++index) {
		const auto id = L"transient-" + std::to_wstring(index);
		ASSERT_EQ(Status::AppliedTransient, control.CreateTransient(
			Profile(id, id), Mutation("transient-" + std::to_string(index), 1)).Status());
	}
	const auto beforeRename = control.Snapshot().Snapshot();
	ASSERT_TRUE(beforeRename.has_value());
	ASSERT_GT(beforeRename->Profiles().size(), 256U);
	// A lost response is ambiguous. Until the same operation is replayed,
	// expose only the prior confirmed version and retain the CAS precondition.
	store->FailAt(Fault::AfterCommit);
	const auto lost = control.Rename(L"first", L"Renamed", Mutation("rename", 1));
	ASSERT_EQ(Status::PersistFailed, lost.Status());
	EXPECT_EQ(beforeRename, control.Snapshot().Snapshot());
	EXPECT_EQ(1U, control.StorageRevision());
	EXPECT_EQ(2U, store->Snapshot().Revision());
	store->FailAt(Fault::None);
	const auto replay = control.Rename(L"first", L"Renamed", Mutation("rename", 1));
	ASSERT_EQ(Status::Applied, replay.Status());
	ASSERT_TRUE(replay.Durable().has_value());
	EXPECT_TRUE(replay.Durable()->Replayed());
	EXPECT_EQ(2U, control.StorageRevision());
	EXPECT_EQ(Status::Resolved, control.SwitchTo(L"transient-254").Status());
	ASSERT_EQ(Status::Stopped, control.Stop(Mutation("shutdown", 2)).Status());

	ControlUserDataProfileRegistry restarted(store);
	ASSERT_EQ(Status::Started, restarted.Start().Status());
	const auto persisted = restarted.SwitchTo(L"first");
	ASSERT_TRUE(persisted.Resolution().has_value());
	ASSERT_TRUE(persisted.Resolution()->Profile().has_value());
	EXPECT_EQ(L"Renamed", persisted.Resolution()->Profile()->DisplayName());
	EXPECT_EQ(Status::ProfileNotFound, restarted.SwitchTo(L"transient-254").Status());
	EXPECT_EQ(Status::ProfileNotFound, restarted.SwitchTo(L"other").Status());
}

TEST(ControlUserDataProfileRegistry, ControlLifecyclePersistsNamedProfilesAndFencesTransientProfiles)
{
	auto storage = std::make_shared<::platform::storage::CInMemoryStorageService>();
	ControlUserDataProfileRegistry control(storage);
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Started, control.Start().Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Applied,
		control.CreateNamed(Profile(L"opaque-named", L"Named"), Mutation("create-named", 0)).Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Applied,
		control.AssociateWorkspace(L"opaque-named", Workspace(L"file:///C:/profile-project"), Mutation("associate-workspace", 1)).Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::AppliedTransient,
		control.CreateTransient(Profile(L"temporary", L"Temporary"), Mutation("create-transient", 2)).Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Resolved, control.SwitchTo(L"temporary").Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Applied,
		control.Rename(L"opaque-named", L"Renamed", Mutation("rename-named", 2)).Status());
	const auto portable = control.ExportPortableDocument();
	EXPECT_FALSE(portable.empty());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Stopped,
		control.Stop(Mutation("shutdown-profile-registry", 3)).Status());

	ControlUserDataProfileRegistry restarted(storage);
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Started, restarted.Start().Status());
	const auto resolved = restarted.Resolve({ std::nullopt, Workspace(L"FILE://localhost/c:/profile-project"), std::nullopt });
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Resolved, resolved.Status());
	EXPECT_EQ(L"opaque-named", resolved.Resolution()->Profile()->ProfileId());
	EXPECT_EQ(L"Renamed", resolved.Resolution()->Profile()->DisplayName());
	EXPECT_EQ(ControlUserDataProfileRegistryStatus::ProfileNotFound, restarted.SwitchTo(L"temporary").Status());
	EXPECT_EQ(ControlUserDataProfileRegistryStatus::Stopped,
		restarted.Stop(Mutation("shutdown-profile-registry-restarted", 3)).Status());
}

TEST(ControlUserDataProfileRegistry, ConflictRollsBackMutationAndReplayRemainsObservable)
{
	auto storage = std::make_shared<::platform::storage::CInMemoryStorageService>();
	ControlUserDataProfileRegistry control(storage);
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Started, control.Start().Status());
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::Applied,
		control.CreateNamed(Profile(L"first", L"First"), Mutation("create-first", 0)).Status());
	const auto conflict = control.CreateNamed(Profile(L"second", L"Second"), Mutation("create-second", 0));
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::PersistConflict, conflict.Status());
	ASSERT_TRUE(conflict.Durable().has_value());
	EXPECT_FALSE(conflict.Durable()->Replayed());
	EXPECT_EQ(ControlUserDataProfileRegistryStatus::ProfileNotFound, control.SwitchTo(L"second").Status());
	const auto replay = control.CreateNamed(Profile(L"second", L"Second"), Mutation("create-second", 0));
	ASSERT_EQ(ControlUserDataProfileRegistryStatus::PersistConflict, replay.Status());
	ASSERT_TRUE(replay.Durable().has_value());
	EXPECT_TRUE(replay.Durable()->Replayed());
	EXPECT_EQ(ControlUserDataProfileRegistryStatus::ProfileNotFound, control.SwitchTo(L"second").Status());
}

} // namespace platform::profiles
