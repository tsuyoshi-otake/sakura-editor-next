/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <sakura/uri/UriIdentity.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace platform::profiles {

//! Durable profile identity.  The registry never changes an existing value.
using UserDataProfileId = std::wstring;
//! Workspace identity is a URI value, never a display path.  Comparisons are
//! delegated to UriIdentityService so Windows file URI aliases converge.
using WorkspaceUri = ::platform::uri::Uri;
using EmptyWindowId = std::wstring;

enum class UserDataProfileKind : unsigned char {
	Default,
	Normal,
	Transient,
};

//! Controls which resources a profile reads from its parent/default profile.
//! The flags describe policy only; resource I/O belongs to the profile storage adapter.
class UserDataProfileResourceInheritance final {
public:
	//! Registry documents and RPC use the same five flags. Bit 4 is reserved
	//! and remains ignored when reading either version-one representation.
	static constexpr std::uint8_t Settings = 1;
	static constexpr std::uint8_t Keybindings = 2;
	static constexpr std::uint8_t Tasks = 4;
	static constexpr std::uint8_t Snippets = 8;
	static constexpr std::uint8_t GlobalState = 32;

	constexpr UserDataProfileResourceInheritance() = default;
	[[nodiscard]] static constexpr UserDataProfileResourceInheritance FromFlags(std::uint8_t flags)
	{
		return UserDataProfileResourceInheritance(flags & (Settings | Keybindings | Tasks | Snippets | GlobalState));
	}
	[[nodiscard]] constexpr std::uint8_t Flags() const noexcept { return m_flags; }
	[[nodiscard]] constexpr bool Inherits(std::uint8_t resource) const noexcept { return (m_flags & resource) != 0; }
	friend constexpr bool operator==(const UserDataProfileResourceInheritance&,
		const UserDataProfileResourceInheritance&) = default;

private:
	explicit constexpr UserDataProfileResourceInheritance(std::uint8_t flags) : m_flags(flags) {}
	std::uint8_t m_flags{};
};

//! An immutable snapshot. Only the registry may change the fields of a live descriptor.
class UserDataProfileDescriptor final {
public:
	UserDataProfileDescriptor() : UserDataProfileDescriptor({}, {}) {}
	UserDataProfileDescriptor(UserDataProfileId profileId, std::wstring displayName,
		UserDataProfileKind kind = UserDataProfileKind::Normal, std::vector<std::wstring> legacyAliases = {},
		UserDataProfileResourceInheritance resourceInheritance = {})
		: m_profileId(std::move(profileId)), m_displayName(std::move(displayName)), m_kind(kind),
		  m_legacyAliases(std::move(legacyAliases)), m_resourceInheritance(resourceInheritance) {}

	[[nodiscard]] const UserDataProfileId& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] const std::wstring& DisplayName() const noexcept { return m_displayName; }
	[[nodiscard]] UserDataProfileKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const std::vector<std::wstring>& LegacyAliases() const noexcept { return m_legacyAliases; }
	[[nodiscard]] UserDataProfileResourceInheritance ResourceInheritance() const noexcept { return m_resourceInheritance; }

	//! The dispatch operation decides whether a creation is transient.
	[[nodiscard]] UserDataProfileDescriptor ForCreation(UserDataProfileKind kind) &&
	{
		return { std::move(m_profileId), std::move(m_displayName), kind, std::move(m_legacyAliases), m_resourceInheritance };
	}
	friend bool operator==(const UserDataProfileDescriptor&, const UserDataProfileDescriptor&) = default;

private:
	friend class UserDataProfileRegistry;
	UserDataProfileId m_profileId;
	std::wstring m_displayName;
	UserDataProfileKind m_kind;
	std::vector<std::wstring> m_legacyAliases;
	UserDataProfileResourceInheritance m_resourceInheritance;
};

enum class UserDataProfileOperationStatus : unsigned char {
	Applied,
	NoChange,
	InvalidArgument,
	ProfileNotFound,
	DuplicateProfileId,
	DuplicateDisplayName,
	DuplicateLegacyAlias,
	DefaultProfileProtected,
	AssociationNotFound,
	AssociationConflict,
};

//! Every mutating request reaches an explicit terminal state.  A successful
//! no-op deliberately retains the current revision.
class UserDataProfileOperationResult final {
public:
	UserDataProfileOperationResult() : UserDataProfileOperationResult(UserDataProfileOperationStatus::InvalidArgument, 0) {}
	UserDataProfileOperationResult(UserDataProfileOperationStatus status, std::uint64_t revision,
		UserDataProfileId profileId = {}, std::size_t removedTransientProfiles = 0)
		: m_status(status), m_revision(revision), m_profileId(std::move(profileId)),
		  m_removedTransientProfiles(removedTransientProfiles) {}

	[[nodiscard]] UserDataProfileOperationStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const UserDataProfileId& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] std::size_t RemovedTransientProfiles() const noexcept { return m_removedTransientProfiles; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return Changed() || m_status == UserDataProfileOperationStatus::NoChange;
	}
	[[nodiscard]] bool Changed() const noexcept { return m_status == UserDataProfileOperationStatus::Applied; }

private:
	UserDataProfileOperationStatus m_status;
	std::uint64_t m_revision;
	UserDataProfileId m_profileId;
	std::size_t m_removedTransientProfiles;
};

//! Creation uses the entire descriptor. The registry validates it before
//! installing it, including the kind, duplicate aliases and immutable ID.
using UserDataProfileCreateRequest = UserDataProfileDescriptor;

//! A legacy import only adds aliases and missing associations to an existing
//! profile.  It never overwrites a user-selected display name or association.
class LegacyUserDataProfileMigrationRequest final {
public:
	LegacyUserDataProfileMigrationRequest(UserDataProfileCreateRequest profile,
		std::vector<WorkspaceUri> workspaceUris, std::vector<EmptyWindowId> emptyWindowIds)
		: m_profile(std::move(profile)), m_workspaceUris(std::move(workspaceUris)),
		m_emptyWindowIds(std::move(emptyWindowIds)) {}

	[[nodiscard]] const UserDataProfileCreateRequest& Profile() const noexcept { return m_profile; }
	[[nodiscard]] const std::vector<WorkspaceUri>& WorkspaceUris() const noexcept { return m_workspaceUris; }
	[[nodiscard]] const std::vector<EmptyWindowId>& EmptyWindowIds() const noexcept { return m_emptyWindowIds; }

private:
	UserDataProfileCreateRequest m_profile;
	std::vector<WorkspaceUri> m_workspaceUris;
	std::vector<EmptyWindowId> m_emptyWindowIds;
};

enum class UserDataProfileResolveSource : unsigned char {
	ExplicitProfile,
	WorkspaceAssociation,
	EmptyWindowAssociation,
	DefaultProfile,
};

enum class UserDataProfileResolveStatus : unsigned char {
	Resolved,
	ExplicitProfileNotFound,
};

class UserDataProfileResolveRequest final {
public:
	UserDataProfileResolveRequest() = default;
	explicit UserDataProfileResolveRequest(std::optional<UserDataProfileId> explicitProfileId)
		: m_explicitProfileId(std::move(explicitProfileId)) {}
	UserDataProfileResolveRequest(std::optional<UserDataProfileId> explicitProfileId,
		std::optional<WorkspaceUri> workspaceUri, std::optional<EmptyWindowId> emptyWindowId = {})
		: m_explicitProfileId(std::move(explicitProfileId)), m_workspaceUri(std::move(workspaceUri)),
		  m_emptyWindowId(std::move(emptyWindowId)) {}

	[[nodiscard]] const std::optional<UserDataProfileId>& ExplicitProfileId() const noexcept { return m_explicitProfileId; }
	[[nodiscard]] const std::optional<WorkspaceUri>& Workspace() const noexcept { return m_workspaceUri; }
	[[nodiscard]] const std::optional<EmptyWindowId>& EmptyWindow() const noexcept { return m_emptyWindowId; }

private:
	std::optional<UserDataProfileId> m_explicitProfileId;
	std::optional<WorkspaceUri> m_workspaceUri;
	std::optional<EmptyWindowId> m_emptyWindowId;
};

class UserDataProfileResolveResult final {
public:
	UserDataProfileResolveResult() : UserDataProfileResolveResult(UserDataProfileResolveStatus::ExplicitProfileNotFound, 0) {}
	UserDataProfileResolveResult(UserDataProfileResolveStatus status, std::uint64_t revision,
		UserDataProfileResolveSource source = UserDataProfileResolveSource::DefaultProfile,
		std::optional<UserDataProfileDescriptor> profile = {})
		: m_status(status), m_revision(revision), m_source(source), m_profile(std::move(profile)) {}

	[[nodiscard]] UserDataProfileResolveStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] UserDataProfileResolveSource Source() const noexcept { return m_source; }
	[[nodiscard]] const std::optional<UserDataProfileDescriptor>& Profile() const noexcept { return m_profile; }

	[[nodiscard]] bool Resolved() const noexcept
	{
		return m_status == UserDataProfileResolveStatus::Resolved && m_profile.has_value();
	}

private:
	UserDataProfileResolveStatus m_status;
	std::uint64_t m_revision;
	UserDataProfileResolveSource m_source;
	std::optional<UserDataProfileDescriptor> m_profile;
};

//! Complete registry state used only at the control-owned durable boundary.
//! A decoded snapshot is validated before it may replace live data.
class UserDataProfileRegistrySnapshot final {
public:
	UserDataProfileRegistrySnapshot() : UserDataProfileRegistrySnapshot(0, {}) {}
	UserDataProfileRegistrySnapshot(std::uint64_t revision, UserDataProfileId defaultProfileId,
		std::vector<UserDataProfileDescriptor> profiles = {},
		std::vector<std::pair<WorkspaceUri, UserDataProfileId>> workspaceAssociations = {},
		std::vector<std::pair<EmptyWindowId, UserDataProfileId>> emptyWindowAssociations = {})
		: m_revision(revision), m_defaultProfileId(std::move(defaultProfileId)), m_profiles(std::move(profiles)),
		  m_workspaceAssociations(std::move(workspaceAssociations)),
		  m_emptyWindowAssociations(std::move(emptyWindowAssociations)) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const UserDataProfileId& DefaultProfileId() const noexcept { return m_defaultProfileId; }
	[[nodiscard]] const std::vector<UserDataProfileDescriptor>& Profiles() const noexcept { return m_profiles; }
	[[nodiscard]] const std::vector<std::pair<WorkspaceUri, UserDataProfileId>>& WorkspaceAssociations() const noexcept { return m_workspaceAssociations; }
	[[nodiscard]] const std::vector<std::pair<EmptyWindowId, UserDataProfileId>>& EmptyWindowAssociations() const noexcept { return m_emptyWindowAssociations; }

	//! Compare persisted data independently of transient revision advances.
	[[nodiscard]] bool SameContent(const UserDataProfileRegistrySnapshot& other) const;
	bool operator==(const UserDataProfileRegistrySnapshot& other) const
	{
		return m_revision == other.m_revision && SameContent(other);
	}

private:
	friend class UserDataProfileRegistry;
	std::uint64_t m_revision;
	UserDataProfileId m_defaultProfileId;
	std::vector<UserDataProfileDescriptor> m_profiles;
	std::vector<std::pair<WorkspaceUri, UserDataProfileId>> m_workspaceAssociations;
	std::vector<std::pair<EmptyWindowId, UserDataProfileId>> m_emptyWindowAssociations;
};

enum class UserDataProfileSnapshotStatus : unsigned char {
	Applied,
	Invalid,
};

//! Control-process-owned, in-memory profile registry.  This class intentionally
//! has no Win32, JSON, INI, filesystem, or UI dependency.  A storage adapter owns
//! persistence and serializes mutations from editor processes before calling it.
class UserDataProfileRegistry final {
public:
	UserDataProfileRegistry();
	~UserDataProfileRegistry() = default;
	UserDataProfileRegistry& operator=(const UserDataProfileRegistry&) = delete;

	//! Stage an isolated edit of trusted, live state. Re-importing a durable
	//! snapshot here would apply document limits to transient profiles and
	//! associations that never belonged to a persisted document.
	[[nodiscard]] UserDataProfileRegistry CopyForMutation() const { return *this; }

	[[nodiscard]] std::uint64_t Revision() const noexcept;
	[[nodiscard]] const UserDataProfileId& DefaultProfileId() const noexcept;
	[[nodiscard]] std::optional<UserDataProfileDescriptor> FindProfile(const UserDataProfileId& profileId) const;
	[[nodiscard]] std::optional<UserDataProfileId> FindProfileByLegacyAlias(const std::wstring& legacyAlias) const;
	[[nodiscard]] std::optional<UserDataProfileId> FindProfileForWorkspace(const WorkspaceUri& workspaceUri) const;
	[[nodiscard]] std::optional<UserDataProfileId> FindProfileForEmptyWindow(const EmptyWindowId& emptyWindowId) const;

	[[nodiscard]] UserDataProfileOperationResult Create(UserDataProfileCreateRequest request);
	[[nodiscard]] UserDataProfileOperationResult Rename(const UserDataProfileId& profileId, std::wstring displayName);
	[[nodiscard]] UserDataProfileOperationResult Remove(const UserDataProfileId& profileId);
	[[nodiscard]] UserDataProfileOperationResult SetLegacyAliases(
		const UserDataProfileId& profileId, std::vector<std::wstring> legacyAliases);
	[[nodiscard]] UserDataProfileOperationResult AssociateWorkspace(
		const UserDataProfileId& profileId, WorkspaceUri workspaceUri);
	[[nodiscard]] UserDataProfileOperationResult AssociateEmptyWindow(
		const UserDataProfileId& profileId, EmptyWindowId emptyWindowId);
	[[nodiscard]] UserDataProfileOperationResult DisassociateWorkspace(const WorkspaceUri& workspaceUri);
	[[nodiscard]] UserDataProfileOperationResult DisassociateEmptyWindow(const EmptyWindowId& emptyWindowId);
	[[nodiscard]] UserDataProfileOperationResult ApplyLegacyMigration(const LegacyUserDataProfileMigrationRequest& request);
	[[nodiscard]] UserDataProfileOperationResult CleanupTransientProfiles();
	[[nodiscard]] UserDataProfileResolveResult Resolve(const UserDataProfileResolveRequest& request) const;
	//! Produces a durable/portable view. Transient profiles and their associations
	//! are deliberately absent unless a control-only rollback snapshot requests them.
	[[nodiscard]] UserDataProfileRegistrySnapshot Snapshot(bool includeTransientProfiles = false) const;
	//! Validates a whole replacement before changing any observable registry state.
	[[nodiscard]] UserDataProfileSnapshotStatus ReplaceSnapshot(UserDataProfileRegistrySnapshot snapshot);

private:
	UserDataProfileRegistry(const UserDataProfileRegistry&) = default;
	using ProfileIndex = std::size_t;

	[[nodiscard]] std::optional<ProfileIndex> FindProfileIndex(const UserDataProfileId& profileId) const;
	[[nodiscard]] bool HasAssociation(const UserDataProfileId& profileId) const;
	[[nodiscard]] std::size_t EraseUnassociatedTransientProfiles();
	[[nodiscard]] static bool IsValidSnapshot(const UserDataProfileRegistrySnapshot& snapshot);
	[[nodiscard]] UserDataProfileOperationResult Complete(
		UserDataProfileOperationStatus status, const UserDataProfileId& profileId = {},
		std::size_t removedTransientProfiles = 0);

	std::uint64_t m_revision = 0;
	UserDataProfileId m_defaultProfileId;
	std::vector<UserDataProfileDescriptor> m_profiles;
	std::vector<std::pair<std::wstring, UserDataProfileId>> m_legacyAliases;
	std::vector<std::pair<WorkspaceUri, UserDataProfileId>> m_workspaceAssociations;
	std::vector<std::pair<EmptyWindowId, UserDataProfileId>> m_emptyWindowAssociations;
};

} // namespace platform::profiles
