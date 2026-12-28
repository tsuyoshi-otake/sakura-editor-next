/*! @file */
#pragma once

#include "TerminalRenderMapping.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace terminal {

//! A supported HTTP(S) target and its half-open range in model coordinates.
//! Other protocols, file paths and OSC 8 labels are not web-link capabilities.
class TerminalWebLink final {
public:
	[[nodiscard]] const std::wstring& Uri() const noexcept { return m_uri; }
	[[nodiscard]] TerminalSelectionPoint Start() const noexcept { return m_start; }
	[[nodiscard]] TerminalSelectionPoint End() const noexcept { return m_end; }
	friend bool operator==( const TerminalWebLink&, const TerminalWebLink& ) = default;

private:
	// A click must still match the exact validated URI and range from mouse-down.
	friend std::optional<TerminalWebLink> DetectTerminalWebLink(
		const TerminalModel& model, TerminalSelectionPoint point );
	TerminalWebLink( std::wstring uri, TerminalSelectionPoint start, TerminalSelectionPoint end )
		: m_uri(std::move(uri)), m_start(start), m_end(end) {}

	std::wstring m_uri;
	TerminalSelectionPoint m_start;
	TerminalSelectionPoint m_end;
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
