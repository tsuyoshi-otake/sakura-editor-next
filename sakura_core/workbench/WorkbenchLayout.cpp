/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "WorkbenchLayout.h"

#include <numeric>
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <utility>

namespace workbench {
namespace {

constexpr int kDefaultDpi = 96;
constexpr int kTitleHeightDip = 34;
constexpr int kDocumentTabsHeightDip = 32;
constexpr int kActivityBarWidthDip = 42;
constexpr int kActivityBarHeightDip = 35;
constexpr int kStatusHeightDip = 22;
// VS Code's sash reserves only the one-pixel part boundary.  Its easier-to-hit
// four-DIP interaction target is projected by the native host and must not take
// four visible pixels away from the editor.
constexpr int kSplitterDip = 1;
constexpr int kEditorMinimumWidthDip = 320;
constexpr int kEditorMinimumHeightDip = 180;

[[nodiscard]] int NonNegative(int value) noexcept
{
	return std::max(0, value);
}

[[nodiscard]] int ScaleDip(int dip, unsigned int dpi) noexcept
{
	const auto effectiveDpi = dpi == 0 ? kDefaultDpi : dpi;
	const auto scaled = (static_cast<std::int64_t>(NonNegative(dip)) * effectiveDpi + kDefaultDpi / 2) / kDefaultDpi;
	return static_cast<int>(std::min<std::int64_t>(scaled, std::numeric_limits<int>::max()));
}

[[nodiscard]] bool IsShown(WorkbenchPanelState state) noexcept
{
	return state != WorkbenchPanelState::Hidden;
}

[[nodiscard]] int ResolveChromeHeight(int physicalOverride, int standardDip,
	unsigned int dpi, int remainingHeight) noexcept
{
	const int desired = physicalOverride >= 0 ? physicalOverride : ScaleDip(standardDip, dpi);
	return std::min(NonNegative(remainingHeight), NonNegative(desired));
}

[[nodiscard]] WorkbenchRect MakeRect(int left, int top, int right, int bottom) noexcept
{
	left = NonNegative(left);
	top = NonNegative(top);
	right = std::max(left, NonNegative(right));
	bottom = std::max(top, NonNegative(bottom));
	return { left, top, right, bottom };
}

[[nodiscard]] int BoundedEnd(int start, int length, int limit) noexcept
{
	const auto end = static_cast<std::int64_t>(start) + NonNegative(length);
	return static_cast<int>(std::min<std::int64_t>(end, limit));
}

[[nodiscard]] bool IsHorizontalActivityBar(ActivityBarLocation location) noexcept
{
	return location == ActivityBarLocation::Top || location == ActivityBarLocation::Bottom;
}

// Scale desired auxiliary widths into budget while retaining their relative proportions.
void FitInto(int budget, const std::array<int*, 5>& values, const std::array<int, 5>& desired) noexcept
{
	budget = NonNegative(budget);
	const auto total = std::accumulate(desired.begin(), desired.end(), std::int64_t{ 0 });
	if (total <= budget) {
		for (std::size_t i = 0; i < values.size(); ++i) {
			*values[i] = desired[i];
		}
		return;
	}

	int used = 0;
	for (std::size_t i = 0; i < values.size(); ++i) {
		const int fitted = static_cast<int>((static_cast<std::int64_t>(desired[i]) * budget) / total);
		*values[i] = fitted;
		used += fitted;
	}
	// Give the rounding remainder to the final non-empty region. This is stable across calls.
	for (std::size_t i = values.size(); used < budget && i-- > 0;) {
		if (desired[i] != 0) {
			++*values[i];
			++used;
		}
	}
}

} // namespace

WorkbenchLayout CalculateWorkbenchLayout(const WorkbenchLayoutRequest& request,
	const WorkbenchLayoutMeasurements& measurements) noexcept
{
	const int width = NonNegative(request.clientWidth);
	const int height = NonNegative(request.clientHeight);
	const unsigned int dpi = request.dpi == 0 ? kDefaultDpi : request.dpi;
	const bool maximizedPanel = request.bottomPaneMaximized
		&& IsShown(request.bottomPane) && measurements.bottomPaneHeightDip > 0;

	const int titleHeight = ResolveChromeHeight(
		request.titleBarHeightPixels, kTitleHeightDip, dpi, height);
	const int topAccessoryHeight = ResolveChromeHeight(
		request.topAccessoryHeightPixels, 0, dpi, height - titleHeight);
	const int tabsHeight = ResolveChromeHeight(
		maximizedPanel ? 0 : measurements.documentTabsHeightPixels, kDocumentTabsHeightDip, dpi,
		height - titleHeight - topAccessoryHeight);
	const int statusHeight = ResolveChromeHeight(
		request.statusBarHeightPixels, kStatusHeightDip, dpi,
		height - titleHeight - topAccessoryHeight - tabsHeight);
	const int bottomAccessoryHeight = ResolveChromeHeight(
		measurements.bottomAccessoryHeightPixels, 0, dpi,
		height - titleHeight - topAccessoryHeight - tabsHeight - statusHeight);
	const int sidePaneTop = titleHeight + topAccessoryHeight;
	const int editorTop = sidePaneTop + tabsHeight;
	const int bodyBottom = height - statusHeight - bottomAccessoryHeight;
	// There is deliberately no Hidden value in ActivityBarLocation.  A malformed
	// value from an untyped settings boundary therefore falls back to the pinned
	// vertical default instead of looking like a supported hidden layout.
	const auto activityBarLocation = IsSupportedActivityBarLocation(request.activityBarLocation)
		? request.activityBarLocation
		: ActivityBarLocation::Default;
	const bool horizontalActivityBar = IsHorizontalActivityBar(activityBarLocation);
	const int activityWidth = horizontalActivityBar
		? 0
		: std::min(width, ScaleDip(kActivityBarWidthDip, dpi));

	int leftPane = 0;
	int leftSplitter = 0;
	int minimap = 0;
	int rightSplitter = 0;
	int rightPane = 0;
	const int desiredLeftPane = IsShown(request.leftPane) ? ScaleDip(measurements.leftPaneWidthDip, dpi) : 0;
	const int desiredLeftSplitter = desiredLeftPane == 0 ? 0 : ScaleDip(kSplitterDip, dpi);
	const int desiredMinimap = request.showMinimap && !maximizedPanel ? ScaleDip(request.minimapWidthDip, dpi) : 0;
	const int desiredRightPane = IsShown(request.rightPane) ? ScaleDip(measurements.rightPaneWidthDip, dpi) : 0;
	const int desiredRightSplitter = desiredRightPane == 0 ? 0 : ScaleDip(kSplitterDip, dpi);
	const int mainWidth = width - activityWidth;
	const int editorMinimumWidth = std::min(mainWidth, ScaleDip(kEditorMinimumWidthDip, dpi));
	FitInto(mainWidth - editorMinimumWidth,
		{ &leftPane, &leftSplitter, &minimap, &rightSplitter, &rightPane },
		{ desiredLeftPane, desiredLeftSplitter, desiredMinimap, desiredRightSplitter, desiredRightPane });

	const int centralLeft = activityWidth + leftPane + leftSplitter;
	const int centralRight = width - rightPane - rightSplitter;
	const int desiredBottomPane = IsShown(request.bottomPane) ? ScaleDip(measurements.bottomPaneHeightDip, dpi) : 0;
	const int desiredBottomSplitter = desiredBottomPane == 0 ? 0 : ScaleDip(kSplitterDip, dpi);
	const auto desiredBottomHeight = static_cast<std::int64_t>(desiredBottomPane) + desiredBottomSplitter;
	const int editorMinimumHeight = std::min(bodyBottom - editorTop, ScaleDip(kEditorMinimumHeightDip, dpi));
	int bottomPane = 0;
	int bottomSplitter = 0;
	const int bottomBudget = std::max(0, bodyBottom - editorTop - editorMinimumHeight);
	if (maximizedPanel) {
		// VS Code hides the complete Editor Part, including tabs and breadcrumbs,
		// while the Panel is maximized. Its retained extent is used on restore.
		bottomPane = std::max(0, bodyBottom - editorTop);
		bottomSplitter = 0;
	} else if (desiredBottomHeight <= bottomBudget) {
		bottomPane = desiredBottomPane;
		bottomSplitter = desiredBottomSplitter;
	} else if (desiredBottomHeight > 0) {
		bottomPane = static_cast<int>((static_cast<std::int64_t>(desiredBottomPane) * bottomBudget) / desiredBottomHeight);
		bottomSplitter = bottomBudget - bottomPane;
	}

	const int editorBottom = bodyBottom - bottomPane - bottomSplitter;
	const auto verticalBar = MakeRect(0, sidePaneTop, activityWidth, bodyBottom);
	const int barHeight = ScaleDip(kActivityBarHeightDip, dpi);
	// The horizontal strip consumes a band of its own visible Side Bar.
	// Reserve it and return the remaining content in the same calculation.
	const auto splitSideBar = [&](WorkbenchRect area) noexcept {
		if (!horizontalActivityBar || !area.Width() || !area.Height()) {
			return std::pair{ WorkbenchRect{}, area };
		}
		const int band = std::min(area.Height(), NonNegative(barHeight));
		const int split = activityBarLocation == ActivityBarLocation::Top ? area.top + band : area.bottom - band;
		const auto top = MakeRect(area.left, area.top, area.right, split);
		const auto bottom = MakeRect(area.left, split, area.right, area.bottom);
		return activityBarLocation == ActivityBarLocation::Top ? std::pair{ top, bottom } : std::pair{ bottom, top };
	};
	const auto [primaryBar, primaryPane] = splitSideBar(
		MakeRect(activityWidth, sidePaneTop, activityWidth + leftPane, bodyBottom));
	const auto [secondaryBar, secondaryPane] = splitSideBar(
		MakeRect(centralRight + rightSplitter, sidePaneTop, width, bodyBottom));
	const auto bottom = MakeRect(centralLeft, editorBottom + bottomSplitter, centralRight, bodyBottom);
	const int headerHeight = ScaleDip(request.paneHeaderHeightDip, dpi);
	const auto header = [headerHeight](WorkbenchRect pane) noexcept {
		return MakeRect(pane.left, pane.top, pane.right, BoundedEnd(pane.top, headerHeight, pane.bottom));
	};
	const int split = request.minimapOnLeft
		? std::min(centralRight, centralLeft + minimap) : std::max(centralLeft, centralRight - minimap);
	const auto leftColumn = MakeRect(centralLeft, editorTop, split, editorBottom);
	const auto rightColumn = MakeRect(split, editorTop, centralRight, editorBottom);
	const auto accessory = MakeRect(0, bodyBottom, width, bodyBottom + bottomAccessoryHeight);
	return {
		.titleBar = MakeRect(0, 0, width, titleHeight),
		.topAccessory = MakeRect(0, titleHeight, width, sidePaneTop),
		.activityBar = horizontalActivityBar ? WorkbenchRect{} : verticalBar,
		.primaryActivityBar = horizontalActivityBar ? primaryBar : verticalBar,
		.secondaryActivityBar = secondaryBar,
		.documentTabs = MakeRect(centralLeft, sidePaneTop, centralRight, editorTop),
		.leftPane = primaryPane,
		.leftPaneHeader = header(primaryPane),
		.leftSplitter = MakeRect(activityWidth + leftPane, sidePaneTop, centralLeft, bodyBottom),
		.editor = request.minimapOnLeft ? rightColumn : leftColumn,
		.minimap = request.minimapOnLeft ? leftColumn : rightColumn,
		.rightSplitter = MakeRect(centralRight, sidePaneTop, centralRight + rightSplitter, bodyBottom),
		.rightPane = secondaryPane,
		.rightPaneHeader = header(secondaryPane),
		.bottomSplitter = MakeRect(centralLeft, editorBottom, centralRight, editorBottom + bottomSplitter),
		.bottomPane = bottom,
		.bottomPaneHeader = header(bottom),
		.bottomAccessory = accessory,
		.statusBar = MakeRect(0, accessory.bottom, width, height),
	};
}

} // namespace workbench
