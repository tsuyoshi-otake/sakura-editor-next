/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"

#include "platform/profiles/UserDataProfileRegistry.h"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace platform::profiles {
namespace {

template<class PairVector, class Key>
auto FindAssociation(PairVector& associations, const Key& key)
{
	return std::find_if(associations.begin(), associations.end(), [&key](const auto& association) {
		return association.first == key;
	});
}

template<class PairVector>
auto FindWorkspaceAssociation(PairVector& associations, const WorkspaceUri& workspaceUri)
{
	return std::find_if(associations.begin(), associations.end(), [&workspaceUri](const auto& association) {
		return ::platform::uri::UriIdentityService::IsEqual(association.first, workspaceUri);
	});
}

bool HasDuplicateWorkspaceUri(const std::vector<WorkspaceUri>& workspaceUris)
{
	for (auto current = workspaceUris.begin(); current != workspaceUris.end(); ++current) {
		if (std::any_of(workspaceUris.begin(), current, [&current](const auto& existing) {
			return ::platform::uri::UriIdentityService::IsEqual(existing, *current);
		})) {
			return true;
		}
	}
	return false;
}

template<class StringVector>
bool HasEmptyOrDuplicate(const StringVector& values)
{
	for (auto current = values.begin(); current != values.end(); ++current) {
		if (current->empty() || std::find(values.begin(), current, *current) != current) {
			return true;
		}
	}
	return false;
}

void AppendLegacyAliases(std::vector<std::pair<std::wstring, UserDataProfileId>>& associations,
	const std::vector<std::wstring>& aliases, const UserDataProfileId& profileId)
{
	std::ranges::for_each(aliases, [&](const auto& alias) {
		associations.emplace_back(alias, profileId);
	});
}

bool IsCreatableKind(UserDataProfileKind kind) noexcept
{
	return kind == UserDataProfileKind::Normal || kind == UserDataProfileKind::Transient;
}

} // namespace

UserDataProfileRegistry::UserDataProfileRegistry()
	: m_defaultProfileId(L"default")
{
	m_profiles.push_back({ m_defaultProfileId, L"Default", UserDataProfileKind::Default, {}, {} });
}

std::uint64_t UserDataProfileRegistry::Revision() const noexcept
{
	return m_revision;
}

const UserDataProfileId& UserDataProfileRegistry::DefaultProfileId() const noexcept
{
	return m_defaultProfileId;
}

std::optional<UserDataProfileDescriptor> UserDataProfileRegistry::FindProfile(const UserDataProfileId& profileId) const
{
	const auto index = FindProfileIndex(profileId);
	return index ? std::optional<UserDataProfileDescriptor>(m_profiles[*index]) : std::nullopt;
}

std::optional<UserDataProfileId> UserDataProfileRegistry::FindProfileByLegacyAlias(const std::wstring& legacyAlias) const
{
	const auto found = FindAssociation(m_legacyAliases, legacyAlias);
	return found == m_legacyAliases.end() ? std::nullopt : std::optional<UserDataProfileId>(found->second);
}

std::optional<UserDataProfileId> UserDataProfileRegistry::FindProfileForWorkspace(const WorkspaceUri& workspaceUri) const
{
	const auto found = FindWorkspaceAssociation(m_workspaceAssociations, workspaceUri);
	return found == m_workspaceAssociations.end() ? std::nullopt : std::optional<UserDataProfileId>(found->second);
}

std::optional<UserDataProfileId> UserDataProfileRegistry::FindProfileForEmptyWindow(const EmptyWindowId& emptyWindowId) const
{
	const auto found = FindAssociation(m_emptyWindowAssociations, emptyWindowId);
	return found == m_emptyWindowAssociations.end() ? std::nullopt : std::optional<UserDataProfileId>(found->second);
}

UserDataProfileOperationResult UserDataProfileRegistry::Create(UserDataProfileCreateRequest request)
{
	if (request.ProfileId().empty() || request.DisplayName().empty()
		|| !IsCreatableKind(request.Kind()) || HasEmptyOrDuplicate(request.LegacyAliases())) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument, request.ProfileId());
	}
	if (FindProfileIndex(request.ProfileId())) {
		return Complete(UserDataProfileOperationStatus::DuplicateProfileId, request.ProfileId());
	}
	if (std::any_of(m_profiles.begin(), m_profiles.end(), [&request](const auto& profile) {
		return profile.DisplayName() == request.DisplayName();
	})) {
		return Complete(UserDataProfileOperationStatus::DuplicateDisplayName, request.ProfileId());
	}
	if (std::ranges::any_of(request.LegacyAliases(), [this](const auto& alias) {
		return FindAssociation(m_legacyAliases, alias) != m_legacyAliases.end();
	})) {
		return Complete(UserDataProfileOperationStatus::DuplicateLegacyAlias, request.ProfileId());
	}

	m_profiles.emplace_back(std::move(request));
	AppendLegacyAliases(m_legacyAliases, m_profiles.back().LegacyAliases(), m_profiles.back().ProfileId());
	return Complete(UserDataProfileOperationStatus::Applied, m_profiles.back().ProfileId());
}

UserDataProfileOperationResult UserDataProfileRegistry::Rename(const UserDataProfileId& profileId, std::wstring displayName)
{
	const auto index = FindProfileIndex(profileId);
	if (!index) {
		return Complete(UserDataProfileOperationStatus::ProfileNotFound, profileId);
	}
	if (profileId == m_defaultProfileId) {
		return Complete(UserDataProfileOperationStatus::DefaultProfileProtected, profileId);
	}
	if (displayName.empty()) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument, profileId);
	}
	if (m_profiles[*index].DisplayName() == displayName) {
		return Complete(UserDataProfileOperationStatus::NoChange, profileId);
	}
	if (std::any_of(m_profiles.begin(), m_profiles.end(), [&profileId, &displayName](const auto& profile) {
		return profile.ProfileId() != profileId && profile.DisplayName() == displayName;
	})) {
		return Complete(UserDataProfileOperationStatus::DuplicateDisplayName, profileId);
	}
	m_profiles[*index].m_displayName = std::move(displayName);
	return Complete(UserDataProfileOperationStatus::Applied, profileId);
}

UserDataProfileOperationResult UserDataProfileRegistry::Remove(const UserDataProfileId& profileId)
{
	const auto index = FindProfileIndex(profileId);
	if (!index) {
		return Complete(UserDataProfileOperationStatus::ProfileNotFound, profileId);
	}
	if (profileId == m_defaultProfileId) {
		return Complete(UserDataProfileOperationStatus::DefaultProfileProtected, profileId);
	}
	m_profiles.erase(m_profiles.begin() + static_cast<std::ptrdiff_t>(*index));
	m_legacyAliases.erase(std::remove_if(m_legacyAliases.begin(), m_legacyAliases.end(), [&profileId](const auto& alias) {
		return alias.second == profileId;
	}), m_legacyAliases.end());
	m_workspaceAssociations.erase(std::remove_if(m_workspaceAssociations.begin(), m_workspaceAssociations.end(), [&profileId](const auto& association) {
		return association.second == profileId;
	}), m_workspaceAssociations.end());
	m_emptyWindowAssociations.erase(std::remove_if(m_emptyWindowAssociations.begin(), m_emptyWindowAssociations.end(), [&profileId](const auto& association) {
		return association.second == profileId;
	}), m_emptyWindowAssociations.end());
	const auto removedTransientProfiles = EraseUnassociatedTransientProfiles();
	return Complete(UserDataProfileOperationStatus::Applied, profileId, removedTransientProfiles);
}

UserDataProfileOperationResult UserDataProfileRegistry::SetLegacyAliases(
	const UserDataProfileId& profileId, std::vector<std::wstring> legacyAliases)
{
	const auto index = FindProfileIndex(profileId);
	if (!index) {
		return Complete(UserDataProfileOperationStatus::ProfileNotFound, profileId);
	}
	if (HasEmptyOrDuplicate(legacyAliases)) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument, profileId);
	}
	if (m_profiles[*index].LegacyAliases() == legacyAliases) {
		return Complete(UserDataProfileOperationStatus::NoChange, profileId);
	}
	for (const auto& alias : legacyAliases) {
		const auto found = FindAssociation(m_legacyAliases, alias);
		if (found != m_legacyAliases.end() && found->second != profileId) {
			return Complete(UserDataProfileOperationStatus::DuplicateLegacyAlias, profileId);
		}
	}
	m_legacyAliases.erase(std::remove_if(m_legacyAliases.begin(), m_legacyAliases.end(), [&profileId](const auto& alias) {
		return alias.second == profileId;
	}), m_legacyAliases.end());
	m_profiles[*index].m_legacyAliases = std::move(legacyAliases);
	AppendLegacyAliases(m_legacyAliases, m_profiles[*index].LegacyAliases(), profileId);
	return Complete(UserDataProfileOperationStatus::Applied, profileId);
}

UserDataProfileOperationResult UserDataProfileRegistry::AssociateWorkspace(
	const UserDataProfileId& profileId, WorkspaceUri workspaceUri)
{
	if (!FindProfileIndex(profileId)) {
		return Complete(UserDataProfileOperationStatus::ProfileNotFound, profileId);
	}
	const auto found = FindWorkspaceAssociation(m_workspaceAssociations, workspaceUri);
	if (found != m_workspaceAssociations.end() && found->second == profileId) {
		return Complete(UserDataProfileOperationStatus::NoChange, profileId);
	}
	if (found == m_workspaceAssociations.end()) {
		m_workspaceAssociations.emplace_back(std::move(workspaceUri), profileId);
	}
	else {
		found->second = profileId;
	}
	return Complete(UserDataProfileOperationStatus::Applied, profileId, EraseUnassociatedTransientProfiles());
}

UserDataProfileOperationResult UserDataProfileRegistry::AssociateEmptyWindow(
	const UserDataProfileId& profileId, EmptyWindowId emptyWindowId)
{
	if (emptyWindowId.empty()) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument, profileId);
	}
	if (!FindProfileIndex(profileId)) {
		return Complete(UserDataProfileOperationStatus::ProfileNotFound, profileId);
	}
	const auto found = FindAssociation(m_emptyWindowAssociations, emptyWindowId);
	if (found != m_emptyWindowAssociations.end() && found->second == profileId) {
		return Complete(UserDataProfileOperationStatus::NoChange, profileId);
	}
	if (found == m_emptyWindowAssociations.end()) {
		m_emptyWindowAssociations.emplace_back(std::move(emptyWindowId), profileId);
	}
	else {
		found->second = profileId;
	}
	return Complete(UserDataProfileOperationStatus::Applied, profileId, EraseUnassociatedTransientProfiles());
}

UserDataProfileOperationResult UserDataProfileRegistry::DisassociateWorkspace(const WorkspaceUri& workspaceUri)
{
	const auto found = FindWorkspaceAssociation(m_workspaceAssociations, workspaceUri);
	if (found == m_workspaceAssociations.end()) {
		return Complete(UserDataProfileOperationStatus::AssociationNotFound);
	}
	const auto profileId = found->second;
	m_workspaceAssociations.erase(found);
	return Complete(UserDataProfileOperationStatus::Applied, profileId, EraseUnassociatedTransientProfiles());
}

UserDataProfileOperationResult UserDataProfileRegistry::DisassociateEmptyWindow(const EmptyWindowId& emptyWindowId)
{
	if (emptyWindowId.empty()) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument);
	}
	const auto found = FindAssociation(m_emptyWindowAssociations, emptyWindowId);
	if (found == m_emptyWindowAssociations.end()) {
		return Complete(UserDataProfileOperationStatus::AssociationNotFound);
	}
	const auto profileId = found->second;
	m_emptyWindowAssociations.erase(found);
	return Complete(UserDataProfileOperationStatus::Applied, profileId, EraseUnassociatedTransientProfiles());
}

UserDataProfileOperationResult UserDataProfileRegistry::ApplyLegacyMigration(const LegacyUserDataProfileMigrationRequest& request)
{
	const auto& profile = request.Profile();
	if (profile.ProfileId().empty() || profile.DisplayName().empty() || !IsCreatableKind(profile.Kind())
		|| HasEmptyOrDuplicate(profile.LegacyAliases()) || HasDuplicateWorkspaceUri(request.WorkspaceUris())
		|| HasEmptyOrDuplicate(request.EmptyWindowIds())) {
		return Complete(UserDataProfileOperationStatus::InvalidArgument, profile.ProfileId());
	}
	const auto profileIndex = FindProfileIndex(profile.ProfileId());
	if (!profileIndex && std::any_of(m_profiles.begin(), m_profiles.end(), [&profile](const auto& existing) {
		return existing.DisplayName() == profile.DisplayName();
	})) {
		return Complete(UserDataProfileOperationStatus::DuplicateDisplayName, profile.ProfileId());
	}
	for (const auto& alias : profile.LegacyAliases()) {
		const auto found = FindAssociation(m_legacyAliases, alias);
		if (found != m_legacyAliases.end() && found->second != profile.ProfileId()) {
			return Complete(UserDataProfileOperationStatus::DuplicateLegacyAlias, profile.ProfileId());
		}
	}
	for (const auto& workspaceUri : request.WorkspaceUris()) {
		const auto found = FindWorkspaceAssociation(m_workspaceAssociations, workspaceUri);
		if (found != m_workspaceAssociations.end() && found->second != profile.ProfileId()) {
			return Complete(UserDataProfileOperationStatus::AssociationConflict, profile.ProfileId());
		}
	}
	for (const auto& emptyWindowId : request.EmptyWindowIds()) {
		const auto found = FindAssociation(m_emptyWindowAssociations, emptyWindowId);
		if (found != m_emptyWindowAssociations.end() && found->second != profile.ProfileId()) {
			return Complete(UserDataProfileOperationStatus::AssociationConflict, profile.ProfileId());
		}
	}

	bool changed = false;
	if (!profileIndex) {
		m_profiles.push_back({ profile.ProfileId(), profile.DisplayName(), profile.Kind(), {}, profile.ResourceInheritance() });
		changed = true;
	}
	const auto currentIndex = FindProfileIndex(profile.ProfileId());
	for (const auto& alias : profile.LegacyAliases()) {
		if (FindAssociation(m_legacyAliases, alias) == m_legacyAliases.end()) {
			m_profiles[*currentIndex].m_legacyAliases.emplace_back(alias);
			m_legacyAliases.emplace_back(alias, profile.ProfileId());
			changed = true;
		}
	}
	for (const auto& workspaceUri : request.WorkspaceUris()) {
		if (FindWorkspaceAssociation(m_workspaceAssociations, workspaceUri) == m_workspaceAssociations.end()) {
			m_workspaceAssociations.emplace_back(workspaceUri, profile.ProfileId());
			changed = true;
		}
	}
	for (const auto& emptyWindowId : request.EmptyWindowIds()) {
		if (FindAssociation(m_emptyWindowAssociations, emptyWindowId) == m_emptyWindowAssociations.end()) {
			m_emptyWindowAssociations.emplace_back(emptyWindowId, profile.ProfileId());
			changed = true;
		}
	}
	return Complete(changed ? UserDataProfileOperationStatus::Applied : UserDataProfileOperationStatus::NoChange, profile.ProfileId());
}

UserDataProfileOperationResult UserDataProfileRegistry::CleanupTransientProfiles()
{
	const auto removedTransientProfiles = EraseUnassociatedTransientProfiles();
	return Complete(removedTransientProfiles == 0 ? UserDataProfileOperationStatus::NoChange : UserDataProfileOperationStatus::Applied,
		{}, removedTransientProfiles);
}

UserDataProfileResolveResult UserDataProfileRegistry::Resolve(const UserDataProfileResolveRequest& request) const
{
	auto resolved = [this](const UserDataProfileId& profileId, UserDataProfileResolveSource source) {
		auto profile = FindProfile(profileId);
		return UserDataProfileResolveResult{ profile ? UserDataProfileResolveStatus::Resolved : UserDataProfileResolveStatus::ExplicitProfileNotFound,
			m_revision, source, std::move(profile) };
	};
	if (request.ExplicitProfileId()) {
		return resolved(*request.ExplicitProfileId(), UserDataProfileResolveSource::ExplicitProfile);
	}
	if (request.Workspace()) {
		if (const auto profileId = FindProfileForWorkspace(*request.Workspace())) {
			return resolved(*profileId, UserDataProfileResolveSource::WorkspaceAssociation);
		}
	}
	if (request.EmptyWindow()) {
		if (const auto profileId = FindProfileForEmptyWindow(*request.EmptyWindow())) {
			return resolved(*profileId, UserDataProfileResolveSource::EmptyWindowAssociation);
		}
	}
	return resolved(m_defaultProfileId, UserDataProfileResolveSource::DefaultProfile);
}

UserDataProfileRegistrySnapshot UserDataProfileRegistry::Snapshot(bool includeTransientProfiles) const
{
	if (includeTransientProfiles) {
		return { m_revision, m_defaultProfileId, m_profiles, m_workspaceAssociations, m_emptyWindowAssociations };
	}
	// String views refer to the live registry for the duration of this const
	// operation. Filter both association lists against one set of durable IDs.
	std::unordered_set<std::wstring_view> persisted;
	std::vector<UserDataProfileDescriptor> profiles;
	for (const auto& profile : m_profiles) {
		if (profile.Kind() == UserDataProfileKind::Transient) continue;
		persisted.emplace(profile.ProfileId());
		profiles.push_back(profile);
	}
	const auto filter = [&persisted](const auto& entries) {
		std::decay_t<decltype(entries)> retained;
		std::ranges::copy_if(entries, std::back_inserter(retained), [&persisted](const auto& entry) {
			return persisted.contains(entry.second);
		});
		return retained;
	};
	return { m_revision, m_defaultProfileId, std::move(profiles),
		filter(m_workspaceAssociations), filter(m_emptyWindowAssociations) };
}

UserDataProfileSnapshotStatus UserDataProfileRegistry::ReplaceSnapshot(UserDataProfileRegistrySnapshot snapshot)
{
	if (!IsValidSnapshot(snapshot)) return UserDataProfileSnapshotStatus::Invalid;

	std::vector<std::pair<std::wstring, UserDataProfileId>> aliases;
	for (const auto& profile : snapshot.Profiles()) {
		AppendLegacyAliases(aliases, profile.LegacyAliases(), profile.ProfileId());
	}
	m_revision = snapshot.Revision();
	m_defaultProfileId = std::move(snapshot.m_defaultProfileId);
	m_profiles = std::move(snapshot.m_profiles);
	m_legacyAliases = std::move(aliases);
	m_workspaceAssociations = std::move(snapshot.m_workspaceAssociations);
	m_emptyWindowAssociations = std::move(snapshot.m_emptyWindowAssociations);
	return UserDataProfileSnapshotStatus::Applied;
}

std::optional<UserDataProfileRegistry::ProfileIndex> UserDataProfileRegistry::FindProfileIndex(const UserDataProfileId& profileId) const
{
	const auto found = std::find_if(m_profiles.begin(), m_profiles.end(), [&profileId](const auto& profile) {
		return profile.ProfileId() == profileId;
	});
	if (found == m_profiles.end()) {
		return std::nullopt;
	}
	return static_cast<ProfileIndex>(std::distance(m_profiles.begin(), found));
}

bool UserDataProfileRegistry::HasAssociation(const UserDataProfileId& profileId) const
{
	const auto isAssociated = [&profileId](const auto& association) { return association.second == profileId; };
	return std::any_of(m_workspaceAssociations.begin(), m_workspaceAssociations.end(), isAssociated)
		|| std::any_of(m_emptyWindowAssociations.begin(), m_emptyWindowAssociations.end(), isAssociated);
}

std::size_t UserDataProfileRegistry::EraseUnassociatedTransientProfiles()
{
	std::vector<UserDataProfileId> removedProfileIds;
	for (const auto& profile : m_profiles) {
		if (profile.Kind() == UserDataProfileKind::Transient && !HasAssociation(profile.ProfileId())) {
			removedProfileIds.emplace_back(profile.ProfileId());
		}
	}
	for (const auto& profileId : removedProfileIds) {
		const auto index = FindProfileIndex(profileId);
		if (index) {
			m_profiles.erase(m_profiles.begin() + static_cast<std::ptrdiff_t>(*index));
		}
		m_legacyAliases.erase(std::remove_if(m_legacyAliases.begin(), m_legacyAliases.end(), [&profileId](const auto& alias) {
			return alias.second == profileId;
		}), m_legacyAliases.end());
	}
	return removedProfileIds.size();
}

bool UserDataProfileRegistry::IsValidSnapshot(const UserDataProfileRegistrySnapshot& snapshot)
{
	if (snapshot.DefaultProfileId().empty() || snapshot.Profiles().empty() || snapshot.Profiles().size() > 256
		|| snapshot.WorkspaceAssociations().size() > 1024 || snapshot.EmptyWindowAssociations().size() > 1024) return false;
	std::vector<UserDataProfileId> profileIds;
	std::vector<std::wstring> displayNames;
	std::vector<std::wstring> aliases;
	bool foundDefault = false;
	for (const auto& profile : snapshot.Profiles()) {
		if (profile.ProfileId().empty() || profile.DisplayName().empty() || profile.ProfileId().size() > 256
			|| profile.DisplayName().size() > 1024 || HasEmptyOrDuplicate(profile.LegacyAliases())) return false;
		if (std::find(profileIds.begin(), profileIds.end(), profile.ProfileId()) != profileIds.end()
			|| std::find(displayNames.begin(), displayNames.end(), profile.DisplayName()) != displayNames.end()) return false;
		profileIds.push_back(profile.ProfileId());
		displayNames.push_back(profile.DisplayName());
		if (profile.ProfileId() == snapshot.DefaultProfileId()) {
			if (profile.Kind() != UserDataProfileKind::Default || foundDefault) return false;
			foundDefault = true;
		} else if (profile.Kind() == UserDataProfileKind::Default) return false;
		for (const auto& alias : profile.LegacyAliases()) {
			if (std::find(aliases.begin(), aliases.end(), alias) != aliases.end()) return false;
			aliases.push_back(alias);
		}
	}
	if (!foundDefault) return false;
	if (HasDuplicateWorkspaceUri([&snapshot] {
		std::vector<WorkspaceUri> result;
		result.reserve(snapshot.WorkspaceAssociations().size());
		std::ranges::for_each(snapshot.WorkspaceAssociations(), [&result](const auto& association) {
			result.push_back(association.first);
		});
		return result;
	}())) return false;
	std::vector<EmptyWindowId> emptyWindowIds;
	if (std::ranges::any_of(snapshot.WorkspaceAssociations(), [&profileIds](const auto& association) {
		return association.second.empty() || std::find(profileIds.begin(), profileIds.end(), association.second) == profileIds.end();
	})) return false;
	for (const auto& association : snapshot.EmptyWindowAssociations()) {
		if (association.first.empty() || association.second.empty()
			|| std::find(profileIds.begin(), profileIds.end(), association.second) == profileIds.end()
			|| std::find(emptyWindowIds.begin(), emptyWindowIds.end(), association.first) != emptyWindowIds.end()) return false;
		emptyWindowIds.push_back(association.first);
	}
	return true;
}

bool UserDataProfileRegistrySnapshot::SameContent(const UserDataProfileRegistrySnapshot& other) const
{
	if (m_defaultProfileId != other.m_defaultProfileId || m_profiles != other.m_profiles
		|| m_workspaceAssociations.size() != other.m_workspaceAssociations.size()
		|| m_emptyWindowAssociations != other.m_emptyWindowAssociations) return false;
	for (std::size_t index = 0; index < m_workspaceAssociations.size(); ++index) {
		const auto& left = m_workspaceAssociations[index];
		const auto& right = other.m_workspaceAssociations[index];
		if (left.second != right.second || !::platform::uri::UriIdentityService::IsEqual(left.first, right.first)) return false;
	}
	return true;
}

UserDataProfileOperationResult UserDataProfileRegistry::Complete(
	UserDataProfileOperationStatus status, const UserDataProfileId& profileId, std::size_t removedTransientProfiles)
{
	if (status == UserDataProfileOperationStatus::Applied) {
		++m_revision;
	}
	return { status, m_revision, profileId, removedTransientProfiles };
}

} // namespace platform::profiles
