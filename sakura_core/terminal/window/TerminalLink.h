/*! @file */
#pragma once

#include "terminal/window/TerminalRenderMapping.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace terminal {

//! A supported HTTP(S) target and its half-open range in model coordinates.
//! Other protocols, file paths and OSC 8 labels are not web-link capabilities.
struct TerminalWebLink final {
	std::wstring uri;
	TerminalSelectionPoint start;
	TerminalSelectionPoint end;
	friend bool operator==( const TerminalWebLink&, const TerminalWebLink& ) = default;
};

//! Inspects only the clicked logical line, joining soft wraps but never hard
//! newlines. Both inspected cells and UTF-16 units are bounded by this limit;
//! an incomplete/oversized logical line fails closed rather than opening a prefix.
inline constexpr std::size_t kTerminalLinkScanLimit = 8192;
[[nodiscard]] std::optional<TerminalWebLink> DetectTerminalWebLink(
	const TerminalModel& model, TerminalSelectionPoint point );

using TerminalRemotePortResolver = std::function<std::optional<std::uint16_t>(std::uint16_t)>;

//! The Ports service forwards explicit IPv4 loopback leases only. Never open
//! a remote loopback URL on a Windows port by assuming the two ports match.
[[nodiscard]] std::optional<std::wstring> ResolveRemoteTerminalWebLink(
	std::wstring_view uri, const TerminalRemotePortResolver& resolve );

} // namespace terminal
