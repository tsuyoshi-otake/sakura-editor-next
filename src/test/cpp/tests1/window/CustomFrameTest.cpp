/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>

#include <cstdlib>
#include <climits>

#include "window/CCustomFrameController.h"
#include "cxx/ResourceHolder.hpp"
#include <stdexcept>
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "window/CClientMenuBar.h"
#include "workbench/WorkbenchLayout.h"
#include "workbench/IconMetrics.h"
#include "workbench/icons/CodiconsActivityIcons.h"

TEST(CustomFrame, MenuLabelsHideMnemonicSuffixWithoutChangingMenuModel)
{
	EXPECT_EQ(L"ファイル", FormatClientMenuDisplayText(L"ファイル(&F)"));
	EXPECT_EQ(L"File", FormatClientMenuDisplayText(L"&File"));
	EXPECT_EQ(L"Research & Development", FormatClientMenuDisplayText(L"Research && Development"));
}

TEST(CustomFrame, ClientMenuHitTestingUsesHalfOpenItemBounds)
{
	const std::vector<RECT> items{
		{ 10, 0, 30, 34 },
		{ 30, 0, 60, 34 },
	};
	EXPECT_EQ(0, HitTestClientMenuItemBounds(items, { 10, 0 }));
	EXPECT_EQ(0, HitTestClientMenuItemBounds(items, { 29, 33 }));
	EXPECT_EQ(1, HitTestClientMenuItemBounds(items, { 30, 0 }));
	EXPECT_EQ(-1, HitTestClientMenuItemBounds(items, { 60, 0 }));
	EXPECT_EQ(-1, HitTestClientMenuItemBounds(items, { 20, 34 }));
}

TEST(CustomFrame, PopupHotTrackingOnlyRequestsSiblingMenuSwitches)
{
	EXPECT_EQ(-1, NextClientMenuPopupItem(1, -1));
	EXPECT_EQ(-1, NextClientMenuPopupItem(1, 1));
	EXPECT_EQ(0, NextClientMenuPopupItem(1, 0));
	EXPECT_EQ(2, NextClientMenuPopupItem(1, 2));
}

TEST(CustomFrame, PopupHotTrackingUsesTheWhMsgFilterCodeContract)
{
	EXPECT_TRUE(IsClientMenuMouseMoveFilter(MSGF_MENU, WM_MOUSEMOVE));
	EXPECT_FALSE(IsClientMenuMouseMoveFilter(MSGF_DIALOGBOX, WM_MOUSEMOVE));
	EXPECT_FALSE(IsClientMenuMouseMoveFilter(MSGF_MENU, WM_LBUTTONDOWN));
}

TEST(CustomFrameOverflow, ScalesTheMoreButtonToThirtyEightDip)
{
	EXPECT_EQ(38, ClientMenuBarOverflowWidth(96));
	EXPECT_EQ(48, ClientMenuBarOverflowWidth(120));
	EXPECT_EQ(57, ClientMenuBarOverflowWidth(144));
	EXPECT_EQ(76, ClientMenuBarOverflowWidth(192));
}

TEST(CustomFrameOverflow, KeepsEveryMenuVisibleWhileTheirCumulativeWidthFits)
{
	const int widths[] = { 50, 60, 40, 70 };
	const auto plan = PlanClientMenuOverflow(widths, 220, 38);
	EXPECT_EQ(4, plan.shownCount);
	EXPECT_FALSE(plan.overflowVisible);
	EXPECT_FALSE(plan.hamburgerOnly);

	// The fit pass compares with `>`, so four items land exactly on the edge; the
	// drop loop still removes the fourth so the More button has a place (upstream
	// runs the same unconditional pass once `full` is set).
	const int edge[] = { 50, 50, 50, 50, 50 };
	const auto exact = PlanClientMenuOverflow(edge, 200, 38);
	EXPECT_EQ(3, exact.shownCount);
	EXPECT_TRUE(exact.overflowVisible);
}

TEST(CustomFrameOverflow, WidthAndOverflowReservationCannotWrapToFitTheStrip)
{
	const int widths[] = { INT_MAX - 20, 5, 5, 20 };
	const auto lastDoesNotFit = PlanClientMenuOverflow(widths, INT_MAX, 10);
	EXPECT_EQ(3, lastDoesNotFit.shownCount);
	EXPECT_TRUE(lastDoesNotFit.overflowVisible);
	EXPECT_FALSE(lastDoesNotFit.hamburgerOnly);
	const auto reserved = PlanClientMenuOverflow(widths, INT_MAX, INT_MAX);
	EXPECT_EQ(0, reserved.shownCount);
	EXPECT_TRUE(reserved.hamburgerOnly);
}

TEST(CustomFrameOverflow, DropsTrailingMenusUntilTheOverflowButtonAlsoFits)
{
	const int widths[] = { 50, 50, 50, 50, 50, 50, 50, 50, 50, 50 };
	// 288px fits five menus but not six; the five shown (250) plus the 38px
	// button land exactly on the edge, so nothing further is removed.
	const auto fits = PlanClientMenuOverflow(widths, 288, 38);
	EXPECT_EQ(5, fits.shownCount);
	EXPECT_TRUE(fits.overflowVisible);
	EXPECT_FALSE(fits.hamburgerOnly);

	// At 270 the same five menus leave the button overhanging, so upstream's
	// drop loop removes one more menu (250 + 38 > 270 -> 200 + 38 <= 270).
	const auto dropped = PlanClientMenuOverflow(widths, 270, 38);
	EXPECT_EQ(4, dropped.shownCount);
	EXPECT_TRUE(dropped.overflowVisible);
	EXPECT_FALSE(dropped.hamburgerOnly);
}

TEST(CustomFrameOverflow, CollapsesToTheHamburgerBelowTheQuarterThreshold)
{
	const int widths[] = { 50, 50, 50, 50, 50, 50, 50, 50 };
	// Upstream collapses once `numMenusShown - 1 <= count / 4`. With eight menus
	// a fit of four stays above the threshold (3 > 2), but the drop loop then
	// still removes one more menu so the More button itself fits (200 + 38 > 200).
	const auto partial = PlanClientMenuOverflow(widths, 200, 38);
	EXPECT_EQ(3, partial.shownCount);
	EXPECT_TRUE(partial.overflowVisible);
	EXPECT_FALSE(partial.hamburgerOnly);

	const auto collapsed = PlanClientMenuOverflow(widths, 150, 38);
	EXPECT_EQ(0, collapsed.shownCount);
	EXPECT_TRUE(collapsed.overflowVisible);
	EXPECT_TRUE(collapsed.hamburgerOnly);

	// The exact threshold is inclusive upstream: 3 - 1 <= 9 / 4 (2.25).
	const int nine[] = { 50, 50, 50, 50, 50, 50, 50, 50, 50 };
	const auto edge = PlanClientMenuOverflow(nine, 150, 38);
	EXPECT_EQ(0, edge.shownCount);
	EXPECT_TRUE(edge.hamburgerOnly);

	// One menu below threshold collapses even when it would have fit; upstream's
	// `showableMenus.length / 4` boundary keeps a lone menu inside the hamburger.
	const int one[] = { 40 };
	const auto single = PlanClientMenuOverflow(one, 400, 38);
	EXPECT_EQ(0, single.shownCount);
	EXPECT_TRUE(single.overflowVisible);
	EXPECT_TRUE(single.hamburgerOnly);
}

TEST(CustomFrameOverflow, RestoresMenusInOrderAsTheBarWidens)
{
	const int widths[] = { 50, 50, 50, 50, 50, 50, 50, 50 };
	int previousShown = -1;
	for (int available = 38; available <= 450; available += 37) {
		const auto plan = PlanClientMenuOverflow(widths, available, 38);
		EXPECT_GE(plan.shownCount, previousShown) << "available = " << available;
		previousShown = plan.shownCount;
	}
	EXPECT_EQ(8, previousShown);
	const auto full = PlanClientMenuOverflow(widths, 400, 38);
	EXPECT_EQ(8, full.shownCount);
	EXPECT_FALSE(full.overflowVisible);
}

TEST(CustomFrameOverflow, StaysDimensionlessAcrossOneToTwoHundredPercentScaling)
{
	// The algorithm consumes measured physical widths, so scaling every width and
	// the available span by the DPI factor must produce the identical plan.
	const int base[] = { 50, 50, 50, 50, 50, 50, 50, 50 };
	for (const UINT dpi : { 96u, 144u, 192u }) {
		std::vector<int> widths;
		std::ranges::transform(base, std::back_inserter(widths),
		[dpi](const auto& item) { return ::MulDiv(item, dpi, 96); });
		const auto plan = PlanClientMenuOverflow(widths, ::MulDiv(270, dpi, 96),
			ClientMenuBarOverflowWidth(dpi));
		EXPECT_EQ(4, plan.shownCount) << "dpi = " << dpi;
		EXPECT_TRUE(plan.overflowVisible) << "dpi = " << dpi;
		EXPECT_FALSE(plan.hamburgerOnly) << "dpi = " << dpi;
	}
}

TEST(CustomFrameOverflow, HandlesEmptyMenusAndZeroWidthSpans)
{
	const auto empty = PlanClientMenuOverflow({}, 300, 38);
	EXPECT_EQ(0, empty.shownCount);
	EXPECT_FALSE(empty.overflowVisible);
	EXPECT_FALSE(empty.hamburgerOnly);

	// Even when nothing fits, the hamburger is still offered so every command
	// remains reachable; the caller clips the button cell to its own bounds.
	const int widths[] = { 50, 50 };
	const auto clipped = PlanClientMenuOverflow(widths, 20, 38);
	EXPECT_EQ(0, clipped.shownCount);
	EXPECT_TRUE(clipped.overflowVisible);
	EXPECT_TRUE(clipped.hamburgerOnly);
}

TEST(CustomFrameOverflow, ReservesTheCollapsedMenubarFloorAheadOfTitleControls)
{
	// At this width the four compact controls fit only by taking the menubar's
	// strip. Upstream keeps the overflow-menu-only hamburger ahead of them, so
	// the floor wins the strip and the controls yield as a whole.
	const auto layout = CalculateCustomFrameLayout(328, 96, 500, 0, false, 38);
	EXPECT_GE(layout.menu.right - layout.menu.left, 38);
	EXPECT_TRUE(::IsRectEmpty(&layout.layoutButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.secondarySidebarButton));
}

TEST(CustomFrameOverflow, MenubarFloorNeverCrossesTheCaptionButtons)
{
	// The floor is bounded by the caption buttons: when even the hamburger can
	// no longer sit beside them the strip narrows instead of overlapping.
	const auto narrow = CalculateCustomFrameLayout(200, 96, 500, 0, false, 38);
	EXPECT_LE(narrow.menu.right, narrow.minimizeButton.left);
	EXPECT_LE(narrow.menu.left, narrow.menu.right);

	const auto collapsed = CalculateCustomFrameLayout(250, 96, 500, 0, false, 38);
	EXPECT_EQ(38, collapsed.menu.right - collapsed.menu.left);
	EXPECT_LE(collapsed.menu.right, collapsed.minimizeButton.left);
}

TEST(CustomFrameOverflow, ZeroMenuFloorKeepsTheCompactControlPriority)
{
	// Callers that declare no minimum keep the legacy priority where the
	// controls crowd the strip out entirely.
	const auto layout = CalculateCustomFrameLayout(328, 96, 500);
	EXPECT_FALSE(::IsRectEmpty(&layout.layoutButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.menu));
}

TEST(CustomFrame, ScalesFixedTitleMetricsPerDpi)
{
	EXPECT_EQ(34, ScaleCustomFrameDip(34, 96));
	EXPECT_EQ(43, ScaleCustomFrameDip(34, 120));
	EXPECT_EQ(51, ScaleCustomFrameDip(34, 144));
	EXPECT_EQ(68, ScaleCustomFrameDip(34, 192));
	const auto layout = CalculateCustomFrameLayout(1200, 144, 430);
	EXPECT_EQ(51, layout.title.bottom);
	EXPECT_EQ(45, layout.layoutButton.right - layout.layoutButton.left);
	EXPECT_EQ(layout.minimizeButton.left, layout.secondarySidebarButton.right);
}

TEST(CustomFrame, CentersCaptionInAWindowSymmetricSafeRectangleAcrossDpi)
{
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		constexpr int clientWidth = 1601;
		const auto layout = CalculateCustomFrameLayout(clientWidth, dpi, 430);
		EXPECT_EQ(clientWidth, layout.captionText.left + layout.captionText.right);
		EXPECT_LE(layout.menu.right, layout.captionText.left);
		EXPECT_LE(layout.captionText.right, layout.layoutButton.left);
		EXPECT_EQ(ScaleCustomFrameDip(30, dpi), layout.layoutButton.right - layout.layoutButton.left);
		EXPECT_EQ(ScaleCustomFrameDip(34, dpi), layout.layoutButton.bottom - layout.layoutButton.top);
	}
}

TEST(CustomFrame, RetainsAnEllipsizedCaptionSafeFallbackWhenTheCenteredRegionDoesNotFit)
{
	const auto layout = CalculateCustomFrameLayout(500, 96, 430);
	EXPECT_LT(layout.captionText.left, layout.captionText.right);
	EXPECT_GE(layout.captionText.left, layout.menu.right);
	EXPECT_LE(layout.captionText.right, layout.layoutButton.left);
	EXPECT_NE(500, layout.captionText.left + layout.captionText.right);

	const auto oddNarrowLayout = CalculateCustomFrameLayout(351, 96, 300);
	EXPECT_EQ(351, oddNarrowLayout.captionText.left + oddNarrowLayout.captionText.right);
	EXPECT_LE(oddNarrowLayout.captionText.right, oddNarrowLayout.minimizeButton.left);
}

TEST(CustomFrame, UsesSixteenDipGlyphsInsideThirtyByThirtyFourDipTitleTargets)
{
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		const auto layout = CalculateCustomFrameLayout(1601, dpi, 430);
		const auto glyph = workbench::icons::CenteredIconBounds(
			{ layout.layoutButton.left, layout.layoutButton.top, layout.layoutButton.right, layout.layoutButton.bottom },
			workbench::icons::kStatusIconDip, dpi);
		EXPECT_EQ(ScaleCustomFrameDip(16, dpi), glyph.Width());
		EXPECT_EQ(ScaleCustomFrameDip(16, dpi), glyph.Height());
	}
}

TEST(CustomFrame, IconGlyphAndVectorViewportUseTheSameOddPixelCenter)
{
	using workbench::icons::IconRect;
	constexpr IconRect bounds{ 11, 20, 38, 40 };
	constexpr IconRect glyph = workbench::icons::CenteredIconBounds(bounds, 20, 96);
	constexpr IconRect svg = workbench::icons::codicons::detail::SvgIconLetterboxBounds(bounds);
	static_assert(glyph == svg);
	EXPECT_EQ((IconRect{ 14, 20, 34, 40 }), glyph);
	EXPECT_NE((IconRect{ 15, 20, 35, 40 }), glyph);
	EXPECT_EQ((IconRect{ 24, 30, 24, 30 }), bounds.CenteredSquare(0));
}

TEST(CustomFrame, LetterboxesSvgCodiconsInsteadOfStretchingNonSquareBoxes)
{
	using workbench::icons::codicons::detail::SvgIconLetterboxBounds;
	const auto wide = SvgIconLetterboxBounds({ 10, 20, 50, 40 });
	EXPECT_EQ(20, wide.left);
	EXPECT_EQ(20, wide.top);
	EXPECT_EQ(40, wide.right);
	EXPECT_EQ(40, wide.bottom);

	const auto tall = SvgIconLetterboxBounds({ 10, 20, 30, 60 });
	EXPECT_EQ(10, tall.left);
	EXPECT_EQ(30, tall.top);
	EXPECT_EQ(30, tall.right);
	EXPECT_EQ(50, tall.bottom);

	const auto empty = SvgIconLetterboxBounds({ 10, 20, 10, 40 });
	EXPECT_EQ(10, empty.left);
	EXPECT_EQ(30, empty.top);
	EXPECT_EQ(10, empty.right);
	EXPECT_EQ(30, empty.bottom);
}

TEST(CustomFrame, CompactsStatusItemsToAnEightDipAdjacentGapWithoutNativeChrome)
{
	using namespace workbench::icons;
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		EXPECT_EQ(ScaleDip(kStatusItemAdjacentGapDip, dpi), StatusItemHorizontalPaddingPixels(dpi));
		EXPECT_EQ(StatusItemHorizontalPaddingPixels(dpi), StatusItemPartWidthPaddingPixels(dpi));
		EXPECT_EQ(StatusItemPartWidthPaddingPixels(dpi), StatusItemPartWidthPixels(0, dpi));
		EXPECT_EQ(25 + StatusItemPartWidthPaddingPixels(dpi), StatusItemPartWidthPixels(25, dpi));
		EXPECT_EQ(0, ScaleDip(kNativeStatusPartChromeDip, dpi));
	}
}

TEST(CustomFrame, UsesDpiScaledIconSizesAndHighlightTextForCloseButton)
{
	EXPECT_EQ(20, CalculateCustomTitleBarIconSize(34, 96));
	EXPECT_EQ(40, CalculateCustomTitleBarIconSize(68, 192));
	auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	palette = palette.WithColors({ { theme::ColorRole::HighlightText, { 1, 2, 3 } } });
	EXPECT_EQ(palette.Color(theme::ColorRole::HighlightText), CustomTitleBarGlyphColor(palette, true, HTCLOSE, HTCLOSE, HTNOWHERE));
	EXPECT_EQ(palette.Color(theme::ColorRole::HighlightText), CustomTitleBarGlyphColor(palette, true, HTCLOSE, HTNOWHERE, HTCLOSE));
	EXPECT_EQ(palette.Color(theme::ColorRole::PrimaryText), CustomTitleBarGlyphColor(palette, true, HTCLOSE, HTNOWHERE, HTNOWHERE));
}

TEST(CustomFrame, CaptionButtonsRemainAtRightEdgeWithoutOverlap)
{
	const auto layout = CalculateCustomFrameLayout(1000, 96, 500);
	EXPECT_EQ(1000, layout.closeButton.right);
	EXPECT_EQ(layout.closeButton.left, layout.maximizeButton.right);
	EXPECT_EQ(layout.maximizeButton.left, layout.minimizeButton.right);
	EXPECT_LE(layout.menu.right, layout.captionText.left);
	EXPECT_LE(layout.captionText.right, layout.minimizeButton.left);
}

TEST(CustomFrame, PlacesAllCompactTitleControlsImmediatelyBeforeNativeCaptionButtons)
{
	const auto layout = CalculateCustomFrameLayout(1200, 96, 430);
	EXPECT_FALSE(::IsRectEmpty(&layout.layoutButton));
	EXPECT_EQ(layout.minimizeButton.left, layout.secondarySidebarButton.right);
	EXPECT_EQ(layout.secondarySidebarButton.left, layout.bottomPanelButton.right);
	EXPECT_EQ(layout.bottomPanelButton.left, layout.primarySidebarButton.right);
	EXPECT_EQ(layout.primarySidebarButton.left, layout.layoutButton.right);
	EXPECT_TRUE(::IsRectEmpty(&layout.accountButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.manageButton));
	EXPECT_LE(layout.menu.right, layout.captionText.left);
	EXPECT_LE(layout.captionText.right, layout.layoutButton.left);
}

TEST(CustomFrame, TitleControlNamesUseTheirLocalizedResourceContracts)
{
	EXPECT_EQ(LS(STR_WORKBENCH_TITLEBAR_LAYOUT),
		CustomFrameControlName(CustomFrameControl::Layout));
	EXPECT_EQ(LS(STR_WORKBENCH_LAYOUT_TOGGLE_PRIMARY_SIDEBAR),
		CustomFrameControlName(CustomFrameControl::PrimarySidebar));
	EXPECT_EQ(LS(STR_WORKBENCH_LAYOUT_TOGGLE_PANEL),
		CustomFrameControlName(CustomFrameControl::BottomPanel));
	EXPECT_EQ(LS(STR_WORKBENCH_LAYOUT_TOGGLE_SECONDARY_SIDEBAR),
		CustomFrameControlName(CustomFrameControl::SecondarySidebar));
	EXPECT_EQ(LS(STR_WORKBENCH_COMMAND_UPDATE_INDICATOR),
		CustomFrameControlName(CustomFrameControl::Update));
	EXPECT_EQ(LS(STR_WORKBENCH_ACTIVITY_ACCOUNTS),
		CustomFrameControlName(CustomFrameControl::Account));
	EXPECT_EQ(LS(STR_WORKBENCH_ACTIVITY_MANAGE),
		CustomFrameControlName(CustomFrameControl::Manage));
}

TEST(CustomFrame, ProjectsActivityBarGlobalActionsIntoTheTitleBarOnlyWhenEnabled)
{
	const auto vertical = CalculateCustomFrameLayout(1200, 96, 430);
	EXPECT_TRUE(::IsRectEmpty(&vertical.accountButton));
	EXPECT_TRUE(::IsRectEmpty(&vertical.manageButton));

	const auto topOrBottom = CalculateCustomFrameLayout(1200, 96, 430, 0, true);
	EXPECT_FALSE(::IsRectEmpty(&topOrBottom.accountButton));
	EXPECT_FALSE(::IsRectEmpty(&topOrBottom.manageButton));
	EXPECT_EQ(topOrBottom.secondarySidebarButton.right, topOrBottom.accountButton.left);
	EXPECT_EQ(topOrBottom.accountButton.right, topOrBottom.manageButton.left);
	EXPECT_EQ(topOrBottom.manageButton.right, topOrBottom.minimizeButton.left);
	EXPECT_LE(topOrBottom.captionText.right, topOrBottom.layoutButton.left);

	const auto center = [](const RECT& rect) {
		return POINT{ (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2 };
	};
	EXPECT_EQ(CustomFrameControl::Account,
		HitTestCustomFrameControl(topOrBottom, center(topOrBottom.accountButton)));
	EXPECT_EQ(CustomFrameControl::Manage,
		HitTestCustomFrameControl(topOrBottom, center(topOrBottom.manageButton)));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(
		topOrBottom, center(topOrBottom.manageButton), 1200, 700, 8, false));

	const auto account = CustomFrameControlAccessibilityNode(
		CustomFrameControl::Account, topOrBottom, true);
	EXPECT_EQ(CustomFrameControlName(CustomFrameControl::Account), account.name);
	EXPECT_EQ(L"Sakura.TitleBar.Account", account.automationId);
	EXPECT_EQ(topOrBottom.accountButton.left, account.bounds.left);
	EXPECT_TRUE(account.enabled);

	const auto manage = CustomFrameControlAccessibilityNode(
		CustomFrameControl::Manage, topOrBottom, false);
	EXPECT_EQ(CustomFrameControlName(CustomFrameControl::Manage), manage.name);
	EXPECT_EQ(L"Sakura.TitleBar.Manage", manage.automationId);
	EXPECT_EQ(topOrBottom.manageButton.left, manage.bounds.left);
	EXPECT_TRUE(manage.enabled);
}

TEST(CustomFrame, ActivityBarGlobalActionsPresentationDefaultsToVertical)
{
	CCustomFrameController controller;
	EXPECT_FALSE(controller.AreActivityBarGlobalActionsInTitleBar());
	controller.SetActivityBarGlobalActionsInTitleBar(true);
	EXPECT_TRUE(controller.AreActivityBarGlobalActionsInTitleBar());
	controller.SetActivityBarLocation(workbench::ActivityBarLocation::Top);
	EXPECT_TRUE(controller.AreActivityBarGlobalActionsInTitleBar());
	controller.SetActivityBarLocation(workbench::ActivityBarLocation::Bottom);
	EXPECT_TRUE(controller.AreActivityBarGlobalActionsInTitleBar());
	controller.SetActivityBarLocation(workbench::ActivityBarLocation::Default);
	EXPECT_FALSE(controller.AreActivityBarGlobalActionsInTitleBar());
	controller.SetActivityBarGlobalActionsInTitleBar(false);
	EXPECT_FALSE(controller.AreActivityBarGlobalActionsInTitleBar());
}

TEST(CustomFrame, RecreatesAnExternallyDestroyedOverlayAndDetachesAllChildren)
{
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"",
		WS_OVERLAPPEDWINDOW, 0, 0, 640, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	CCustomFrameController controller;
	controller.Attach(parent.get(), theme::ThemeMode::Dark);
	const auto& host = static_cast<const accessibility::ICustomUiAutomationHost&>(controller);
	const auto lifetime = host.AccessibilityLifetime();
	ASSERT_TRUE(lifetime->IsAlive());
	const auto countChildren = [&] {
		int count = 0;
		for (auto child = ::GetWindow(parent.get(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
			++count;
		}
		return count;
	};
	controller.LayoutResizeOverlays();
	constexpr int expected = static_cast<int>(CustomFrameResizeEdge::Count);
	ASSERT_EQ(expected, countChildren());
	ASSERT_TRUE(::DestroyWindow(::GetWindow(parent.get(), GW_CHILD)));
	EXPECT_EQ(expected - 1, countChildren());
	controller.LayoutResizeOverlays();
	EXPECT_EQ(expected, countChildren());
	controller.Detach();
	EXPECT_FALSE(lifetime->IsAlive());
	EXPECT_EQ(0, countChildren());
	controller.Attach(parent.get(), theme::ThemeMode::Dark);
	EXPECT_TRUE(host.AccessibilityLifetime()->IsAlive());
	EXPECT_NE(lifetime, host.AccessibilityLifetime());
}

TEST(CustomFrameAccountMenu, ProviderCanDetachAndRemoveItselfBeforeFailing)
{
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"",
		WS_OVERLAPPEDWINDOW, 0, 0, 640, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	CCustomFrameController controller;
	controller.Attach(parent.get(), theme::ThemeMode::Dark);
	int calls = 0;
	controller.SetAccountMenuModelCallback([&]() -> CustomFrameAccountMenuModel {
		controller.SetAccountMenuModel({});
		++calls;
		controller.Detach();
		throw std::runtime_error("provider stopped");
	});
	// No popup may open against the retired attachment, even on the fallback path.
	controller.ShowAccountMenuAt({ 4, 6 });
	EXPECT_EQ(1, calls);
	EXPECT_FALSE(controller.IsAttached());
}

TEST(CustomFramePopup, ActivityBarPlacementUsesTheRightBottomAnchorAndHorizontalDpiGap)
{
	const RECT anchor{ 42, 187, 42, 187 };
	const SIZE menu{ 270, 145 };
	const RECT workArea{ 0, 0, 954, 233 };
	const auto placement = CalculateCustomFramePopupPlacement(
		anchor, menu, workArea, 96, CustomFramePopupPlacementKind::ActivityBar);

	// The menu sits just to the right of the 42px Activity Bar and its bottom edge
	// aligns with the action's bottom edge, so the native menu grows upward.
	EXPECT_EQ(46, placement.point.x);
	EXPECT_EQ(187, placement.point.y);
	EXPECT_EQ(46, placement.bounds.left);
	EXPECT_EQ(42, placement.bounds.top);
	EXPECT_EQ(316, placement.bounds.right);
	EXPECT_EQ(187, placement.bounds.bottom);
	EXPECT_EQ(0u, placement.flags & TPM_RIGHTALIGN);
	EXPECT_NE(0u, placement.flags & TPM_BOTTOMALIGN);
	EXPECT_NE(0u, placement.flags & TPM_VERTICAL);
	EXPECT_NE(0u, placement.flags & TPM_WORKAREA);

	const auto highDpi = CalculateCustomFramePopupPlacement(
		RECT{ 200, 700, 200, 700 }, SIZE{ 300, 220 }, RECT{ 0, 0, 1200, 900 },
		144, CustomFramePopupPlacementKind::ActivityBar);
	EXPECT_EQ(206, highDpi.point.x);
	EXPECT_EQ(700, highDpi.point.y);
}

TEST(CustomFramePopup, ActivityBarPlacementReversesAtTheScreenEdgeAndClampsVertically)
{
	const auto reversed = CalculateCustomFramePopupPlacement(
		RECT{ 960, 500, 960, 500 }, SIZE{ 300, 220 }, RECT{ 0, 0, 1000, 700 },
		96, CustomFramePopupPlacementKind::ActivityBar);
	EXPECT_NE(0u, reversed.flags & TPM_RIGHTALIGN);
	EXPECT_EQ(956, reversed.point.x);
	EXPECT_EQ(500, reversed.point.y);
	EXPECT_EQ(656, reversed.bounds.left);
	EXPECT_EQ(956, reversed.bounds.right);

	const auto topClamped = CalculateCustomFramePopupPlacement(
		RECT{ 42, 50, 42, 50 }, SIZE{ 270, 200 }, RECT{ 0, 0, 954, 700 },
		96, CustomFramePopupPlacementKind::ActivityBar);
	EXPECT_EQ(0, topClamped.bounds.top);
	EXPECT_EQ(200, topClamped.bounds.bottom);
	EXPECT_EQ(200, topClamped.point.y);
}

TEST(CustomFramePopup, TitleBarPlacementOpensBelowAndClampsToTheWorkArea)
{
	const auto below = CalculateCustomFramePopupPlacement(
		RECT{ 700, 10, 760, 40 }, SIZE{ 250, 100 }, RECT{ 0, 0, 1000, 700 },
		96, CustomFramePopupPlacementKind::TitleBar, true);
	EXPECT_NE(0u, below.flags & TPM_RIGHTALIGN);
	EXPECT_EQ(756, below.point.x);
	EXPECT_EQ(44, below.point.y);
	EXPECT_EQ(506, below.bounds.left);
	EXPECT_EQ(756, below.bounds.right);

	const auto edge = CalculateCustomFramePopupPlacement(
		RECT{ 920, 650, 980, 680 }, SIZE{ 240, 100 }, RECT{ 0, 0, 1000, 700 },
		96, CustomFramePopupPlacementKind::TitleBar, true);
	EXPECT_EQ(600, edge.bounds.top);
	EXPECT_EQ(700, edge.bounds.bottom);
	EXPECT_EQ(976, edge.point.x);
	EXPECT_EQ(600, edge.point.y);
}

TEST(CustomFrameAccountMenu, ProjectsLocalizedParentsAndReadOnlyDetailRows)
{
	const CustomFrameAccountMenuModel model{ CustomFrameAccountMenuState::Available,
		L"Account information unavailable", {
		{ L"Alice (GitHub)", { L"alice@example.test", L"Signed in", L"" } },
		{ L"", { L"discarded" } },
		{ L"Empty (Provider)", {} },
		{ L"Bob (Microsoft)", { L"bob@example.test" } },
	} };

	const auto projection = ProjectCustomFrameAccountMenu(model);
	ASSERT_EQ(CustomFrameAccountMenuState::Available, projection.State());
	ASSERT_EQ(2u, projection.Parents().size());

	EXPECT_EQ(L"Alice (GitHub)", projection.Parents()[0].Label());
	ASSERT_EQ(2u, projection.Parents()[0].DetailRows().size());
	EXPECT_EQ(L"alice@example.test", projection.Parents()[0].DetailRows()[0]);
	EXPECT_EQ(L"Signed in", projection.Parents()[0].DetailRows()[1]);
	EXPECT_EQ(L"Bob (Microsoft)", projection.Parents()[1].Label());
	ASSERT_EQ(1u, projection.Parents()[1].DetailRows().size());
	EXPECT_EQ(L"bob@example.test", projection.Parents()[1].DetailRows()[0]);

	// The native adapter turns every projected detail row into MF_GRAYED with
	// command id zero; the pure projection carries no action/callback field at all.
}

TEST(CustomFrameAccountMenu, SanitizesProviderTextForOneNativeMenuRow)
{
	EXPECT_EQ(L"Provider && Co. Line one Line two",
		SanitizeCustomFrameAccountMenuText(L"Provider & Co.\r\nLine one\tLine two"));
	EXPECT_EQ(L"Control text", SanitizeCustomFrameAccountMenuText(L"\aControl\b text"));
	const wchar_t embeddedNull[] = { L'A', L'\0', L'B' };
	EXPECT_EQ(L"A B", SanitizeCustomFrameAccountMenuText(std::wstring_view(embeddedNull, 3)));
	EXPECT_TRUE(SanitizeCustomFrameAccountMenuText(L" \r\n\t ").empty());
	// A pre-escaped provider ampersand is still data, so it is escaped once for
	// AppendMenuW rather than interpreted as a second mnemonic layer.
	EXPECT_EQ(L"A &&&& B", SanitizeCustomFrameAccountMenuText(L"A && B"));
}

TEST(CustomFrameAccountMenu, KeepsAbsentLoadingAndUnavailableStatesExplicit)
{
	const auto checkFallback = [](CustomFrameAccountMenuState state, const wchar_t* label) {
		const CustomFrameAccountMenuModel model{ state, label, { { L"Account (Provider)", { L"detail" } } } };
		EXPECT_TRUE(model.Parents().empty());
		const auto projection = ProjectCustomFrameAccountMenu(model);
		EXPECT_EQ(state, projection.State());
		EXPECT_TRUE(projection.Parents().empty());
		EXPECT_EQ(label, projection.FallbackLabel());
	};
	checkFallback(CustomFrameAccountMenuState::Absent, L"No provider");
	checkFallback(CustomFrameAccountMenuState::Loading, L"Loading accounts...");
	checkFallback(CustomFrameAccountMenuState::Unavailable, L"Accounts unavailable");
}

TEST(CustomFrameAccountMenu, MalformedStateCannotExposeRowsAndSanitizesItsFallback)
{
	const CustomFrameAccountMenuModel model{ static_cast<CustomFrameAccountMenuState>(255),
		L"Failed & offline", { { L"Invalid", { L"detail" } } } };
	const auto projection = ProjectCustomFrameAccountMenu(model);
	EXPECT_EQ(CustomFrameAccountMenuState::Unavailable, projection.State());
	EXPECT_TRUE(projection.Parents().empty());
	EXPECT_EQ(L"Failed && offline", projection.FallbackLabel());
}

TEST(CustomFrameAccountMenu, EmptyAvailableSnapshotFallsBackToUnavailable)
{
	const CustomFrameAccountMenuModel model{ CustomFrameAccountMenuState::Available,
		L"Accounts unavailable", {
		{ L"Missing details (Provider)", {} },
		{ L"", { L"orphan detail" } },
	} };

	const auto projection = ProjectCustomFrameAccountMenu(model);
	EXPECT_EQ(CustomFrameAccountMenuState::Unavailable, projection.State());
	EXPECT_TRUE(projection.Parents().empty());
	EXPECT_EQ(L"Accounts unavailable", projection.FallbackLabel());
}

TEST(CustomFrame, CollapsesActivityBarGlobalActionsWithTheWholeTitleControlRun)
{
	// At this width the native caption buttons still fit, but the four fixed controls
	// plus Account/Manage do not. The run must disappear as a unit rather than overlap
	// the system menu or leave only one global action visible.
	const auto layout = CalculateCustomFrameLayout(350, 96, 300, true);
	EXPECT_TRUE(::IsRectEmpty(&layout.layoutButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.secondarySidebarButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.accountButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.manageButton));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(layout, { 200, 16 }));
	EXPECT_LE(layout.captionText.right, layout.minimizeButton.left);
}

TEST(CustomFrame, PlacesActivityBarGlobalActionsAfterTheUpdateIndicator)
{
	constexpr int kIndicatorWidth = 56;
	const auto layout = CalculateCustomFrameLayout(1200, 96, 430, kIndicatorWidth, true);
	EXPECT_FALSE(::IsRectEmpty(&layout.updateButton));
	EXPECT_FALSE(::IsRectEmpty(&layout.accountButton));
	EXPECT_FALSE(::IsRectEmpty(&layout.manageButton));
	EXPECT_EQ(layout.updateButton.right, layout.layoutButton.left);
	EXPECT_EQ(layout.secondarySidebarButton.right, layout.accountButton.left);
	EXPECT_EQ(layout.accountButton.right, layout.manageButton.left);
	EXPECT_EQ(layout.manageButton.right, layout.minimizeButton.left);
	EXPECT_EQ(CustomFrameControl::Update,
		HitTestCustomFrameControl(layout,
			{ (layout.updateButton.left + layout.updateButton.right) / 2, 16 }));
	EXPECT_EQ(CustomFrameControl::Account,
		HitTestCustomFrameControl(layout,
			{ (layout.accountButton.left + layout.accountButton.right) / 2, 16 }));
	EXPECT_EQ(CustomFrameControl::Manage,
		HitTestCustomFrameControl(layout,
			{ (layout.manageButton.left + layout.manageButton.right) / 2, 16 }));
}

TEST(CustomFrame, CollapsesTitleControlsTogetherOnNarrowWidthsWithoutCreatingCaptionOverlap)
{
	const auto layout = CalculateCustomFrameLayout(350, 96, 300);
	EXPECT_TRUE(::IsRectEmpty(&layout.layoutButton));
	EXPECT_TRUE(::IsRectEmpty(&layout.secondarySidebarButton));
	const POINT captionPoint{
		(layout.captionText.left + layout.captionText.right) / 2,
		(layout.captionText.top + layout.captionText.bottom) / 2,
	};
	EXPECT_EQ(HTCAPTION, HitTestCustomFrame(layout, captionPoint, 350, 700, 8, false));
}

TEST(CustomFrame, CompactTitleControlHitTestingUsesHalfOpenBoundsAndClientHits)
{
	const auto layout = CalculateCustomFrameLayout(1200, 96, 300);
	const auto center = [](const RECT& rect) {
		return POINT{ (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2 };
	};
	EXPECT_EQ(CustomFrameControl::Layout, HitTestCustomFrameControl(layout, center(layout.layoutButton)));
	EXPECT_EQ(CustomFrameControl::PrimarySidebar, HitTestCustomFrameControl(layout, center(layout.primarySidebarButton)));
	EXPECT_EQ(CustomFrameControl::BottomPanel, HitTestCustomFrameControl(layout, center(layout.bottomPanelButton)));
	EXPECT_EQ(CustomFrameControl::SecondarySidebar, HitTestCustomFrameControl(layout, center(layout.secondarySidebarButton)));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(layout, center(layout.accountButton)));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(layout, center(layout.manageButton)));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(layout, { layout.secondarySidebarButton.right, 16 }));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, center(layout.secondarySidebarButton), 1200, 700, 8, false));
}

TEST(CustomFrame, CompactTitleControlInvokeMappingsUseExistingEditorCommands)
{
	EXPECT_EQ(static_cast<UINT>(F_TOGGLE_LEFT_EXPLORER), CustomFrameControlCommand(CustomFrameControl::PrimarySidebar));
	EXPECT_EQ(static_cast<UINT>(F_TOGGLE_BOTTOM_PANEL), CustomFrameControlCommand(CustomFrameControl::BottomPanel));
	EXPECT_EQ(static_cast<UINT>(F_TOGGLE_SECONDARY_SIDEBAR), CustomFrameControlCommand(CustomFrameControl::SecondarySidebar));
	EXPECT_EQ(0u, CustomFrameControlCommand(CustomFrameControl::Manage));
	EXPECT_EQ(0u, CustomFrameControlCommand(CustomFrameControl::Layout));
	EXPECT_EQ(0u, CustomFrameControlCommand(CustomFrameControl::Account));
}

TEST(CustomFrame, CompactTitleControlsExposeAccessibleButtonsWithInvokeMetadata)
{
	const auto layout = CalculateCustomFrameLayout(1200, 96, 300);
	const auto secondary = CustomFrameControlAccessibilityNode(CustomFrameControl::SecondarySidebar, layout, true);
	EXPECT_EQ(CustomFrameControlName(CustomFrameControl::SecondarySidebar), secondary.name);
	EXPECT_EQ(L"Sakura.TitleBar.SecondarySidebar", secondary.automationId);
	EXPECT_EQ(UIA_ButtonControlTypeId, secondary.controlType);
	EXPECT_EQ(layout.secondarySidebarButton.left, secondary.bounds.left);
	EXPECT_EQ(layout.secondarySidebarButton.right, secondary.bounds.right);
	EXPECT_TRUE(secondary.enabled);
	EXPECT_TRUE(secondary.focused);
	EXPECT_TRUE(secondary.invoke);

	const auto primary = CustomFrameControlAccessibilityNode(CustomFrameControl::PrimarySidebar, layout, false);
	EXPECT_EQ(CustomFrameControlName(CustomFrameControl::PrimarySidebar), primary.name);
	EXPECT_EQ(L"Sakura.TitleBar.PrimarySidebar", primary.automationId);
	EXPECT_TRUE(primary.enabled);
	EXPECT_TRUE(primary.invoke);
}

namespace {

//! Every title-control rectangle except the indicator's own, so a hidden indicator can be
//! proven to change nothing at all rather than only nothing obvious.
void ExpectSameFrameExceptUpdateIndicator(const CustomFrameLayout& expected, const CustomFrameLayout& actual)
{
	const auto same = [](const RECT& a, const RECT& b) {
		EXPECT_EQ(a.left, b.left);
		EXPECT_EQ(a.top, b.top);
		EXPECT_EQ(a.right, b.right);
		EXPECT_EQ(a.bottom, b.bottom);
	};
	same(expected.title, actual.title);
	same(expected.systemMenu, actual.systemMenu);
	same(expected.menu, actual.menu);
	same(expected.captionText, actual.captionText);
	same(expected.layoutButton, actual.layoutButton);
	same(expected.primarySidebarButton, actual.primarySidebarButton);
	same(expected.bottomPanelButton, actual.bottomPanelButton);
	same(expected.secondarySidebarButton, actual.secondarySidebarButton);
	same(expected.accountButton, actual.accountButton);
	same(expected.manageButton, actual.manageButton);
	same(expected.minimizeButton, actual.minimizeButton);
	same(expected.maximizeButton, actual.maximizeButton);
	same(expected.closeButton, actual.closeButton);
}

} // namespace

TEST(CustomFrameUpdateControl, LeavesEveryOtherRectangleUntouchedWhileTheStateIsNotActionable)
{
	// The indicator exists only for `available for download` / `downloaded` / `ready`.
	// In all nine other states the composition root passes width zero, and zero must be
	// indistinguishable from a build that never had an indicator at all.
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		const auto withoutIndicator = CalculateCustomFrameLayout(1200, dpi, 430);
		const auto hidden = CalculateCustomFrameLayout(1200, dpi, 430, 0);
		ExpectSameFrameExceptUpdateIndicator(withoutIndicator, hidden);
		EXPECT_TRUE(::IsRectEmpty(&hidden.updateButton));
		// A degenerate rectangle at the current offset would still hit-test as absent, but
		// it would also paint and expose an accessible node; the layout skips it outright.
		EXPECT_EQ(0, hidden.updateButton.left);
		EXPECT_EQ(0, hidden.updateButton.right);

		// A negative measurement is clamped to hidden rather than shifting controls right.
		const auto negative = CalculateCustomFrameLayout(1200, dpi, 430, -40);
		ExpectSameFrameExceptUpdateIndicator(withoutIndicator, negative);
		EXPECT_TRUE(::IsRectEmpty(&negative.updateButton));
	}
}

TEST(CustomFrameUpdateControl, PlacesTheLabelledIndicatorBeforeTheLayoutControls)
{
	constexpr int kIndicatorWidth = 56;
	const auto hidden = CalculateCustomFrameLayout(1200, 96, 430, 0);
	const auto shown = CalculateCustomFrameLayout(1200, 96, 430, kIndicatorWidth);

	// VS Code renders `MenuId.TitleBarUpdate` in its own toolbar before the right-aligned
	// action toolbar (microsoft/vscode 84ed7dda5, #330726), so the indicator leads the run.
	EXPECT_FALSE(::IsRectEmpty(&shown.updateButton));
	EXPECT_EQ(kIndicatorWidth, shown.updateButton.right - shown.updateButton.left);
	EXPECT_EQ(shown.title.bottom, shown.updateButton.bottom);
	EXPECT_EQ(shown.updateButton.right, shown.layoutButton.left);
	EXPECT_EQ(shown.secondarySidebarButton.right, shown.minimizeButton.left);
	EXPECT_TRUE(::IsRectEmpty(&shown.accountButton));
	EXPECT_TRUE(::IsRectEmpty(&shown.manageButton));

	// The run is right-aligned against the native caption buttons. Showing the indicator
	// moves no other control: it takes caption space to the left of the fixed run.
	EXPECT_EQ(hidden.minimizeButton.left, shown.minimizeButton.left);
	EXPECT_EQ(hidden.layoutButton.left, shown.layoutButton.left);
	EXPECT_EQ(hidden.primarySidebarButton.left, shown.primarySidebarButton.left);
	EXPECT_EQ(hidden.bottomPanelButton.left, shown.bottomPanelButton.left);
	EXPECT_EQ(hidden.secondarySidebarButton.left, shown.secondarySidebarButton.left);
	EXPECT_EQ(hidden.layoutButton.left - kIndicatorWidth, shown.updateButton.left);
	// The indicator takes its width from its label; the glyph controls keep the fixed one.
	EXPECT_EQ(ScaleCustomFrameDip(30, 96), shown.layoutButton.right - shown.layoutButton.left);
	EXPECT_LE(shown.captionText.right, shown.updateButton.left);
}

TEST(CustomFrameUpdateControl, CollapsesTheWholeRunWhenTheIndicatorNoLongerFits)
{
	// 320px shows the four glyph controls, but not once the indicator claims 56 more.
	// Partially drawing the run, or letting it overlap the system menu, is not an option.
	const auto hidden = CalculateCustomFrameLayout(320, 96, 300, 0);
	EXPECT_FALSE(::IsRectEmpty(&hidden.layoutButton));
	EXPECT_FALSE(::IsRectEmpty(&hidden.secondarySidebarButton));

	const auto shown = CalculateCustomFrameLayout(320, 96, 300, 56);
	EXPECT_TRUE(::IsRectEmpty(&shown.updateButton));
	EXPECT_TRUE(::IsRectEmpty(&shown.layoutButton));
	EXPECT_TRUE(::IsRectEmpty(&shown.secondarySidebarButton));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(shown, { 300, 16 }));

	// First width that fits the four glyph controls plus a 56px indicator:
	// system(42) + controls(4*30+56) + captionButtons(46*2+48) = 42+176+140 = 358.
	const auto fits = CalculateCustomFrameLayout(358, 96, 300, 56);
	EXPECT_FALSE(::IsRectEmpty(&fits.updateButton));
	EXPECT_EQ(ScaleCustomFrameDip(42, 96), fits.updateButton.left);
	EXPECT_EQ(ScaleCustomFrameDip(42, 96) + 56, fits.layoutButton.left);
}

TEST(CustomFrameUpdateControl, HitTestsTheIndicatorWithTheSameHalfOpenBoundsAsEveryOtherControl)
{
	const auto layout = CalculateCustomFrameLayout(1200, 96, 300, 56);
	const auto center = [](const RECT& rect) {
		return POINT{ (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2 };
	};
	EXPECT_EQ(CustomFrameControl::Update, HitTestCustomFrameControl(layout, center(layout.updateButton)));
	EXPECT_EQ(CustomFrameControl::Update, HitTestCustomFrameControl(layout, { layout.updateButton.left, 16 }));
	// The indicator leads the run: caption space to its left, the Layout control to its right.
	EXPECT_EQ(CustomFrameControl::None,
		HitTestCustomFrameControl(layout, { layout.updateButton.left - 1, 16 }));
	EXPECT_EQ(CustomFrameControl::Layout, HitTestCustomFrameControl(layout, { layout.updateButton.right, 16 }));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, center(layout.updateButton), 1200, 700, 8, false));

	// While the indicator is hidden its empty rectangle can never contain a point, so no
	// client point anywhere in the caption resolves to Update. The fixed controls do not
	// move when it hides; the x it occupied returns to the caption.
	const auto hidden = CalculateCustomFrameLayout(1200, 96, 300, 0);
	EXPECT_TRUE(::IsRectEmpty(&hidden.updateButton));
	EXPECT_EQ(CustomFrameControl::None, HitTestCustomFrameControl(hidden, { 0, 0 }));
	EXPECT_EQ(CustomFrameControl::None,
		HitTestCustomFrameControl(hidden, { (layout.updateButton.left + layout.updateButton.right) / 2, 16 }));
	for (int x = 0; x < 1200; ++x) {
		ASSERT_NE(CustomFrameControl::Update, HitTestCustomFrameControl(hidden, { x, 16 }))
			<< "x = " << x;
	}
}

TEST(CustomFrameUpdateControl, HasNoLegacyFunctionCodeBecauseItsCommandDependsOnTheUpdateState)
{
	// `update.downloadNow` / `update.install` / `update.restart` are resolved from the
	// current context snapshot by the registry, so pinning one `EFunctionCode` here would
	// be wrong in two of the three actionable states.
	EXPECT_EQ(0u, CustomFrameControlCommand(CustomFrameControl::Update));
}

TEST(CustomFrameUpdateControl, ExposesUpstreamsUpdateTitleAsItsAccessibleNameAndAutomationId)
{
	const auto layout = CalculateCustomFrameLayout(1200, 96, 300, 56);
	const auto node = CustomFrameControlAccessibilityNode(CustomFrameControl::Update, layout, true);
	EXPECT_EQ(CustomFrameControlName(CustomFrameControl::Update), node.name);
	EXPECT_EQ(L"Sakura.TitleBar.Update", node.automationId);
	EXPECT_EQ(UIA_ButtonControlTypeId, node.controlType);
	EXPECT_EQ(layout.updateButton.left, node.bounds.left);
	EXPECT_EQ(layout.updateButton.right, node.bounds.right);
	EXPECT_TRUE(node.enabled);
	EXPECT_TRUE(node.focused);
	EXPECT_TRUE(node.invoke);

	const auto hidden = CalculateCustomFrameLayout(1200, 96, 300, 0);
	const auto hiddenNode = CustomFrameControlAccessibilityNode(CustomFrameControl::Update, hidden, false);
	EXPECT_EQ(hiddenNode.bounds.left, hiddenNode.bounds.right);
	EXPECT_EQ(hiddenNode.bounds.top, hiddenNode.bounds.bottom);
}

TEST(CustomFrameUpdateControl, FallsBackToAMinimumButtonWidthWhenTheCaptionFontCannotBeMeasured)
{
	// A zero width here would mean "hidden", which is a different fact from "unmeasurable".
	// The fallback covers the button itself plus the 4 DIP margin on each side that keeps
	// the painted pill clear of the caption to its left and the Layout control to its right.
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		const int expected = ScaleCustomFrameDip(56, dpi) + ScaleCustomFrameDip(4, dpi) * 2;
		EXPECT_EQ(expected, MeasureCustomFrameUpdateButtonWidth(nullptr, dpi));
		EXPECT_GT(MeasureCustomFrameUpdateButtonWidth(nullptr, dpi), ScaleCustomFrameDip(30, dpi));
	}
}

TEST(CustomFrameUpdateControl, PaintsAnInsetButtonRatherThanAFullHeightCaptionCell)
{
	// VS Code draws the actionable indicator as a button sitting on the title bar. The
	// action rectangle still spans the full caption height for hit-testing, so the painted
	// pill has to be strictly inside it on every edge.
	for (const UINT dpi : { 96u, 120u, 144u, 192u }) {
		const auto layout = CalculateCustomFrameLayout(
			1200, dpi, 430, MeasureCustomFrameUpdateButtonWidth(nullptr, dpi));
		ASSERT_FALSE(::IsRectEmpty(&layout.updateButton));
		const RECT pill = CustomFrameUpdateIndicatorPillRect(layout.updateButton, dpi);
		ASSERT_FALSE(::IsRectEmpty(&pill));

		const int margin = ScaleCustomFrameDip(4, dpi);
		EXPECT_EQ(layout.updateButton.left + margin, pill.left);
		EXPECT_EQ(layout.updateButton.right - margin, pill.right);
		EXPECT_EQ(ScaleCustomFrameDip(22, dpi), pill.bottom - pill.top);
		EXPECT_GT(pill.top, layout.updateButton.top);
		EXPECT_LT(pill.bottom, layout.updateButton.bottom);
		// Centred vertically: the space above and below the pill differs by at most the
		// odd pixel an integral title height cannot split.
		const int above = pill.top - layout.updateButton.top;
		const int below = layout.updateButton.bottom - pill.bottom;
		EXPECT_LE(std::abs(above - below), 1);
	}
}

TEST(CustomFrameUpdateControl, HasNoPillWithoutAnActionRectangle)
{
	// The hidden state must not produce a paintable pill out of an empty rectangle, and a
	// title bar too short for the button keeps its full height instead of collapsing.
	const RECT hidden = CustomFrameUpdateIndicatorPillRect(RECT{}, 96);
	const RECT degenerate = CustomFrameUpdateIndicatorPillRect(RECT{ 40, 0, 40, 34 }, 96);
	EXPECT_TRUE(::IsRectEmpty(&hidden));
	EXPECT_TRUE(::IsRectEmpty(&degenerate));

	const RECT shortBar = CustomFrameUpdateIndicatorPillRect(RECT{ 100, 0, 164, 12 }, 96);
	EXPECT_EQ(0, shortBar.top);
	EXPECT_EQ(12, shortBar.bottom);
	EXPECT_EQ(104, shortBar.left);
	EXPECT_EQ(160, shortBar.right);
}

TEST(CustomFrame, ReturnsSnapCompatibleCaptionButtonHits)
{
	const auto layout = CalculateCustomFrameLayout(1000, 96, 400);
	const auto center = [](const RECT& rect) {
		return POINT{ (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2 };
	};
	EXPECT_EQ(HTMINBUTTON, HitTestCustomFrame(layout, center(layout.minimizeButton), 1000, 700, 8, false));
	EXPECT_EQ(HTMAXBUTTON, HitTestCustomFrame(layout, center(layout.maximizeButton), 1000, 700, 8, false));
	EXPECT_EQ(HTCLOSE, HitTestCustomFrame(layout, center(layout.closeButton), 1000, 700, 8, false));
	EXPECT_EQ(HTSYSMENU, HitTestCustomFrame(layout, center(layout.systemMenu), 1000, 700, 8, false));
}

TEST(CustomFrame, PreservesCornerAndEdgeResizeHits)
{
	const auto layout = CalculateCustomFrameLayout(1000, 96, 300);
	// The top band is inside the client, because the client was extended over the
	// caption. Both top corners reach inside with it.
	EXPECT_EQ(HTTOPLEFT, HitTestCustomFrame(layout, { 1, 1 }, 1000, 700, 8, false));
	EXPECT_EQ(HTTOPRIGHT, HitTestCustomFrame(layout, { 998, 1 }, 1000, 700, 8, false));
	EXPECT_EQ(HTTOP, HitTestCustomFrame(layout, { 500, 1 }, 1000, 700, 8, false));
	// The left, right, and bottom bands live in the surviving system frame, which is
	// outside the client and therefore arrives as negative or past-the-edge points.
	EXPECT_EQ(HTLEFT, HitTestCustomFrame(layout, { -1, 300 }, 1000, 700, 8, false));
	EXPECT_EQ(HTRIGHT, HitTestCustomFrame(layout, { 1001, 300 }, 1000, 700, 8, false));
	EXPECT_EQ(HTBOTTOM, HitTestCustomFrame(layout, { 500, 701 }, 1000, 700, 8, false));
	EXPECT_EQ(HTTOP, HitTestCustomFrame(layout, { 500, -1 }, 1000, 700, 8, false));
	EXPECT_EQ(HTTOPLEFT, HitTestCustomFrame(layout, { -1, -1 }, 1000, 700, 8, false));
	EXPECT_EQ(HTBOTTOMLEFT, HitTestCustomFrame(layout, { 1, 701 }, 1000, 700, 8, false));
	EXPECT_EQ(HTBOTTOMRIGHT, HitTestCustomFrame(layout, { 998, 701 }, 1000, 700, 8, false));
	EXPECT_EQ(HTBOTTOMRIGHT, HitTestCustomFrame(layout, { 1001, 701 }, 1000, 700, 8, false));
}

TEST(CustomFrame, LeavesTheOutermostClientPixelsOfTheSystemFrameEdgesClickable)
{
	// VS Code resizes from the frame outside its visible border, not from a band eaten
	// out of the Activity Bar, the editor, or the status bar. Every point here is
	// inside the client and must stay client, however close to the edge it sits.
	const auto layout = CalculateCustomFrameLayout(1000, 96, 300);
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, { 0, 300 }, 1000, 700, 8, false));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, { 999, 300 }, 1000, 700, 8, false));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, { 500, 699 }, 1000, 700, 8, false));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, { 0, 699 }, 1000, 700, 8, false));
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, { 999, 699 }, 1000, 700, 8, false));
}

TEST(CustomFrame, ExtendsTheClientOverTheCaptionAndKeepsTheSystemFrame)
{
	// Window rectangle 100,100,1100,900 with the system frame applied: 8px of frame on
	// the left, right, and bottom, and the caption removed from the top.
	const RECT systemFrameClient{ 108, 140, 1092, 892 };
	const RECT client = CalculateCustomFrameClientRect(systemFrameClient, 100, false, 8);
	EXPECT_EQ(100, client.top);
	// The remaining edges must stay with the system frame; DWM paints the window
	// border and rounds the corners inside exactly that region.
	EXPECT_EQ(108, client.left);
	EXPECT_EQ(1092, client.right);
	EXPECT_EQ(892, client.bottom);
}

TEST(CustomFrame, GivesTheResizeHandleBackToTheMaximizedClientTop)
{
	// A maximized window sits one resize handle outside the work area on every edge.
	const RECT systemFrameClient{ 0, 40, 2560, 1032 };
	const RECT client = CalculateCustomFrameClientRect(systemFrameClient, -8, true, 8);
	EXPECT_EQ(0, client.top);
	EXPECT_EQ(0, client.left);
	EXPECT_EQ(2560, client.right);
	EXPECT_EQ(1032, client.bottom);
}

TEST(CustomFrame, NeverExtendsTheClientTopPastItsBottom)
{
	// A window shorter than its own resize handle: the maximized adjustment would
	// otherwise push the extended top below the client's bottom edge.
	const RECT systemFrameClient{ 0, 20, 100, 22 };
	const RECT client = CalculateCustomFrameClientRect(systemFrameClient, 18, true, 8);
	EXPECT_EQ(22, client.top);
	EXPECT_EQ(22, client.bottom);
}

TEST(CustomFrame, OverlaysOnlyTheOneResizeEdgeThatLiesInsideTheClient)
{
	// The client is extended over the caption alone, so the top band is the only one a
	// child control could take the initial press away from. The other three bands are
	// in the system frame outside the client, where no child window exists.
	const auto bounds = CalculateCustomFrameResizeOverlayBounds(1000, 700, 8, false);
	const RECT& top = bounds[static_cast<size_t>(CustomFrameResizeEdge::Top)];
	EXPECT_EQ(0, top.left);
	EXPECT_EQ(0, top.top);
	EXPECT_EQ(1000, top.right);
	EXPECT_EQ(8, top.bottom);
	EXPECT_EQ(static_cast<size_t>(1), bounds.size());

	const auto maximized = CalculateCustomFrameResizeOverlayBounds(1000, 700, 8, true);
	for (const RECT& rect : maximized) EXPECT_TRUE(::IsRectEmpty(&rect));
}

TEST(CustomFrame, ClampsResizeOverlaysForTinyWindows)
{
	const auto bounds = CalculateCustomFrameResizeOverlayBounds(6, 4, 8, false);
	const RECT& top = bounds[static_cast<size_t>(CustomFrameResizeEdge::Top)];
	EXPECT_EQ(0, top.left);
	EXPECT_EQ(0, top.top);
	EXPECT_EQ(6, top.right);
	EXPECT_EQ(4, top.bottom);
}

TEST(CustomFrame, MaximizedWindowDisablesResizeBorderButKeepsSnapButton)
{
	const auto layout = CalculateCustomFrameLayout(1000, 96, 300);
	const POINT captionPoint{ layout.captionText.left + 4, layout.captionText.top + 16 };
	EXPECT_EQ(HTCAPTION, HitTestCustomFrame(layout, captionPoint, 1000, 700, 8, true));
	const POINT maximizeCenter{
		(layout.maximizeButton.left + layout.maximizeButton.right) / 2,
		(layout.maximizeButton.top + layout.maximizeButton.bottom) / 2,
	};
	EXPECT_EQ(HTMAXBUTTON, HitTestCustomFrame(layout, maximizeCenter, 1000, 700, 8, true));
}

TEST(CustomFrame, MenuIsClientOwnedAndRemainingTitleDrags)
{
	const auto layout = CalculateCustomFrameLayout(1000, 96, 360);
	const POINT menuPoint{ layout.menu.left + 4, layout.menu.top + 16 };
	const POINT captionPoint{ layout.captionText.left + 4, layout.captionText.top + 16 };
	EXPECT_EQ(HTCLIENT, HitTestCustomFrame(layout, menuPoint, 1000, 700, 8, false));
	EXPECT_EQ(HTCAPTION, HitTestCustomFrame(layout, captionPoint, 1000, 700, 8, false));
}

TEST(CustomFrame, PrefersProcessedDwmTargetsButKeepsExtendedClientGeometry)
{
	EXPECT_TRUE(ShouldPreferDwmNonClientResult(WM_NCHITTEST, HTMAXBUTTON));
	EXPECT_FALSE(ShouldPreferDwmNonClientResult(WM_NCHITTEST, HTCLIENT));
	EXPECT_FALSE(ShouldPreferDwmNonClientResult(WM_NCHITTEST, HTNOWHERE));
	EXPECT_TRUE(ShouldPreferDwmNonClientResult(WM_NCLBUTTONDBLCLK, 0));
	EXPECT_TRUE(ShouldPreferDwmNonClientResult(WM_NCRBUTTONUP, 0));
	EXPECT_FALSE(ShouldPreferDwmNonClientResult(WM_SYSCOMMAND, 0));
}

TEST(CustomFrame, MapsCaptionButtonsToStandardWindowCommands)
{
	EXPECT_EQ(SC_MINIMIZE, CaptionButtonSystemCommand(HTMINBUTTON, false));
	EXPECT_EQ(SC_MAXIMIZE, CaptionButtonSystemCommand(HTMAXBUTTON, false));
	EXPECT_EQ(SC_RESTORE, CaptionButtonSystemCommand(HTMAXBUTTON, true));
	EXPECT_EQ(SC_CLOSE, CaptionButtonSystemCommand(HTCLOSE, false));
	EXPECT_EQ(0u, CaptionButtonSystemCommand(HTCAPTION, false));
}
