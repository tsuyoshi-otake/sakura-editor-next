/*! @file
	@brief Durable control-platform startup and shutdown composition owner.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/controlipc/ControlPlatformServiceHost.h"
#include "platform/controlipc/ControlSenpComposition.h"
#include "platform/profiles/ControlUserDataProfileRegistry.h"
#include "platform/profiles/ProfileAuthorityStore.h"
#include <sakura/storage/IStorageAuthority.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace platform::controlipc {

//! Starting and Stopping are serialized transitional states. Every public call
//! returns with the runtime in either Running or Stopped.
enum class EControlPlatformRuntimeState : std::uint8_t {
	Stopped,
	Starting,
	Running,
	Stopping,
};

//! One terminal result for a serialized Start() or Stop() call.
enum class EControlPlatformRuntimeResultCode : std::uint8_t {
	Running,
	AlreadyRunning,
	Stopped,
	AlreadyStopped,
	InvalidOptions,
	AuthorityFailed,
	StorageCreateFailed,
	StorageOpenFailed,
	HostCreateFailed,
	HostStartFailed,
	HostStopFailed,
	ProfileRegistryCreateFailed,
	ProfileRegistryLoadFailed,
	ProfileRegistrySaveFailed,
	UnexpectedFailure,
};

//! Immutable identity published by the running host. The profile and storage
//! directories remain caller-owned policy and are deliberately not identities.
//! Kept private: the only writer is CControlPlatformRuntime::Start(), and every
//! reader is a caller of Identity() or Result(), so there is no reason to expose
//! these fields as mutable state once constructed.
class ControlPlatformRuntimeIdentity {
public:
	ControlPlatformRuntimeIdentity(std::string profileId, std::uint64_t authorityGeneration)
		: m_profileId(std::move(profileId)), m_authorityGeneration(authorityGeneration) {}

	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] std::uint64_t AuthorityGeneration() const noexcept { return m_authorityGeneration; }

	friend bool operator==(const ControlPlatformRuntimeIdentity&, const ControlPlatformRuntimeIdentity&) = default;

private:
	std::string m_profileId;
	std::uint64_t m_authorityGeneration = 0;
};

//! Immutable inputs resolved by the legacy process-composition layer before
//! this UI-independent runtime is started.
class ControlPlatformRuntimeOptions final {
public:
	ControlPlatformRuntimeOptions(std::filesystem::path profileDirectory, std::filesystem::path storageDirectory,
		std::wstring legacyProfileAlias = {}, ControlIpcNamedPipeOptions pipeOptions = {},
		std::size_t maximumCompletedOperations = storage::kMaximumStorageCompletedOperations)
		: m_profileDirectory(std::move(profileDirectory)), m_storageDirectory(std::move(storageDirectory)),
		  m_legacyProfileAlias(std::move(legacyProfileAlias)), m_pipeOptions(std::move(pipeOptions)),
		  m_maximumCompletedOperations(maximumCompletedOperations) {}

	[[nodiscard]] const std::filesystem::path& ProfileDirectory() const noexcept { return m_profileDirectory; }
	[[nodiscard]] const std::filesystem::path& StorageDirectory() const noexcept { return m_storageDirectory; }
	[[nodiscard]] const std::wstring& LegacyProfileAlias() const noexcept { return m_legacyProfileAlias; }
	[[nodiscard]] const ControlIpcNamedPipeOptions& PipeOptions() const noexcept { return m_pipeOptions; }
	[[nodiscard]] std::size_t MaximumCompletedOperations() const noexcept { return m_maximumCompletedOperations; }

private:
	std::filesystem::path m_profileDirectory;
	std::filesystem::path m_storageDirectory;
	std::wstring m_legacyProfileAlias;
	ControlIpcNamedPipeOptions m_pipeOptions;
	std::size_t m_maximumCompletedOperations;
};

//! Existing narrow dependency seams are forwarded to their owning components.
//! A disengaged hostDependencies selects the production host dependencies;
//! an engaged value must contain both factories.
class ControlPlatformRuntimeDependencies final {
public:
	using StorageFactory = std::function<std::shared_ptr<storage::IStorageAuthority>(
		const std::filesystem::path&, std::uint64_t, std::size_t)>;

	ControlPlatformRuntimeDependencies() : ControlPlatformRuntimeDependencies(std::shared_ptr<profiles::IProfileAuthorityStoreBackend>{}) {}
	explicit ControlPlatformRuntimeDependencies(std::shared_ptr<profiles::IProfileAuthorityStoreBackend> backend)
		: ControlPlatformRuntimeDependencies(std::move(backend), {}) {}
	ControlPlatformRuntimeDependencies(std::shared_ptr<profiles::IProfileAuthorityStoreBackend> backend,
		StorageFactory storageFactory, std::optional<ControlPlatformServiceHostDependencies> host = {})
		: m_backend(std::move(backend)), m_storageFactory(std::move(storageFactory)), m_host(std::move(host)) {}

	[[nodiscard]] const std::shared_ptr<profiles::IProfileAuthorityStoreBackend>& Backend() const noexcept { return m_backend; }
	[[nodiscard]] const std::optional<ControlPlatformServiceHostDependencies>& Host() const noexcept { return m_host; }
	//! The default factory is the only route that knows durable I/O.
	[[nodiscard]] std::shared_ptr<storage::IStorageAuthority> CreateStorage(
		const ControlPlatformRuntimeOptions& options, std::uint64_t generation) const;

private:
	std::shared_ptr<profiles::IProfileAuthorityStoreBackend> m_backend;
	StorageFactory m_storageFactory;
	std::optional<ControlPlatformServiceHostDependencies> m_host;
};

//! Phase results stay typed so callers never have to infer a durable failure
//! from a diagnostic string. identity is present only after authority acquisition
//! and is published by Identity() only while the complete runtime is Running.
class ControlPlatformRuntimeResult final {
public:
	explicit ControlPlatformRuntimeResult(EControlPlatformRuntimeResultCode code,
		std::optional<storage::StorageAuthorityOpenResult> storageOpenResult = {})
		: m_code(code), m_storageOpenResult(std::move(storageOpenResult)) {}

	[[nodiscard]] EControlPlatformRuntimeResultCode Code() const noexcept { return m_code; }
	[[nodiscard]] EControlPlatformRuntimeState State() const noexcept
	{
		return m_code == EControlPlatformRuntimeResultCode::Running || m_code == EControlPlatformRuntimeResultCode::AlreadyRunning
			? EControlPlatformRuntimeState::Running : EControlPlatformRuntimeState::Stopped;
	}
	[[nodiscard]] const auto& AuthorityResult() const noexcept { return m_authorityResult; }
	[[nodiscard]] const auto& StorageOpenResult() const noexcept { return m_storageOpenResult; }
	[[nodiscard]] const auto& HostResult() const noexcept { return m_hostResult; }
	[[nodiscard]] const auto& ProfileRegistryResult() const noexcept { return m_profileRegistryResult; }
	[[nodiscard]] const auto& Identity() const noexcept { return m_identity; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

private:
	// The serialized runtime is the only writer until a complete result is returned.
	friend class CControlPlatformRuntime;
	void RecordRollback(ControlPlatformRuntimeResult rollback);
	EControlPlatformRuntimeResultCode m_code;
	std::optional<profiles::ProfileAuthorityResult> m_authorityResult;
	std::optional<storage::StorageAuthorityOpenResult> m_storageOpenResult;
	std::optional<ControlPlatformServiceHostResult> m_hostResult;
	std::optional<profiles::ControlUserDataProfileRegistryResult> m_profileRegistryResult;
	std::optional<ControlPlatformRuntimeIdentity> m_identity;
	std::wstring m_diagnostic;
};

/*!
	@brief Owns the durable control-platform lifetime without UI or legacy shared data.

	Start order is fixed: validate resolved inputs, prepare the next profile-authority
	candidate, open durable storage as its pre-commit check, commit the authority,
	load the profile registry, then start the endpoint/pipe host. A failure closes
	everything created by that attempt and returns Stopped. Stop order is the exact
	reverse.
*/
class CControlPlatformRuntime final {
public:
	explicit CControlPlatformRuntime(ControlPlatformRuntimeOptions options);
	CControlPlatformRuntime(ControlPlatformRuntimeOptions options,
		ControlPlatformRuntimeDependencies dependencies);
	~CControlPlatformRuntime();
	CControlPlatformRuntime(const CControlPlatformRuntime&) = delete;
	CControlPlatformRuntime& operator=(const CControlPlatformRuntime&) = delete;

	[[nodiscard]] ControlPlatformRuntimeResult Start();
	[[nodiscard]] ControlPlatformRuntimeResult Stop();
	[[nodiscard]] EControlPlatformRuntimeState State() const noexcept;
	[[nodiscard]] std::optional<ControlPlatformRuntimeIdentity> Identity() const;
	//! Control-process composition entry point for profile selection and mutation.
	//! It is unavailable to editors and becomes terminally fenced during Stop().
	[[nodiscard]] std::shared_ptr<profiles::ControlUserDataProfileRegistry> UserDataProfiles() const;

private:
	[[nodiscard]] bool HasValidOptions(std::wstring& diagnostic) const;

	const ControlPlatformRuntimeOptions m_options;
	const ControlPlatformRuntimeDependencies m_dependencies;
	class Session;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::controlipc
