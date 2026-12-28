/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "platform/storage/CInMemoryStorageService.h"

#include <algorithm>
#include <sakura/foundation/CallbackBoundary.h>

#include <deque>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <limits>
#include <set>
#include <utility>

namespace platform::storage {
namespace {

constexpr std::size_t kEncodedSnapshotHeaderBytes = sizeof(std::uint64_t) * 2 + sizeof(std::uint32_t);
constexpr std::size_t kEncodedAddressFixedBytes = sizeof(std::uint8_t) + sizeof(std::uint32_t) * 3;
constexpr std::size_t kEncodedEntryFixedBytes = kEncodedAddressFixedBytes + sizeof(std::uint8_t)
	+ sizeof(std::uint32_t) + sizeof(std::uint64_t);
constexpr std::size_t kEncodedMutationFixedBytes = kEncodedAddressFixedBytes + sizeof(std::uint8_t) * 2;

[[nodiscard]] bool CheckedAdd(std::size_t& value, std::size_t addend, std::size_t maximum) noexcept
{
	if (value > maximum || addend > maximum - value) {
		return false;
	}
	value += addend;
	return true;
}

[[nodiscard]] std::size_t EncodedEntryBytes(const StorageEntry& entry) noexcept
{
	return kEncodedEntryFixedBytes + entry.Address().PartBytes() + entry.Value().size();
}

} // namespace

// Reads share the committed view. A writer alone owns the revision, replay
// window and encoded-size accounting until all three have been updated.
class CInMemoryStorageService::State final {
	friend class CInMemoryStorageService;

	struct CompletedOperation {
		CompletedOperation(const StorageMutationRequest& input, const StorageMutationResult& receipt)
			: request(input), result(receipt) {}
		const StorageMutationRequest request;
		const StorageMutationResult result;
	};

	std::shared_mutex mutex;
	bool open = true;
	std::uint64_t generation;
	std::uint64_t revision;
	std::size_t snapshotPayloadBytes = kEncodedSnapshotHeaderBytes;
	const std::size_t maxCompletedOperations;
	std::map<StorageAddress, StorageEntry> entries;
	using CompletedIndex = std::map<std::string, CompletedOperation>;
	CompletedIndex completed;
	// Insertions preserve map iterators. Retire the oldest receipt without a
	// second copy of its operation ID or a second tree lookup.
	std::deque<CompletedIndex::iterator> order;

	class PendingReceipt final {
	public:
		PendingReceipt(CompletedIndex& index, CompletedIndex::iterator receipt) noexcept
			: m_index(index), m_receipt(receipt) {}
		PendingReceipt(const PendingReceipt&) = delete;
		PendingReceipt& operator=(const PendingReceipt&) = delete;
		~PendingReceipt() noexcept
		{
			if (!m_published) m_index.erase(m_receipt);
		}

		void Publish(std::deque<CompletedIndex::iterator>& fifo)
		{
			fifo.push_back(m_receipt);
			m_published = true;
		}

	private:
		CompletedIndex& m_index;
		const CompletedIndex::iterator m_receipt;
		bool m_published{};
	};

public:
	State(std::uint64_t initialGeneration, std::uint64_t initialRevision, std::size_t limit)
		: generation(initialGeneration == 0 ? 1 : initialGeneration), revision(initialRevision)
		, maxCompletedOperations(std::max<std::size_t>(1, limit)) {}
};

CInMemoryStorageService::CInMemoryStorageService(
	std::uint64_t generation,
	std::size_t maxCompletedOperations,
	std::uint64_t initialRevision)
	: m_state(std::make_unique<State>(generation, initialRevision, maxCompletedOperations))
{
}

CInMemoryStorageService::~CInMemoryStorageService()
{
	m_changes.Stop();
}

StorageAuthorityOpenResult CInMemoryStorageService::Open()
{
	std::lock_guard lock(m_state->mutex);
	if (m_state->open) return { EStorageAuthorityOpenStatus::AlreadyOpen, "in-memory storage is already open" };
	m_state->open = true;
	return { EStorageAuthorityOpenStatus::Opened, {} };
}

void CInMemoryStorageService::Close() noexcept
{
	std::lock_guard lock(m_state->mutex);
	m_state->open = false;
}

bool CInMemoryStorageService::IsOpen() const noexcept
{
	std::shared_lock lock(m_state->mutex);
	return m_state->open;
}

StorageMutationResult CInMemoryStorageService::ValidateRequest(const StorageMutationRequest& request) const
{
	if (request.OperationId().empty() || request.OperationId().size() > kMaximumStorageOperationIdBytes
		|| !IsValidStorageUtf8(request.OperationId(), false)) {
		return { EStorageMutationStatus::Failed, m_state->revision,
			false, "storage operationId is invalid" };
	}
	if (request.Mutations().empty()) {
		return { EStorageMutationStatus::NotApplicable, m_state->revision,
			false, "storage mutation batch is empty" };
	}
	if (request.Mutations().size() > kMaximumStorageItems) {
		return { EStorageMutationStatus::Failed, m_state->revision,
			false, "storage mutation batch exceeds the item limit" };
	}

	std::set<StorageAddress> addresses;
	std::size_t encodedBytes = sizeof(std::uint32_t) + sizeof(std::uint32_t) + request.OperationId().size()
		+ (request.ExpectedRevision() ? sizeof(std::uint64_t) : 0);
	for (const auto& mutation : request.Mutations()) {
		if (!mutation.Address().IsValid()) {
			return { EStorageMutationStatus::Failed, m_state->revision,
				false, "storage address is invalid" };
		}
		if (!addresses.emplace(mutation.Address()).second) {
			return { EStorageMutationStatus::Failed, m_state->revision,
				false, "storage batch contains a duplicate address" };
		}
		if (!IsValidStorageTarget(mutation.Target())) {
			return { EStorageMutationStatus::Failed, m_state->revision,
				false, "storage target is invalid" };
		}
		if (mutation.Value() && (mutation.Value()->size() > kMaximumStorageStringBytes
			|| !IsValidStorageUtf8(*mutation.Value()))) {
			return { EStorageMutationStatus::Failed, m_state->revision,
				false, "storage value is invalid" };
		}
		const std::size_t stringBytes = mutation.Address().PartBytes() + (mutation.Value() ? mutation.Value()->size() : 0);
		if (!CheckedAdd(encodedBytes, kEncodedMutationFixedBytes, kMaximumStorageMutationPayloadBytes)
			|| !CheckedAdd(encodedBytes, stringBytes, kMaximumStorageMutationPayloadBytes)) {
			return { EStorageMutationStatus::Failed, m_state->revision,
				false, "storage mutation batch exceeds the byte limit" };
		}
	}

	return { EStorageMutationStatus::Succeeded, m_state->revision };
}

StorageMutationResult CInMemoryStorageService::Apply(const StorageMutationRequest& request)
{
	std::unique_lock lock(m_state->mutex);
	auto commit = foundation::CallbackBoundary::Invoke(
		[&] { return ApplyLocked(request); },
		[this]() noexcept {
			return Commit{ StorageMutationResult{ EStorageMutationStatus::Failed, m_state->revision }, false };
		});
	lock.unlock();
	if (commit.second) m_changes.Drain();
	return std::move(commit.first);
}

CInMemoryStorageService::Commit CInMemoryStorageService::ApplyLocked(const StorageMutationRequest& request)
{
	if (const auto completed = m_state->completed.find(request.OperationId());
		completed != m_state->completed.end()) {
		if (!(completed->second.request == request)) {
			return { StorageMutationResult{ EStorageMutationStatus::Failed, m_state->revision,
				false, "storage operationId was reused with a different request" }, false };
		}
		return { completed->second.result.Replay(), false };
	}

	auto validation = ValidateRequest(request);
	if (validation.Status() != EStorageMutationStatus::Succeeded) {
		if (validation.Status() == EStorageMutationStatus::NotApplicable) {
			RememberCompleted(request, validation);
		}
		return { std::move(validation), false };
	}

	if (request.ExpectedRevision() && *request.ExpectedRevision() != m_state->revision) {
		StorageMutationResult conflict{ EStorageMutationStatus::Conflict, m_state->revision,
			false, "storage revision conflict" };
		RememberCompleted(request, conflict);
		return { std::move(conflict), false };
	}

	// A no-op at the last revision still returns NotApplicable. A genuine
	// change must pass the exhaustion check below before publication.
	const auto nextRevision = m_state->revision == std::numeric_limits<std::uint64_t>::max()
		? m_state->revision : m_state->revision + 1;
	std::vector<StorageChange> changes;
	changes.reserve(request.Mutations().size());
	for (const auto& mutation : request.Mutations()) {
		const auto existing = m_state->entries.find(mutation.Address());
		auto change = mutation.ChangeFrom(existing == m_state->entries.end() ? nullptr : &existing->second, nextRevision);
		if (change) changes.emplace_back(std::move(*change));
	}
	if (changes.empty()) {
		StorageMutationResult noChange{ EStorageMutationStatus::NotApplicable, m_state->revision,
			false, "storage mutation does not change state" };
		RememberCompleted(request, noChange);
		return { std::move(noChange), false };
	}
	if (m_state->revision == std::numeric_limits<std::uint64_t>::max()) {
		StorageMutationResult exhausted{ EStorageMutationStatus::Failed, m_state->revision,
			false, "storage revision is exhausted" };
		RememberCompleted(request, exhausted);
		return { std::move(exhausted), false };
	}

	std::size_t projectedEntryCount = m_state->entries.size();
	std::size_t projectedPayloadBytes = m_state->snapshotPayloadBytes;
	for (const auto& change : changes) {
		const auto existing = m_state->entries.find(change.Address());
		if (existing != m_state->entries.end()) {
			const auto oldBytes = EncodedEntryBytes(existing->second);
			if (oldBytes > projectedPayloadBytes) {
				StorageMutationResult invalidState{ EStorageMutationStatus::Failed, m_state->revision,
					false, "storage state accounting is invalid" };
				RememberCompleted(request, invalidState);
				return { std::move(invalidState), false };
			}
			projectedPayloadBytes -= oldBytes;
		} else if (change.Entry()) {
			++projectedEntryCount;
		}
		if (!change.Entry()) {
			if (existing != m_state->entries.end()) {
				--projectedEntryCount;
			}
			continue;
		}
		if (!CheckedAdd(projectedPayloadBytes, EncodedEntryBytes(*change.Entry()),
			kMaximumStorageSnapshotPayloadBytes)) {
			StorageMutationResult capacity{ EStorageMutationStatus::Failed, m_state->revision,
				false, "storage snapshot exceeds the byte limit" };
			RememberCompleted(request, capacity);
			return { std::move(capacity), false };
		}
	}
	if (projectedEntryCount > kMaximumStorageItems) {
		StorageMutationResult capacity{ EStorageMutationStatus::Failed, m_state->revision,
			false, "storage snapshot exceeds the item limit" };
		RememberCompleted(request, capacity);
		return { std::move(capacity), false };
	}

	// Stage only the touched values, the replay receipt and the queued
	// notice before publishing. Node transfer uses the same allocator and
	// StorageAddress comparisons are noexcept. No partial batch can escape.
	std::map<StorageAddress, StorageEntry> replacements;
	for (const auto& change : changes) {
		if (!change.Entry()) continue;
		replacements.emplace(change.Address(), *change.Entry());
	}
	StorageChangeBatch batch{ m_state->generation, m_state->revision,
		nextRevision, std::move(changes) };
	StorageMutationResult success{ EStorageMutationStatus::Succeeded, nextRevision,
		false, {}, std::move(batch) };
	ChangePublisher::Pending pending(*success.ChangeBatch());
	RememberCompleted(request, success);
	for (const auto& change : success.ChangeBatch()->Changes()) m_state->entries.erase(change.Address());
	m_state->entries.merge(replacements);
	m_state->revision = nextRevision;
	m_state->snapshotPayloadBytes = projectedPayloadBytes;
	return { std::move(success), m_changes.Enqueue(std::move(pending)) };
}

StorageChangeWatch CInMemoryStorageService::WatchChanges(StorageChangeCallback callback)
{
	return m_changes.Watch(std::move(callback));
}

void CInMemoryStorageService::RememberCompleted(
	const StorageMutationRequest& request,
	const StorageMutationResult& result)
{
	const auto [entry, inserted] = m_state->completed.try_emplace(
		request.OperationId(), request, result);
	if (!inserted) return;
	// If growing the FIFO throws, withdraw the entry before Apply observes failure.
	State::PendingReceipt pending(m_state->completed, entry);
	pending.Publish(m_state->order);
	while (m_state->order.size() > m_state->maxCompletedOperations) {
		const auto oldest = m_state->order.front();
		m_state->order.pop_front();
		m_state->completed.erase(oldest);
	}
}

StorageSnapshot CInMemoryStorageService::Snapshot() const
{
	std::shared_lock lock(m_state->mutex);
	std::vector<StorageEntry> entries;
	entries.reserve(m_state->entries.size());
	for (const auto& [address, entry] : m_state->entries) {
		(void)address;
		entries.push_back(entry);
	}
	return { m_state->generation, m_state->revision, std::move(entries) };
}

std::optional<StorageEntry> CInMemoryStorageService::Find(const StorageAddress& address) const
{
	std::shared_lock lock(m_state->mutex);
	const auto entry = m_state->entries.find(address);
	return entry == m_state->entries.end() ? std::nullopt : std::optional<StorageEntry>{ entry->second };
}

std::uint64_t CInMemoryStorageService::RestartGeneration() noexcept
{
	std::unique_lock lock(m_state->mutex);
	if (m_state->generation == std::numeric_limits<std::uint64_t>::max()) {
		return 0;
	}
	return ++m_state->generation;
}

} // namespace platform::storage
