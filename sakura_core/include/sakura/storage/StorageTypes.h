/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platform::storage {

//! Transport-safe limits shared by in-process and control-process storage adapters.
inline constexpr std::size_t kMaximumStorageItems = 1024;
inline constexpr std::size_t kMaximumStorageOperationIdBytes = 256;
inline constexpr std::size_t kMaximumStorageAddressPartBytes = 4 * 1024;
inline constexpr std::size_t kMaximumStorageStringBytes = 64 * 1024;
//! Leaves room in the 1 MiB IPC frame for the outer TLV envelope and response metadata.
inline constexpr std::size_t kMaximumStorageSnapshotPayloadBytes = 768 * 1024;
//! A change response repeats address metadata, so requests use a smaller conservative budget.
inline constexpr std::size_t kMaximumStorageMutationPayloadBytes = 384 * 1024;

[[nodiscard]] bool IsValidStorageUtf8(std::string_view value, bool allowEmpty = true) noexcept;

enum class EStorageScope : std::uint8_t {
	ApplicationShared,
	Application,
	Profile,
	Workspace,
};

enum class EStorageTarget : std::uint8_t {
	User,
	Machine,
};

[[nodiscard]] constexpr bool IsValidStorageScope(EStorageScope scope) noexcept
{
	return scope == EStorageScope::ApplicationShared || scope == EStorageScope::Application
		|| scope == EStorageScope::Profile || scope == EStorageScope::Workspace;
}

[[nodiscard]] constexpr bool IsValidStorageTarget(EStorageTarget target) noexcept
{
	return target == EStorageTarget::User || target == EStorageTarget::Machine;
}

//! Stored keys and ledger records are values. Construct a complete value
//! before publication, including when decoding untrusted storage or RPC data.
//! Validation remains at the corresponding authority/codec boundary.
class StorageAddress final {
public:
	StorageAddress() = default;
	StorageAddress(EStorageScope scope, std::string scopeId, std::string owner, std::string key)
		: m_scope(scope), m_scopeId(std::move(scopeId)), m_owner(std::move(owner)), m_key(std::move(key)) {}

	[[nodiscard]] EStorageScope Scope() const noexcept { return m_scope; }
	[[nodiscard]] const std::string& ScopeId() const noexcept { return m_scopeId; }
	[[nodiscard]] const std::string& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::string& Key() const noexcept { return m_key; }
	[[nodiscard]] std::size_t PartBytes() const noexcept { return m_scopeId.size() + m_owner.size() + m_key.size(); }
	[[nodiscard]] bool IsValid() const noexcept;
	friend bool operator==(const StorageAddress&, const StorageAddress&) noexcept = default;
	[[nodiscard]] bool operator<(const StorageAddress& other) const noexcept;

private:
	EStorageScope m_scope{ EStorageScope::Application };
	std::string m_scopeId;
	std::string m_owner;
	std::string m_key;
};

class StorageEntry final {
public:
	StorageEntry() = default;
	StorageEntry(StorageAddress address, EStorageTarget target, std::string value, std::uint64_t revision)
		: m_address(std::move(address)), m_target(target), m_value(std::move(value)), m_revision(revision) {}

	[[nodiscard]] const StorageAddress& Address() const noexcept { return m_address; }
	[[nodiscard]] EStorageTarget Target() const noexcept { return m_target; }
	[[nodiscard]] const std::string& Value() const noexcept { return m_value; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	friend bool operator==(const StorageEntry&, const StorageEntry&) noexcept = default;

private:
	StorageAddress m_address;
	EStorageTarget m_target{ EStorageTarget::Machine };
	std::string m_value;
	std::uint64_t m_revision{};
};

class StorageChange final {
public:
	StorageChange(StorageAddress address, EStorageTarget target, std::optional<StorageEntry> entry)
		: m_address(std::move(address)), m_target(target), m_entry(std::move(entry)) {}

	[[nodiscard]] const StorageAddress& Address() const noexcept { return m_address; }
	//! The old target is retained even for a deletion.
	[[nodiscard]] EStorageTarget Target() const noexcept { return m_target; }
	[[nodiscard]] const std::optional<StorageEntry>& Entry() const noexcept { return m_entry; }
	friend bool operator==(const StorageChange&, const StorageChange&) noexcept = default;

private:
	StorageAddress m_address;
	EStorageTarget m_target;
	std::optional<StorageEntry> m_entry;
};

class StorageMutation final {
public:
	StorageMutation() = default;
	StorageMutation(StorageAddress address, EStorageTarget target, std::optional<std::string> value)
		: m_address(std::move(address)), m_target(target), m_value(std::move(value)) {}

	[[nodiscard]] const StorageAddress& Address() const noexcept { return m_address; }
	[[nodiscard]] EStorageTarget Target() const noexcept { return m_target; }
	//! A missing value removes the entry.
	[[nodiscard]] const std::optional<std::string>& Value() const noexcept { return m_value; }
	//! A missing change means that the existing value and target already match.
	[[nodiscard]] std::optional<StorageChange> ChangeFrom(
		const StorageEntry* existing, std::uint64_t nextRevision) const;
	friend bool operator==(const StorageMutation&, const StorageMutation&) noexcept = default;

private:
	StorageAddress m_address;
	EStorageTarget m_target{ EStorageTarget::Machine };
	std::optional<std::string> m_value;
};

//! The durable operation id, CAS precondition and ordered mutations form one
//! replay identity. Accumulate the batch before constructing the request.
class StorageMutationRequest final {
public:
	StorageMutationRequest() = default;
	explicit StorageMutationRequest(std::string operationId)
		: StorageMutationRequest(std::move(operationId), {}) {}
	StorageMutationRequest(std::string operationId, std::optional<std::uint64_t> expected,
		std::vector<StorageMutation> mutations = {})
		: m_operationId(std::move(operationId)), m_expectedRevision(expected), m_mutations(std::move(mutations)) {}

	[[nodiscard]] const std::string& OperationId() const noexcept { return m_operationId; }
	[[nodiscard]] std::optional<std::uint64_t> ExpectedRevision() const noexcept { return m_expectedRevision; }
	[[nodiscard]] const std::vector<StorageMutation>& Mutations() const noexcept { return m_mutations; }
	friend bool operator==(const StorageMutationRequest&, const StorageMutationRequest&) noexcept = default;

private:
	std::string m_operationId;
	std::optional<std::uint64_t> m_expectedRevision;
	std::vector<StorageMutation> m_mutations;
};

enum class EStorageMutationStatus : std::uint8_t {
	Succeeded,
	Conflict,
	Failed,
	NotApplicable,
};

class StorageChangeBatch final {
public:
	StorageChangeBatch() = default;
	StorageChangeBatch(std::uint64_t generation, std::uint64_t base, std::uint64_t revision,
		std::vector<StorageChange> changes = {})
		: m_generation(generation), m_baseRevision(base), m_revision(revision), m_changes(std::move(changes)) {}

	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t BaseRevision() const noexcept { return m_baseRevision; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const std::vector<StorageChange>& Changes() const noexcept { return m_changes; }

	//! A validated receipt loaded from disk describes the new writer's generation.
	[[nodiscard]] StorageChangeBatch ForGeneration(std::uint64_t generation) && noexcept
	{
		return { generation, m_baseRevision, m_revision, std::move(m_changes) };
	}
	friend bool operator==(const StorageChangeBatch&, const StorageChangeBatch&) noexcept = default;

private:
	std::uint64_t m_generation{};
	std::uint64_t m_baseRevision{};
	std::uint64_t m_revision{};
	std::vector<StorageChange> m_changes;
};

//! Invoked after an authoritative mutation commits. The batch is immutable.
using StorageChangeCallback = std::function<void(const StorageChangeBatch&)>;

class StorageMutationResult final {
public:
	StorageMutationResult() noexcept : StorageMutationResult(EStorageMutationStatus::Failed) {}
	explicit StorageMutationResult(EStorageMutationStatus status) noexcept
		: StorageMutationResult(status, 0) {}
	StorageMutationResult(EStorageMutationStatus status,
		std::uint64_t revision, bool replayed = false, std::string diagnostic = {},
		std::optional<StorageChangeBatch> batch = {}) noexcept
		: m_status(status), m_revision(revision), m_replayed(replayed),
		  m_diagnostic(std::move(diagnostic)), m_changeBatch(std::move(batch)) {}

	[[nodiscard]] EStorageMutationStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Replayed() const noexcept { return m_replayed; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] const std::optional<StorageChangeBatch>& ChangeBatch() const noexcept { return m_changeBatch; }
	[[nodiscard]] StorageMutationResult Replay() const
	{
		return { m_status, m_revision, true, m_diagnostic, m_changeBatch };
	}

private:
	EStorageMutationStatus m_status;
	std::uint64_t m_revision;
	bool m_replayed;
	std::string m_diagnostic;
	std::optional<StorageChangeBatch> m_changeBatch;
};

class StorageSnapshot final {
public:
	StorageSnapshot() = default;
	StorageSnapshot(std::uint64_t generation, std::uint64_t revision, std::vector<StorageEntry> entries = {})
		: m_generation(generation), m_revision(revision), m_entries(std::move(entries)) {}

	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const std::vector<StorageEntry>& Entries() const noexcept { return m_entries; }
	[[nodiscard]] std::vector<StorageEntry> TakeEntries() && noexcept { return std::move(m_entries); }

private:
	std::uint64_t m_generation{};
	std::uint64_t m_revision{};
	std::vector<StorageEntry> m_entries;
};

enum class EStorageChangeApplyStatus : std::uint8_t {
	Applied,
	IgnoredStale,
	ResyncRequired,
};

} // namespace platform::storage
