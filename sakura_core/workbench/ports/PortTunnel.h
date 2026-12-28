/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/identity/RemoteIdentity.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::ports {

//! Supplied by the connected workspace. Never populate this from port input.
struct PortConnection final {
	enum class Transport : std::uint8_t { Wsl, Ssh };
	Transport transport{};
	std::wstring target{};
	std::uint64_t epoch{};
	std::optional<remote::RemoteProjectIdentity> identity{};
	[[nodiscard]] bool IsValid() const;
	[[nodiscard]]
	friend bool operator==(const PortConnection&, const PortConnection&) noexcept = default;
};

enum class PortTunnelState : std::uint8_t {
	Starting,
	Ready,
	AddressUnavailable,
	ConnectionFailed,
};

//! A single private listener. Destruction revokes all accepted streams and
//! waits for the relay to exit. No callbacks escape the lease lifetime.
class IPortTunnel {
public:
	virtual ~IPortTunnel() = default;
	[[nodiscard]] virtual PortTunnelState State() const noexcept = 0;
};

[[nodiscard]] std::unique_ptr<IPortTunnel> StartPortTunnel(
	const PortConnection& connection, std::uint16_t remotePort, std::uint16_t localPort);

namespace detail {

//! Trusted process composition boundary. The remote bootstrap is the same
//! one used by RemoteSession. Only the local interpreter fixture has no args.
struct RelayLaunch final {
	std::wstring executable{};
	std::vector<std::wstring> arguments{};
	std::optional<remote::RemoteProjectIdentity> identity{};
};

[[nodiscard]] std::optional<RelayLaunch> BuildRelayLaunch(const PortConnection& connection);
[[nodiscard]] std::unique_ptr<IPortTunnel> StartRelay(
	RelayLaunch launch, std::uint16_t remotePort, std::uint16_t localPort);

} // namespace detail
} // namespace workbench::ports
