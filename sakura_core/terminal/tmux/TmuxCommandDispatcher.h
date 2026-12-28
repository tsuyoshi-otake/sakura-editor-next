/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/tmux/TmuxCommandTypes.h"
#include "terminal/tmux/TmuxFormatEvaluator.h"

namespace terminal::tmux {

struct TmuxDispatcherLimits final {
	const std::chrono::seconds maximumWait{ 300 };
	const std::size_t maximumInputBytes{ 64u * 1024u };
	const std::size_t maximumOutputBytes{ 512u * 1024u };
	const TmuxFormatLimits formatLimits;
};

class TmuxCommandDispatcher final {
public:
	//! `caller` is the pane the command ran from; see TmuxCallerContext.
	explicit TmuxCommandDispatcher(ITmuxRuntimePort& runtime,
		const TmuxCompatibilityProfile& profile = {}, TmuxDispatcherLimits limits = {},
		const TmuxCallerContext caller = {});

	[[nodiscard]] TmuxCommandResult Dispatch(const TmuxCommand& command) noexcept;

private:
	[[nodiscard]] TmuxCommandResult DispatchList(const TmuxCommand&, const TmuxRuntimeSnapshot&);
	[[nodiscard]] TmuxCommandResult DispatchSend(const TmuxCommand&, const TmuxRuntimeSnapshot&);
	[[nodiscard]] TmuxCommandResult DispatchCapture(const TmuxCommand&, const TmuxRuntimeSnapshot&);
	[[nodiscard]] TmuxCommandResult DispatchDisplay(const TmuxCommand&, const TmuxRuntimeSnapshot&);
	[[nodiscard]] TmuxCommandResult DispatchTopology(const TmuxCommand&, const TmuxRuntimeSnapshot&);
	[[nodiscard]] TmuxCommandResult DispatchWait(const TmuxCommand&, const TmuxRuntimeSnapshot&);

	ITmuxRuntimePort& m_runtime;
	TmuxCompatibilityProfile m_profile;
	TmuxDispatcherLimits m_limits;
	TmuxCallerContext m_caller;
};

} // namespace terminal::tmux
