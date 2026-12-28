/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlStorageRpcServerAdapter.h"
#include "platform/controlipc/ControlRpcDispatch.h"

#include <stdexcept>
#include <utility>

namespace platform::controlipc {
namespace {

void ValidateIdentity(const ControlStorageRpcSessionIdentity& identity)
{
	// The storage RPC codec is the authoritative validation for the externally
	// visible profile identifier. Validate before creating gate/session state.
	if (identity.Generation() == 0 || !EncodeControlStorageHello(identity.ProfileId())) {
		throw std::invalid_argument("Control storage RPC server identity is invalid");
	}
}

} // namespace

struct CControlStorageRpcServerAdapter::Gate final : ControlRpcDispatchGate<EControlStorageRpcServerAdapterState> {};

class CControlStorageRpcServerAdapter::SessionHandler final : public IControlIpcSessionHandler {
public:
	SessionHandler(ControlStorageRpcSessionIdentity identity,
		std::shared_ptr<storage::IStorageAuthority> storage,
		std::shared_ptr<Gate> gate)
		: m_session(std::move(identity), *storage), m_storage(std::move(storage)), m_gate(std::move(gate))
	{
	}

	ControlIpcFrameDispatchResult HandleFrame(const ControlIpcSessionContext&, const ControlIpcFrame& frame) override;

private:
	CControlStorageRpcSession m_session;
	// The connection must keep the control-owned service alive through its last response.
	std::shared_ptr<storage::IStorageAuthority> m_storage;
	std::shared_ptr<Gate> m_gate;
};

ControlIpcFrameDispatchResult CControlStorageRpcServerAdapter::SessionHandler::HandleFrame(
	const ControlIpcSessionContext&, const ControlIpcFrame& frame)
{
	const Gate::Admission admission(*m_gate);
	if (!admission) {
		return { { ControlRpcError(frame, EControlIpcTerminalStatus::ServerStopping,
			m_session.GetIdentity().Generation(), "storage RPC server is stopping") }, EControlIpcSessionDecision::Close };
	}
	return { { m_session.Process(frame) }, EControlIpcSessionDecision::KeepOpen };
}

CControlStorageRpcServerAdapter::CControlStorageRpcServerAdapter(
	ControlStorageRpcSessionIdentity identity, std::shared_ptr<storage::IStorageAuthority> storage)
	: m_storage(std::move(storage))
{
	if (!m_storage) {
		throw std::invalid_argument("Control storage RPC server requires a storage service");
	}
	ValidateIdentity(identity);
	m_identity = std::move(identity);
	m_gate = std::make_shared<Gate>();
}

CControlStorageRpcServerAdapter::~CControlStorageRpcServerAdapter()
{
	// A direct owner teardown has the same externally visible gate semantics as
	// coordinated shutdown, even if a caller still retains a local session.
	Stop();
}

bool CControlStorageRpcServerAdapter::BeginStopping() noexcept
{
	return m_gate->BeginStopping();
}

void CControlStorageRpcServerAdapter::Stop() noexcept
{
	m_gate->Stop();
}

EControlStorageRpcServerAdapterState CControlStorageRpcServerAdapter::State() const noexcept
{
	return m_gate->Current();
}

bool CControlStorageRpcServerAdapter::IsAccepting() const noexcept
{
	return State() == EControlStorageRpcServerAdapterState::Accepting;
}

std::unique_ptr<IControlIpcSessionHandler> CControlStorageRpcServerAdapter::CreateSession(
	const ControlIpcSessionContext&)
{
	const Gate::Admission admission(*m_gate);
	if (!admission) return nullptr;
	return std::make_unique<SessionHandler>(m_identity, m_storage, m_gate);
}

} // namespace platform::controlipc
