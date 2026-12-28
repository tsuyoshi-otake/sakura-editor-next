/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "workbench/WorkbenchLayout.h"

namespace workbench {
namespace {

TEST(WorkbenchLayout, ScalesStandardChromeAtExplicitDpi)
{
	for (const unsigned int dpi : { 96U, 144U, 192U }) {
		const auto layout = CalculateWorkbenchLayout({ .clientWidth = 2000, .clientHeight = 1400, .dpi = dpi });
		EXPECT_EQ(34 * static_cast<int>(dpi) / 96, layout.titleBar.Height());
		EXPECT_EQ(32 * static_cast<int>(dpi) / 96, layout.documentTabs.Height());
		EXPECT_EQ(42 * static_cast<int>(dpi) / 96, layout.activityBar.Width());
		EXPECT_EQ(22 * static_cast<int>(dpi) / 96, layout.statusBar.Height());
		EXPECT_EQ(::MulDiv(1, static_cast<int>(dpi), 96), layout.leftSplitter.Width());
		EXPECT_EQ(::MulDiv(1, static_cast<int>(dpi), 96), layout.rightSplitter.Width());
		EXPECT_EQ(::MulDiv(1, static_cast<int>(dpi), 96), layout.bottomSplitter.Height());
		EXPECT_EQ(30 * static_cast<int>(dpi) / 96, layout.leftPaneHeader.Height());
		EXPECT_EQ(layout.titleBar.bottom, layout.documentTabs.top);
		EXPECT_EQ(layout.titleBar.bottom, layout.activityBar.top);
		EXPECT_EQ(layout.leftSplitter.right, layout.documentTabs.left);
		EXPECT_EQ(layout.rightSplitter.left, layout.documentTabs.right);
		EXPECT_EQ(layout.documentTabs.bottom, layout.editor.top);
	}
}

TEST(WorkbenchLayout, HiddenPanesConsumeNoSpaceAndDragResizingRemainsLaidOut)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1600,
		.clientHeight = 1000,
		.leftPane = WorkbenchPaneState::Hidden,
		.rightPane = WorkbenchPaneState::DragResizing,
		.bottomPane = WorkbenchPaneState::Hidden,
	};
	const auto layout = CalculateWorkbenchLayout(request);

	EXPECT_EQ(0, layout.leftPane.Width());
	EXPECT_EQ(0, layout.leftSplitter.Width());
	EXPECT_GT(layout.rightPane.Width(), 0);
	EXPECT_GT(layout.rightSplitter.Width(), 0);
	EXPECT_EQ(0, layout.bottomPane.Height());
	EXPECT_EQ(0, layout.bottomSplitter.Height());
}

TEST(WorkbenchLayout, UsesMeasuredLegacyChromeWithoutDoubleReservingBodySpace)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1200,
		.clientHeight = 900,
		.dpi = 192,
		.titleBarHeightPixels = 68,
		.topAccessoryHeightPixels = 51,
		.statusBarHeightPixels = 25,
	};
	const auto layout = CalculateWorkbenchLayout(request, {
		.documentTabsHeightPixels = 37, .bottomAccessoryHeightPixels = 29 });

	EXPECT_EQ(68, layout.titleBar.Height());
	EXPECT_EQ(51, layout.topAccessory.Height());
	EXPECT_EQ(37, layout.documentTabs.Height());
	EXPECT_EQ(29, layout.bottomAccessory.Height());
	EXPECT_EQ(25, layout.statusBar.Height());
	EXPECT_EQ(layout.topAccessory.bottom, layout.activityBar.top);
	EXPECT_EQ(layout.documentTabs.bottom, layout.editor.top);
	EXPECT_EQ(layout.activityBar.bottom, layout.bottomAccessory.top);
	EXPECT_EQ(layout.bottomAccessory.bottom, layout.statusBar.top);
	EXPECT_EQ(900, layout.statusBar.bottom);
}

TEST(WorkbenchLayout, TabsOccupyOnlyTheEditorColumnWhileSidebarsStartAboveThem)
{
	const auto layout = CalculateWorkbenchLayout({ .clientWidth = 1600, .clientHeight = 1000 });

	EXPECT_EQ(layout.leftSplitter.right, layout.documentTabs.left);
	EXPECT_EQ(layout.rightSplitter.left, layout.documentTabs.right);
	EXPECT_EQ(layout.documentTabs.top, layout.leftPane.top);
	EXPECT_EQ(layout.documentTabs.top, layout.activityBar.top);
	EXPECT_EQ(layout.documentTabs.bottom, layout.editor.top);
	EXPECT_LT(layout.leftPane.top, layout.editor.top);
}

TEST(WorkbenchLayout, BottomPaneSpansOnlyCentralEditorColumn)
{
	const auto layout = CalculateWorkbenchLayout({ .clientWidth = 1600, .clientHeight = 1000 });
	EXPECT_EQ(layout.editor.left, layout.bottomPane.left);
	EXPECT_EQ(layout.minimap.right, layout.bottomPane.right);
	EXPECT_GT(layout.leftPane.Width(), 0);
	EXPECT_GT(layout.rightPane.Width(), 0);
}

TEST(WorkbenchLayout, MaximizedBottomPaneReplacesCompleteEditorPart)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1600,
		.clientHeight = 1000,
		.showMinimap = true,
		.bottomPaneMaximized = true,
	};
	const auto layout = CalculateWorkbenchLayout(request);

	EXPECT_EQ(0, layout.documentTabs.Height());
	EXPECT_EQ(0, layout.editor.Height());
	EXPECT_EQ(0, layout.minimap.Height());
	EXPECT_EQ(0, layout.minimap.Width());
	EXPECT_EQ(0, layout.bottomSplitter.Height());
	EXPECT_EQ(layout.topAccessory.bottom, layout.bottomPane.top);
	EXPECT_EQ(layout.documentTabs.bottom, layout.bottomPane.top);
	EXPECT_EQ(layout.editor.left, layout.bottomPane.left);
	EXPECT_EQ(layout.rightSplitter.left, layout.bottomPane.right);
	EXPECT_GT(layout.bottomPane.Height(), 220);
}

TEST(WorkbenchLayout, MaximizedPanelIgnoresMeasuredTabAndBreadcrumbHeightsUntilRestore)
{
	for (const unsigned int dpi : { 96U, 144U, 192U }) {
		for (const int tabHeight : { 0, 32, 54, 108 }) {
			const auto calculate = [dpi, tabHeight](bool maximized) {
				return CalculateWorkbenchLayout({ .clientWidth = 1600, .clientHeight = 1000, .dpi = dpi,
					.bottomPaneMaximized = maximized }, { .documentTabsHeightPixels = tabHeight });
			};
			const auto original = calculate(false);
			const auto maximized = calculate(true);
			EXPECT_EQ(maximized.topAccessory.bottom, maximized.bottomPane.top);
			EXPECT_EQ(0, maximized.documentTabs.Height());
			EXPECT_GT(maximized.bottomPaneHeader.Height(), 0);
			const auto restored = calculate(false);
			EXPECT_EQ(tabHeight, restored.documentTabs.Height());
			EXPECT_EQ(original.bottomPane.top, restored.bottomPane.top);
			EXPECT_EQ(original.bottomPane.Height(), restored.bottomPane.Height());
		}
	}
}

TEST(WorkbenchLayout, HiddenPanelCannotHideEditorChromeThroughStaleMaximizedState)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1600,
		.clientHeight = 1000,
		.bottomPane = WorkbenchPanelState::Hidden,
		.bottomPaneMaximized = true,
	};
	const auto layout = CalculateWorkbenchLayout(request, { .documentTabsHeightPixels = 54 });
	EXPECT_EQ(54, layout.documentTabs.Height());
	EXPECT_GT(layout.editor.Height(), 0);
	EXPECT_EQ(0, layout.bottomPane.Height());
}

TEST(WorkbenchLayout, MinimapIsInsideEditorAtTheRightEdge)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1800,
		.clientHeight = 1000,
		.showMinimap = true,
	};
	const auto layout = CalculateWorkbenchLayout(request);

	EXPECT_GT(layout.minimap.Width(), 0);
	EXPECT_EQ(layout.editor.right, layout.minimap.left);
	EXPECT_EQ(layout.minimap.right, layout.rightSplitter.left);
	EXPECT_EQ(layout.editor.top, layout.minimap.top);
	EXPECT_EQ(layout.editor.bottom, layout.minimap.bottom);
}

TEST(WorkbenchLayout, MinimapCanOwnTheLeftEdgeOfTheEditorGroup)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1800,
		.clientHeight = 1000,
		.showMinimap = true,
		.minimapOnLeft = true,
	};
	const auto layout = CalculateWorkbenchLayout(request);

	EXPECT_GT(layout.minimap.Width(), 0);
	EXPECT_EQ(layout.leftSplitter.right, layout.minimap.left);
	EXPECT_EQ(layout.minimap.right, layout.editor.left);
	EXPECT_EQ(layout.editor.top, layout.minimap.top);
	EXPECT_EQ(layout.editor.bottom, layout.minimap.bottom);
}

TEST(WorkbenchLayout, UndersizedClientsRemainClampedAndNonNegative)
{
	const auto layout = CalculateWorkbenchLayout({ .clientWidth = 8, .clientHeight = 7, .dpi = 192, .showMinimap = true });
	for (const auto& rect : { layout.titleBar, layout.topAccessory, layout.activityBar, layout.primaryActivityBar,
		layout.secondaryActivityBar, layout.documentTabs, layout.leftPane,
		layout.leftPaneHeader, layout.leftSplitter, layout.editor, layout.minimap, layout.rightSplitter,
		layout.rightPane, layout.rightPaneHeader, layout.bottomSplitter, layout.bottomPane, layout.bottomPaneHeader,
		layout.bottomAccessory, layout.statusBar }) {
		EXPECT_GE(rect.left, 0);
		EXPECT_GE(rect.top, 0);
		EXPECT_GE(rect.right, rect.left);
		EXPECT_GE(rect.bottom, rect.top);
	}
}

TEST(WorkbenchLayout, EveryBandFitsTheSameClientAcrossDpiAndActivityBarPositions)
{
	for (const auto dpi : { 0u, 96u, 120u, 144u, 192u, 288u }) {
		for (const auto location : { ActivityBarLocation::Default, ActivityBarLocation::Top, ActivityBarLocation::Bottom }) {
			for (const int width : { 0, 1, 80, 500, 1201 }) {
				for (const int height : { 0, 1, 57, 780 }) {
					const auto layout = CalculateWorkbenchLayout({
						.clientWidth = width, .clientHeight = height, .dpi = dpi, .activityBarLocation = location,
						.showMinimap = true,
					}, { .bottomAccessoryHeightPixels = 21 });
					const auto bounds = layout.Rectangles();
					ASSERT_EQ(19u, bounds.size());
					for (const auto& rect : bounds) {
						EXPECT_GE(rect.left, 0);
						EXPECT_GE(rect.top, 0);
						EXPECT_LE(rect.left, rect.right);
						EXPECT_LE(rect.top, rect.bottom);
						EXPECT_LE(rect.right, width);
						EXPECT_LE(rect.bottom, height);
					}
					EXPECT_EQ(layout.bottomAccessory.bottom, layout.statusBar.top);
					EXPECT_EQ(layout.statusBar.bottom, height);
				}
			}
		}
	}
}

TEST(WorkbenchLayout, RepeatedCalculationIsIdempotent)
{
	const WorkbenchLayoutRequest request{ .clientWidth = 1234, .clientHeight = 789, .dpi = 144,
		.leftPane = WorkbenchPaneState::DragResizing, .showMinimap = true };
	EXPECT_EQ(CalculateWorkbenchLayout(request), CalculateWorkbenchLayout(request));
}

TEST(WorkbenchLayout, DefaultActivityBarRemainsVerticalAndExposesPrimaryAlias)
{
	const auto layout = CalculateWorkbenchLayout({ .clientWidth = 1600, .clientHeight = 1000 });

	EXPECT_GT(layout.activityBar.Width(), 0);
	EXPECT_GT(layout.activityBar.Height(), 0);
	EXPECT_EQ(layout.activityBar, layout.primaryActivityBar);
	EXPECT_EQ(WorkbenchRect{}, layout.secondaryActivityBar);
	EXPECT_EQ(layout.activityBar.top, layout.leftPane.top);
	EXPECT_EQ(layout.activityBar.bottom, layout.leftPane.bottom);
}

TEST(WorkbenchLayout, TopActivityBarsReserveBandsInBothVisibleSidebars)
{
	for (const unsigned int dpi : { 96U, 144U, 192U }) {
		const WorkbenchLayoutRequest request{
			.clientWidth = 1600,
			.clientHeight = 1000,
			.dpi = dpi,
			.activityBarLocation = ActivityBarLocation::Top,
		};
		const auto layout = CalculateWorkbenchLayout(request);
		const int expectedBarHeight = ::MulDiv(35, static_cast<int>(dpi), 96);

		EXPECT_EQ(WorkbenchRect{}, layout.activityBar);
		EXPECT_GT(layout.primaryActivityBar.Width(), 0);
		EXPECT_GT(layout.secondaryActivityBar.Width(), 0);
		EXPECT_EQ(expectedBarHeight, layout.primaryActivityBar.Height());
		EXPECT_EQ(expectedBarHeight, layout.secondaryActivityBar.Height());
		EXPECT_EQ(layout.primaryActivityBar.top, layout.leftPane.top - expectedBarHeight);
		EXPECT_EQ(layout.secondaryActivityBar.top, layout.rightPane.top - expectedBarHeight);
		EXPECT_EQ(layout.primaryActivityBar.bottom, layout.leftPane.top);
		EXPECT_EQ(layout.secondaryActivityBar.bottom, layout.rightPane.top);
		EXPECT_GT(layout.leftPane.Height(), 0);
		EXPECT_GT(layout.rightPane.Height(), 0);
		EXPECT_EQ(layout.primaryActivityBar.left, layout.leftPane.left);
		EXPECT_EQ(layout.primaryActivityBar.right, layout.leftPane.right);
		EXPECT_EQ(layout.secondaryActivityBar.left, layout.rightPane.left);
		EXPECT_EQ(layout.secondaryActivityBar.right, layout.rightPane.right);
		EXPECT_EQ(layout.primaryActivityBar.Height() + layout.leftPane.Height(),
			layout.bottomAccessory.top - layout.topAccessory.bottom);
		EXPECT_EQ(layout.secondaryActivityBar.Height() + layout.rightPane.Height(),
			layout.bottomAccessory.top - layout.topAccessory.bottom);
	}
}

TEST(WorkbenchLayout, BottomActivityBarReservesOnlyVisibleSidebars)
{
	for (const unsigned int dpi : { 96U, 144U, 192U }) {
		const WorkbenchLayoutRequest request{
			.clientWidth = 1600,
			.clientHeight = 1000,
			.dpi = dpi,
			.activityBarLocation = ActivityBarLocation::Bottom,
			.rightPane = WorkbenchPaneState::Hidden,
		};
		const auto layout = CalculateWorkbenchLayout(request);
		const int expectedBarHeight = ::MulDiv(35, static_cast<int>(dpi), 96);

		EXPECT_EQ(WorkbenchRect{}, layout.activityBar);
		EXPECT_GT(layout.primaryActivityBar.Width(), 0);
		EXPECT_EQ(WorkbenchRect{}, layout.secondaryActivityBar);
		EXPECT_EQ(expectedBarHeight, layout.primaryActivityBar.Height());
		EXPECT_EQ(layout.primaryActivityBar.bottom, layout.leftPane.bottom + expectedBarHeight);
		EXPECT_EQ(layout.primaryActivityBar.top, layout.leftPane.bottom);
		EXPECT_EQ(layout.primaryActivityBar.left, layout.leftPane.left);
		EXPECT_EQ(layout.primaryActivityBar.right, layout.leftPane.right);
		EXPECT_EQ(0, layout.rightPane.Width());
		EXPECT_EQ(layout.leftPane.Height() + layout.primaryActivityBar.Height(),
			layout.bottomAccessory.top - layout.topAccessory.bottom);
	}
}

TEST(WorkbenchLayout, UnsupportedActivityBarLocationFallsBackToVerticalDefault)
{
	const WorkbenchLayoutRequest request{
		.clientWidth = 1000,
		.clientHeight = 700,
		.activityBarLocation = static_cast<ActivityBarLocation>(255),
	};
	const auto fallback = CalculateWorkbenchLayout(request);
	EXPECT_EQ(fallback, CalculateWorkbenchLayout({ .clientWidth = 1000, .clientHeight = 700 }));
}

} // namespace
} // namespace workbench
