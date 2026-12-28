/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/ports/PortForwardingService.h"
#include "workbench/ports/PortTunnel.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace workbench::ports {

//! UI-thread owner. Only an explicit Forward can launch a backend. Poll
//! observes existing leases and is independent of panel selection/visibility.
class PortForwardingController final {
public:
	using Factory = std::function<std::unique_ptr<IPortTunnel>(const PortConnection&, std::uint16_t, std::uint16_t)>;
	explicit PortForwardingController(Factory factory = StartPortTunnel);
	[[nodiscard]] bool SetConnection(PortConnection connection);
	void Disconnect();
	[[nodiscard]] bool IsConnected() const noexcept { return m_connection.has_value(); }
	[[nodiscard]] std::optional<std::uint16_t> ForwardedLocalPort(std::uint16_t remote) const;
	[[nodiscard]] bool Forward(std::uint16_t remotePort, std::uint16_t localPort);
	[[nodiscard]] bool Stop(std::uint16_t remotePort);
	[[nodiscard]] bool Poll();
	[[nodiscard]] PortForwardingServiceSnapshot Snapshot() const { return m_service.Snapshot(); }

private:
	struct Lease {
	private:
		friend class PortForwardingController;
		std::unique_ptr<IPortTunnel> tunnel;
		std::uint16_t localPort{};
		bool published{};
	};
	[[nodiscard]] PortOperation NextOperation();
	[[nodiscard]] PortMutationRequest Mutation(const std::string& portId);
	[[nodiscard]] bool Retire(const std::string& portId, Lease& lease);
	Factory m_factory;
	PortForwardingService m_service;
	std::optional<PortConnection> m_connection;
	PortOwner m_owner{ "workspace", 0 };
	std::uint64_t m_serial{};
	std::map<std::string, Lease> m_leases;
};

} // namespace workbench::ports
