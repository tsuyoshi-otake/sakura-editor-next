/*! @file @brief Bounded ConPTY child environment construction. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/session/TerminalSession.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace terminal {

enum class TerminalEnvironmentBuildStatus : std::uint8_t {
	Succeeded,
	InvalidOverride,
	InvalidPathDirectory,
	TooLarge,
	ReadFailed,
};

class TerminalEnvironmentBuildResult final {
public:
	TerminalEnvironmentBuildResult(TerminalEnvironmentBuildStatus result, std::vector<wchar_t> environment)
		: status(result), m_block(std::move(environment)) {}
	const TerminalEnvironmentBuildStatus status;
	[[nodiscard]] bool Succeeded() const noexcept { return status == TerminalEnvironmentBuildStatus::Succeeded; }
	[[nodiscard]] const std::vector<wchar_t>& Block() const noexcept { return m_block; }
	//! CreateProcess takes a writable buffer. Transfer it with the launch,
	//! keeping the validated representation read-only for other consumers.
	[[nodiscard]] std::vector<wchar_t> TakeBlock() && noexcept { return std::move(m_block); }

private:
	std::vector<wchar_t> m_block;
};

//! Builds a sorted, double-NUL-terminated Windows environment block without
//! changing the current process. The supplied inherited entries exclude their
//! final double NUL and exist as a test seam around GetEnvironmentStringsW.
[[nodiscard]] TerminalEnvironmentBuildResult BuildTerminalEnvironmentBlock(
	const TerminalLaunchOptions& options,
	std::span<const std::wstring> inheritedEntries );

//! Production overload which snapshots the current process environment.
[[nodiscard]] TerminalEnvironmentBuildResult BuildTerminalEnvironmentBlock(
	const TerminalLaunchOptions& options ) noexcept;

} // namespace terminal
