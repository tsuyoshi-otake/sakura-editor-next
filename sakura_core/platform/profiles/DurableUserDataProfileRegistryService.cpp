/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/profiles/DurableUserDataProfileRegistryService.h"

#include <algorithm>
#include <limits>

namespace platform::profiles {
namespace {

constexpr std::string_view kOwner = "platform.profiles";
constexpr std::string_view kKey = "user-data-profile-registry-v1";

DurableUserDataProfileRegistryResult Result(DurableUserDataProfileRegistryStatus status,
	std::uint64_t storageRevision, std::uint64_t registryRevision, bool replayed = false)
{
	return { status, storageRevision, registryRevision, replayed };
}

} // namespace

DurableUserDataProfileRegistryService::DurableUserDataProfileRegistryService(
	UserDataProfileRegistry& registry, ::platform::storage::IStorageService& storage) noexcept
	: m_registry(registry), m_storage(storage)
{
}

::platform::storage::StorageAddress DurableUserDataProfileRegistryService::Address()
{
	return { ::platform::storage::EStorageScope::Application, {}, std::string(kOwner), std::string(kKey) };
}

DurableUserDataProfileRegistryResult DurableUserDataProfileRegistryService::Load()
{
	const auto snapshot = m_storage.Snapshot();
	const auto address = Address();
	const auto entry = std::find_if(snapshot.Entries().begin(), snapshot.Entries().end(), [&address](const auto& value) {
		return value.Address() == address && value.Target() == ::platform::storage::EStorageTarget::Machine;
	});
	if (entry == snapshot.Entries().end()) return Result(DurableUserDataProfileRegistryStatus::NotFound, snapshot.Revision(), m_registry.Revision());
	auto decoded = DecodeUserDataProfileRegistryDocument(entry->Value());
	if (decoded.Status() == UserDataProfileRegistryCodecStatus::UnsupportedVersion) {
		return Result(DurableUserDataProfileRegistryStatus::UnsupportedPreserved, snapshot.Revision(), m_registry.Revision());
	}
	if (!decoded.Decoded() || m_registry.ReplaceSnapshot(std::move(decoded).TakeSnapshot()) != UserDataProfileSnapshotStatus::Applied) {
		return Result(DurableUserDataProfileRegistryStatus::CorruptPreserved, snapshot.Revision(), m_registry.Revision());
	}
	return Result(DurableUserDataProfileRegistryStatus::Loaded, snapshot.Revision(), m_registry.Revision());
}

DurableUserDataProfileRegistryResult DurableUserDataProfileRegistryService::Persist(
	std::string operationId, std::optional<std::uint64_t> expectedStorageRevision)
{
	const auto encoded = EncodeUserDataProfileRegistryDocument(m_registry.Snapshot());
	if (encoded.empty()) return Result(DurableUserDataProfileRegistryStatus::InvalidArgument, 0, m_registry.Revision());
	const ::platform::storage::StorageMutationRequest request{
		std::move(operationId), expectedStorageRevision, { { Address(), ::platform::storage::EStorageTarget::Machine, encoded } }
	};
	const auto result = m_storage.Apply(request);
	if (result.Status() == ::platform::storage::EStorageMutationStatus::Conflict) {
		return Result(DurableUserDataProfileRegistryStatus::Conflict, result.Revision(), m_registry.Revision(), result.Replayed());
	}
	if (result.Status() != ::platform::storage::EStorageMutationStatus::Succeeded
		&& result.Status() != ::platform::storage::EStorageMutationStatus::NotApplicable) {
		return Result(DurableUserDataProfileRegistryStatus::StorageFailure, result.Revision(), m_registry.Revision());
	}
	return Result(result.Replayed() ? DurableUserDataProfileRegistryStatus::Replayed : DurableUserDataProfileRegistryStatus::Saved,
		result.Revision(), m_registry.Revision(), result.Replayed());
}

DurableUserDataProfileRegistryResult DurableUserDataProfileRegistryService::Save(
	std::string operationId, std::optional<std::uint64_t> expectedStorageRevision)
{
	return Persist(std::move(operationId), expectedStorageRevision);
}

std::string DurableUserDataProfileRegistryService::ExportPortableDocument() const
{
	return EncodeUserDataProfileRegistryDocument(m_registry.Snapshot());
}

DurableUserDataProfileRegistryResult DurableUserDataProfileRegistryService::ImportPortableDocument(
	std::string_view document, std::string operationId, std::optional<std::uint64_t> expectedStorageRevision)
{
	const auto decoded = DecodeUserDataProfileRegistryDocument(document);
	if (!decoded.Decoded()) return Result(DurableUserDataProfileRegistryStatus::InvalidArgument, 0, m_registry.Revision());
	const auto before = m_registry.Snapshot(true);
	auto profiles = before.Profiles();
	auto workspaces = before.WorkspaceAssociations();
	auto windows = before.EmptyWindowAssociations();
	for (const auto& profile : decoded.Snapshot().Profiles()) {
		// The portable default is a schema anchor, not an instruction to replace
		// this installation's protected default descriptor.
		if (profile.Kind() == UserDataProfileKind::Default) continue;
		if (std::any_of(profiles.begin(), profiles.end(), [&profile](const auto& existing) { return existing.ProfileId() == profile.ProfileId(); }))
			return Result(DurableUserDataProfileRegistryStatus::DuplicateProfileId, 0, m_registry.Revision());
		if (std::any_of(profiles.begin(), profiles.end(), [&profile](const auto& existing) { return existing.DisplayName() == profile.DisplayName(); }))
			return Result(DurableUserDataProfileRegistryStatus::DuplicateDisplayName, 0, m_registry.Revision());
		profiles.push_back(profile);
	}
	for (const auto& association : decoded.Snapshot().WorkspaceAssociations()) {
		if (m_registry.FindProfileForWorkspace(association.first)) return Result(DurableUserDataProfileRegistryStatus::AssociationConflict, 0, m_registry.Revision());
		workspaces.push_back(association);
	}
	for (const auto& association : decoded.Snapshot().EmptyWindowAssociations()) {
		if (m_registry.FindProfileForEmptyWindow(association.first)) return Result(DurableUserDataProfileRegistryStatus::AssociationConflict, 0, m_registry.Revision());
		windows.push_back(association);
	}
	if (before.Revision() == (std::numeric_limits<std::uint64_t>::max)()) {
		return Result(DurableUserDataProfileRegistryStatus::InvalidArgument, 0, before.Revision());
	}
	UserDataProfileRegistrySnapshot merged{ before.Revision() + 1, before.DefaultProfileId(), std::move(profiles),
		std::move(workspaces), std::move(windows) };
	if (m_registry.ReplaceSnapshot(std::move(merged)) != UserDataProfileSnapshotStatus::Applied) return Result(DurableUserDataProfileRegistryStatus::InvalidArgument, 0, before.Revision());
	const auto persisted = Persist(std::move(operationId), expectedStorageRevision);
	if (!persisted.Succeeded()) (void)m_registry.ReplaceSnapshot(before);
	return persisted;
}

UserDataProfileResolveResult DurableUserDataProfileRegistryService::Resolve(const UserDataProfileResolveRequest& request) const
{
	return m_registry.Resolve(request);
}

} // namespace platform::profiles
