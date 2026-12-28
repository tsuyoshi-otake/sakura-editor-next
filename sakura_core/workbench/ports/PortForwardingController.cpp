/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/ports/PortForwardingController.h"

#include <limits>
#include <utility>

namespace workbench::ports {

PortForwardingController::PortForwardingController(Factory factory) : m_factory(std::move(factory)) {}

PortOperation PortForwardingController::NextOperation()
{
	if (m_serial == (std::numeric_limits<std::uint64_t>::max)()) return {};
	return { .operationId = "ports." + std::to_string(++m_serial) };
}

PortMutationRequest PortForwardingController::Mutation(const std::string& portId)
{
	return { .operation = NextOperation(), .owner = m_owner, .portId = portId };
}

bool PortForwardingController::SetConnection(PortConnection connection)
{
	if (m_connection && *m_connection == connection) return true;
	if (connection.epoch <= m_owner.Generation()) return false;
	Disconnect();
	m_owner = PortOwner{ m_owner.Id(), connection.epoch };
	if (!connection.IsValid()) return false;
	m_connection.emplace(std::move(connection));
	return true;
}

void PortForwardingController::Disconnect()
{
	if (!m_connection) return;
	m_connection.reset();
	m_leases.clear(); // Dispose physical listeners before retiring the owner.
	(void)m_service.DisposeOwner({ .operation = NextOperation(), .owner = m_owner });
}

std::optional<std::uint16_t> PortForwardingController::ForwardedLocalPort(std::uint16_t remote) const
{
	if (!m_connection || m_connection->epoch != m_owner.Generation() || !remote) return std::nullopt;
	const auto found = m_leases.find(std::to_string(remote));
	if (found == m_leases.end()) return std::nullopt;
	// All leases originate in Forward: explicit user request, TCP, private
	// loopback only. A previous service snapshot may outlive a dying relay.
	const auto& lease = found->second;
	if (!lease.published || !lease.tunnel || lease.tunnel->State() != PortTunnelState::Ready) return std::nullopt;
	return lease.localPort;
}

bool PortForwardingController::Forward(std::uint16_t remotePort, std::uint16_t localPort)
{
	constexpr std::size_t maximumSimultaneousForwards = 16;
	if (!m_connection || !remotePort || !localPort || !m_factory ||
		m_leases.size() >= maximumSimultaneousForwards) return false;
	const auto id = std::to_string(remotePort);
	auto [it, inserted] = m_leases.try_emplace(id);
	if (!inserted) return false;
	const auto discovered = m_service.Discover({
		.operation = NextOperation(), .owner = m_owner, .portId = id,
		.remoteEndpoint = { "127.0.0.1", remotePort }, .privacy = EPortPrivacy::ConstantPrivate,
		.protocol = EPortProtocol::Tcp, .source = EPortSource::User, .sourceDescription = "User",
	});
	if ((!discovered.Succeeded() && discovered.Reason() != EPortOperationReason::PortAlreadyExists)
		|| !m_service.StartForwarding(Mutation(id)).Succeeded()) {
		m_leases.erase(it);
		return false;
	}
	auto& lease = it->second;
	lease.localPort = localPort;
	try {
		lease.tunnel = m_factory(*m_connection, remotePort, localPort);
	} catch (const std::exception&) {
		// Thread/handle exhaustion has the same terminal outcome as failed launch.
	}
	if (lease.tunnel) return true;
	m_leases.erase(it);
	(void)m_service.FailForwarding({ Mutation(id), { static_cast<std::uint32_t>(PortTunnelState::ConnectionFailed),
		"Could not start the remote transport." } });
	return false;
}

bool PortForwardingController::Retire(const std::string& portId, Lease& lease)
{
	const auto stopping = m_service.RequestStop(Mutation(portId));
	lease.tunnel.reset();
	return stopping.Succeeded() && m_service.CompleteStop(Mutation(portId)).Succeeded();
}

bool PortForwardingController::Stop(std::uint16_t remotePort)
{
	const auto it = m_leases.find(std::to_string(remotePort));
	if (it == m_leases.end()) return false;
	const auto stopped = Retire(it->first, it->second);
	m_leases.erase(it);
	return stopped;
}

bool PortForwardingController::Poll()
{
	bool changed = false;
	for (auto it = m_leases.begin(); it != m_leases.end();) {
		auto& [id, lease] = *it;
		const auto state = lease.tunnel->State();
		if (state == PortTunnelState::Starting || (state == PortTunnelState::Ready && lease.published)) {
			++it;
			continue;
		}
		changed = true;
		if (state == PortTunnelState::Ready) {
			const auto mutation = Mutation(id);
			lease.published = m_service.CompleteForwarding({
				.mutation = mutation, .tunnelId = mutation.operation.operationId,
				.localAddress = "127.0.0.1:" + std::to_string(lease.localPort), .localPort = lease.localPort,
			}).Succeeded();
			if (lease.published) {
				++it;
				continue;
			}
			(void)Retire(id, lease);
		} else if (lease.published) {
			(void)Retire(id, lease);
		} else {
			lease.tunnel.reset();
			(void)m_service.FailForwarding({ Mutation(id), { static_cast<std::uint32_t>(state),
				state == PortTunnelState::AddressUnavailable ? "Local port unavailable." : "Remote connection failed." } });
		}
		it = m_leases.erase(it);
	}
	return changed;
}

} // namespace workbench::ports
