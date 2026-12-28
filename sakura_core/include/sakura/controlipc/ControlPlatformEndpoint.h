/*! @file
	@brief Control-process platform endpoint の共有メタデータ
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CONTROLPLATFORMENDPOINT_1A9FDDB0_B4D6_4413_A97B_51D16C9936C6_H_
#define SAKURA_CONTROLPLATFORMENDPOINT_1A9FDDB0_B4D6_4413_A97B_51D16C9936C6_H_
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace platform::controlipc {

//! Lifecycle values are durable ABI values. Only Accepting is usable by an editor.
enum class ControlPlatformEndpointLifecycle : std::uint32_t {
	Starting = 1,
	Accepting = 2,
	Stopping = 3,
	Stopped = 4,
};

//! Typed terminal result of one endpoint discovery/read operation.  Callers
//! must make retry decisions from this value, never from diagnostic text.
enum class EControlPlatformEndpointDiscoveryDisposition : std::uint8_t {
	Discovered,
	NotPublished,
	NotAccepting,
	DeadOrStale,
	Busy,
	InvalidDescriptor,
	Closed,
	AccessDenied,
	SecurityRejected,
	UnsupportedOrMalformedAbi,
	ResourceOrIoFailure,
};

//! One advertised control authority. The fixed shared-memory ABI lives in the
//! endpoint mapping. A snapshot is a decoded value and still requires validation.
//! The opaque authority ID remains last. A missing ID cannot authorize a connection.
class ControlPlatformEndpointSnapshot final {
public:
	ControlPlatformEndpointSnapshot(std::uint32_t controlProcessId, std::uint64_t generation,
		ControlPlatformEndpointLifecycle lifecycle, std::wstring profileHash, std::wstring pipeName,
		std::string profileId = {})
		: m_controlProcessId(controlProcessId), m_generation(generation), m_lifecycle(lifecycle),
		  m_profileHash(std::move(profileHash)), m_pipeName(std::move(pipeName)), m_profileId(std::move(profileId)) {}

	[[nodiscard]] std::uint32_t ControlProcessId() const noexcept { return m_controlProcessId; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] ControlPlatformEndpointLifecycle Lifecycle() const noexcept { return m_lifecycle; }
	[[nodiscard]] const std::wstring& ProfileHash() const noexcept { return m_profileHash; }
	[[nodiscard]] const std::wstring& PipeName() const noexcept { return m_pipeName; }
	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }

	//! Verify the advertised opaque ID before connecting the editor or SENP client.
	[[nodiscard]] bool MatchesAuthority(std::string_view expectedProfileId) const noexcept;

private:
	std::uint32_t m_controlProcessId;
	std::uint64_t m_generation;
	ControlPlatformEndpointLifecycle m_lifecycle;
	std::wstring m_profileHash;
	std::wstring m_pipeName;
	std::string m_profileId;
};

//! Per-reader anti-rollback requirement. Set minimumGeneration after a reconnect or
//! a previously observed endpoint generation; zero accepts any live generation.
struct ControlPlatformEndpointReadRequirements {
	const std::uint64_t minimumGeneration = 0;
	const bool requireLiveControlProcess = true;
};

class ControlPlatformEndpointDiscoveryResult final {
public:
	ControlPlatformEndpointDiscoveryResult() : ControlPlatformEndpointDiscoveryResult(EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure) {}
	explicit ControlPlatformEndpointDiscoveryResult(EControlPlatformEndpointDiscoveryDisposition disposition)
		: ControlPlatformEndpointDiscoveryResult(disposition, {}) {}
	ControlPlatformEndpointDiscoveryResult(EControlPlatformEndpointDiscoveryDisposition disposition,
		std::optional<ControlPlatformEndpointSnapshot> snapshot, std::uint32_t errorCode = 0,
		std::wstring diagnostic = {})
		: m_disposition(disposition), m_snapshot(std::move(snapshot)), m_errorCode(errorCode),
		  m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EControlPlatformEndpointDiscoveryDisposition Disposition() const noexcept { return m_disposition; }
	[[nodiscard]] const std::optional<ControlPlatformEndpointSnapshot>& Snapshot() const noexcept { return m_snapshot; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return m_errorCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

	//! A successful open has no snapshot. Only a successful read can authorize use.
	[[nodiscard]] bool IsDiscovered() const noexcept
	{
		return m_disposition == EControlPlatformEndpointDiscoveryDisposition::Discovered && m_snapshot.has_value();
	}
	[[nodiscard]] std::optional<ControlPlatformEndpointSnapshot> TakeSnapshot() && noexcept
	{
		return std::exchange(m_snapshot, std::nullopt);
	}
	[[nodiscard]] std::wstring TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

private:
	EControlPlatformEndpointDiscoveryDisposition m_disposition;
	std::optional<ControlPlatformEndpointSnapshot> m_snapshot;
	std::uint32_t m_errorCode;
	std::wstring m_diagnostic;
};

//! A dedicated shared-memory ABI. It is intentionally unrelated to DLLSHAREDATA and
//! platform-service endpoint state. One control process writes; editor processes read a
//! bounded seqlock snapshot.
class CControlPlatformEndpoint final {
public:
	CControlPlatformEndpoint();
	~CControlPlatformEndpoint();
	CControlPlatformEndpoint(const CControlPlatformEndpoint&) = delete;
	CControlPlatformEndpoint& operator=(const CControlPlatformEndpoint&) = delete;

	bool CreateForControl(const std::filesystem::path& profileDirectory, std::wstring& diagnostic);
	bool OpenForEditor(const std::filesystem::path& profileDirectory, std::wstring& diagnostic);
	//! Typed counterpart of OpenForEditor.  The bool overload is retained for
	//! existing composition code that only needs a diagnostic convenience.
	[[nodiscard]] ControlPlatformEndpointDiscoveryResult OpenForEditorDetailed(
		const std::filesystem::path& profileDirectory);
	void Close() noexcept;

	bool Publish(const ControlPlatformEndpointSnapshot& snapshot, std::wstring& diagnostic);
	[[nodiscard]] std::optional<ControlPlatformEndpointSnapshot> Read(
		const ControlPlatformEndpointReadRequirements& requirements = {}) const;
	[[nodiscard]] ControlPlatformEndpointDiscoveryResult ReadDetailed(
		const ControlPlatformEndpointReadRequirements& requirements = {}) const;
	//! Identity borrows are valid for the current open interval. The owner
	//! must exclude Open/Create/Close while using these references.
	[[nodiscard]] const std::wstring& MappingName() const noexcept;
	[[nodiscard]] const std::wstring& ProfileHash() const noexcept;

	//! Validates an untrusted decoded endpoint snapshot without dereferencing shared memory.
	static bool IsSnapshotUsable(
		const ControlPlatformEndpointSnapshot& snapshot,
		std::wstring_view expectedProfileHash,
		const ControlPlatformEndpointReadRequirements& requirements = {}) noexcept;
	//! Classifies a decoded snapshot before it is used for a pipe connection.
	[[nodiscard]] static EControlPlatformEndpointDiscoveryDisposition ClassifySnapshot(
		const ControlPlatformEndpointSnapshot& snapshot,
		std::wstring_view expectedProfileHash,
		const ControlPlatformEndpointReadRequirements& requirements = {}) noexcept;

private:
	struct SharedBlock;

	//! Native mapping ownership and its read/write exclusion are inseparable.
	class Mapping;
	const std::unique_ptr<Mapping> m_mapping;
};

} // namespace platform::controlipc

#endif /* SAKURA_CONTROLPLATFORMENDPOINT_1A9FDDB0_B4D6_4413_A97B_51D16C9936C6_H_ */
