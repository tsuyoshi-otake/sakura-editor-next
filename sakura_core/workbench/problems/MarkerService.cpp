/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/problems/MarkerService.h"

#include <algorithm>
#include <limits>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

namespace workbench::problems {
namespace {

constexpr std::size_t kMaximumCollections = 256U;
constexpr std::size_t kMaximumResourcesPerCollection = 1'024U;
constexpr std::size_t kMaximumMarkersPerResource = 1'024U;
constexpr std::size_t kMaximumMarkerMessageBytes = 4'096U;
constexpr std::size_t kMaximumMarkerMetadataBytes = 256U;
//! VS Code accepts a bounded related-information list on each marker.
constexpr std::size_t kMaximumRelatedInformation = 64U;
constexpr std::size_t kMaximumPayloadBytes = 64U * 1'024U;
constexpr std::size_t kMaximumSubscriptions = 256U;
constexpr std::size_t kMaximumPendingNotifications = 1'024U;
constexpr std::size_t kMaximumResourceUriCharacters = 8'192U;

bool IsValidUtf8Text(const std::string_view value, const bool permitSpace, const std::size_t maximumBytes,
	const bool permitNewlines = false) noexcept
{
	if (value.empty() || value.size() > maximumBytes) return false;
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80) {
			// VS Code marker messages are multiline: tab, LF, and CR are legal
			// inside a message even though they are never legal in an id.
			if (permitNewlines && (first == 0x09 || first == 0x0a || first == 0x0d)) {
				++index;
				continue;
			}
			if (first < (permitSpace ? 0x20 : 0x21) || first == 0x7f) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2 && first <= 0xdf) {
			continuationCount = 1;
			codePoint = first & 0x1f;
		} else if (first >= 0xe0 && first <= 0xef) {
			continuationCount = 2;
			codePoint = first & 0x0f;
		} else if (first >= 0xf0 && first <= 0xf4) {
			continuationCount = 3;
			codePoint = first & 0x07;
		} else {
			return false;
		}
		if (index + continuationCount >= value.size()) return false;
		for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
			const auto next = static_cast<unsigned char>(value[index + continuation]);
			if ((next & 0xc0) != 0x80) return false;
			codePoint = (codePoint << 6) | (next & 0x3f);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)
			|| (codePoint >= 0x80 && codePoint <= 0x9f)) return false;
		index += continuationCount + 1;
	}
	return true;
}

bool IsValidSeverity(const EMarkerSeverity severity) noexcept
{
	return severity == EMarkerSeverity::Error || severity == EMarkerSeverity::Warning
		|| severity == EMarkerSeverity::Information || severity == EMarkerSeverity::Hint;
}

bool IsValidResource(const platform::uri::Uri& resource)
{
	const auto stableResource = resource.ToString();
	return !stableResource.empty() && stableResource.size() <= kMaximumResourceUriCharacters;
}

//! Internally a resource does not repeat the collection identity or own a
//! second copy of its comparison key. Filtering copies only matching markers.
class StoredResource final {
public:
	explicit StoredResource(const ReplaceMarkersRequest& request)
		: m_resource(request.resource), m_markers(request.markers)
	{
		std::sort(m_markers.begin(), m_markers.end(),
			[](const ProblemMarker& first, const ProblemMarker& second) { return first.Before(second); });
	}

	[[nodiscard]] std::optional<ProblemResourceSnapshot> Select(const MarkerCollectionIdentity& collection,
		const std::optional<EMarkerSeverity>& maximum) const
	{
		if (!maximum) return ProblemResourceSnapshot{ m_resource, collection, m_markers };
		std::vector<ProblemMarker> selected;
		std::ranges::copy_if(m_markers, std::back_inserter(selected),
			[&](const auto& marker) { return marker.Severity() <= *maximum; });
		if (selected.empty()) return std::nullopt;
		return ProblemResourceSnapshot{ m_resource, collection, std::move(selected) };
	}

private:
	platform::uri::Uri m_resource;
	std::vector<ProblemMarker> m_markers;
};

} // namespace

std::wstring MarkerService::ResourceKey(const platform::uri::Uri& resource)
{
	return resource.Scheme() == L"vscode-remote" ? resource.ToString()
		: platform::uri::UriIdentityService::MakeComparisonKey(resource);
}

// Committed data and the observer registry form one revision boundary.
// Delivery has its own mutex so a callback never runs with either lock held.
class MarkerService::Model final {
	friend class MarkerService;
public:
	explicit Model(MarkerServiceLimits bounded) : limits(std::move(bounded)) {}
private:
	std::mutex mutex;
	std::uint64_t revision{};
	bool stopped{};
	const MarkerServiceLimits limits;
	//! This registry includes disposed IDs. It is intentionally never evicted before Stop().
	std::map<std::string, std::uint64_t, std::less<>> ownerGenerations;
	//! A disposed generation remains a fence; it must never be resurrected by a late extension callback.
	std::map<std::string, std::uint64_t, std::less<>> disposedOwnerGenerations;
	using Resources = std::map<std::wstring, StoredResource, std::less<>>;
	std::map<MarkerCollectionIdentity, Resources> collections;
	std::shared_ptr<ListenerRegistry> listeners = std::make_shared<ListenerRegistry>();
	MarkerSubscriptionId nextSubscriptionId{ 1 };
	std::uint64_t droppedNotificationCount{};
};

class MarkerService::Delivery final {
	friend class MarkerService;
	std::mutex mutex;
	std::condition_variable drained;
	std::deque<MarkerChange> queue;
	bool dispatching{};
	std::thread::id thread;
};

MarkerService::MarkerService(MarkerServiceLimits limits)
	: m_model(std::make_unique<Model>([&] {
		// A zero host-provided limit must not disable the owner fence.
		if (!limits.maximumOwners) limits.maximumOwners = 1;
		return limits;
	}()))
	, m_delivery(std::make_unique<Delivery>())
{
}

MarkerService::~MarkerService()
{
	(void)Stop();
}

bool MarkerOwner::IsValid() const noexcept
{
	return m_generation != 0 && MarkerService::IsValidStableId(m_id);
}

bool MarkerCollectionIdentity::IsValid() const noexcept
{
	return m_owner.IsValid() && MarkerService::IsValidStableId(m_id);
}

bool MarkerRange::IsValid() const noexcept
{
	return endLine > startLine || (endLine == startLine && endColumn >= startColumn);
}

bool MarkerOperationResult::Succeeded() const noexcept
{
	return status == EMarkerOperationStatus::Replaced || status == EMarkerOperationStatus::Deleted
		|| status == EMarkerOperationStatus::CollectionCleared || status == EMarkerOperationStatus::OwnerDisposed
		|| status == EMarkerOperationStatus::Stopped;
}

bool MarkerService::IsValidStableId(const std::string_view value) noexcept
{
	return IsValidUtf8Text(value, false, 160U);
}

MarkerOperationResult MarkerService::ResultLocked(const EMarkerOperationStatus status) const noexcept
{
	return { status, m_model->revision };
}

bool MarkerService::IsExpectedRevisionCurrentLocked(const std::optional<std::uint64_t>& expectedRevision) const noexcept
{
	return !expectedRevision || *expectedRevision == m_model->revision;
}

bool MarkerService::CanAdvanceRevisionLocked() const noexcept
{
	return m_model->revision != std::numeric_limits<std::uint64_t>::max();
}

bool MarkerService::IsStopped() const noexcept
{
	std::lock_guard lock(m_model->mutex);
	return m_model->stopped;
}

void MarkerService::AdvanceRevisionLocked() noexcept
{
	++m_model->revision;
}

void MarkerService::RemoveOwnerDataLocked(const MarkerOwner& owner) noexcept
{
	for (auto collection = m_model->collections.begin(); collection != m_model->collections.end();) {
		if (collection->first.Owner() == owner) {
			collection = m_model->collections.erase(collection);
		} else {
			++collection;
		}
	}
}

bool MarkerService::EraseResourceLocked(const MarkerCollectionIdentity& key, const std::wstring& resourceKey)
{
	const auto collection = m_model->collections.find(key);
	if (collection == m_model->collections.end() || collection->second.erase(resourceKey) == 0U) return false;
	if (collection->second.empty()) m_model->collections.erase(collection);
	return true;
}

void MarkerService::SaturatingIncrement(std::uint64_t& value) noexcept
{
	if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
}

bool MarkerService::EnqueueNotificationLocked(EMarkerChangeKind kind, const MarkerOwner& owner,
	const MarkerCollectionIdentity* collection, const platform::uri::Uri* resource) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		std::lock_guard notificationLock(m_delivery->mutex);
		if (m_delivery->queue.size() >= kMaximumPendingNotifications) {
			// Notifications are advisory. The bounded model mutation remains
			// observable through Snapshot even when a reentrant listener floods
			// the delivery queue.
			SaturatingIncrement(m_model->droppedNotificationCount);
			return false;
		}
		// Copy the advisory payload inside the same failure boundary as queue growth.
		m_delivery->queue.emplace_back(m_model->revision, kind, owner,
			collection ? std::optional(*collection) : std::nullopt, resource ? std::optional(*resource) : std::nullopt);
		if (m_delivery->dispatching) return false;
		m_delivery->dispatching = true;
		return true;
	}, [this]() noexcept {
		// Notification allocation is advisory; the already-committed model result remains observable by Snapshot().
		SaturatingIncrement(m_model->droppedNotificationCount);
		return false;
	});
}

bool MarkerService::IsNotificationDispatchThreadLocked() const noexcept
{
	return m_delivery->dispatching && m_delivery->thread == std::this_thread::get_id();
}

bool MarkerService::WaitForNotificationDrain() noexcept
{
	std::unique_lock lock(m_delivery->mutex);
	if (IsNotificationDispatchThreadLocked()) return true;
	try {
		m_delivery->drained.wait(lock, [this] { return !m_delivery->dispatching; });
	} catch (const std::system_error&) {
		return m_delivery->dispatching;
	}
	return false;
}

void MarkerService::DrainNotifications() noexcept
{
	{
		std::lock_guard notificationLock(m_delivery->mutex);
		if (!m_delivery->dispatching) return;
		if (m_delivery->thread != std::thread::id{}) return;
		m_delivery->thread = std::this_thread::get_id();
	}
	for (;;) {
		std::optional<MarkerChange> change;
		{
			std::lock_guard notificationLock(m_delivery->mutex);
			if (m_delivery->queue.empty()) {
				m_delivery->dispatching = false;
				m_delivery->thread = {};
				m_delivery->drained.notify_all();
				return;
			}
			change.emplace(std::move(m_delivery->queue.front()));
			m_delivery->queue.pop_front();
		}

		std::vector<MarkerChangeListener> listeners;
		// Copy each listener once per batch, as before. A listener's copy
		// constructor can call the model or disconnect another registration.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::vector<std::shared_ptr<const MarkerChangeListener>> batch;
			{
				std::lock_guard lock(m_model->mutex);
				if (m_model->stopped) return;
				batch = m_model->listeners->Snapshot();
			}
			listeners.reserve(batch.size());
			for (const auto& entry : batch) listeners.push_back(*entry);
		})) continue;
		for (const auto& listener : listeners) {
			// Observers are advisory and cannot affect committed marker state.
			(void)platform::foundation::CallbackBoundary::Try([&] {
				listener(*change);
			});
		}
	}
}

MarkerOperationResult MarkerService::Replace(const ReplaceMarkersRequest& request)
{
	if (IsStopped()) return { EMarkerOperationStatus::Stopped, Revision() };
	if (!request.collection.Owner().IsValid()) return { EMarkerOperationStatus::InvalidOwner, Revision() };
	if (!request.collection.IsValid()) return { EMarkerOperationStatus::InvalidCollection, Revision() };
	if (!IsValidResource(request.resource)) return { EMarkerOperationStatus::InvalidResource, Revision() };
	if (request.markers.size() > kMaximumMarkersPerResource) return { EMarkerOperationStatus::MaximumMarkersExceeded, Revision() };

	std::size_t payloadBytes{};
	for (const auto& marker : request.markers) {
		if (marker.Message().size() > kMaximumMarkerMessageBytes
			|| (marker.Code() && marker.Code()->size() > kMaximumMarkerMetadataBytes)
			|| (marker.Source() && marker.Source()->size() > kMaximumMarkerMetadataBytes)) {
			return { EMarkerOperationStatus::MaximumPayloadExceeded, Revision() };
		}
		if (!marker.Range().IsValid() || !IsValidSeverity(marker.Severity())
			|| !IsValidUtf8Text(marker.Message(), true, kMaximumMarkerMessageBytes, true)
			|| (marker.Code() && !IsValidUtf8Text(*marker.Code(), true, kMaximumMarkerMetadataBytes))
			|| (marker.Source() && !IsValidUtf8Text(*marker.Source(), true, kMaximumMarkerMetadataBytes))
			|| marker.RelatedInformation().size() > kMaximumRelatedInformation
			|| std::ranges::any_of(marker.RelatedInformation(), [](const ProblemRelatedInformation& related) {
				return !related.Range().IsValid() || !IsValidResource(related.Resource())
					|| !IsValidUtf8Text(related.Message(), true, kMaximumMarkerMessageBytes, true);
			})) {
			return { EMarkerOperationStatus::InvalidMarker, Revision() };
		}
		payloadBytes += marker.Message().size() + (marker.Code() ? marker.Code()->size() : 0U) + (marker.Source() ? marker.Source()->size() : 0U);
		for (const auto& related : marker.RelatedInformation()) {
			payloadBytes += related.Message().size();
			if (payloadBytes > kMaximumPayloadBytes) return { EMarkerOperationStatus::MaximumPayloadExceeded, Revision() };
		}
		if (payloadBytes > kMaximumPayloadBytes) return { EMarkerOperationStatus::MaximumPayloadExceeded, Revision() };
	}

	bool dispatch{};
	MarkerOperationResult result;
	{
		std::lock_guard lock(m_model->mutex);
		if (m_model->stopped) return ResultLocked(EMarkerOperationStatus::Stopped);
		const auto knownOwner = m_model->ownerGenerations.find(request.collection.Owner().Id());
		if (knownOwner != m_model->ownerGenerations.end() && (request.collection.Owner().Generation() < knownOwner->second
			|| (request.collection.Owner().Generation() == knownOwner->second
				&& m_model->disposedOwnerGenerations.find(request.collection.Owner().Id()) != m_model->disposedOwnerGenerations.end()))) {
			return ResultLocked(EMarkerOperationStatus::StaleGeneration);
		}
		if (!IsExpectedRevisionCurrentLocked(request.expectedRevision)) return ResultLocked(EMarkerOperationStatus::StaleRevision);
		if (!CanAdvanceRevisionLocked()) return ResultLocked(EMarkerOperationStatus::RevisionExhausted);
		const bool adoptsNewGeneration = knownOwner != m_model->ownerGenerations.end()
			&& request.collection.Owner().Generation() > knownOwner->second;
		const auto oldOwner = knownOwner != m_model->ownerGenerations.end()
			? MarkerOwner { request.collection.Owner().Id(), knownOwner->second }
			: MarkerOwner {};
		const auto resourceKey = ResourceKey(request.resource);
		if (request.markers.empty()) {
			if (!EraseResourceLocked(request.collection, resourceKey) && !adoptsNewGeneration) {
				return ResultLocked(EMarkerOperationStatus::NotApplicable);
			}
			if (adoptsNewGeneration) RemoveOwnerDataLocked(oldOwner);
			m_model->ownerGenerations[request.collection.Owner().Id()] = request.collection.Owner().Generation();
			m_model->disposedOwnerGenerations.erase(request.collection.Owner().Id());
			AdvanceRevisionLocked();
			result = ResultLocked(EMarkerOperationStatus::Deleted);
			dispatch = EnqueueNotificationLocked(EMarkerChangeKind::Deleted, request.collection.Owner(),
			&request.collection, &request.resource);
		} else {
			if (knownOwner == m_model->ownerGenerations.end() && m_model->ownerGenerations.size() >= m_model->limits.maximumOwners) {
				return ResultLocked(EMarkerOperationStatus::MaximumOwnersExceeded);
			}
			StoredResource replacement(request);
			auto collection = m_model->collections.find(request.collection);
			if (collection == m_model->collections.end()) {
				const auto oldOwnerCollectionCount = adoptsNewGeneration
					? static_cast<std::size_t>(std::count_if(m_model->collections.begin(), m_model->collections.end(), [&oldOwner](const auto& entry) {
						return entry.first.Owner() == oldOwner;
					}))
					: 0U;
				const auto effectiveCollectionCount = m_model->collections.size() - oldOwnerCollectionCount;
				if (effectiveCollectionCount >= kMaximumCollections) return ResultLocked(EMarkerOperationStatus::MaximumCollectionsExceeded);
				if (adoptsNewGeneration) RemoveOwnerDataLocked(oldOwner);
				collection = m_model->collections.try_emplace(request.collection).first;
			}
			if (collection->second.find(resourceKey) == collection->second.end()
				&& collection->second.size() >= kMaximumResourcesPerCollection) {
				return ResultLocked(EMarkerOperationStatus::MaximumResourcesExceeded);
			}
			m_model->ownerGenerations[request.collection.Owner().Id()] = request.collection.Owner().Generation();
			m_model->disposedOwnerGenerations.erase(request.collection.Owner().Id());
			collection->second.insert_or_assign(resourceKey, std::move(replacement));
			AdvanceRevisionLocked();
			result = ResultLocked(EMarkerOperationStatus::Replaced);
			dispatch = EnqueueNotificationLocked(EMarkerChangeKind::Replaced, request.collection.Owner(),
				&request.collection, &request.resource);
		}
	}
	if (dispatch) DrainNotifications();
	return result;
}

MarkerOperationResult MarkerService::Delete(const DeleteMarkersRequest& request)
{
	if (IsStopped()) return { EMarkerOperationStatus::Stopped, Revision() };
	if (!request.collection.Owner().IsValid()) return { EMarkerOperationStatus::InvalidOwner, Revision() };
	if (!request.collection.IsValid()) return { EMarkerOperationStatus::InvalidCollection, Revision() };
	if (!IsValidResource(request.resource)) return { EMarkerOperationStatus::InvalidResource, Revision() };
	bool dispatch{};
	MarkerOperationResult result;
	{
		std::lock_guard lock(m_model->mutex);
		if (m_model->stopped) return ResultLocked(EMarkerOperationStatus::Stopped);
		const auto owner = m_model->ownerGenerations.find(request.collection.Owner().Id());
		if (owner == m_model->ownerGenerations.end()) return ResultLocked(EMarkerOperationStatus::NotApplicable);
		if (owner->second != request.collection.Owner().Generation()) return ResultLocked(EMarkerOperationStatus::StaleGeneration);
		if (m_model->disposedOwnerGenerations.find(request.collection.Owner().Id()) != m_model->disposedOwnerGenerations.end()) {
			return ResultLocked(EMarkerOperationStatus::NotApplicable);
		}
		if (!IsExpectedRevisionCurrentLocked(request.expectedRevision)) return ResultLocked(EMarkerOperationStatus::StaleRevision);
		if (!CanAdvanceRevisionLocked()) return ResultLocked(EMarkerOperationStatus::RevisionExhausted);
		if (!EraseResourceLocked(request.collection, ResourceKey(request.resource))) {
			return ResultLocked(EMarkerOperationStatus::NotApplicable);
		}
		AdvanceRevisionLocked();
		result = ResultLocked(EMarkerOperationStatus::Deleted);
		dispatch = EnqueueNotificationLocked(EMarkerChangeKind::Deleted, request.collection.Owner(),
			&request.collection, &request.resource);
	}
	if (dispatch) DrainNotifications();
	return result;
}

MarkerOperationResult MarkerService::ClearCollection(const ClearCollectionRequest& request)
{
	if (IsStopped()) return { EMarkerOperationStatus::Stopped, Revision() };
	if (!request.collection.Owner().IsValid()) return { EMarkerOperationStatus::InvalidOwner, Revision() };
	if (!request.collection.IsValid()) return { EMarkerOperationStatus::InvalidCollection, Revision() };
	bool dispatch{};
	MarkerOperationResult result;
	{
		std::lock_guard lock(m_model->mutex);
		if (m_model->stopped) return ResultLocked(EMarkerOperationStatus::Stopped);
		const auto owner = m_model->ownerGenerations.find(request.collection.Owner().Id());
		if (owner == m_model->ownerGenerations.end()) return ResultLocked(EMarkerOperationStatus::NotApplicable);
		if (owner->second != request.collection.Owner().Generation()) return ResultLocked(EMarkerOperationStatus::StaleGeneration);
		if (m_model->disposedOwnerGenerations.find(request.collection.Owner().Id()) != m_model->disposedOwnerGenerations.end()) {
			return ResultLocked(EMarkerOperationStatus::NotApplicable);
		}
		if (!IsExpectedRevisionCurrentLocked(request.expectedRevision)) return ResultLocked(EMarkerOperationStatus::StaleRevision);
		if (!CanAdvanceRevisionLocked()) return ResultLocked(EMarkerOperationStatus::RevisionExhausted);
		const auto collection = m_model->collections.find(request.collection);
		if (collection == m_model->collections.end() || collection->second.empty()) {
			return ResultLocked(EMarkerOperationStatus::NotApplicable);
		}
		m_model->collections.erase(collection);
		AdvanceRevisionLocked();
		result = ResultLocked(EMarkerOperationStatus::CollectionCleared);
		dispatch = EnqueueNotificationLocked(EMarkerChangeKind::CollectionCleared, request.collection.Owner(),
			&request.collection, nullptr);
	}
	if (dispatch) DrainNotifications();
	return result;
}

MarkerOperationResult MarkerService::DisposeOwner(const DisposeMarkerOwnerRequest& request)
{
	if (IsStopped()) return { EMarkerOperationStatus::Stopped, Revision() };
	if (!request.owner.IsValid()) return { EMarkerOperationStatus::InvalidOwner, Revision() };
	bool dispatch{};
	MarkerOperationResult result;
	{
		std::lock_guard lock(m_model->mutex);
		if (m_model->stopped) return ResultLocked(EMarkerOperationStatus::Stopped);
		const auto knownOwner = m_model->ownerGenerations.find(request.owner.Id());
		if (knownOwner == m_model->ownerGenerations.end()) return ResultLocked(EMarkerOperationStatus::NotApplicable);
		if (knownOwner->second != request.owner.Generation()) return ResultLocked(EMarkerOperationStatus::StaleGeneration);
		if (m_model->disposedOwnerGenerations.find(request.owner.Id()) != m_model->disposedOwnerGenerations.end()) {
			return ResultLocked(EMarkerOperationStatus::NotApplicable);
		}
		if (!IsExpectedRevisionCurrentLocked(request.expectedRevision)) return ResultLocked(EMarkerOperationStatus::StaleRevision);
		if (!CanAdvanceRevisionLocked()) return ResultLocked(EMarkerOperationStatus::RevisionExhausted);
		RemoveOwnerDataLocked(request.owner);
		m_model->disposedOwnerGenerations[request.owner.Id()] = request.owner.Generation();
		AdvanceRevisionLocked();
		result = ResultLocked(EMarkerOperationStatus::OwnerDisposed);
		dispatch = EnqueueNotificationLocked(EMarkerChangeKind::OwnerDisposed, request.owner, nullptr, nullptr);
	}
	if (dispatch) DrainNotifications();
	return result;
}

MarkerOperationResult MarkerService::Stop() noexcept
{
	std::shared_ptr<ListenerRegistry> retired;
	MarkerOperationResult result;
	{
		std::scoped_lock lock(m_model->mutex, m_delivery->mutex);
		if (m_model->stopped) {
			// Repeated Stop shares the terminal result after waiting for the first
			// caller's dispatch cleanup, matching the other workbench authorities.
			result = ResultLocked(EMarkerOperationStatus::Stopped);
		} else {
			if (CanAdvanceRevisionLocked()) AdvanceRevisionLocked();
			m_model->stopped = true;
			m_model->ownerGenerations.clear();
			m_model->disposedOwnerGenerations.clear();
			m_model->collections.clear();
			retired = std::move(m_model->listeners);
			m_delivery->queue.clear();
			result = ResultLocked(EMarkerOperationStatus::Stopped);
		}
	}
	// Captured objects may re-enter the service when destroyed.
	retired.reset();
	result.callbackDrainDeferred = WaitForNotificationDrain();
	return result;
}

std::uint64_t MarkerService::Revision() const noexcept
{
	std::lock_guard lock(m_model->mutex);
	return m_model->revision;
}

ProblemsSnapshot MarkerService::Snapshot(const ProblemsSnapshotQuery& query) const
{
	const auto requestedKey = query.resource ? std::optional(ResourceKey(*query.resource)) : std::nullopt;
	// Copy the already normalized keys with the same revision as the entries.
	// Sorting after releasing both locks avoids serializing all readers and
	// writers around repeated URI conversion in the comparator.
	std::vector<std::pair<std::wstring, ProblemResourceSnapshot>> selected;
	std::uint64_t revision;
	std::uint64_t dropped;
	{
		std::scoped_lock lock(m_model->mutex, m_delivery->mutex);
		revision = m_model->revision;
		dropped = m_model->droppedNotificationCount;
		if (m_model->stopped || (query.owner && !query.owner->IsValid()) || (query.collection && !query.collection->IsValid())) {
			return { revision, m_model->stopped, dropped, {} };
		}
		for (const auto& [identity, resources] : m_model->collections) {
			if (query.owner && identity.Owner() != *query.owner) continue;
			if (query.collection && identity != *query.collection) continue;
			const auto append = [&](const auto& item) {
				if (auto entry = item.second.Select(identity, query.maximumSeverity)) {
					selected.emplace_back(item.first, std::move(*entry));
				}
			};
			if (requestedKey) {
				const auto item = resources.find(*requestedKey);
				if (item != resources.end()) append(*item);
			} else {
				for (const auto& item : resources) append(item);
			}
		}
	}
	std::sort(selected.begin(), selected.end(), [](const auto& left, const auto& right) {
		return left.first == right.first ? left.second.Collection() < right.second.Collection() : left.first < right.first;
	});
	std::vector<ProblemResourceSnapshot> resources;
	resources.reserve(selected.size());
	for (auto& item : selected) resources.push_back(std::move(item.second));
	return { revision, false, dropped, std::move(resources) };
}

MarkerSubscriptionResult MarkerService::Observe(MarkerChangeListener listener)
{
	using Status = EMarkerSubscriptionStatus;
	if (!listener) return MarkerSubscriptionResult(Status::InvalidListener);
	auto target = std::make_shared<const MarkerChangeListener>(std::move(listener));
	std::lock_guard lock(m_model->mutex);
	if (m_model->stopped) return MarkerSubscriptionResult(Status::Stopped);
	if (m_model->listeners->Size() >= kMaximumSubscriptions) return MarkerSubscriptionResult(Status::SubscriptionLimitExceeded);
	if (m_model->nextSubscriptionId == std::numeric_limits<MarkerSubscriptionId>::max()) {
		return MarkerSubscriptionResult(Status::RevisionExhausted);
	}
	auto connection = ListenerRegistry::AttachPrepared(m_model->listeners, m_model->nextSubscriptionId, target, kMaximumSubscriptions);
	if (connection) ++m_model->nextSubscriptionId;
	return MarkerSubscriptionResult(std::move(connection));
}

} // namespace workbench::problems
