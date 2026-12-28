/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <array>
#include <cstdint>

namespace workbench {

//! A rectangle expressed in physical client pixels.  It deliberately has no Win32 dependency.
struct WorkbenchRect {
	constexpr WorkbenchRect() noexcept : WorkbenchRect(0, 0, 0, 0) {}
	constexpr WorkbenchRect(int x1, int y1, int x2, int y2) noexcept
		: left(x1), top(y1), right(x2), bottom(y2) {}

	const int left;
	const int top;
	const int right;
	const int bottom;

	[[nodiscard]] constexpr int Width() const noexcept { return right - left; }
	[[nodiscard]] constexpr int Height() const noexcept { return bottom - top; }
	[[nodiscard]] constexpr bool operator==(const WorkbenchRect& other) const noexcept
	{
		return left == other.left && top == other.top && right == other.right && bottom == other.bottom;
	}
};

enum class WorkbenchPanelState : std::uint8_t {
	Hidden,
	Visible,
	DragResizing,
};

//! The supported values of VS Code's `workbench.activityBar.location` setting.
//!
//! Hidden is intentionally not represented here.  The native workbench does not
//! have an Activity Bar-hidden layout yet, so accepting that value would make a
//! request look supported while silently projecting one of the other layouts.
enum class ActivityBarLocation : std::uint8_t {
	Default,
	Top,
	Bottom,
};

//! Returns whether a value crossing an untyped settings boundary is supported.
[[nodiscard]] constexpr bool IsSupportedActivityBarLocation(ActivityBarLocation location) noexcept
{
	return location == ActivityBarLocation::Default
		|| location == ActivityBarLocation::Top
		|| location == ActivityBarLocation::Bottom;
}

// Compatibility name retained for the pure-layout callers introduced first.
using WorkbenchPaneState = WorkbenchPanelState;

//! All configurable dimensions are in DIPs; the client size is in physical pixels.
struct WorkbenchLayoutRequest {
	const int clientWidth = 0;
	const int clientHeight = 0;
	const unsigned int dpi = 96;
	const ActivityBarLocation activityBarLocation = ActivityBarLocation::Default;
	//! -1 selects the standard DIP token; non-negative values are physical pixels.
	const int titleBarHeightPixels = -1;
	const int topAccessoryHeightPixels = 0;
	const int statusBarHeightPixels = -1;

	const WorkbenchPanelState leftPane = WorkbenchPanelState::Visible;
	const WorkbenchPanelState rightPane = WorkbenchPanelState::Visible;
	const WorkbenchPanelState bottomPane = WorkbenchPanelState::Visible;
	const bool showMinimap = false;
	const bool minimapOnLeft = false;
	//! Expands the visible bottom pane over the complete editor, including document tabs.
	//! This is window-local runtime state and is never persisted with pane extents.
	const bool bottomPaneMaximized = false;

	const int minimapWidthDip = 100;
	const int paneHeaderHeightDip = 30;
};

//! Measurements refined within a single layout transaction. Tab bands are
//! physical pixels. The sash extents are the pending values in DIPs.
struct WorkbenchLayoutMeasurements {
	const int documentTabsHeightPixels = -1;
	const int bottomAccessoryHeightPixels = 0;
	const int leftPaneWidthDip = 280;
	const int rightPaneWidthDip = 260;
	const int bottomPaneHeightDip = 220;
};

//! Result rectangles never contain a negative coordinate or inverted edge.
struct WorkbenchLayout {
	const WorkbenchRect titleBar;
	const WorkbenchRect topAccessory;
	//! The legacy/default Activity Bar rectangle.  It aliases primaryActivityBar
	//! for the default location and remains empty for horizontal locations.
	const WorkbenchRect activityBar;
	//! Explicit Activity Bar rectangles for the Primary and Secondary Side Bars.
	//! The Secondary rectangle is empty when that side bar is hidden.
	const WorkbenchRect primaryActivityBar;
	const WorkbenchRect secondaryActivityBar;
	const WorkbenchRect documentTabs;
	const WorkbenchRect leftPane;
	const WorkbenchRect leftPaneHeader;
	const WorkbenchRect leftSplitter;
	const WorkbenchRect editor;
	const WorkbenchRect minimap;
	const WorkbenchRect rightSplitter;
	const WorkbenchRect rightPane;
	const WorkbenchRect rightPaneHeader;
	const WorkbenchRect bottomSplitter;
	const WorkbenchRect bottomPane;
	const WorkbenchRect bottomPaneHeader;
	const WorkbenchRect bottomAccessory;
	const WorkbenchRect statusBar;

	//! All frame rectangles in stable declaration order, including the legacy alias.
	[[nodiscard]] constexpr auto Rectangles() const noexcept
	{
		return std::array{ titleBar, topAccessory, activityBar, primaryActivityBar, secondaryActivityBar,
			documentTabs, leftPane, leftPaneHeader, leftSplitter, editor, minimap, rightSplitter, rightPane,
			rightPaneHeader, bottomSplitter, bottomPane, bottomPaneHeader, bottomAccessory, statusBar };
	}

	[[nodiscard]] constexpr bool operator==(const WorkbenchLayout& other) const noexcept
	{
		return Rectangles() == other.Rectangles();
	}
};

//! Computes an entirely deterministic workbench geometry from explicit client pixels and DPI.
[[nodiscard]] WorkbenchLayout CalculateWorkbenchLayout(const WorkbenchLayoutRequest& request,
	const WorkbenchLayoutMeasurements& measurements = {}) noexcept;

} // namespace workbench
