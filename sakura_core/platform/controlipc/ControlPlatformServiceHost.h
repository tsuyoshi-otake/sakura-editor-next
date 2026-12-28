/*! @file
	@brief UI-independent composition root for the control-process platform service.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/controlipc/ControlIpcTransport.h>
#include <sakura/controlipc/ControlPlatformEndpoint.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace platform::storage {
class IStorageAuthority;
}

namespace platform::profiles {
class ControlUserDataProfileRegistry;
}

namespace platform::controlipc {

class CControlPlatformRpcServerAdapter;

//! Observable lifecycle. Starting and Stopping are internal serialized states, never terminal results.
enum class EControlPlatformServiceHostState : std::uint8_t {
	Stopped,
	Starting,
	Started,
	Stopping,
};

//! The terminal result of one serialized Start() or Stop() call.
enum class EControlPlatformServiceHostResultCode : std::uint8_t {
	Started,
	AlreadyStarted,
	Stopped,
	AlreadyStopped,
	InvalidOptions,
	EndpointFactoryFailed,
	EndpointCreateFailed,
	StartingPublishFailed,
	AdapterCreateFailed,
	PipeServerFactoryFailed,
	PipeStartFailed,
	AcceptingPublishFailed,
	StoppingPublishFailed,
	UnexpectedFailure,
};

class ControlPlatformServiceHostResult final {
public:
	ControlPlatformServiceHostResult(EControlPlatformServiceHostResultCode code,
		EControlPlatformServiceHostState state, std::wstring diagnostic)
		: m_code(code), m_state(state), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EControlPlatformServiceHostResultCode Code() const noexcept { return m_code; }
	[[nodiscard]] EControlPlatformServiceHostState State() const noexcept { return m_state; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Started() const noexcept
	{
		return m_state == EControlPlatformServiceHostState::Started &&
			(m_code == EControlPlatformServiceHostResultCode::Started ||
				m_code == EControlPlatformServiceHostResultCode::AlreadyStarted);
	}
	[[nodiscard]] bool Stopped() const noexcept
	{
		return m_state == EControlPlatformServiceHostState::Stopped &&
			(m_code == EControlPlatformServiceHostResultCode::Stopped ||
				m_code == EControlPlatformServiceHostResultCode::AlreadyStopped);
	}

private:
	EControlPlatformServiceHostResultCode m_code;
	EControlPlatformServiceHostState m_state;
	std::wstring m_diagnostic;
};

/*!
	@brief Immutable process-composition inputs.

	profileDirectory is passed only to the endpoint, which remains authoritative for
	canonical identity and profile hashing. the host binds its pipe limits to
	BuildControlPipeName(endpoint.ProfileHash()) after creating the endpoint.
*/
class ControlPlatformServiceHostOptions final {
public:
	ControlPlatformServiceHostOptions(std::filesystem::path profileDirectory, std::string profileId,
		std::uint64_t authorityGeneration, ControlIpcNamedPipeOptions pipeOptions)
		: m_profileDirectory(std::move(profileDirectory)), m_profileId(std::move(profileId)),
		  m_authorityGeneration(authorityGeneration), m_pipeOptions(std::move(pipeOptions)) {}

	[[nodiscard]] const std::filesystem::path& ProfileDirectory() const noexcept { return m_profileDirectory; }
	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] std::uint64_t AuthorityGeneration() const noexcept { return m_authorityGeneration; }
	[[nodiscard]] const ControlIpcNamedPipeOptions& PipeOptions() const noexcept { return m_pipeOptions; }

private:
	std::filesystem::path m_profileDirectory;
	std::string m_profileId;
	std::uint64_t m_authorityGeneration;
	ControlIpcNamedPipeOptions m_pipeOptions;
};

//! Narrow seam for deterministic host tests; implementations must make Close() idempotent.
class IControlPlatformServiceEndpoint {
public:
	virtual ~IControlPlatformServiceEndpoint() = default;
	virtual bool CreateForControl(const std::filesystem::path& profileDirectory, std::wstring& diagnostic) = 0;
	virtual void Close() noexcept = 0;
	virtual bool Publish(const ControlPlatformEndpointSnapshot& snapshot, std::wstring& diagnostic) = 0;
	[[nodiscard]] virtual const std::wstring& ProfileHash() const noexcept = 0;
};

//! Narrow seam for deterministic host tests; Stop() must cancel and join all sessions before returning.
class IControlPlatformServicePipeServer {
public:
	virtual ~IControlPlatformServicePipeServer() = default;
	[[nodiscard]] virtual ControlIpcTransportResult Start(const ControlIpcNamedPipeOptions& options) = 0;
	virtual void Stop() noexcept = 0;
};

//! The endpoint and server must come from the same composition. A missing
//! factory is a preflight error, never a request to fall back to production.
class ControlPlatformServiceHostDependencies final {
public:
	using EndpointFactory = std::function<std::unique_ptr<IControlPlatformServiceEndpoint>()>;
	using PipeServerFactory = std::function<std::unique_ptr<IControlPlatformServicePipeServer>(
		std::shared_ptr<IControlIpcFrameHandler>)>;

	ControlPlatformServiceHostDependencies(EndpointFactory endpointFactory, PipeServerFactory pipeServerFactory)
		: m_endpointFactory(std::move(endpointFactory)), m_pipeServerFactory(std::move(pipeServerFactory)) {}

	[[nodiscard]] bool IsComplete() const noexcept { return m_endpointFactory && m_pipeServerFactory; }
	[[nodiscard]] std::unique_ptr<IControlPlatformServiceEndpoint> CreateEndpoint() const { return m_endpointFactory(); }
	[[nodiscard]] std::unique_ptr<IControlPlatformServicePipeServer> CreateServer(
		std::shared_ptr<IControlIpcFrameHandler> handler) const
	{
		return m_pipeServerFactory(std::move(handler));
	}

private:
	EndpointFactory m_endpointFactory;
	PipeServerFactory m_pipeServerFactory;
};

/*!
	@brief Bounded control-process composition root with serialized, rollback-safe lifecycle.

	The host owns the server. The server owns the shared composite frame handler,
	which keeps control-owned storage and the profile registry alive through its
	last joined session. No callback or session handler retains or calls this host.
*/
class CControlPlatformServiceHost final {
public:
	//! Composition explicitly supplies the SENP handler. Storage/profile-only
	//! hosts pass an empty handler and reject SENP requests.
	CControlPlatformServiceHost(ControlPlatformServiceHostOptions options,
		std::shared_ptr<storage::IStorageAuthority> storage,
		std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
		std::shared_ptr<IControlIpcFrameHandler> senp);
	CControlPlatformServiceHost(ControlPlatformServiceHostOptions options,
		std::shared_ptr<storage::IStorageAuthority> storage,
		std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
		ControlPlatformServiceHostDependencies dependencies,
		std::shared_ptr<IControlIpcFrameHandler> senp);
	~CControlPlatformServiceHost();
	CControlPlatformServiceHost(const CControlPlatformServiceHost&) = delete;
	CControlPlatformServiceHost& operator=(const CControlPlatformServiceHost&) = delete;

	[[nodiscard]] ControlPlatformServiceHostResult Start();
	[[nodiscard]] ControlPlatformServiceHostResult Stop();
	[[nodiscard]] EControlPlatformServiceHostState State() const noexcept;

private:
	[[nodiscard]] bool HasValidOptions(std::wstring& diagnostic) const;
	[[nodiscard]] ControlPlatformEndpointSnapshot Snapshot(ControlPlatformEndpointLifecycle lifecycle) const;
	[[nodiscard]] ControlPlatformServiceHostResult Result(EControlPlatformServiceHostResultCode code,
		std::wstring diagnostic = {}) const;
	[[nodiscard]] ControlPlatformServiceHostResult StartLocked();
	[[nodiscard]] ControlPlatformServiceHostResult FailStart(EControlPlatformServiceHostResultCode code,
		std::wstring diagnostic);
	[[nodiscard]] bool FinishStopping() noexcept;

	const ControlPlatformServiceHostOptions m_options;
	const std::shared_ptr<storage::IStorageAuthority> m_storage;
	const std::shared_ptr<profiles::ControlUserDataProfileRegistry> m_profiles;
	const std::shared_ptr<IControlIpcFrameHandler> m_senp;
	const ControlPlatformServiceHostDependencies m_dependencies;
	class Session;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::controlipc
