/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/tmux/TmuxCommandTypes.h"

#include <optional>
#include <string_view>
#include <utility>

namespace terminal::tmux {

enum class TmuxTargetCode : std::uint8_t {
	Succeeded,
	InvalidSyntax,
	TargetMissing,
	Ambiguous,
};

class TmuxTargetResult final {
public:
	TmuxTargetResult() noexcept = default;
	TmuxTargetResult(TmuxTargetCode status, TmuxResolvedTarget resolved, std::string_view diagnostic) noexcept
		: code(status), diagnosticCode(diagnostic), m_target(std::move(resolved)) {}

	const TmuxTargetCode code{ TmuxTargetCode::InvalidSyntax };
	const std::string_view diagnosticCode{};

	[[nodiscard]] bool Succeeded() const noexcept { return code == TmuxTargetCode::Succeeded; }
	[[nodiscard]] const TmuxResolvedTarget& Target() const noexcept { return m_target; }
	[[nodiscard]] TmuxResolvedTarget TakeTarget() && noexcept { return std::move(m_target); }

private:
	TmuxResolvedTarget m_target;
};

//! Resolves only exact tmux-shaped selectors against one immutable snapshot.
//! It never performs special-target, fuzzy-name, or active-target fallback for
//! an explicitly supplied selector.
//!
//! The implicit current target follows tmux: the caller's pane, its window
//! and its session. A selector that leaves the session out (":2", "1") is
//! scoped to that session and window. An explicitly named window still means
//! that window's active pane. Only a caller without a live pane falls back to
//! the runtime's active session, window and pane.
class TmuxTargetResolver final {
public:
	[[nodiscard]] static TmuxTargetResult Resolve(
		const TmuxRuntimeSnapshot& snapshot,
		TmuxTargetKind kind,
		std::optional<std::string_view> selector = std::nullopt,
		const TmuxCallerContext& caller = {}) noexcept;
};

} // namespace terminal::tmux
