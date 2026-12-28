/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlPlatformServiceHost.h"

#include <sakura/controlipc/ControlIpcSecurity.h>
#include "platform/controlipc/ControlPlatformRpcServerAdapter.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/controlipc/ProfileAuthorityIdentity.h>

#include <Windows.h>

#include <mutex>
#include <utility>

namespace platform::controlipc {

using foundation::CallbackBoundary;

namespace {

class CProductionEndpoint final : public IControlPlatformServiceEndpoint {
public:
	bool CreateForControl(const std::filesystem::path& profileDirectory, std::wstring& diagnostic) override
	{
		return m_endpoint.CreateForControl(profileDirectory, diagnostic);
	}

	void Close() noexcept override { m_endpoint.Close(); }

	bool Publish(const ControlPlatformEndpointSnapshot& snapshot, std::wstring& diagnostic) override
	{
		return m_endpoint.Publish(snapshot, diagnostic);
	}

	const std::wstring& ProfileHash() const noexcept override { return m_endpoint.ProfileHash(); }

private:
	CControlPlatformEndpoint m_endpoint;
};

class CProductionPipeServer final : public IControlPlatformServicePipeServer {
public:
	explicit CProductionPipeServer(std::shared_ptr<IControlIpcFrameHandler> handler) : m_server(std::move(handler)) {}

	ControlIpcTransportResult Start(const ControlIpcNamedPipeOptions& options) override { return m_server.Start(options); }
	void Stop() noexcept override { m_server.Stop(); }

private:
	CControlIpcNamedPipeServer m_server;
};

ControlPlatformServiceHostDependencies ProductionDependencies()
{
	return {
		[] { return std::make_unique<CProductionEndpoint>(); },
		[](std::shared_ptr<IControlIpcFrameHandler> handler) {
			return std::make_unique<CProductionPipeServer>(std::move(handler));
		},
	};
}

} // namespace

// A single serialized session owns all resources from endpoint creation
// through the final withdrawal. Observers wait for a terminal lifecycle state.
class CControlPlatformServiceHost::Session final {
	friend class CControlPlatformServiceHost;

	std::mutex mutex;
	EControlPlatformServiceHostState state = EControlPlatformServiceHostState::Stopped;
	std::unique_ptr<IControlPlatformServiceEndpoint> endpoint;
	std::shared_ptr<CControlPlatformRpcServerAdapter> adapter;
	std::unique_ptr<IControlPlatformServicePipeServer> pipeServer;
};

CControlPlatformServiceHost::CControlPlatformServiceHost(ControlPlatformServiceHostOptions options,
	std::shared_ptr<storage::IStorageAuthority> storage,
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
	std::shared_ptr<IControlIpcFrameHandler> senp) :
	CControlPlatformServiceHost(std::move(options), std::move(storage), std::move(profiles), ProductionDependencies(), std::move(senp))
{
}

CControlPlatformServiceHost::CControlPlatformServiceHost(ControlPlatformServiceHostOptions options,
	std::shared_ptr<storage::IStorageAuthority> storage,
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
	ControlPlatformServiceHostDependencies dependencies,
	std::shared_ptr<IControlIpcFrameHandler> senp) :
	m_options(std::move(options)),
	m_storage(std::move(storage)),
	m_profiles(std::move(profiles)),
	m_senp(std::move(senp)),
	m_dependencies(std::move(dependencies)),
	m_session(std::make_unique<Session>())
{
}

CControlPlatformServiceHost::~CControlPlatformServiceHost()
{
	(void)CallbackBoundary::Try([this] { (void)Stop(); });
}

bool CControlPlatformServiceHost::HasValidOptions(std::wstring& diagnostic) const
{
	if (m_options.ProfileDirectory().empty()) diagnostic = L"profileDirectory is required";
	else if (m_options.AuthorityGeneration() == 0) diagnostic = L"authorityGeneration is required";
	else if (!profiles::IsCanonicalProfileAuthorityId(m_options.ProfileId())) diagnostic = L"profileId must be a canonical profile authority identifier";
	else if (!m_storage) diagnostic = L"storage is required";
	else if (!m_profiles) diagnostic = L"profile registry is required";
	else if (!m_dependencies.IsComplete()) diagnostic = L"control IPC factories are required";
	else if (const auto limits = m_options.PipeOptions().LimitError(); !limits.empty()) diagnostic = limits;
	else return true;
	return false;
}

ControlPlatformEndpointSnapshot CControlPlatformServiceHost::Snapshot(ControlPlatformEndpointLifecycle lifecycle) const
{
	const auto profileHash = m_session->endpoint ? m_session->endpoint->ProfileHash() : std::wstring{};
	return { ::GetCurrentProcessId(), m_options.AuthorityGeneration(), lifecycle, profileHash,
		BuildControlPipeName(profileHash), m_options.ProfileId() };
}

ControlPlatformServiceHostResult CControlPlatformServiceHost::Result(EControlPlatformServiceHostResultCode code,
	std::wstring diagnostic) const
{
	return { code, m_session->state, std::move(diagnostic) };
}

ControlPlatformServiceHostResult CControlPlatformServiceHost::Start()
{
	std::lock_guard lock(m_session->mutex);
	if (m_session->state == EControlPlatformServiceHostState::Started) {
		return Result(EControlPlatformServiceHostResultCode::AlreadyStarted);
	}
	return CallbackBoundary::Invoke([this] { return StartLocked(); }, [this] {
		return FailStart(EControlPlatformServiceHostResultCode::UnexpectedFailure, L"control platform service startup failed");
	});
}

ControlPlatformServiceHostResult CControlPlatformServiceHost::StartLocked()
{
	using Code = EControlPlatformServiceHostResultCode;
	auto& session = *m_session;
	std::wstring diagnostic;
	if (!HasValidOptions(diagnostic)) return Result(Code::InvalidOptions, std::move(diagnostic));
	session.state = EControlPlatformServiceHostState::Starting;

	if (!CallbackBoundary::Try([&] { session.endpoint = m_dependencies.CreateEndpoint(); })) {
		return FailStart(Code::EndpointFactoryFailed, L"endpoint factory failed");
	}
	if (!session.endpoint) return FailStart(Code::EndpointFactoryFailed, L"endpoint factory returned null");
	bool created = false;
	if (!CallbackBoundary::Try([&] {
		created = session.endpoint->CreateForControl(m_options.ProfileDirectory(), diagnostic);
	})) {
		return FailStart(Code::EndpointCreateFailed, L"endpoint creation failed");
	}
	if (!created) {
		// This endpoint never acquired publication rights.
		session.endpoint->Close();
		session.endpoint.reset();
		session.state = EControlPlatformServiceHostState::Stopped;
		return Result(Code::EndpointCreateFailed, std::move(diagnostic));
	}

	const auto starting = Snapshot(ControlPlatformEndpointLifecycle::Starting);
	bool published = false;
	if (!CallbackBoundary::Try([&] {
		published = !starting.ProfileHash().empty() && !starting.PipeName().empty() &&
			session.endpoint->Publish(starting, diagnostic);
	})) {
		return FailStart(Code::StartingPublishFailed, L"starting endpoint publish failed");
	}
	if (!published) return FailStart(Code::StartingPublishFailed, std::move(diagnostic));

	if (!CallbackBoundary::Try([&] {
		session.adapter = std::make_shared<CControlPlatformRpcServerAdapter>(
			ControlStorageRpcSessionIdentity{ m_options.ProfileId(), m_options.AuthorityGeneration() },
			m_storage, m_profiles, m_senp);
	})) {
		return FailStart(Code::AdapterCreateFailed, L"control platform RPC adapter creation failed");
	}
	if (!CallbackBoundary::Try([&] { session.pipeServer = m_dependencies.CreateServer(session.adapter); })) {
		return FailStart(Code::PipeServerFactoryFailed, L"pipe server factory failed");
	}
	if (!session.pipeServer) return FailStart(Code::PipeServerFactoryFailed, L"pipe server factory returned null");

	ControlIpcTransportResult pipeStart;
	if (!CallbackBoundary::Try([&] {
		pipeStart = session.pipeServer->Start(m_options.PipeOptions().ForEndpoint(starting.PipeName()));
	})) {
		return FailStart(Code::PipeStartFailed, L"pipe startup failed");
	}
	if (!pipeStart.Succeeded()) return FailStart(Code::PipeStartFailed, std::move(pipeStart).TakeDiagnostic());

	if (!CallbackBoundary::Try([&] {
		published = session.endpoint->Publish(Snapshot(ControlPlatformEndpointLifecycle::Accepting), diagnostic);
	})) {
		return FailStart(Code::AcceptingPublishFailed, L"accepting endpoint publish failed");
	}
	if (!published) return FailStart(Code::AcceptingPublishFailed, std::move(diagnostic));
	session.state = EControlPlatformServiceHostState::Started;
	return Result(Code::Started);
}

ControlPlatformServiceHostResult CControlPlatformServiceHost::FailStart(
	EControlPlatformServiceHostResultCode code, std::wstring diagnostic)
{
	m_session->state = EControlPlatformServiceHostState::Stopping;
	if (m_session->adapter) (void)m_session->adapter->BeginStopping();
	// Preserve the initiating stage's diagnostic even when withdrawal fails.
	(void)FinishStopping();
	return Result(code, std::move(diagnostic));
}

bool CControlPlatformServiceHost::FinishStopping() noexcept
{
	auto& session = *m_session;
	if (session.pipeServer) session.pipeServer->Stop();
	if (session.adapter) session.adapter->Stop();
	const bool completed = CallbackBoundary::Try([&] {
		if (session.endpoint) {
			std::wstring ignored;
			(void)session.endpoint->Publish(Snapshot(ControlPlatformEndpointLifecycle::Stopped), ignored);
		}
	});
	session.pipeServer.reset();
	session.adapter.reset();
	if (session.endpoint) {
		session.endpoint->Close();
		session.endpoint.reset();
	}
	session.state = EControlPlatformServiceHostState::Stopped;
	return completed;
}

ControlPlatformServiceHostResult CControlPlatformServiceHost::Stop()
{
	auto& session = *m_session;
	std::lock_guard lock(session.mutex);
	if (session.state == EControlPlatformServiceHostState::Stopped) {
		return Result(EControlPlatformServiceHostResultCode::AlreadyStopped);
	}
	session.state = EControlPlatformServiceHostState::Stopping;
	if (session.adapter) (void)session.adapter->BeginStopping();

	std::wstring diagnostic;
	bool published = false;
	const bool completed = CallbackBoundary::Try([&] {
		published = !session.endpoint || session.endpoint->Publish(Snapshot(ControlPlatformEndpointLifecycle::Stopping), diagnostic);
	});
	// The join, final announcement and withdrawal have exactly one owner,
	// including when a publication callback throws.
	if (!FinishStopping() || !completed) {
		return Result(EControlPlatformServiceHostResultCode::UnexpectedFailure, L"control platform service shutdown failed");
	}
	return Result(published ? EControlPlatformServiceHostResultCode::Stopped :
		EControlPlatformServiceHostResultCode::StoppingPublishFailed, std::move(diagnostic));
}

EControlPlatformServiceHostState CControlPlatformServiceHost::State() const noexcept
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state;
}

} // namespace platform::controlipc
