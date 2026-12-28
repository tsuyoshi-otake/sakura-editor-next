/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/model/TerminalModel.h"
#include "terminal/presentation/TerminalViewportGeometry.h"

#include <cstddef>
#include <string>
#include <vector>

namespace terminal {

struct TerminalViewport {
	std::size_t totalRows{};
	std::size_t visibleRows{};
	std::size_t topRow{};
};

//! Result of preserving a scrolled viewport across bounded-history mutation.
struct TerminalViewportAnchorUpdate final {
	std::size_t scrollOffset{};
	bool retainedContentDiscarded{};
};

struct TerminalSelectionPoint {
	std::size_t row{};
	std::size_t column{};
	friend constexpr bool operator==( const TerminalSelectionPoint&, const TerminalSelectionPoint& ) noexcept = default;
};

struct TerminalSelectionRange {
	TerminalSelectionPoint anchor{};
	TerminalSelectionPoint active{};
	friend constexpr bool operator==( const TerminalSelectionRange&, const TerminalSelectionRange& ) noexcept = default;
};

[[nodiscard]] TerminalViewport CalculateTerminalViewport( const TerminalModel& model, std::size_t visibleRows, std::size_t scrollOffset ) noexcept;
[[nodiscard]] TerminalViewportAnchorUpdate UpdateTerminalViewportAnchor(
	std::size_t scrollOffset, std::size_t appendedHistoryRows, std::size_t maximumScrollOffset ) noexcept;
[[nodiscard]] const TerminalRow* GetTerminalRow( const TerminalModel& model, std::size_t globalRow ) noexcept;
[[nodiscard]] TerminalSelectionPoint TerminalCellFromPoint( const TerminalViewport& viewport, int x, int y,
	int cellWidth, int cellHeight, std::size_t columns,
	TerminalViewportGeometry geometry = {} ) noexcept;
[[nodiscard]] TerminalSelectionRange NormalizeTerminalSelection( const TerminalModel& model, TerminalSelectionPoint origin, TerminalSelectionPoint point ) noexcept;
//! Word under a double-click, using VS Code's default terminal.integrated.wordSeparators.
//! A separator or empty cell selects only itself. The range never crosses a row.
[[nodiscard]] TerminalSelectionRange SelectTerminalWord( const TerminalModel& model, TerminalSelectionPoint point ) noexcept;
[[nodiscard]] std::vector<std::size_t> MapDirtyRowsToViewport( const TerminalModel& model, const TerminalViewport& viewport, const std::vector<std::size_t>& dirtyScreenRows );
[[nodiscard]] std::wstring ExtractTerminalSelection( const TerminalModel& model, TerminalSelectionPoint anchor, TerminalSelectionPoint active );

} // namespace terminal
