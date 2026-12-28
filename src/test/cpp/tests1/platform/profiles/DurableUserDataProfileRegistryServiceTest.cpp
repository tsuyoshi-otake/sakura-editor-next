/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/profiles/DurableUserDataProfileRegistryService.h"
#include "platform/storage/CInMemoryStorageService.h"

#include <algorithm>
#include <stdexcept>

namespace platform::profiles {
namespace {

UserDataProfileCreateRequest Profile(UserDataProfileId id, std::wstring name, UserDataProfileKind kind = UserDataProfileKind::Normal)
{
	return { std::move(id), std::move(name), kind, {}, UserDataProfileResourceInheritance::FromFlags(
		UserDataProfileResourceInheritance::Settings | UserDataProfileResourceInheritance::GlobalState) };
}
WorkspaceUri Workspace(std::wstring_view text)
{
	auto uri = ::platform::uri::Uri::Parse(text);
	if (!uri) throw std::logic_error("test URI is invalid");
	return std::move(uri).TakeValue();
}
::platform::storage::StorageAddress Address()
{
	return { ::platform::storage::EStorageScope::Application, {}, "platform.profiles", "user-data-profile-registry-v1" };
}

} // namespace

TEST(DurableUserDataProfileRegistryService, RoundTripsRenameAssociationsAndInheritanceAcrossRestart)
{
	::platform::storage::CInMemoryStorageService storage;
	UserDataProfileRegistry writer;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, writer.Create(Profile(L"opaque-a", L"Before")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, writer.Rename(L"opaque-a", L"After").Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, writer.AssociateWorkspace(L"opaque-a", Workspace(L"file:///C:/Work/Project")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, writer.AssociateEmptyWindow(L"opaque-a", L"empty-a").Status());
	DurableUserDataProfileRegistryService writerService(writer, storage);
	ASSERT_EQ(DurableUserDataProfileRegistryStatus::Saved, writerService.Save("profile-save-a", 0).Status());
	const auto persisted = storage.Snapshot();
	ASSERT_EQ(1u, persisted.Entries().size());
	EXPECT_EQ(Address(), persisted.Entries().front().Address());
	EXPECT_EQ(::platform::storage::EStorageTarget::Machine, persisted.Entries().front().Target());

	UserDataProfileRegistry restarted;
	DurableUserDataProfileRegistryService readerService(restarted, storage);
	ASSERT_EQ(DurableUserDataProfileRegistryStatus::Loaded, readerService.Load().Status());
	ASSERT_TRUE(restarted.FindProfile(L"opaque-a").has_value());
	EXPECT_EQ(L"After", restarted.FindProfile(L"opaque-a")->DisplayName());
	EXPECT_TRUE(restarted.FindProfile(L"opaque-a")->ResourceInheritance().Inherits(UserDataProfileResourceInheritance::Settings));
	EXPECT_TRUE(restarted.FindProfile(L"opaque-a")->ResourceInheritance().Inherits(UserDataProfileResourceInheritance::GlobalState));
	EXPECT_EQ(L"opaque-a", *restarted.FindProfileForWorkspace(Workspace(L"FILE://localhost/c:/work/project")));
	EXPECT_EQ(L"opaque-a", *restarted.FindProfileForEmptyWindow(L"empty-a"));
}

TEST(DurableUserDataProfileRegistryService, MapsCasConflictAndExactOperationReplay)
{
	::platform::storage::CInMemoryStorageService storage;
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"opaque-a", L"A")).Status());
	DurableUserDataProfileRegistryService service(registry, storage);
	const auto saved = service.Save("replayable-save", 0);
	ASSERT_EQ(DurableUserDataProfileRegistryStatus::Saved, saved.Status());
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::Replayed, service.Save("replayable-save", 0).Status());
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::Conflict, service.Save("conflicting-save", 0).Status());
}

TEST(DurableUserDataProfileRegistryService, CorruptBytesRemainStoredAndDoNotReplaceLiveRegistry)
{
	::platform::storage::CInMemoryStorageService storage;
	const auto put = storage.Apply({ "put-corrupt-profile-registry", 0,
		{ { Address(), ::platform::storage::EStorageTarget::Machine, std::string("not-a-profile-registry") } } });
	ASSERT_EQ(::platform::storage::EStorageMutationStatus::Succeeded, put.Status());
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"live", L"Live")).Status());
	DurableUserDataProfileRegistryService service(registry, storage);
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::CorruptPreserved, service.Load().Status());
	EXPECT_TRUE(registry.FindProfile(L"live").has_value());
	const auto stored = storage.Snapshot();
	ASSERT_EQ(1u, stored.Entries().size());
	EXPECT_EQ("not-a-profile-registry", stored.Entries().front().Value());
}

TEST(DurableUserDataProfileRegistryService, RejectsTruncatedRecordsAtEveryBase64Block)
{
	::platform::storage::CInMemoryStorageService storage;
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"portable", L"Profile")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateWorkspace(L"portable", Workspace(L"file:///C:/Workspace")).Status());
	DurableUserDataProfileRegistryService service(registry, storage);
	const auto document = service.ExportPortableDocument();
	ASSERT_TRUE(DecodeUserDataProfileRegistryDocument(document).Decoded());
	for (std::size_t length = 0; length < document.size(); length += 4) {
		const std::string_view prefix(document.data(), length);
		EXPECT_FALSE(DecodeUserDataProfileRegistryDocument(prefix).Decoded()) << length;
	}
}

TEST(DurableUserDataProfileRegistryService, TransientProfilesAreExcludedFromDurableAndPortableDocuments)
{
	::platform::storage::CInMemoryStorageService storage;
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"normal", L"Normal")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"transient", L"Transient", UserDataProfileKind::Transient)).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.AssociateEmptyWindow(L"transient", L"transient-window").Status());
	DurableUserDataProfileRegistryService service(registry, storage);
	const auto portable = service.ExportPortableDocument();
	const auto decoded = DecodeUserDataProfileRegistryDocument(portable);
	ASSERT_TRUE(decoded.Decoded());
	EXPECT_FALSE(std::any_of(decoded.Snapshot().Profiles().begin(), decoded.Snapshot().Profiles().end(), [](const auto& profile) {
		return profile.Kind() == UserDataProfileKind::Transient;
	}));
	ASSERT_EQ(DurableUserDataProfileRegistryStatus::Saved, service.Save("save-with-transient", 0).Status());
	UserDataProfileRegistry restarted;
	DurableUserDataProfileRegistryService reader(restarted, storage);
	ASSERT_EQ(DurableUserDataProfileRegistryStatus::Loaded, reader.Load().Status());
	EXPECT_FALSE(restarted.FindProfile(L"transient").has_value());
}

TEST(DurableUserDataProfileRegistryService, ImportReportsStableIdAndDisplayNameCollisions)
{
	::platform::storage::CInMemoryStorageService sourceStorage;
	UserDataProfileRegistry source;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, source.Create(Profile(L"portable-id", L"Portable")).Status());
	DurableUserDataProfileRegistryService sourceService(source, sourceStorage);
	const auto document = sourceService.ExportPortableDocument();

	::platform::storage::CInMemoryStorageService targetStorage;
	UserDataProfileRegistry target;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, target.Create(Profile(L"portable-id", L"Other")).Status());
	DurableUserDataProfileRegistryService targetService(target, targetStorage);
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::DuplicateProfileId,
		targetService.ImportPortableDocument(document, "import-id", 0).Status());

	UserDataProfileRegistry displayTarget;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, displayTarget.Create(Profile(L"other-id", L"Portable")).Status());
	DurableUserDataProfileRegistryService displayTargetService(displayTarget, targetStorage);
	EXPECT_EQ(DurableUserDataProfileRegistryStatus::DuplicateDisplayName,
		displayTargetService.ImportPortableDocument(document, "import-name", 0).Status());
}

TEST(DurableUserDataProfileRegistryService, ResolvesWithPureExplicitWorkspaceEmptyAndDefaultPrecedence)
{
	::platform::storage::CInMemoryStorageService storage;
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"workspace", L"Workspace")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"empty", L"Empty")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"explicit", L"Explicit")).Status());
	const auto workspace = Workspace(L"file:///C:/Work/Selection");
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.AssociateWorkspace(L"workspace", workspace).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.AssociateEmptyWindow(L"empty", L"empty-window").Status());
	DurableUserDataProfileRegistryService service(registry, storage);

	EXPECT_EQ(L"explicit", service.Resolve({ L"explicit", workspace, L"empty-window" }).Profile()->ProfileId());
	EXPECT_EQ(L"workspace", service.Resolve({ std::nullopt, workspace, L"empty-window" }).Profile()->ProfileId());
	EXPECT_EQ(L"empty", service.Resolve({ std::nullopt, std::nullopt, L"empty-window" }).Profile()->ProfileId());
	EXPECT_EQ(L"default", service.Resolve({}).Profile()->ProfileId());
}

} // namespace platform::profiles
