/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "_main/ControlPlatformRecentlyOpenedWorkspaceStore.h"

#include <bcrypt.h>

#include <array>
#include <utility>

namespace {

constexpr char kOwner[] = "workbench.recentlyOpened";
constexpr char kKey[] = "state";

std::string GenerateOperationId()
{
	std::array<std::uint8_t, 16> random{};
	if (::BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
	static constexpr char hex[] = "0123456789abcdef";
	std::string result = "workbench.recentlyOpened-";
	result.reserve(result.size() + random.size() * 2);
	for (const auto value : random) { result.push_back(hex[value >> 4]); result.push_back(hex[value & 0xf]); }
	return result;
}

bool IsValidOperationId(const std::string& value) noexcept
{
	return !value.empty() && value.size() <= platform::storage::kMaximumStorageOperationIdBytes
		&& platform::storage::IsValidStorageUtf8(value, false);
}

} // namespace

CControlPlatformRecentlyOpenedWorkspaceStore::CControlPlatformRecentlyOpenedWorkspaceStore(
	platform::controlipc::CEditorControlPlatformRuntime& runtime, std::string canonicalProfileId) :
	CControlPlatformRecentlyOpenedWorkspaceStore(std::move(canonicalProfileId), {
		.storageCacheCoordinates = [&runtime] { return runtime.StorageCacheCoordinates(); },
		.waitForStorageCacheReady = [&runtime](std::chrono::milliseconds timeout) {
			return runtime.WaitForStorageCacheReady(timeout);
		},
		.find = [&runtime](const platform::storage::StorageAddress& address) { return runtime.Find(address); },
		.apply = [&runtime](const platform::storage::StorageMutationRequest& request) { return runtime.Apply(request); },
		.operationIdFactory = GenerateOperationId,
	})
{
}

CControlPlatformRecentlyOpenedWorkspaceStore::CControlPlatformRecentlyOpenedWorkspaceStore(
	std::string canonicalProfileId, workbench::recent::ControlPlatformRecentlyOpenedWorkspaceStoreDependencies dependencies) :
	m_canonicalProfileId(std::move(canonicalProfileId)), m_dependencies(std::move(dependencies))
{
}

std::optional<platform::storage::StorageAddress> CControlPlatformRecentlyOpenedWorkspaceStore::Address() const noexcept
{
	platform::storage::StorageAddress address{ platform::storage::EStorageScope::Profile, m_canonicalProfileId, kOwner, kKey };
	return address.IsValid() ? std::optional<platform::storage::StorageAddress>(std::move(address)) : std::nullopt;
}

bool CControlPlatformRecentlyOpenedWorkspaceStore::HasUsableDependencies() const noexcept
{
	return m_dependencies.storageCacheCoordinates && m_dependencies.find && m_dependencies.apply && m_dependencies.operationIdFactory;
}

workbench::recent::RecentlyOpenedWorkspaceStoreLoadResult CControlPlatformRecentlyOpenedWorkspaceStore::Load()
{
	using namespace workbench::recent;
	using platform::controlipc::EEditorControlStorageCacheCoordinateCode;
	std::scoped_lock lock(m_mutex);
	m_coordinates.reset();
	if (!HasUsableDependencies() || !Address()) return { ERecentlyOpenedWorkspaceStoreLoadStatus::Failed, std::nullopt, "recent workspace store is not configured" };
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
		return { before.Code() == EEditorControlStorageCacheCoordinateCode::Failed ? ERecentlyOpenedWorkspaceStoreLoadStatus::Failed : ERecentlyOpenedWorkspaceStoreLoadStatus::Unavailable,
			std::nullopt, "control-platform storage cache is unavailable" };
	}
	const auto entry = m_dependencies.find(*Address());
	const auto after = m_dependencies.storageCacheCoordinates();
	if (!after.IsReady() || !after.Coordinates()->IsForProfile(m_canonicalProfileId)) {
		return { after.Code() == EEditorControlStorageCacheCoordinateCode::Failed ? ERecentlyOpenedWorkspaceStoreLoadStatus::Failed : ERecentlyOpenedWorkspaceStoreLoadStatus::Unavailable,
			std::nullopt, "control-platform storage cache is unavailable" };
	}
	if (*before.Coordinates() != *after.Coordinates()) return { ERecentlyOpenedWorkspaceStoreLoadStatus::Unavailable, std::nullopt, "control-platform storage changed during recent history load" };
	m_coordinates = *after.Coordinates();
	if (!entry) return { ERecentlyOpenedWorkspaceStoreLoadStatus::NotFound, std::nullopt, {} };
	if (entry->Address() != *Address() || entry->Target() != platform::storage::EStorageTarget::User) {
		return { ERecentlyOpenedWorkspaceStoreLoadStatus::Failed, std::nullopt, "recent workspace storage entry has an invalid scope or target" };
	}
	return { ERecentlyOpenedWorkspaceStoreLoadStatus::Succeeded, entry->Value(), {} };
}

workbench::recent::RecentlyOpenedWorkspaceStoreSaveResult CControlPlatformRecentlyOpenedWorkspaceStore::Save(std::string payload)
{
	using namespace workbench::recent;
	using platform::controlipc::EEditorControlStorageApplyCode;
	std::scoped_lock lock(m_mutex);
	if (!HasUsableDependencies() || !Address() || !m_coordinates) return { ERecentlyOpenedWorkspaceStoreSaveStatus::Failed, "recent workspace save requires a coherent load" };
	if (payload.empty() || payload.size() > platform::storage::kMaximumStorageStringBytes || !platform::storage::IsValidStorageUtf8(payload, false)) {
		return { ERecentlyOpenedWorkspaceStoreSaveStatus::Failed, "recent workspace payload is invalid" };
	}
	const auto operationId = m_dependencies.operationIdFactory();
	if (!IsValidOperationId(operationId)) return { ERecentlyOpenedWorkspaceStoreSaveStatus::Failed, "recent workspace operation identity is invalid" };
	const platform::storage::StorageMutationRequest request{
		operationId,
		m_coordinates->StorageRevision(),
		{ { *Address(), platform::storage::EStorageTarget::User, std::move(payload) } },
	};
	auto result = m_dependencies.apply(request);
	if (result.Code() == EEditorControlStorageApplyCode::RetryWithSameOperationId) result = m_dependencies.apply(request);
	if (result.Succeeded()) {
		m_coordinates->Observe(result);
		return { ERecentlyOpenedWorkspaceStoreSaveStatus::Succeeded, {} };
	}
	if (result.Code() == EEditorControlStorageApplyCode::ConflictResnapshotScheduled || result.Code() == EEditorControlStorageApplyCode::ResnapshotScheduled) {
		return { ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "recent workspace storage conflict requires resnapshot" };
	}
	if (result.Code() == EEditorControlStorageApplyCode::NotReady || result.Code() == EEditorControlStorageApplyCode::OperationInFlight
		|| result.Code() == EEditorControlStorageApplyCode::Stopped) {
		return { ERecentlyOpenedWorkspaceStoreSaveStatus::Unavailable, "control-platform storage writer is unavailable" };
	}
	return { ERecentlyOpenedWorkspaceStoreSaveStatus::Failed, "control-platform storage write failed" };
}
