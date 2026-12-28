/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include "platform/profiles/UserDataProfileRegistry.h"

#include <stdexcept>

namespace platform::profiles {
namespace {

UserDataProfileCreateRequest Profile(UserDataProfileId id, std::wstring name,
	UserDataProfileKind kind = UserDataProfileKind::Normal)
{
	return { std::move(id), std::move(name), kind, {}, {} };
}

WorkspaceUri Workspace(std::wstring_view value)
{
	auto parsed = ::platform::uri::Uri::Parse(value);
	if (!parsed) {
		throw std::logic_error("invalid workspace URI in test");
	}
	return std::move(parsed).TakeValue();
}

} // namespace

TEST(UserDataProfileRegistry, DefaultProfileCannotBeRenamedOrRemoved)
{
	UserDataProfileRegistry registry;
	const auto defaultId = registry.DefaultProfileId();

	EXPECT_EQ(UserDataProfileOperationStatus::DefaultProfileProtected, registry.Rename(defaultId, L"Changed").Status());
	EXPECT_EQ(UserDataProfileOperationStatus::DefaultProfileProtected, registry.Remove(defaultId).Status());
	EXPECT_EQ(0u, registry.Revision());
	ASSERT_TRUE(registry.FindProfile(defaultId).has_value());
	EXPECT_EQ(L"Default", registry.FindProfile(defaultId)->DisplayName());
}

TEST(UserDataProfileRegistry, RejectsLegacyAliasCollisions)
{
	UserDataProfileRegistry registry;
	UserDataProfileCreateRequest first{ L"one", L"One", UserDataProfileKind::Normal, { L"legacy-one" } };
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(first).Status());

	UserDataProfileCreateRequest second{ L"two", L"Two", UserDataProfileKind::Normal, { L"legacy-one" } };
	EXPECT_EQ(UserDataProfileOperationStatus::DuplicateLegacyAlias, registry.Create(second).Status());
	EXPECT_EQ(L"one", *registry.FindProfileByLegacyAlias(L"legacy-one"));
}

TEST(UserDataProfileRegistry, RenameKeepsStableProfileId)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"stable-id", L"Before")).Status());
	const auto revisionBeforeRename = registry.Revision();

	const auto renamed = registry.Rename(L"stable-id", L"After");

	EXPECT_EQ(UserDataProfileOperationStatus::Applied, renamed.Status());
	EXPECT_EQ(revisionBeforeRename + 1, renamed.Revision());
	ASSERT_TRUE(registry.FindProfile(L"stable-id").has_value());
	EXPECT_EQ(L"After", registry.FindProfile(L"stable-id")->DisplayName());
	EXPECT_FALSE(registry.FindProfile(L"After").has_value());
}

TEST(UserDataProfileRegistry, LegacyMigrationIsIdempotent)
{
	UserDataProfileRegistry registry;
	UserDataProfileCreateRequest legacy{ L"legacy-id", L"Migrated", UserDataProfileKind::Normal, { L"-PROF:Legacy" } };
	const LegacyUserDataProfileMigrationRequest migration{
		std::move(legacy), { Workspace(L"file:///workspace") }, { L"empty-window-1" },
	};

	const auto first = registry.ApplyLegacyMigration(migration);
	const auto second = registry.ApplyLegacyMigration(migration);

	EXPECT_EQ(UserDataProfileOperationStatus::Applied, first.Status());
	EXPECT_EQ(UserDataProfileOperationStatus::NoChange, second.Status());
	EXPECT_EQ(first.Revision(), second.Revision());
	EXPECT_EQ(L"legacy-id", *registry.FindProfileByLegacyAlias(L"-PROF:Legacy"));
	EXPECT_EQ(L"legacy-id", *registry.FindProfileForWorkspace(Workspace(L"file:///workspace")));
	EXPECT_EQ(L"legacy-id", *registry.FindProfileForEmptyWindow(L"empty-window-1"));
}

TEST(UserDataProfileRegistry, LastTransientAssociationRemovalCleansUpProfile)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.Create(Profile(L"temporary", L"Temporary", UserDataProfileKind::Transient)).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateEmptyWindow(L"temporary", L"empty-window").Status());

	const auto removed = registry.DisassociateEmptyWindow(L"empty-window");

	EXPECT_EQ(UserDataProfileOperationStatus::Applied, removed.Status());
	EXPECT_EQ(1u, removed.RemovedTransientProfiles());
	EXPECT_FALSE(registry.FindProfile(L"temporary").has_value());
}

TEST(UserDataProfileRegistry, ResolveUsesExplicitThenWorkspaceThenEmptyWindowThenDefault)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"explicit", L"Explicit")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"workspace", L"Workspace")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"empty", L"Empty")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateWorkspace(L"workspace", Workspace(L"file:///workspace")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.AssociateEmptyWindow(L"empty", L"empty-window").Status());

	const auto explicitProfile = registry.Resolve({
		L"explicit", Workspace(L"file:///workspace"), L"empty-window" });
	const auto workspaceProfile = registry.Resolve({
		std::nullopt, Workspace(L"file:///workspace"), L"empty-window" });
	const auto emptyWindowProfile = registry.Resolve({ std::nullopt, std::nullopt, L"empty-window" });
	const auto defaultProfile = registry.Resolve({});

	ASSERT_TRUE(explicitProfile.Resolved());
	EXPECT_EQ(UserDataProfileResolveSource::ExplicitProfile, explicitProfile.Source());
	EXPECT_EQ(L"explicit", explicitProfile.Profile()->ProfileId());
	ASSERT_TRUE(workspaceProfile.Resolved());
	EXPECT_EQ(UserDataProfileResolveSource::WorkspaceAssociation, workspaceProfile.Source());
	EXPECT_EQ(L"workspace", workspaceProfile.Profile()->ProfileId());
	ASSERT_TRUE(emptyWindowProfile.Resolved());
	EXPECT_EQ(UserDataProfileResolveSource::EmptyWindowAssociation, emptyWindowProfile.Source());
	EXPECT_EQ(L"empty", emptyWindowProfile.Profile()->ProfileId());
	ASSERT_TRUE(defaultProfile.Resolved());
	EXPECT_EQ(UserDataProfileResolveSource::DefaultProfile, defaultProfile.Source());
	EXPECT_EQ(registry.DefaultProfileId(), defaultProfile.Profile()->ProfileId());
}

TEST(UserDataProfileRegistry, WorkspaceAssociationUsesCanonicalUriIdentity)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"workspace", L"Workspace")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateWorkspace(L"workspace", Workspace(L"file:///C:/Work/Project")).Status());

	const auto resolved = registry.FindProfileForWorkspace(Workspace(L"FILE://localhost/c:/work/project"));
	ASSERT_TRUE(resolved.has_value());
	EXPECT_EQ(L"workspace", *resolved);
}

} // namespace platform::profiles
