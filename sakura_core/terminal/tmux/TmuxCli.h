/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/tmux/TmuxCommandDispatcher.h"
#include "terminal/tmux/TmuxArgumentParser.h"

#include <string>
#include <utility>

namespace terminal::tmux {

//! Deliver the complete response through the noexcept callback boundary.
//! The default failure needs no diagnostic allocation.
class TmuxCliResponse final {
public:
	TmuxCliResponse() noexcept = default;
	TmuxCliResponse(int exitCode, std::string stdoutText, std::string stderrText) noexcept
		: m_exitCode(exitCode), m_stdoutText(std::move(stdoutText)), m_stderrText(std::move(stderrText)) {}

	[[nodiscard]] bool Succeeded() const noexcept { return m_exitCode == 0; }
	[[nodiscard]] int ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] const std::string& StdoutText() const noexcept { return m_stdoutText; }
	[[nodiscard]] const std::string& StderrText() const noexcept { return m_stderrText; }

private:
	int m_exitCode{ 1 };
	std::string m_stdoutText;
	std::string m_stderrText;
};

//! Canonical process boundary for both sakura-tmux.exe and tmux.exe shim.
//! The caller owns stdout/stderr handles and supplies the runtime transport.
class TmuxCli final {
public:
	[[nodiscard]] static TmuxCliResponse Run(
		const std::vector<std::string>& argv,
		ITmuxRuntimePort& runtime,
		const TmuxCompatibilityProfile& profile = {},
		TmuxDispatcherLimits limits = {},
		const TmuxCallerContext caller = {}) noexcept;

	[[nodiscard]] static TmuxCliResponse FromParse(const TmuxParseResult&) noexcept;
	[[nodiscard]] static TmuxCliResponse FromDispatch(TmuxCommandResult) noexcept;
};

} // namespace terminal::tmux
