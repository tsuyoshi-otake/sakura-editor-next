/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"

#include "platform/profiles/UserDataProfileBootstrap.h"

#include "platform/profiles/UserDataProfileIdentity.h"
#include "platform/profiles/UserDataProfileRegistryCodec.h"

#include <algorithm>
#include <utility>

namespace platform::profiles {
namespace {

constexpr std::size_t kMaximumControlProfileRootCharacters = 4096;
constexpr std::size_t kMaximumProfiles = 256;
constexpr std::size_t kMaximumAssociations = 1024;

bool IsSeparator(wchar_t character) noexcept
{
	return character == L'\\' || character == L'/';
}

bool IsDotComponent(std::wstring_view path) noexcept
{
	std::size_t componentStart = 0;
	while (componentStart < path.size()) {
		while (componentStart < path.size() && IsSeparator(path[componentStart])) ++componentStart;
		const auto componentEnd = path.find_first_of(L"\\/", componentStart);
		const auto component = path.substr(componentStart, componentEnd - componentStart);
		if (component == L"." || component == L"..") return true;
		if (componentEnd == std::wstring_view::npos) break;
		componentStart = componentEnd + 1;
	}
	return false;
}

bool IsNormalizedAbsoluteWindowsDirectory(std::wstring_view directory) noexcept
{
	if (directory.empty() || directory.size() > kMaximumControlProfileRootCharacters || IsDotComponent(directory)) return false;
	if (directory.size() >= 4 && directory[0] == L'\\' && directory[1] == L'\\'
		&& (directory[2] == L'?' || directory[2] == L'.') && IsSeparator(directory[3])) return false;

	const bool drivePath = directory.size() >= 3
		&& ((directory[0] >= L'A' && directory[0] <= L'Z') || (directory[0] >= L'a' && directory[0] <= L'z'))
		&& directory[1] == L':' && IsSeparator(directory[2]);
	const bool uncPath = directory.size() > 2 && directory[0] == L'\\' && directory[1] == L'\\';
	if (!drivePath && !uncPath) return false;
	for (std::size_t index = drivePath ? 3 : 2; index < directory.size(); ++index) {
		if (IsSeparator(directory[index]) && index + 1 < directory.size() && IsSeparator(directory[index + 1])) return false;
	}
	return true;
}

bool IsKnownProfileKind(UserDataProfileKind kind) noexcept
{
	return kind == UserDataProfileKind::Default || kind == UserDataProfileKind::Normal || kind == UserDataProfileKind::Transient;
}

std::wstring JoinWindowsPath(std::wstring_view directory, std::wstring_view child)
{
	std::wstring result(directory);
	if (!result.empty() && !IsSeparator(result.back())) result.push_back(L'\\');
	result.append(child);
	return result;
}

UserDataProfileBootstrapResult Failed(UserDataProfileBootstrapStatus status)
{
	return { status, std::nullopt };
}

bool IsValidSnapshot(const UserDataProfileRegistrySnapshot& snapshot) noexcept
{
	if (!IsOpaqueUserDataProfileId(snapshot.DefaultProfileId()) || snapshot.Profiles().empty() || snapshot.Profiles().size() > kMaximumProfiles
		|| snapshot.WorkspaceAssociations().size() > kMaximumAssociations || snapshot.EmptyWindowAssociations().size() > kMaximumAssociations) return false;

	bool foundDefault = false;
	for (auto current = snapshot.Profiles().begin(); current != snapshot.Profiles().end(); ++current) {
		if (!IsOpaqueUserDataProfileId(current->ProfileId()) || current->DisplayName().empty() || current->DisplayName().size() > 1024
			|| !IsKnownProfileKind(current->Kind())) return false;
		if (std::any_of(snapshot.Profiles().begin(), current, [&current](const auto& existing) {
			return existing.ProfileId() == current->ProfileId() || existing.DisplayName() == current->DisplayName();
		})) return false;
		if (current->ProfileId() == snapshot.DefaultProfileId()) {
			if (current->Kind() != UserDataProfileKind::Default || foundDefault) return false;
			foundDefault = true;
		} else if (current->Kind() == UserDataProfileKind::Default) return false;
	}
	if (!foundDefault) return false;

	auto containsProfile = [&snapshot](const UserDataProfileId& profileId) {
		return std::any_of(snapshot.Profiles().begin(), snapshot.Profiles().end(), [&profileId](const auto& profile) {
			return profile.ProfileId() == profileId;
		});
	};
	for (auto current = snapshot.WorkspaceAssociations().begin(); current != snapshot.WorkspaceAssociations().end(); ++current) {
		if (!containsProfile(current->second)
			|| std::any_of(snapshot.WorkspaceAssociations().begin(), current, [&current](const auto& existing) {
				return ::platform::uri::UriIdentityService::IsEqual(existing.first, current->first);
			})) return false;
	}
	for (auto current = snapshot.EmptyWindowAssociations().begin(); current != snapshot.EmptyWindowAssociations().end(); ++current) {
		if (!IsStableEmptyWindowIdentity(current->first) || !containsProfile(current->second)
			|| std::any_of(snapshot.EmptyWindowAssociations().begin(), current, [&current](const auto& existing) {
				return existing.first == current->first;
			})) return false;
	}
	return true;
}

std::optional<UserDataProfileDescriptor> FindProfile(
	const UserDataProfileRegistrySnapshot& snapshot, const UserDataProfileId& profileId)
{
	const auto found = std::find_if(snapshot.Profiles().begin(), snapshot.Profiles().end(), [&profileId](const auto& profile) {
		return profile.ProfileId() == profileId;
	});
	return found == snapshot.Profiles().end() ? std::nullopt : std::optional<UserDataProfileDescriptor>(*found);
}

std::optional<UserDataProfileId> FindWorkspaceProfile(
	const UserDataProfileRegistrySnapshot& snapshot, const WorkspaceUri& workspaceUri)
{
	const auto found = std::find_if(snapshot.WorkspaceAssociations().begin(), snapshot.WorkspaceAssociations().end(), [&workspaceUri](const auto& association) {
		return ::platform::uri::UriIdentityService::IsEqual(association.first, workspaceUri);
	});
	return found == snapshot.WorkspaceAssociations().end() ? std::nullopt : std::optional<UserDataProfileId>(found->second);
}

std::optional<UserDataProfileId> FindEmptyWindowProfile(
	const UserDataProfileRegistrySnapshot& snapshot, const EmptyWindowId& emptyWindowId)
{
	const auto found = std::find_if(snapshot.EmptyWindowAssociations().begin(), snapshot.EmptyWindowAssociations().end(), [&emptyWindowId](const auto& association) {
		return association.first == emptyWindowId;
	});
	return found == snapshot.EmptyWindowAssociations().end() ? std::nullopt : std::optional<UserDataProfileId>(found->second);
}

} // namespace

bool IsStableEmptyWindowIdentity(const EmptyWindowId& value) noexcept
{
	constexpr std::wstring_view kPrefix = L"empty-window:";
	const std::wstring_view identity(value);
	if (!identity.starts_with(kPrefix)) return false;
	const auto suffix = identity.substr(kPrefix.size());
	return suffix.size() >= 8 && suffix.size() <= 128 && std::all_of(suffix.begin(), suffix.end(), [](wchar_t character) {
		return (character >= L'a' && character <= L'z') || (character >= L'A' && character <= L'Z')
			|| (character >= L'0' && character <= L'9') || character == L'-' || character == L'_';
	});
}

UserDataProfileResourceUris::UserDataProfileResourceUris(
	::platform::uri::Uri profileHome, ::platform::uri::Uri settings, ::platform::uri::Uri keybindings,
	::platform::uri::Uri snippets, ::platform::uri::Uri tasks,
	::platform::uri::Uri globalState, ::platform::uri::Uri workingCopies, ::platform::uri::Uri workbenchLayout) noexcept
	: m_profileHome(std::move(profileHome))
	, m_settings(std::move(settings))
	, m_keybindings(std::move(keybindings))
	, m_snippets(std::move(snippets))
	, m_tasks(std::move(tasks))
	, m_globalState(std::move(globalState))
	, m_workingCopies(std::move(workingCopies))
	, m_workbenchLayout(std::move(workbenchLayout))
{
}

UserDataProfileBootstrapSnapshot::UserDataProfileBootstrapSnapshot(
	ControlProfileAuthorityIdentity controlAuthority, std::uint64_t registryRevision,
	UserDataProfileResolveSource selectionSource, UserDataProfileDescriptor selectedProfile,
	UserDataProfileResourceUris resources) noexcept
	: m_controlAuthority(std::move(controlAuthority))
	, m_registryRevision(registryRevision)
	, m_selectionSource(selectionSource)
	, m_selectedProfile(std::move(selectedProfile))
	, m_resources(std::move(resources))
{
}

UserDataProfileBootstrapResult ResolveUserDataProfileBootstrap(
	const UserDataProfileBootstrapRequest& request, const UserDataProfileRegistrySnapshot& registrySnapshot)
{
	if (!IsCanonicalProfileAuthorityId(request.ControlAuthority().AuthorityId())) {
		return Failed(UserDataProfileBootstrapStatus::InvalidControlAuthorityId);
	}
	if (request.ControlAuthority().Generation() == 0) {
		return Failed(UserDataProfileBootstrapStatus::InvalidControlAuthorityGeneration);
	}
	if (!IsNormalizedAbsoluteWindowsDirectory(request.ControlProfileRoot())) {
		return Failed(UserDataProfileBootstrapStatus::InvalidControlProfileRoot);
	}
	if (!IsValidSnapshot(registrySnapshot)) return Failed(UserDataProfileBootstrapStatus::InvalidRegistrySnapshot);
	if (request.Selection().ExplicitProfileId() && !IsOpaqueUserDataProfileId(*request.Selection().ExplicitProfileId())) {
		return Failed(UserDataProfileBootstrapStatus::InvalidProfileId);
	}
	if (request.Selection().EmptyWindow() && !IsStableEmptyWindowIdentity(*request.Selection().EmptyWindow())) {
		return Failed(UserDataProfileBootstrapStatus::InvalidEmptyWindowIdentity);
	}

	UserDataProfileResolveSource selectionSource = UserDataProfileResolveSource::DefaultProfile;
	std::optional<UserDataProfileDescriptor> selectedProfile;
	if (request.Selection().ExplicitProfileId()) {
		selectionSource = UserDataProfileResolveSource::ExplicitProfile;
		selectedProfile = FindProfile(registrySnapshot, *request.Selection().ExplicitProfileId());
		if (!selectedProfile) return Failed(UserDataProfileBootstrapStatus::ProfileNotFound);
	} else if (request.Selection().Workspace()) {
		if (const auto profileId = FindWorkspaceProfile(registrySnapshot, *request.Selection().Workspace())) {
			selectionSource = UserDataProfileResolveSource::WorkspaceAssociation;
			selectedProfile = FindProfile(registrySnapshot, *profileId);
		}
	}
	if (!selectedProfile && request.Selection().EmptyWindow()) {
		if (const auto profileId = FindEmptyWindowProfile(registrySnapshot, *request.Selection().EmptyWindow())) {
			selectionSource = UserDataProfileResolveSource::EmptyWindowAssociation;
			selectedProfile = FindProfile(registrySnapshot, *profileId);
		}
	}
	if (!selectedProfile) selectedProfile = FindProfile(registrySnapshot, registrySnapshot.DefaultProfileId());
	if (!selectedProfile) return Failed(UserDataProfileBootstrapStatus::InvalidRegistrySnapshot);

	std::wstring profileRoot;
	if (request.ResourceRootMode() == UserDataProfileResourceRootMode::ProfileIdNamespace) {
		profileRoot = JoinWindowsPath(request.ControlProfileRoot(), L"user-data-profiles\\" + selectedProfile->ProfileId());
	} else if (request.ResourceRootMode() == UserDataProfileResourceRootMode::LegacyControlRootForDefault
		&& selectedProfile->Kind() == UserDataProfileKind::Default && selectedProfile->ProfileId() == registrySnapshot.DefaultProfileId()) {
		profileRoot = request.ControlProfileRoot();
	} else {
		return Failed(UserDataProfileBootstrapStatus::InvalidResourceRootMode);
	}

	auto profileHome = ::platform::uri::Uri::FromWindowsPath(profileRoot);
	auto settings = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L"settings.json"));
	auto keybindings = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L"keybindings.json"));
	auto snippets = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L"snippets"));
	auto tasks = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L"tasks.json"));
	auto globalState = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L".sakura-platform\\globalState"));
	auto workingCopies = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L".sakura-platform\\workingCopies"));
	auto workbenchLayout = ::platform::uri::Uri::FromWindowsPath(JoinWindowsPath(profileRoot, L".sakura-platform\\workbench\\layout.json"));
	if (!profileHome || !settings || !keybindings || !snippets || !tasks || !globalState || !workingCopies || !workbenchLayout) {
		return Failed(UserDataProfileBootstrapStatus::InvalidResourceIdentity);
	}

	UserDataProfileResourceUris resources(
		std::move(profileHome).TakeValue(), std::move(settings).TakeValue(), std::move(keybindings).TakeValue(),
		std::move(snippets).TakeValue(), std::move(tasks).TakeValue(),
		std::move(globalState).TakeValue(), std::move(workingCopies).TakeValue(), std::move(workbenchLayout).TakeValue());
	return { UserDataProfileBootstrapStatus::Resolved,
		UserDataProfileBootstrapSnapshot(request.ControlAuthority(), registrySnapshot.Revision(), selectionSource,
			std::move(*selectedProfile), std::move(resources)) };
}

UserDataProfileBootstrapResult ResolveUserDataProfileBootstrap(
	const UserDataProfileBootstrapRequest& request, std::string_view registryDocument)
{
	const auto decoded = DecodeUserDataProfileRegistryDocument(registryDocument);
	if (!decoded.Decoded()) return Failed(UserDataProfileBootstrapStatus::InvalidRegistryDocument);
	return ResolveUserDataProfileBootstrap(request, decoded.Snapshot());
}

UserDataProfileBootstrapResult ResolveUserDataProfileBootstrap(
	const UserDataProfileBootstrapRequest& request, const UserDataProfileRegistry& registry)
{
	return ResolveUserDataProfileBootstrap(request, registry.Snapshot(true));
}

} // namespace platform::profiles
