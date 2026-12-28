/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <utility>
#include <sakura/storage/IStorageAuthority.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace platform::storage {

/*!
	@brief Authoritative storage semantics without durable I/O.

	The control-process backend will compose these transaction, revision, and
	replay rules with a durable database. Editor processes must not instantiate
	this class as an independent writer.
*/
class CInMemoryStorageService final : public IStorageAuthority {
public:
	explicit CInMemoryStorageService(std::uint64_t generation = 1,
		std::size_t maxCompletedOperations = kMaximumStorageCompletedOperations)
		: CInMemoryStorageService(generation, maxCompletedOperations, 0) {}
	//! Seed the revision explicitly to model an authority close to exhaustion.
	CInMemoryStorageService(std::uint64_t generation, std::size_t maxCompletedOperations,
		std::uint64_t initialRevision);
	~CInMemoryStorageService() override;

	// The in-memory implementation is a test/legacy authority. It starts in an
	// already-open state so existing service-only tests remain source-compatible;
	// production composition still requires an explicit durable Open().
	[[nodiscard]] StorageAuthorityOpenResult Open() override;
	void Close() noexcept override;
	[[nodiscard]] bool IsOpen() const noexcept override;

	[[nodiscard]] StorageMutationResult Apply(const StorageMutationRequest& request) override;
	[[nodiscard]] StorageSnapshot Snapshot() const override;
	[[nodiscard]] StorageChangeWatch WatchChanges(StorageChangeCallback callback) override;
	[[nodiscard]] std::optional<StorageEntry> Find(const StorageAddress& address) const;

	//! Models a new authoritative connection generation while retaining state. Zero means exhausted.
	[[nodiscard]] std::uint64_t RestartGeneration() noexcept;

private:
	class State;

	[[nodiscard]] StorageMutationResult ValidateRequest(const StorageMutationRequest& request) const;
	// Only a new committed mutation can transfer responsibility for draining
	// queued notifications. The caller releases the state lock before delivery.
	using Commit = std::pair<StorageMutationResult, bool>;
	[[nodiscard]] Commit ApplyLocked(const StorageMutationRequest& request);
	void RememberCompleted(const StorageMutationRequest& request, const StorageMutationResult& result);

	const std::unique_ptr<State> m_state;
	ChangePublisher m_changes;
};

} // namespace platform::storage
