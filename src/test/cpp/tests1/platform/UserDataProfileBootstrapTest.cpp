/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include "platform/profiles/UserDataProfileBootstrap.h"

#include "platform/profiles/UserDataProfileRegistryCodec.h"

#include <type_traits>

namespace platform::profiles {
namespace {

constexpr char kAuthorityId[] = "0123456789abcdef0123456789abcdef";

UserDataProfileCreateRequest Profile(UserDataProfileId id, std::wstring displayName,
	UserDataProfileKind kind = UserDataProfileKind::Normal)
{
	return { std::move(id), std::move(displayName), kind, {}, {} };
}

WorkspaceUri Workspace(std::wstring_view value)
{
	auto parsed = ::platform::uri::Uri::Parse(value);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

UserDataProfileBootstrapRequest Request(UserDataProfileResolveRequest selection = {},
	UserDataProfileResourceRootMode mode = UserDataProfileResourceRootMode::ProfileIdNamespace)
{
	return { { kAuthorityId, 17 }, L"C:\\Sakura\\ControlProfile", std::move(selection), mode };
}

template<class T>
constexpr bool HasSecretAccessor = requires(const T& value) { value.Secrets(); };

static_assert(!HasSecretAccessor<UserDataProfileResourceUris>);

} // namespace

TEST(UserDataProfileBootstrap, SeparatesPinnedControlAuthorityFromSelectedUserProfile)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"work-profile-01", L"Work profile")).Status());
	auto request = Request(UserDataProfileResolveRequest{ L"work-profile-01" });

	const auto result = ResolveUserDataProfileBootstrap(request, registry);

	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(kAuthorityId, result.Snapshot()->ControlAuthority().AuthorityId());
	EXPECT_EQ(17u, result.Snapshot()->ControlAuthority().Generation());
	EXPECT_EQ(L"work-profile-01", result.Snapshot()->SelectedProfileId());
	EXPECT_NE(result.Snapshot()->ControlAuthority().AuthorityId(), "work-profile-01");
	EXPECT_EQ(UserDataProfileResolveSource::ExplicitProfile, result.Snapshot()->SelectionSource());
}

TEST(UserDataProfileBootstrap, AppliesRegistrySelectionPrecedenceAgainstImmutableSnapshot)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"explicit-profile", L"Explicit")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"workspace-profile", L"Workspace")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"empty-profile", L"Empty")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateWorkspace(L"workspace-profile", Workspace(L"file:///C:/work/project")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied,
		registry.AssociateEmptyWindow(L"empty-profile", L"empty-window:stable-token-0001").Status());

	const auto workspace = Workspace(L"file:///c:/WORK/project");
	const auto* windowId = L"empty-window:stable-token-0001";
	auto request = Request({ L"explicit-profile", workspace, windowId });
	const auto explicitResult = ResolveUserDataProfileBootstrap(request, registry.Snapshot(true));
	ASSERT_TRUE(explicitResult.Resolved());
	EXPECT_EQ(L"explicit-profile", explicitResult.Snapshot()->SelectedProfileId());
	EXPECT_EQ(UserDataProfileResolveSource::ExplicitProfile, explicitResult.Snapshot()->SelectionSource());

	request = Request({ std::nullopt, workspace, windowId });
	const auto workspaceResult = ResolveUserDataProfileBootstrap(request, registry.Snapshot(true));
	ASSERT_TRUE(workspaceResult.Resolved());
	EXPECT_EQ(L"workspace-profile", workspaceResult.Snapshot()->SelectedProfileId());
	EXPECT_EQ(UserDataProfileResolveSource::WorkspaceAssociation, workspaceResult.Snapshot()->SelectionSource());

	request = Request({ std::nullopt, std::nullopt, windowId });
	const auto emptyResult = ResolveUserDataProfileBootstrap(request, registry.Snapshot(true));
	ASSERT_TRUE(emptyResult.Resolved());
	EXPECT_EQ(L"empty-profile", emptyResult.Snapshot()->SelectedProfileId());
	EXPECT_EQ(UserDataProfileResolveSource::EmptyWindowAssociation, emptyResult.Snapshot()->SelectionSource());
}

TEST(UserDataProfileBootstrap, ResourceRootsAreRenameStableAndIsolatedByOpaqueId)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"opaque-alpha-01", L"Before rename")).Status());
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"opaque-beta-02", L"Other profile")).Status());
	auto request = Request(UserDataProfileResolveRequest{ L"opaque-alpha-01" });
	const auto originalRevision = registry.Revision();
	const auto before = ResolveUserDataProfileBootstrap(request, registry);
	ASSERT_TRUE(before.Resolved());
	const auto beforeHome = before.Snapshot()->Resources().ProfileHome().ToString();
	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Rename(L"opaque-alpha-01", L"After rename").Status());
	const auto after = ResolveUserDataProfileBootstrap(request, registry);
	ASSERT_TRUE(after.Resolved());
	EXPECT_NE(originalRevision, registry.Revision());
	EXPECT_EQ(originalRevision, before.Snapshot()->RegistryRevision());
	EXPECT_EQ(registry.Revision(), after.Snapshot()->RegistryRevision());
	EXPECT_EQ(beforeHome, after.Snapshot()->Resources().ProfileHome().ToString());
	EXPECT_EQ(L"file:///C:/Sakura/ControlProfile/user-data-profiles/opaque-alpha-01", beforeHome);

	request = Request(UserDataProfileResolveRequest{ L"opaque-beta-02" });
	const auto other = ResolveUserDataProfileBootstrap(request, registry);
	ASSERT_TRUE(other.Resolved());
	EXPECT_NE(after.Snapshot()->Resources().Settings().ToString(), other.Snapshot()->Resources().Settings().ToString());
}

TEST(UserDataProfileBootstrap, RejectsInvalidSelectorsAndProcessDerivedEmptyWindowMarkers)
{
	UserDataProfileRegistry registry;
	auto request = Request(UserDataProfileResolveRequest{ L"..\\escape" });
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidProfileId, ResolveUserDataProfileBootstrap(request, registry).Status());

	request = Request(UserDataProfileResolveRequest{ L"missing-profile" });
	EXPECT_EQ(UserDataProfileBootstrapStatus::ProfileNotFound, ResolveUserDataProfileBootstrap(request, registry).Status());

	request = Request({ std::nullopt, std::nullopt, L"editor-process:1729" });
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidEmptyWindowIdentity, ResolveUserDataProfileBootstrap(request, registry).Status());
	EXPECT_FALSE(IsStableEmptyWindowIdentity(L"editor-process:1729"));
	EXPECT_TRUE(IsStableEmptyWindowIdentity(L"empty-window:durable-token-1234"));
}

TEST(UserDataProfileBootstrap, HasNoSecretResourceSurfaceAndFailsClosedForMalformedAuthorityRootOrSnapshot)
{
	UserDataProfileRegistry registry;
	const UserDataProfileBootstrapRequest invalidId{ { "not-an-authority", 17 }, Request().ControlProfileRoot() };
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidControlAuthorityId, ResolveUserDataProfileBootstrap(invalidId, registry).Status());

	const UserDataProfileBootstrapRequest invalidGeneration{ { kAuthorityId, 0 }, Request().ControlProfileRoot() };
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidControlAuthorityGeneration,
		ResolveUserDataProfileBootstrap(invalidGeneration, registry).Status());

	const UserDataProfileBootstrapRequest invalidRoot{ { kAuthorityId, 17 }, L"C:\\Sakura\\..\\escape" };
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidControlProfileRoot, ResolveUserDataProfileBootstrap(invalidRoot, registry).Status());

	const UserDataProfileRegistrySnapshot malformed{ registry.Revision(), registry.DefaultProfileId(),
		{ { L"..", L"Default", UserDataProfileKind::Default } } };
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidRegistrySnapshot, ResolveUserDataProfileBootstrap(Request(), malformed).Status());
}

TEST(UserDataProfileBootstrap, AllowsOnlyExplicitLegacyDefaultRootCompatibilityMode)
{
	UserDataProfileRegistry registry;
	auto request = Request().ForLegacyDefault();
	const auto defaultResult = ResolveUserDataProfileBootstrap(request, registry);
	ASSERT_TRUE(defaultResult.Resolved());
	EXPECT_EQ(L"file:///C:/Sakura/ControlProfile", defaultResult.Snapshot()->Resources().ProfileHome().ToString());

	ASSERT_EQ(UserDataProfileOperationStatus::Applied, registry.Create(Profile(L"not-default", L"Not default")).Status());
	request = Request(UserDataProfileResolveRequest{ L"not-default" }).ForLegacyDefault();
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidResourceRootMode, ResolveUserDataProfileBootstrap(request, registry).Status());
}

TEST(UserDataProfileBootstrap, DecodesOnlyAValidBoundedRegistryDocument)
{
	UserDataProfileRegistry registry;
	const auto document = EncodeUserDataProfileRegistryDocument(registry.Snapshot(true));

	const auto resolved = ResolveUserDataProfileBootstrap(Request(), std::string_view(document));
	ASSERT_TRUE(resolved.Resolved());
	EXPECT_EQ(registry.DefaultProfileId(), resolved.Snapshot()->SelectedProfileId());

	const auto malformed = ResolveUserDataProfileBootstrap(Request(), std::string_view("not-a-profile-document"));
	EXPECT_EQ(UserDataProfileBootstrapStatus::InvalidRegistryDocument, malformed.Status());
	EXPECT_FALSE(malformed.Snapshot());
}

} // namespace platform::profiles
