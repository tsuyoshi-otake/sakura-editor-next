/*! @file @brief Control-owned persistence and selection boundary for user profiles. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/profiles/UserDataProfileRegistryCodec.h"
#include <sakura/storage/IStorageService.h>

#include <optional>

namespace platform::profiles {

enum class DurableUserDataProfileRegistryStatus : unsigned char {
	Loaded,
	NotFound,
	Saved,
	Replayed,
	Conflict,
	StorageFailure,
	CorruptPreserved,
	UnsupportedPreserved,
	InvalidArgument,
	DuplicateProfileId,
	DuplicateDisplayName,
	AssociationConflict,
};

class DurableUserDataProfileRegistryResult final {
public:
	DurableUserDataProfileRegistryResult() : DurableUserDataProfileRegistryResult(DurableUserDataProfileRegistryStatus::StorageFailure) {}
	explicit DurableUserDataProfileRegistryResult(DurableUserDataProfileRegistryStatus status)
		: DurableUserDataProfileRegistryResult(status, 0) {}
	DurableUserDataProfileRegistryResult(DurableUserDataProfileRegistryStatus status,
		std::uint64_t storageRevision, std::uint64_t registryRevision = 0, bool replayed = false)
		: m_status(status), m_storageRevision(storageRevision), m_registryRevision(registryRevision),
		  m_replayed(replayed) {}

	[[nodiscard]] DurableUserDataProfileRegistryStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::uint64_t StorageRevision() const noexcept { return m_storageRevision; }
	[[nodiscard]] std::uint64_t RegistryRevision() const noexcept { return m_registryRevision; }
	[[nodiscard]] bool Replayed() const noexcept { return m_replayed; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == DurableUserDataProfileRegistryStatus::Loaded || m_status == DurableUserDataProfileRegistryStatus::NotFound
			|| m_status == DurableUserDataProfileRegistryStatus::Saved || m_status == DurableUserDataProfileRegistryStatus::Replayed;
	}

private:
	DurableUserDataProfileRegistryStatus m_status;
	std::uint64_t m_storageRevision;
	std::uint64_t m_registryRevision;
	bool m_replayed;
};

//! The only storage entry touched by this adapter. It stores no secrets and no
//! extension implementation data; callers must serialize access in the control process.
class DurableUserDataProfileRegistryService final {
public:
	DurableUserDataProfileRegistryService(UserDataProfileRegistry& registry, ::platform::storage::IStorageService& storage) noexcept;
	[[nodiscard]] DurableUserDataProfileRegistryResult Load();
	//! Pass an explicit global storage revision for conditional publication.
	[[nodiscard]] DurableUserDataProfileRegistryResult Save(std::string operationId)
	{
		return Save(std::move(operationId), std::nullopt);
	}
	[[nodiscard]] DurableUserDataProfileRegistryResult Save(
		std::string operationId, std::optional<std::uint64_t> expectedStorageRevision);
	[[nodiscard]] std::string ExportPortableDocument() const;
	[[nodiscard]] DurableUserDataProfileRegistryResult ImportPortableDocument(
		std::string_view document, std::string operationId)
	{
		return ImportPortableDocument(document, std::move(operationId), std::nullopt);
	}
	[[nodiscard]] DurableUserDataProfileRegistryResult ImportPortableDocument(
		std::string_view document, std::string operationId, std::optional<std::uint64_t> expectedStorageRevision);
	[[nodiscard]] UserDataProfileResolveResult Resolve(const UserDataProfileResolveRequest& request) const;

private:
	[[nodiscard]] static ::platform::storage::StorageAddress Address();
	[[nodiscard]] DurableUserDataProfileRegistryResult Persist(std::string operationId,
		std::optional<std::uint64_t> expectedStorageRevision);

	UserDataProfileRegistry& m_registry;
	::platform::storage::IStorageService& m_storage;
};

} // namespace platform::profiles
