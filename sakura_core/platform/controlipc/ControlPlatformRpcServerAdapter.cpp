/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlPlatformRpcServerAdapter.h"
#include "platform/controlipc/ControlRpcDispatch.h"
#include "platform/controlipc/ControlProjectLaunchBroker.h"

#include <sakura/controlipc/ProfileAuthorityIdentity.h>

#include <stdexcept>
#include <utility>

namespace platform::controlipc {
namespace {

bool IsStorageKind(EControlIpcKind kind) noexcept
{
	switch (kind) {
	case EControlIpcKind::Hello:
	case EControlIpcKind::StorageSnapshotRequest:
	case EControlIpcKind::StorageApplyRequest:
	case EControlIpcKind::CancelRequest:
		return true;
	default:
		return false;
	}
}

bool IsProfileKind(EControlIpcKind kind) noexcept
{
	return kind == EControlIpcKind::ProfileRequest;
}

void ValidateIdentity(const ControlStorageRpcSessionIdentity& identity)
{
	if (identity.Generation() == 0 || !profiles::IsCanonicalProfileAuthorityId(identity.ProfileId())) {
		throw std::invalid_argument("Control platform RPC adapter requires a canonical identity");
	}
}

} // namespace

struct CControlPlatformRpcServerAdapter::Gate final : ControlRpcDispatchGate<EControlPlatformRpcServerAdapterState> {
private:
	friend class CControlPlatformRpcServerAdapter;
	CControlProjectLaunchBroker projects;
};

class CControlPlatformRpcServerAdapter::SessionHandler final : public IControlIpcSessionHandler {
public:
	SessionHandler(ControlStorageRpcSessionIdentity identity, const ControlIpcSessionContext& context,
		std::shared_ptr<storage::IStorageAuthority> storage,
		std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
		std::shared_ptr<Gate> gate, std::shared_ptr<IControlIpcFrameHandler> senp,
		std::unique_ptr<CControlProjectLaunchBroker::Session> launchSession) :
		m_storageSession(std::move(identity), *storage),
		m_profiles(std::move(profiles)), m_profileSession(m_storageSession.GetIdentity(), m_profiles),
		m_storage(std::move(storage)), m_gate(std::move(gate)),
		m_context(context), m_senp(std::move(senp)), m_launchSession(std::move(launchSession))
	{
	}

	ControlIpcFrameDispatchResult HandleFrame(const ControlIpcSessionContext& context, const ControlIpcFrame& frame) override
	{
		const Gate::Admission admission(*m_gate);
		const auto generation = m_storageSession.GetIdentity().Generation();
		if (m_closed || !admission) {
			CloseSession();
			return ControlIpcFrameDispatchResult::Reply(ControlRpcError(frame, EControlIpcTerminalStatus::ServerStopping, generation), EControlIpcSessionDecision::Close);
		}
		if (frame.Header().Kind() == EControlIpcKind::ProjectLaunchRequest) return ProcessProjectLaunch(context, frame);
		if (frame.Header().Kind() == EControlIpcKind::SenpRequest) return ProcessSenp(context, frame);

		if (IsStorageKind(frame.Header().Kind())) {
			auto response = m_storageSession.Process(frame);
			if (frame.Header().Kind() == EControlIpcKind::Hello && response.Header().Kind() == EControlIpcKind::HelloAck) {
				m_storageHelloCompleted = true;
				if (context != m_context) m_launchSession.reset();
			}
			return ControlIpcFrameDispatchResult::Reply(std::move(response), EControlIpcSessionDecision::KeepOpen);
		}
		if (IsProfileKind(frame.Header().Kind())) {
			if (!m_storageHelloCompleted) {
				return ControlIpcFrameDispatchResult::Reply(ControlRpcError(frame, EControlIpcTerminalStatus::InvalidRequest, generation), EControlIpcSessionDecision::KeepOpen);
			}
			return ControlIpcFrameDispatchResult::Reply(m_profileSession.Process(frame), EControlIpcSessionDecision::KeepOpen);
		}
		return ControlIpcFrameDispatchResult::Reply(ControlRpcError(frame, EControlIpcTerminalStatus::InvalidRequest, generation), EControlIpcSessionDecision::KeepOpen);
	}

private:
	void CloseSession() noexcept
	{
		m_closed = true;
		m_launchSession.reset();
		m_senpSession.reset();
	}

	ControlIpcFrameDispatchResult ProcessProjectLaunch(const ControlIpcSessionContext& context,
		const ControlIpcFrame& frame)
	{
		using Status = EControlIpcTerminalStatus;
		using Decision = EControlIpcSessionDecision;
		const auto generation = m_storageSession.GetIdentity().Generation();
		const auto fail = [&](Status status) {
			CloseSession();
			return ControlIpcFrameDispatchResult::Reply(ControlRpcError(frame, status, generation), Decision::Close);
		};
		if (!m_storageHelloCompleted) return ControlIpcFrameDispatchResult::Reply(
			ControlRpcError(frame, Status::InvalidRequest, generation), Decision::KeepOpen);
		if (!m_context.IsObserved() || context != m_context) return fail(Status::AccessDenied);
		const auto& header = frame.Header();
		if (header.MajorVersion() != kControlIpcMajorVersion || header.MinorVersion() != kControlIpcMinorVersion)
			return fail(Status::UnsupportedVersion);
		if (header.Generation() != generation) return fail(Status::GenerationMismatch);
		if (!header.RequestId() || header.Flags() != EControlIpcFlags::Request
			|| frame.Payload().size() > kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes)
			return fail(Status::InvalidRequest);
		return foundation::CallbackBoundary::Invoke([&] {
			const auto request = DecodeProjectLaunchRequest(frame);
			if (!request) return fail(Status::InvalidRequest);
			const auto response = m_launchSession ? m_launchSession->Process(*request)
				: ProjectLaunchResponse{ Status::AccessDenied };
			auto encoded = EncodeProjectLaunchResponse(response, header.RequestId(), generation);
			if (!encoded) return fail(Status::InternalError);
			return ControlIpcFrameDispatchResult::Reply(std::move(*encoded), Decision::KeepOpen);
		}, [&] { return fail(Status::InternalError); });
	}

	ControlIpcFrameDispatchResult ProcessSenp(const ControlIpcSessionContext& context, const ControlIpcFrame& frame)
	{
		const auto generation = m_storageSession.GetIdentity().Generation();
		const auto fail = [&](EControlIpcTerminalStatus status, bool close = false) {
			if (close) CloseSession();
			return ControlIpcFrameDispatchResult::Reply(ControlRpcError(frame, status, generation),
				close ? EControlIpcSessionDecision::Close : EControlIpcSessionDecision::KeepOpen);
		};
		if (!m_storageHelloCompleted) return fail(EControlIpcTerminalStatus::InvalidRequest);
		if (!m_context.IsObserved() || context != m_context) return fail(EControlIpcTerminalStatus::AccessDenied, true);
		if (frame.Header().MajorVersion() != kControlIpcMajorVersion) return fail(EControlIpcTerminalStatus::UnsupportedVersion, true);
		if (frame.Header().Generation() != generation) return fail(EControlIpcTerminalStatus::GenerationMismatch, true);
		if (frame.Header().RequestId() == 0 || frame.Header().Flags() != EControlIpcFlags::Request
			|| frame.Payload().size() > kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes)
			return fail(EControlIpcTerminalStatus::InvalidRequest, true);
		if (!m_senp) return fail(EControlIpcTerminalStatus::UnsupportedVersion);
		return foundation::CallbackBoundary::Invoke([&] {
			// The transport's captured peer is authoritative, never a payload PID.
			// No automatic retry follows a refused or throwing factory.
			if (!m_senpSession) m_senpSession = m_senp->CreateSession(m_context);
			if (!m_senpSession) return fail(EControlIpcTerminalStatus::ResourceExhausted, true);
			auto result = m_senpSession->HandleFrame(m_context, frame);
			if (result.ResponseFrames().size() != 1
				|| (result.Decision() != EControlIpcSessionDecision::KeepOpen && result.Decision() != EControlIpcSessionDecision::Close))
				return fail(EControlIpcTerminalStatus::InternalError, true);
			const auto& response = result.ResponseFrames().front();
			if ((response.Header().Kind() != EControlIpcKind::SenpResponse && response.Header().Kind() != EControlIpcKind::Error)
				|| response.Header().MajorVersion() != kControlIpcMajorVersion || response.Header().Generation() != generation
				|| response.Header().RequestId() != frame.Header().RequestId()
				|| response.Header().Flags() != (EControlIpcFlags::Response | EControlIpcFlags::Terminal)
				|| response.Payload().size() > kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes
				|| (response.Header().Kind() == EControlIpcKind::Error && !DecodeControlIpcError(response.Payload())))
				return fail(EControlIpcTerminalStatus::InternalError, true);
			if (result.Decision() == EControlIpcSessionDecision::Close) CloseSession();
			return result;
		}, [&] {
			// Destruction owns grant revocation; close prevents retry or reuse.
			return fail(EControlIpcTerminalStatus::InternalError, true);
		});
	}

	CControlStorageRpcSession m_storageSession;
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> m_profiles;
	CControlProfileRpcSession m_profileSession;
	bool m_storageHelloCompleted = false;
	std::shared_ptr<storage::IStorageAuthority> m_storage;
	std::shared_ptr<Gate> m_gate;
	const ControlIpcSessionContext m_context;
	std::shared_ptr<IControlIpcFrameHandler> m_senp;
	std::unique_ptr<IControlIpcSessionHandler> m_senpSession;
	std::unique_ptr<CControlProjectLaunchBroker::Session> m_launchSession;
	bool m_closed{};
};

CControlPlatformRpcServerAdapter::CControlPlatformRpcServerAdapter(ControlStorageRpcSessionIdentity identity,
	std::shared_ptr<storage::IStorageAuthority> storage,
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> profiles,
	std::shared_ptr<IControlIpcFrameHandler> senp) :
	m_storage(std::move(storage)), m_profiles(std::move(profiles)), m_senp(std::move(senp))
{
	if (!m_storage || !m_profiles) throw std::invalid_argument("Control platform RPC adapter requires storage and profile registry");
	ValidateIdentity(identity);
	m_identity = std::move(identity);
	m_gate = std::make_shared<Gate>();
}

CControlPlatformRpcServerAdapter::~CControlPlatformRpcServerAdapter()
{
	Stop();
}

bool CControlPlatformRpcServerAdapter::BeginStopping() noexcept
{
	const bool changed = m_gate->BeginStopping();
	m_gate->projects.Stop();
	return changed;
}

void CControlPlatformRpcServerAdapter::Stop() noexcept
{
	m_gate->Stop();
	m_gate->projects.Stop();
}

EControlPlatformRpcServerAdapterState CControlPlatformRpcServerAdapter::State() const noexcept
{
	return m_gate->Current();
}

bool CControlPlatformRpcServerAdapter::IsAccepting() const noexcept
{
	return State() == EControlPlatformRpcServerAdapterState::Accepting;
}

std::unique_ptr<IControlIpcSessionHandler> CControlPlatformRpcServerAdapter::CreateSession(
	const ControlIpcSessionContext& session)
{
	const Gate::Admission admission(*m_gate);
	if (!admission) return nullptr;
	// Pin the observed peer once at pipe admission, before processing Hello.
	auto launchSession = m_gate->projects.Open(session);
	return std::make_unique<SessionHandler>(m_identity, session, m_storage, m_profiles, m_gate, m_senp,
		std::move(launchSession));
}

} // namespace platform::controlipc
