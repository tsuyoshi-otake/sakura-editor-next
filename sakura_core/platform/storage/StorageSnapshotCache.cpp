/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include <sakura/storage/StorageSnapshotCache.h>

#include <cstddef>
#include <limits>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <set>

namespace platform::storage {
namespace {

constexpr std::size_t kEncodedSnapshotHeaderBytes = sizeof(std::uint64_t) * 2 + sizeof(std::uint32_t);
constexpr std::size_t kEncodedAddressFixedBytes = sizeof(std::uint8_t) + sizeof(std::uint32_t) * 3;
constexpr std::size_t kEncodedEntryFixedBytes = kEncodedAddressFixedBytes + sizeof(std::uint8_t)
	+ sizeof(std::uint32_t) + sizeof(std::uint64_t);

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

[[nodiscard]] bool IsValidEntry(const StorageEntry& entry, std::uint64_t snapshotRevision) noexcept
{
	return entry.Address().IsValid() && IsValidStorageTarget(entry.Target())
		&& entry.Value().size() <= kMaximumStorageStringBytes && IsValidStorageUtf8(entry.Value())
		&& entry.Revision() != 0 && entry.Revision() <= snapshotRevision;
}

} // namespace

// Cache entries and their coordinates share a single publication lock.
// Keep the byte count in that transaction so small batches need not rescan
// the full snapshot to enforce the wire limit.
class CStorageSnapshotCache::State final {
	friend class CStorageSnapshotCache;
	std::shared_mutex mutex;
	std::uint64_t generation{};
	std::uint64_t revision{};
	std::size_t encodedBytes = kEncodedSnapshotHeaderBytes;
	std::map<StorageAddress, StorageEntry> entries;
};

CStorageSnapshotCache::CStorageSnapshotCache() : m_state(std::make_unique<State>()) {}
CStorageSnapshotCache::~CStorageSnapshotCache() = default;

void CStorageSnapshotCache::Replace(StorageSnapshot snapshot)
{
	std::map<StorageAddress, StorageEntry> entries;
	std::size_t encodedBytes = kEncodedSnapshotHeaderBytes;
	const auto generation = snapshot.Generation();
	const auto revision = snapshot.Revision();
	auto incoming = std::move(snapshot).TakeEntries();
	bool valid = generation != 0 && incoming.size() <= kMaximumStorageItems;
	for (auto& entry : incoming) {
		if (!valid || !IsValidEntry(entry, revision)
			|| !CheckedAdd(encodedBytes, EncodedEntryBytes(entry), kMaximumStorageSnapshotPayloadBytes)
			|| !entries.emplace(entry.Address(), std::move(entry)).second) {
			valid = false;
			break;
		}
	}
	std::unique_lock lock(m_state->mutex);
	if (!valid) {
		m_state->entries.clear();
		m_state->generation = 0;
		m_state->revision = 0;
		m_state->encodedBytes = kEncodedSnapshotHeaderBytes;
		return;
	}
	m_state->entries = std::move(entries);
	m_state->encodedBytes = encodedBytes;
	m_state->generation = generation;
	m_state->revision = revision;
}

EStorageChangeApplyStatus CStorageSnapshotCache::Apply(const StorageChangeBatch& batch)
{
	std::unique_lock lock(m_state->mutex);
	if (m_state->generation == 0 || batch.Generation() == 0 || batch.Generation() > m_state->generation) {
		return EStorageChangeApplyStatus::ResyncRequired;
	}
	if (batch.Generation() < m_state->generation || batch.Revision() <= m_state->revision) {
		return EStorageChangeApplyStatus::IgnoredStale;
	}
	if (batch.BaseRevision() != m_state->revision || batch.BaseRevision() == std::numeric_limits<std::uint64_t>::max()
		|| batch.Revision() != batch.BaseRevision() + 1 || batch.Changes().empty()
		|| batch.Changes().size() > kMaximumStorageItems) {
		return EStorageChangeApplyStatus::ResyncRequired;
	}

	std::set<StorageAddress> addresses;
	std::size_t projectedEntryCount = m_state->entries.size();
	std::size_t projectedPayloadBytes = m_state->encodedBytes;
	std::map<StorageAddress, StorageEntry> replacements;
	for (const auto& change : batch.Changes()) {
		if (!change.Address().IsValid() || !IsValidStorageTarget(change.Target())
			|| !addresses.emplace(change.Address()).second) {
			return EStorageChangeApplyStatus::ResyncRequired;
		}
		const auto existing = m_state->entries.find(change.Address());
		if (existing != m_state->entries.end()) {
			const auto oldBytes = EncodedEntryBytes(existing->second);
			if (oldBytes > projectedPayloadBytes) {
				return EStorageChangeApplyStatus::ResyncRequired;
			}
			projectedPayloadBytes -= oldBytes;
		}
		if (change.Entry()) {
			if (change.Entry()->Address() != change.Address() || change.Entry()->Target() != change.Target()
				|| change.Entry()->Revision() != batch.Revision() || !IsValidEntry(*change.Entry(), batch.Revision())
				|| !CheckedAdd(projectedPayloadBytes, EncodedEntryBytes(*change.Entry()),
					kMaximumStorageSnapshotPayloadBytes)) {
				return EStorageChangeApplyStatus::ResyncRequired;
			}
			if (existing == m_state->entries.end()) {
				++projectedEntryCount;
			}
			replacements.emplace(change.Address(), *change.Entry());
		} else if (existing != m_state->entries.end()) {
			--projectedEntryCount;
		}
	}
	if (projectedEntryCount > kMaximumStorageItems) {
		return EStorageChangeApplyStatus::ResyncRequired;
	}

	// Node transfer uses the same allocator and a noexcept key comparator.
	// An allocation failure during staging leaves the old view intact.
	for (const auto& address : addresses) m_state->entries.erase(address);
	m_state->entries.merge(replacements);
	m_state->encodedBytes = projectedPayloadBytes;
	m_state->revision = batch.Revision();
	return EStorageChangeApplyStatus::Applied;
}

std::optional<StorageEntry> CStorageSnapshotCache::Find(const StorageAddress& address) const
{
	std::shared_lock lock(m_state->mutex);
	const auto entry = m_state->entries.find(address);
	return entry == m_state->entries.end() ? std::nullopt : std::optional<StorageEntry>{ entry->second };
}

std::uint64_t CStorageSnapshotCache::GetGeneration() const
{
	std::shared_lock lock(m_state->mutex);
	return m_state->generation;
}

std::uint64_t CStorageSnapshotCache::GetRevision() const
{
	std::shared_lock lock(m_state->mutex);
	return m_state->revision;
}

bool CStorageSnapshotCache::Matches(std::uint64_t generation, std::uint64_t revision) const
{
	std::shared_lock lock(m_state->mutex);
	return m_state->generation == generation && m_state->revision == revision;
}

} // namespace platform::storage
