/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "_main/ControlPlatformProjectCatalogStore.h"

#include <bcrypt.h>

#include <array>
#include <utility>

namespace {

constexpr char kOwner[] = "workbench.projects";

std::string GenerateOperationId()
{
	std::array<std::uint8_t, 16> random{};
	if (::BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
	static constexpr char hex[] = "0123456789abcdef";
	std::string result = "workbench.projects-";
	result.reserve(result.size() + random.size() * 2);
	for (const auto value : random) {
		result.push_back(hex[value >> 4]);
		result.push_back(hex[value & 0xf]);
	}
	return result;
}

bool IsValidOperationId(const std::string& value) noexcept
{
	return !value.empty() && value.size() <= platform::storage::kMaximumStorageOperationIdBytes
		&& platform::storage::IsValidStorageUtf8(value, false);
}

} // namespace

CControlPlatformProjectCatalogStore::CControlPlatformProjectCatalogStore(
	platform::controlipc::CEditorControlPlatformRuntime& runtime,
	std::string canonicalProfileId,
	std::string key) :
	CControlPlatformProjectCatalogStore(std::move(canonicalProfileId), {
		.storageCacheCoordinates = [&runtime] { return runtime.StorageCacheCoordinates(); },
		.waitForStorageCacheReady = [&runtime](const std::chrono::milliseconds timeout) {
			return runtime.WaitForStorageCacheReady(timeout);
		},
		.find = [&runtime](const platform::storage::StorageAddress& address) {
			return runtime.Find(address);
		},
		.apply = [&runtime](const platform::storage::StorageMutationRequest& request) {
			return runtime.Apply(request);
		},
		.operationIdFactory = GenerateOperationId,
	}, std::move(key))
{
}

CControlPlatformProjectCatalogStore::CControlPlatformProjectCatalogStore(
	std::string canonicalProfileId,
	workbench::projects::ControlPlatformProjectCatalogStoreDependencies dependencies,
	std::string key) :
	m_canonicalProfileId(std::move(canonicalProfileId)),
	m_key(std::move(key)),
	m_dependencies(std::move(dependencies))
{
}

std::optional<platform::storage::StorageAddress>
CControlPlatformProjectCatalogStore::Address() const noexcept
{
	platform::storage::StorageAddress address{
		platform::storage::EStorageScope::Profile, m_canonicalProfileId, kOwner, m_key };
	return address.IsValid()
		? std::optional<platform::storage::StorageAddress>(std::move(address)) : std::nullopt;
}

bool CControlPlatformProjectCatalogStore::HasUsableDependencies() const noexcept
{
	return m_dependencies.storageCacheCoordinates && m_dependencies.find
		&& m_dependencies.apply && m_dependencies.operationIdFactory;
}

workbench::projects::ProjectCatalogStoreLoadResult
CControlPlatformProjectCatalogStore::Load()
{
	using namespace workbench::projects;
	using platform::controlipc::EEditorControlStorageCacheCoordinateCode;
	std::scoped_lock lock(m_mutex);
	m_coordinates.reset();
	if (!HasUsableDependencies() || !Address()) {
		return { EProjectCatalogStoreLoadStatus::Failed, std::nullopt,
			"project catalog store is not configured" };
	}
	auto before = m_dependencies.storageCacheCoordinates();
	if (before.Code() == EEditorControlStorageCacheCoordinateCode::Resynchronizing
		&& m_dependencies.waitForStorageCacheReady) {
		auto waited = m_dependencies.waitForStorageCacheReady(std::chrono::seconds(2));
		if (waited.IsReady()) {
			before = { EEditorControlStorageCacheCoordinateCode::Ready, waited.State(),
				std::move(waited).TakeCoordinates(), std::move(waited).TakeDiagnostic() };
		}
	}
	if (!before.IsReady() || !before.Coordinates()->IsForProfile(m_canonicalProfileId)) {
		return { before.Code() == EEditorControlStorageCacheCoordinateCode::Failed
			? EProjectCatalogStoreLoadStatus::Failed : EProjectCatalogStoreLoadStatus::Unavailable,
			std::nullopt, "control-platform storage cache is unavailable" };
	}
	const auto address = Address();
	const auto entry = m_dependencies.find(*address);
	const auto after = m_dependencies.storageCacheCoordinates();
	if (!after.IsReady() || !after.Coordinates()->IsForProfile(m_canonicalProfileId)) {
		return { after.Code() == EEditorControlStorageCacheCoordinateCode::Failed
			? EProjectCatalogStoreLoadStatus::Failed : EProjectCatalogStoreLoadStatus::Unavailable,
			std::nullopt, "control-platform storage cache is unavailable" };
	}
	if (*before.Coordinates() != *after.Coordinates()) {
		return { EProjectCatalogStoreLoadStatus::Unavailable, std::nullopt,
			"control-platform storage changed during project catalog load" };
	}
	m_coordinates = *after.Coordinates();
	if (!entry) return { EProjectCatalogStoreLoadStatus::NotFound, std::nullopt, {} };
	if (entry->Address() != *address || entry->Target() != platform::storage::EStorageTarget::User) {
		return { EProjectCatalogStoreLoadStatus::Failed, std::nullopt,
			"project catalog storage entry has an invalid scope or target" };
	}
	return { EProjectCatalogStoreLoadStatus::Succeeded, entry->Value(), {} };
}

workbench::projects::ProjectCatalogStoreSaveResult
CControlPlatformProjectCatalogStore::Save(std::string payload)
{
	using namespace workbench::projects;
	using platform::controlipc::EEditorControlStorageApplyCode;
	std::scoped_lock lock(m_mutex);
	const auto address = Address();
	if (!HasUsableDependencies() || !address || !m_coordinates) {
		return { EProjectCatalogStoreSaveStatus::Failed,
			"project catalog save requires a coherent load" };
	}
	if (payload.empty() || payload.size() > platform::storage::kMaximumStorageStringBytes
		|| !platform::storage::IsValidStorageUtf8(payload, false)) {
		return { EProjectCatalogStoreSaveStatus::Failed, "project catalog payload is invalid" };
	}
	const auto operationId = m_dependencies.operationIdFactory();
	if (!IsValidOperationId(operationId)) {
		return { EProjectCatalogStoreSaveStatus::Failed,
			"project catalog operation identity is invalid" };
	}
	const platform::storage::StorageMutationRequest request{
		operationId,
		m_coordinates->StorageRevision(),
		{ { *address, platform::storage::EStorageTarget::User, std::move(payload) } },
	};
	auto result = m_dependencies.apply(request);
	if (result.Code() == EEditorControlStorageApplyCode::RetryWithSameOperationId) {
		result = m_dependencies.apply(request);
	}
	if (result.Succeeded()) {
		m_coordinates->Observe(result);
		return { EProjectCatalogStoreSaveStatus::Succeeded, {} };
	}
	if (result.Code() == EEditorControlStorageApplyCode::ConflictResnapshotScheduled
		|| result.Code() == EEditorControlStorageApplyCode::ResnapshotScheduled) {
		return { EProjectCatalogStoreSaveStatus::Conflict,
			"project catalog storage conflict requires resnapshot" };
	}
	if (result.Code() == EEditorControlStorageApplyCode::NotReady
		|| result.Code() == EEditorControlStorageApplyCode::OperationInFlight
		|| result.Code() == EEditorControlStorageApplyCode::Stopped) {
		return { EProjectCatalogStoreSaveStatus::Unavailable,
			"control-platform storage writer is unavailable" };
	}
	return { EProjectCatalogStoreSaveStatus::Failed,
		"control-platform storage write failed" };
}
