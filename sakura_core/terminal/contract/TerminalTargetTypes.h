/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <string>

namespace terminal {

//! Numeric IDs are intentionally not interchangeable, even though their wire
//! representation is an unsigned 64-bit value. Zero is reserved as invalid.
template<typename Tag>
struct TerminalNumericId final {
	std::uint64_t value{};

	[[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
	explicit constexpr operator bool() const noexcept { return IsValid(); }
	friend constexpr bool operator==(const TerminalNumericId&, const TerminalNumericId&) noexcept = default;
	friend constexpr auto operator<=>(const TerminalNumericId&, const TerminalNumericId&) noexcept = default;
};

struct ProfileAuthorityGenerationTag;
struct BridgeEpochTag;
struct TerminalRuntimeGenerationTag;
struct TerminalSessionIdTag;
struct TerminalWindowIdTag;
struct TerminalPaneIdTag;
struct TerminalInstanceIdTag;
struct TerminalTopologyRevisionTag;

using ProfileAuthorityGeneration = TerminalNumericId<ProfileAuthorityGenerationTag>;
using BridgeEpoch = TerminalNumericId<BridgeEpochTag>;
using TerminalRuntimeGeneration = TerminalNumericId<TerminalRuntimeGenerationTag>;
using TerminalSessionId = TerminalNumericId<TerminalSessionIdTag>;
using TerminalWindowId = TerminalNumericId<TerminalWindowIdTag>;
using TerminalPaneId = TerminalNumericId<TerminalPaneIdTag>;
using TerminalInstanceId = TerminalNumericId<TerminalInstanceIdTag>;
using TerminalTopologyRevision = TerminalNumericId<TerminalTopologyRevisionTag>;

struct EditorInstanceId final {
	std::array<std::uint8_t, 16> value{};

	[[nodiscard]] bool IsValid() const noexcept
	{
		return std::ranges::any_of(value, [](auto byte) { return byte != 0; });
	}
	friend constexpr bool operator==(const EditorInstanceId&, const EditorInstanceId&) noexcept = default;
};

struct TerminalTargetCoordinate final {
	std::string profileId{};
	ProfileAuthorityGeneration profileGeneration{};
	EditorInstanceId editorId{};
	BridgeEpoch bridgeEpoch{};
	TerminalRuntimeGeneration runtimeGeneration{};
	std::uint64_t instanceGeneration{};
	TerminalSessionId sessionId{};
	TerminalWindowId windowId{};
	TerminalPaneId paneId{};
	TerminalInstanceId instanceId{};

	friend bool operator==(const TerminalTargetCoordinate&, const TerminalTargetCoordinate&) = default;
};

enum class TerminalPaneOrientation : std::uint8_t {
	Horizontal,
	Vertical,
};

} // namespace terminal
