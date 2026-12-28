/*! @file
	@brief Durable, opaque profile identity and control-authority generation.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace platform::profiles {

//! Stable control-owned metadata root shared by the authority and durable
//! platform-storage composition. Keeping this path policy here prevents the
//! process layer from duplicating the authority store's on-disk layout.
inline constexpr wchar_t kProfilePlatformMetadataDirectoryName[] = L".sakura-platform";

[[nodiscard]] inline std::filesystem::path BuildProfilePlatformMetadataDirectory(
	const std::filesystem::path& profileDirectory)
{
	return profileDirectory / kProfilePlatformMetadataDirectoryName;
}

//! An opaque UTF-8 identifier. It is random at first creation and immutable thereafter.
using ProfileAuthorityProfileId = std::string;

//! Every acquisition reaches one terminal status. Diagnostics deliberately never
//! contain a legacy alias, profile path, endpoint name, PID, or timestamp.
enum class ProfileAuthorityStoreStatus : unsigned char {
	Succeeded,
	InvalidArgument,
	MetadataDirectoryFailed,
	SecurityFailed,
	LockUnavailable,
	RecordReadFailed,
	RecordTooLarge,
	InvalidUtf8,
	UnsupportedSchema,
	CorruptRecord,
	RandomFailed,
	GenerationOverflow,
	PreCommitRejected,
	WriteFailed,
	FlushFailed,
	ReplaceFailed,
	PlatformNotSupported,
	UnexpectedFailure,
};

//! A candidate is visible only to the pre-commit check. Its coordinates
//! cannot be changed independently during lock-protected validation.
class ProfileAuthorityCandidate final {
public:
	[[nodiscard]] const ProfileAuthorityProfileId& ProfileId() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t AuthorityGeneration() const noexcept { return m_generation; }
	[[nodiscard]] bool ExistingIdentity() const noexcept { return m_existing; }

private:
	friend class ProfileAuthorityStore;
	ProfileAuthorityCandidate(ProfileAuthorityProfileId id, std::uint64_t generation, bool existing)
		: m_id(std::move(id)), m_generation(generation), m_existing(existing) {}

	ProfileAuthorityProfileId m_id;
	std::uint64_t m_generation;
	bool m_existing;
};

//! Failed acquisitions never expose uncommitted coordinates. The owner only
//! constructs a successful receipt after the replacement has completed.
class ProfileAuthorityResult final {
public:
	[[nodiscard]] ProfileAuthorityStoreStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const ProfileAuthorityProfileId& ProfileId() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t AuthorityGeneration() const noexcept { return m_generation; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] bool Succeeded() const noexcept { return m_status == ProfileAuthorityStoreStatus::Succeeded; }

private:
	friend class ProfileAuthorityStore;
	ProfileAuthorityResult(ProfileAuthorityProfileId id, std::uint64_t generation) noexcept
		: m_status(ProfileAuthorityStoreStatus::Succeeded), m_id(std::move(id)), m_generation(generation) {}
	ProfileAuthorityResult(ProfileAuthorityStoreStatus failure, std::wstring message) noexcept
		: m_status(failure), m_diagnostic(std::move(message)) {}

	ProfileAuthorityStoreStatus m_status;
	ProfileAuthorityProfileId m_id;
	std::uint64_t m_generation{};
	std::wstring m_diagnostic;
};

//! Runs while the authority store still owns its exclusive lock. Returning false
//! rejects the candidate without changing the durable authority record.
using ProfileAuthorityPreCommitCheck = std::function<bool(const ProfileAuthorityCandidate&)>;

//! Keeps a deny-sharing writer lock alive until the control owner has either
//! observed an existing record or durably replaced it.
class IProfileAuthorityStoreLock {
public:
	virtual ~IProfileAuthorityStoreLock() = default;
};

//! Narrow durable-I/O seam. Production uses the Win32 implementation supplied
//! by ProfileAuthorityStore; tests can inject a deterministic in-memory backend
//! to exercise every write and recovery terminal state.
class IProfileAuthorityStoreBackend {
public:
	virtual ~IProfileAuthorityStoreBackend() = default;

	virtual ProfileAuthorityStoreStatus EnsureMetadataDirectory(const std::filesystem::path& directory) = 0;
	virtual ProfileAuthorityStoreStatus AcquireExclusiveLock(
		const std::filesystem::path& lockPath,
		std::unique_ptr<IProfileAuthorityStoreLock>& lock) = 0;
	virtual ProfileAuthorityStoreStatus ReadRecord(
		const std::filesystem::path& recordPath,
		std::string& bytes,
		bool& exists) = 0;
	virtual ProfileAuthorityStoreStatus GenerateOpaqueProfileId(ProfileAuthorityProfileId& profileId) = 0;
	virtual ProfileAuthorityStoreStatus WriteRecordAtomically(
		const std::filesystem::path& recordPath,
		std::string_view bytes) = 0;
};

//! Creates the Windows backend. It creates new metadata files and directories
//! with a protected current-user-only DACL, holds a deny-sharing lock, writes a
//! same-volume temporary file, flushes it, and then replaces a checksummed,
//! canonical active record.
[[nodiscard]] std::shared_ptr<IProfileAuthorityStoreBackend> CreateWin32ProfileAuthorityStoreBackend();

//! Control-process-owned persistence for exactly one legacy profile directory.
//!
//! The directory is the migration anchor: moving/renaming that directory together
//! with its .sakura-platform metadata retains the generated ID. A legacy alias is
//! accepted only for caller compatibility and validation; it is deliberately not
//! persisted or used as identity. Copying a directory without its metadata is a
//! new profile and receives a new opaque ID.
class ProfileAuthorityStore final {
public:
	explicit ProfileAuthorityStore(std::filesystem::path profileDirectory)
		: ProfileAuthorityStore(std::move(profileDirectory), CreateWin32ProfileAuthorityStoreBackend()) {}
	ProfileAuthorityStore(std::filesystem::path profileDirectory, std::shared_ptr<IProfileAuthorityStoreBackend> backend);
	~ProfileAuthorityStore() = default;
	ProfileAuthorityStore(const ProfileAuthorityStore&) = delete;
	ProfileAuthorityStore& operator=(const ProfileAuthorityStore&) = delete;

	//! Resolves/creates the immutable profile ID and commits a nonzero authority
	//! generation before returning it. The optional check runs under the authority
	//! lock after the candidate is complete but before it is written. The caller
	//! must publish or use the returned generation only after this method succeeds.
	[[nodiscard]] ProfileAuthorityResult Acquire(std::wstring_view legacyProfileAlias = {})
	{
		return Acquire(legacyProfileAlias, {});
	}
	[[nodiscard]] ProfileAuthorityResult Acquire(std::wstring_view legacyProfileAlias,
		ProfileAuthorityPreCommitCheck preCommitCheck);

private:
	[[nodiscard]] static ProfileAuthorityResult Failure(ProfileAuthorityStoreStatus status);
	std::filesystem::path m_profileDirectory;
	std::shared_ptr<IProfileAuthorityStoreBackend> m_backend;
};

} // namespace platform::profiles
