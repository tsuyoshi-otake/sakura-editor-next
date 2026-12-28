/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include "workbench/WorkbenchBootstrapContext.h"

namespace {

using config::EWorkspaceKind;
using config::WorkspaceFolderDescriptor;
using platform::profiles::ProfileBootstrapSnapshot;
using platform::profiles::ResolveProfileBootstrapSnapshot;
using platform::profiles::ResolveUserDataProfileBootstrap;
using platform::profiles::UserDataProfileBootstrapRequest;
using platform::profiles::UserDataProfileBootstrapSnapshot;
using platform::profiles::UserDataProfileRegistry;
using platform::profiles::UserDataProfileResourceRootMode;
using platform::uri::Uri;
using workbench::EWorkbenchBootstrapStatus;
using workbench::ResolveWorkbenchBootstrapContext;
using workbench::WorkbenchBootstrapRequest;
using workbench::WorkbenchLaunchTargets;

constexpr char kProfileId[] = "0123456789abcdef0123456789abcdef";
constexpr char kOtherProfileId[] = "fedcba9876543210fedcba9876543210";

ProfileBootstrapSnapshot Profile()
{
	auto resolved = ResolveProfileBootstrapSnapshot(kProfileId, 5, L"C:\\Profiles\\Sakura");
	EXPECT_TRUE(resolved.Resolved());
	return std::move(resolved).TakeSnapshot();
}

UserDataProfileBootstrapSnapshot UserDataProfile(std::string authorityId = kProfileId, std::uint64_t generation = 5)
{
	UserDataProfileRegistry registry;
	UserDataProfileBootstrapRequest request {
		{ std::move(authorityId), generation }, L"C:\\Profiles\\Sakura", {},
		UserDataProfileResourceRootMode::LegacyControlRootForDefault,
	};
	auto resolved = ResolveUserDataProfileBootstrap(request, registry);
	EXPECT_TRUE(resolved.Resolved());
	return std::move(resolved).TakeSnapshot();
}

Uri Parse(const wchar_t* text)
{
	auto parsed = Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

WorkbenchBootstrapRequest Request()
{
	return { Profile(), UserDataProfile(), L"window-alpha" };
}

TEST(WorkbenchBootstrapContext, EmptyLaunchCarriesAnExplicitEmptyWorkspace)
{
	auto result = ResolveWorkbenchBootstrapContext(Request());
	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(EWorkspaceKind::Empty, result.Context()->Workspace().Kind());
	EXPECT_TRUE(result.Context()->Workspace().Folders().empty());
	EXPECT_FALSE(result.Context()->Workspace().WorkspaceConfigUri());
	EXPECT_EQ(L"empty:12:window-alpha", result.Context()->Workspace().IdentityKey());
}

TEST(WorkbenchBootstrapContext, CopiesAndValidatesSeparatedProfileResources)
{
	auto result = ResolveWorkbenchBootstrapContext(Request());
	ASSERT_TRUE(result.Resolved());
	const auto& resources = result.Context()->ControlProfile().Resources();
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/settings.json", resources.Settings().ToString());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/tasks.json", resources.Tasks().ToString());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/keybindings.json", resources.Keybindings().ToString());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/snippets", resources.Snippets().ToString());
	EXPECT_EQ(result.Context()->ControlProfile().ProfileId(), result.Context()->UserDataProfile().ControlAuthority().AuthorityId());
	EXPECT_EQ(result.Context()->ControlProfile().AuthorityGeneration(), result.Context()->UserDataProfile().ControlAuthority().Generation());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/settings.json", result.Context()->UserDataProfile().Resources().Settings().ToString());
	EXPECT_EQ(result.Context()->ControlProfile().Resources().Settings().ToString(), result.Context()->Profile().Resources().Settings().ToString());
}

TEST(WorkbenchBootstrapContext, RejectsASelectedUserDataProfilePinnedToAnotherControlAuthority)
{
	const auto result = ResolveWorkbenchBootstrapContext({ Profile(), UserDataProfile(kOtherProfileId, 5), L"window-alpha" });

	EXPECT_EQ(EWorkbenchBootstrapStatus::InvalidUserDataProfileSnapshot, result.Status());
	EXPECT_FALSE(result.Resolved());
	EXPECT_FALSE(result.Context());
}

TEST(WorkbenchBootstrapContext, UserDataResourceRootsStaySeparatedFromTheControlProfileWhenNamedProfileIsSelected)
{
	UserDataProfileRegistry registry;
	ASSERT_EQ(platform::profiles::UserDataProfileOperationStatus::Applied,
		registry.Create({ L"named-profile-01", L"Named profile", platform::profiles::UserDataProfileKind::Normal, {}, {} }).Status());
	UserDataProfileBootstrapRequest selection {
		{ kProfileId, 5 }, L"C:\\Profiles\\Sakura", { L"named-profile-01", std::nullopt, std::nullopt },
		UserDataProfileResourceRootMode::ProfileIdNamespace,
	};
	auto userData = ResolveUserDataProfileBootstrap(selection, registry);
	ASSERT_TRUE(userData.Resolved());

	const auto result = ResolveWorkbenchBootstrapContext({ Profile(), std::move(userData).TakeSnapshot(), L"window-alpha" });

	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(L"named-profile-01", result.Context()->UserDataProfile().SelectedProfileId());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/user-data-profiles/named-profile-01/settings.json",
		result.Context()->UserDataProfile().Resources().Settings().ToString());
	EXPECT_EQ(L"file:///C:/Profiles/Sakura/settings.json", result.Context()->ControlProfile().Resources().Settings().ToString());
}

TEST(WorkbenchBootstrapContext, ExplicitFolderIsTheOnlyFolderWorkspaceShape)
{
	const auto result = ResolveWorkbenchBootstrapContext(Request(), {
		.explicitFolderUri = Parse(L"file://localhost/C:/Repo"),
	});
	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(EWorkspaceKind::Folder, result.Context()->Workspace().Kind());
	ASSERT_EQ(1U, result.Context()->Workspace().Folders().size());
	EXPECT_EQ(L"file:///C:/Repo", result.Context()->Workspace().Folders().front().uri.ToString());
	EXPECT_EQ(L"Repo", result.Context()->Workspace().Folders().front().displayName);
}

TEST(WorkbenchBootstrapContext, ExplicitWorkspaceKeepsItsMultiRootDescriptors)
{
	const auto result = ResolveWorkbenchBootstrapContext(Request(), {
		.explicitWorkspaceConfigUri = Parse(L"file:///C:/Work/demo.code-workspace"),
		.workspaceFolders = std::vector<WorkspaceFolderDescriptor>{ { Parse(L"file:///C:/One"), L"one" }, { Parse(L"file:///C:/Two"), L"two" } },
	});
	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(EWorkspaceKind::Workspace, result.Context()->Workspace().Kind());
	ASSERT_TRUE(result.Context()->Workspace().WorkspaceConfigUri());
	EXPECT_EQ(2U, result.Context()->Workspace().Folders().size());
}

TEST(WorkbenchBootstrapContext, OpenedFileNeverEstablishesWorkspace)
{
	const auto result = ResolveWorkbenchBootstrapContext(Request(), {
		.initialDocumentUri = Parse(L"file:///C:/Outside/readme.md"),
	});
	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(EWorkspaceKind::Empty, result.Context()->Workspace().Kind());
	ASSERT_TRUE(result.Context()->InitialDocumentUri());
	EXPECT_EQ(L"file:///C:/Outside/readme.md", result.Context()->InitialDocumentUri()->ToString());
}

TEST(WorkbenchBootstrapContext, TerminalFallbackIsSeparateFromWorkspaceAndDocument)
{
	const auto result = ResolveWorkbenchBootstrapContext(Request(), {
		.initialDocumentUri = Parse(L"file:///C:/Outside/readme.md"),
		.terminalLaunchDirectoryUri = Parse(L"file:///C:/Launch"),
	});
	ASSERT_TRUE(result.Resolved());
	EXPECT_EQ(EWorkspaceKind::Empty, result.Context()->Workspace().Kind());
	ASSERT_TRUE(result.Context()->TerminalLaunchDirectoryUri());
	EXPECT_EQ(L"file:///C:/Launch", result.Context()->TerminalLaunchDirectoryUri()->ToString());
}

TEST(WorkbenchBootstrapContext, RejectsInvalidShapesAndDuplicateWorkspaceFolders)
{
	const auto missingWindow = ResolveWorkbenchBootstrapContext({ Profile(), UserDataProfile(), L"" });
	EXPECT_EQ(EWorkbenchBootstrapStatus::InvalidWindowInstanceIdentity, missingWindow.Status());
	EXPECT_FALSE(missingWindow.Resolved());
	EXPECT_FALSE(missingWindow.Context());

	const auto reject = [](const WorkbenchLaunchTargets& targets, EWorkbenchBootstrapStatus expected) {
		const auto result = ResolveWorkbenchBootstrapContext(Request(), targets);
		EXPECT_EQ(expected, result.Status());
		EXPECT_FALSE(result.Resolved());
		EXPECT_FALSE(result.Context());
	};
	const auto folder = Parse(L"file:///C:/One");
	const auto workspace = Parse(L"file:///C:/demo.code-workspace");
	reject({ .explicitFolderUri = folder, .explicitWorkspaceConfigUri = workspace },
		EWorkbenchBootstrapStatus::InvalidWorkspaceShape);
	reject({ .workspaceFolders = { { folder, L"one" } } }, EWorkbenchBootstrapStatus::InvalidWorkspaceShape);
	reject({ .explicitFolderUri = Parse(L"file:///C:/One?bad") }, EWorkbenchBootstrapStatus::InvalidFolderUri);
	reject({ .explicitWorkspaceConfigUri = Parse(L"file:///C:/demo.code-workspace#bad") },
		EWorkbenchBootstrapStatus::InvalidWorkspaceConfigUri);
	reject({ .explicitWorkspaceConfigUri = workspace,
		.workspaceFolders = { { folder, L"one" }, { Parse(L"file://localhost/c:/one"), L"alias" } } },
		EWorkbenchBootstrapStatus::DuplicateWorkspaceFolderIdentity);
	reject({ .explicitWorkspaceConfigUri = workspace, .workspaceFolders = { { folder, L"" } } },
		EWorkbenchBootstrapStatus::InvalidFolderDisplayName);
	reject({ .initialDocumentUri = Parse(L"untitled:") }, EWorkbenchBootstrapStatus::InvalidInitialDocumentUri);
	reject({ .terminalLaunchDirectoryUri = Parse(L"file:///C:/Launch?bad") },
		EWorkbenchBootstrapStatus::InvalidTerminalLaunchDirectoryUri);
}

TEST(WorkbenchBootstrapContext, TakingAResolvedContextConsumesItsResult)
{
	auto result = ResolveWorkbenchBootstrapContext(Request());
	ASSERT_TRUE(result.Resolved());
	const auto context = std::move(result).TakeContext();
	EXPECT_EQ(L"window-alpha", context.WindowInstanceIdentity());
	EXPECT_EQ(EWorkbenchBootstrapStatus::ContextTaken, result.Status());
	EXPECT_FALSE(result.Resolved());
	EXPECT_FALSE(result.Context());
}

TEST(WorkbenchBootstrapContext, InvalidProfileResolverResultCannotBecomeABootstrapContext)
{
	auto profile = ResolveProfileBootstrapSnapshot("invalid", 1, L"C:\\Profiles\\Sakura");
	EXPECT_EQ(platform::profiles::ProfileBootstrapSnapshotStatus::InvalidProfileId, profile.Status());
	EXPECT_FALSE(profile.Snapshot());
}

} // namespace
