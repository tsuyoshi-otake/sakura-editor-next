#include "pch.h"

#include "workbench/activity/CActivityBar.h"

#include <utility>

namespace workbench::activity {
namespace {

TEST(ActivityBarClickBehavior, OnlyDefaultVerticalPlacementTogglesThePrimarySideBar)
{
	EXPECT_EQ(EActivityBarActiveIconClickBehavior::TogglePrimarySideBar,
		ResolveActivityBarActiveIconClickBehavior(ActivityBarLocation::Default));
	EXPECT_EQ(EActivityBarActiveIconClickBehavior::FocusActiveView,
		ResolveActivityBarActiveIconClickBehavior(ActivityBarLocation::Top));
	EXPECT_EQ(EActivityBarActiveIconClickBehavior::FocusActiveView,
		ResolveActivityBarActiveIconClickBehavior(ActivityBarLocation::Bottom));
	EXPECT_EQ(EActivityBarActiveIconClickBehavior::TogglePrimarySideBar,
		ResolveActivityBarActiveIconClickBehavior(static_cast<ActivityBarLocation>(255)));
}

ActivityBarEntry ViewContainer(std::string id)
{
	return { std::move(id), L"View", L"files" };
}

ActivityBarEntry GlobalAction(std::string id)
{
	return { std::move(id), L"Global", L"settings-gear", ActivityBarEntryKind::GlobalAction };
}

TEST(ActivityBarModel, ReprojectionResolvesAvailabilityAndActionKindByIdentity)
{
	ActivityBarModel model;
	model.SetViewport(240, 35, ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("one"), ViewContainer("two") });
	model.SetSelectedItem("one");
	model.SetFocusedItem("two");
	model.SetHoveredItem("two");
	model.SetPressedItem("two");
	const auto before = model.GetButton(1);
	model.SetItemVisible("two", false);
	EXPECT_TRUE(before.visible);
	EXPECT_TRUE(before.focused);
	EXPECT_TRUE(before.pressed);
	EXPECT_TRUE(before.hovered);
	EXPECT_FALSE(model.Entries()[1].Visible());
	EXPECT_FALSE(model.GetButton(1).visible);
	EXPECT_TRUE(model.GetFocusedItem().empty());
	model.SetEntries({ ViewContainer("two"), GlobalAction("one") });
	EXPECT_TRUE(model.GetSelectedItem().empty());
	EXPECT_TRUE(model.GetButton(1).IsGlobalAction());
	EXPECT_FALSE(model.GetButton(1).selected);
	EXPECT_FALSE(model.GetButton(0).pressed);
	EXPECT_FALSE(model.GetButton(0).hovered);
	EXPECT_EQ("two", model.HitTest(model.GetOuterInsetPixels(), 10));
}

TEST(ActivityBarModel, VerticalAndHorizontalLayoutShareTheSameViewportDefaults)
{
	ActivityBarModel model;
	model.SetEntries({ ViewContainer("one") });
	model.SetViewport(140, 100, ActivityBarOrientation::Horizontal, 0);
	const auto horizontal = model.GetButton(0);
	model.SetViewport(140, 100, ActivityBarOrientation::Vertical);
	EXPECT_NE(horizontal.bounds, model.GetButton(0).bounds);
	model.SetViewport(140, 100, ActivityBarOrientation::Horizontal);
	EXPECT_EQ(horizontal, model.GetButton(0));
}

TEST(ActivityBarModel, VerticalLayoutPinsGlobalActionsToTheBottom)
{
	ActivityBarModel model;
	model.SetEntries({ ViewContainer("one"), ViewContainer("two"), GlobalAction("accounts"), GlobalAction("manage") });
	model.SetViewport(100, 200, 96);

	EXPECT_EQ((ActivityBarRect{ 0, 0, 42, 42 }), model.GetButton(0).bounds);
	EXPECT_EQ((ActivityBarRect{ 0, 42, 42, 84 }), model.GetButton(1).bounds);
	EXPECT_EQ((ActivityBarRect{ 0, 116, 42, 158 }), model.GetButton(2).bounds);
	EXPECT_EQ((ActivityBarRect{ 0, 158, 42, 200 }), model.GetButton(3).bounds);
	EXPECT_EQ("accounts", model.HitTest(20, 120));
}

TEST(ActivityBarModel, HorizontalLayoutUsesNormalOrderForGlobalActions)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("one"), ViewContainer("two"), GlobalAction("accounts") });
	model.SetViewport(200, 50, 96);

	EXPECT_EQ((ActivityBarRect{ 4, 0, 30, 35 }), model.GetButton(0).bounds);
	EXPECT_EQ((ActivityBarRect{ 30, 0, 56, 35 }), model.GetButton(1).bounds);
	EXPECT_EQ((ActivityBarRect{ 56, 0, 82, 35 }), model.GetButton(2).bounds);
	EXPECT_EQ("accounts", model.HitTest(60, 20));
	EXPECT_EQ(ActivityBarOrientation::Horizontal, model.GetOrientation());
	EXPECT_EQ(16, model.GetIconSizePixels());
	EXPECT_EQ(26, model.GetItemFootprintPixels());
	EXPECT_EQ(4, model.GetOuterInsetPixels());
	EXPECT_EQ(35, model.GetPreferredHeightPixels());
}

TEST(ActivityBarModel, SourceControlBadgeUsesThePublishedCountAndVSCodeNumberFormat)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	constexpr auto id = "workbench.view.scm";
	model.SetViewContainerBadge(id, ActivityBarNumberBadge{ 1 });
	model.SetEntries({ ViewContainer(id), ViewContainer("other") });
	model.SetViewport(260, 35, 96);
	ASSERT_TRUE(model.GetButton(0).badge);
	EXPECT_EQ(L"1", FormatActivityBarBadge(model.GetButton(0).badge->Number()));
	EXPECT_FALSE(model.GetButton(1).badge);
	EXPECT_EQ(L"99", FormatActivityBarBadge(99));
	EXPECT_EQ(L"100", FormatActivityBarBadge(100));
	EXPECT_EQ(L"999", FormatActivityBarBadge(999));
	EXPECT_EQ(L"1K", FormatActivityBarBadge(1000));
	EXPECT_EQ(L"1K+", FormatActivityBarBadge(1001));
	EXPECT_EQ(L"12K", FormatActivityBarBadge(12000));
	EXPECT_EQ(L"12K+", FormatActivityBarBadge(12345));
	model.SetViewContainerBadge(id, ActivityBarNumberBadge{ 0 });
	EXPECT_FALSE(model.GetButton(0).badge);
	EXPECT_TRUE(FormatActivityBarBadge(0).empty());
}

TEST(ActivityBarModel, HorizontalCompactGeometryScalesAtSupportedDpis)
{
	struct Expectation {
		const unsigned int dpi;
		const int inset;
		const int item;
		const int height;
		const int icon;
	};
	for (const auto expected : {
		Expectation{ 96, 4, 26, 35, 16 },
		Expectation{ 144, 6, 39, 53, 24 },
		Expectation{ 192, 8, 52, 70, 32 },
	}) {
		ActivityBarModel model(ActivityBarOrientation::Horizontal);
		model.SetEntries({ ViewContainer("one"), ViewContainer("two") });
		model.SetViewport(400, 100, expected.dpi);

		EXPECT_EQ((ActivityBarRect{ expected.inset, 0,
			expected.inset + expected.item, expected.height }), model.GetButton(0).bounds);
		EXPECT_EQ((ActivityBarRect{ expected.inset + expected.item, 0,
			expected.inset + 2 * expected.item, expected.height }), model.GetButton(1).bounds);
		EXPECT_EQ(expected.icon, model.GetIconSizePixels());
		EXPECT_EQ(expected.item, model.GetItemFootprintPixels());
		EXPECT_EQ(expected.inset, model.GetOuterInsetPixels());
		EXPECT_EQ(expected.height, model.GetPreferredHeightPixels());
	}
}

TEST(ActivityBarModel, CompactOverflowKeepsTheSelectedContainerAndRestoresTheOriginalOrder)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("a"), ViewContainer("b"), ViewContainer("c"), ViewContainer("d"),
		ViewContainer("e"), ViewContainer("f"), ViewContainer("g"), ViewContainer("last") });
	model.SetSelectedItem("last");
	for (const unsigned int dpi : { 96U, 120U, 144U, 192U }) {
		model.SetViewport(800, 70, dpi);
		const int inset = model.GetOuterInsetPixels(), slot = model.GetItemFootprintPixels();
		const int full = 2 * inset + 8 * slot;
		model.SetViewport(full, 70, dpi);
		EXPECT_EQ("last", model.FocusEdge(-1));
		EXPECT_EQ(8u, model.GetButtonCount());
		for (int slots : { 7, 6, 2, 1 }) {
			model.SetViewport(2 * inset + (slots + 1) * slot - 1, 70, dpi);
			EXPECT_EQ("additionalComposites.action", model.HitTest(inset + (slots - 1) * slot, 10));
			EXPECT_EQ("additionalComposites.action", model.FocusEdge(-1));
			EXPECT_EQ("additionalComposites.action", model.InvokeFocused());
			EXPECT_FALSE(model.IsDraggable(model.GetFocusedItem()));
			EXPECT_EQ("last", model.GetSelectedItem());
			if (slots > 1) {
				EXPECT_EQ(slot, model.GetButton(7).bounds.Width());
				EXPECT_EQ("last", model.HitTest(inset + (slots - 2) * slot, 10));
				EXPECT_EQ("last", model.MoveFocus(-1));
				EXPECT_EQ("additionalComposites.action", model.MoveFocus(1));
			} else {
				EXPECT_EQ(0, model.GetButton(7).bounds.Width());
			}
		}
		model.SetViewport(full, 70, dpi);
		EXPECT_EQ("last", model.GetFocusedItem());
		for (int i = 0; i < 8; ++i) EXPECT_EQ(model.IdAt(i), model.HitTest(inset + slot * i, 10));
	}
}

TEST(ActivityBarModel, OverflowPreservesLogicalDropGapsBesideThePromotedContainer)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("a"), ViewContainer("b"), ViewContainer("c"), ViewContainer("d"),
		ViewContainer("e"), ViewContainer("f"), ViewContainer("g"), ViewContainer("last") });
	model.SetViewport(180, 35, 96);
	model.SetSelectedItem("last");
	EXPECT_EQ(7U, model.ContainerInsertionIndexAt(110, 10));
	EXPECT_EQ(8U, model.ContainerInsertionIndexAt(130, 10));
	EXPECT_EQ((ActivityBarRect{ 107, 6, 109, 29 }), model.ContainerInsertionMarker(7));
	EXPECT_EQ((ActivityBarRect{ 133, 6, 135, 29 }), model.ContainerInsertionMarker(8));
	EXPECT_FALSE(model.ContainerInsertionMarker(6).has_value());
	EXPECT_FALSE(model.ContainerInsertionIndexAt(140, 10).has_value());
	model.SetItemVisible("e", false);
	EXPECT_EQ(6U, model.ContainerInsertionIndexAt(110, 10));
	model.SetEnabled("last", false);
	EXPECT_EQ("f", model.HitTest(110, 10));
	model.SetEntries({});
	EXPECT_EQ(0U, model.ContainerInsertionIndexAt(110, 10));
}

TEST(ActivityBarModel, CallbackSurvivesSelfReplacementAndRejectsRecursiveInvocation)
{
	CActivityBar bar;
	bar.SetEntries({ ViewContainer("one") });
	bar.Layout({ 0, 0, 50, 200 }, 96);
	int firstCalls = 0;
	int secondCalls = 0;
	bar.SetToggleRequestCallback([&](std::string_view id) {
		++firstCalls;
		if (firstCalls != 1) return;
		EXPECT_FALSE(bar.Invoke(id));
		bar.SetToggleRequestCallback([&](std::string_view next) {
			++secondCalls;
			EXPECT_EQ("two", next);
		});
		bar.SetEntries({ ViewContainer("two") });
		EXPECT_EQ("one", id);
		throw 29;
	});
	EXPECT_FALSE(bar.Invoke("one"));
	EXPECT_EQ(1, firstCalls);
	EXPECT_EQ(0, secondCalls);
	EXPECT_FALSE(bar.Invoke("one"));
	EXPECT_TRUE(bar.Invoke("two"));
	EXPECT_EQ(1, secondCalls);
	bar.Destroy();
	EXPECT_FALSE(bar.Invoke("two"));
	EXPECT_EQ(1, secondCalls);
}

TEST(ActivityBarModel, ToggleKeepsItsStateAndReleasesTheRegistrationAfterAThrow)
{
	CActivityBar bar;
	bar.SetEntries({ ViewContainer("one") });
	bar.Layout({ 0, 0, 50, 200 }, 96);
	class ThrowOnce final {
	public:
		explicit ThrowOnce(int& observed) : m_observed(observed) {}
		void operator()(std::string_view)
		{
			m_observed = ++m_calls;
			if (m_calls == 1) throw 41;
		}
	private:
		int& m_observed;
		int m_calls = 0;
	};
	int observed = 0;
	bar.SetToggleRequestCallback(ThrowOnce(observed));
	EXPECT_FALSE(bar.Invoke("one"));
	EXPECT_EQ(1, observed);
	EXPECT_TRUE(bar.Invoke("one"));
	EXPECT_EQ(2, observed);
}

TEST(ActivityBarModel, AutomationExposesOnlyDisplayedButtonsAndTheOverflowAction)
{
	CActivityBar bar;
	bar.SetLocation(ActivityBarLocation::Top);
	bar.SetEntries({ ViewContainer("one"), ViewContainer("two"), ViewContainer("three"), ViewContainer("last") });
	bar.Layout({ 0, 0, 86, 35 }, 96);
	bar.SetSelectedItem("last");
	auto& host = static_cast<accessibility::ICustomUiAutomationHost&>(bar);
	ASSERT_EQ(3, host.AccessibilityChildCount(-1));
	EXPECT_EQ(3, host.AccessibilityChildAt(-1, 1));
	EXPECT_EQ(-2, host.AccessibilityParent(1));
	EXPECT_FALSE(host.AccessibilityInvoke(1));
	EXPECT_EQ(L"Sakura.ActivityBar.additionalComposites.action",
		host.AccessibilityNode(host.AccessibilityChildAt(-1, 2)).automationId);
	bar.Layout({ 0, 0, 112, 35 }, 96);
	EXPECT_EQ(4, host.AccessibilityChildCount(-1));
	EXPECT_EQ(1, host.AccessibilityChildAt(-1, 1));
	EXPECT_EQ(-2, host.AccessibilityParent(4));
}

TEST(ActivityBarModel, SwitchingOrientationRestoresVerticalMetricsAndReflows)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("one"), ViewContainer("two") });
	model.SetViewport(200, 200, 96);
	model.SetOrientation(ActivityBarOrientation::Vertical);

	EXPECT_EQ((ActivityBarRect{ 0, 0, 42, 42 }), model.GetButton(0).bounds);
	EXPECT_EQ((ActivityBarRect{ 0, 42, 42, 84 }), model.GetButton(1).bounds);
	EXPECT_EQ(20, model.GetIconSizePixels());
	EXPECT_EQ(42, model.GetItemFootprintPixels());
	EXPECT_EQ(0, model.GetOuterInsetPixels());
	EXPECT_EQ(42, model.GetPreferredWidthPixels());
}

TEST(ActivityBarModel, KeyboardFocusDirectionIsIndependentOfOrientation)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("one"), ViewContainer("two"), ViewContainer("three") });
	model.SetViewport(200, 50, 96);

	EXPECT_EQ("one", model.MoveFocus(1));
	EXPECT_EQ("two", model.MoveFocus(1));
	EXPECT_EQ("one", model.MoveFocus(-1));
	EXPECT_EQ("three", model.MoveFocus(-1));
	EXPECT_EQ("three", model.FocusEdge(-1));
	EXPECT_EQ("one", model.FocusEdge(1));
}

TEST(ActivityBarModel, VerticalDropGapsExcludePinnedGlobalActions)
{
	ActivityBarModel model;
	model.SetEntries({ ViewContainer("one"), ViewContainer("two"), GlobalAction("accounts") });
	model.SetViewport(42, 200, 96);

	EXPECT_EQ(0U, model.ContainerInsertionIndexAt(20, 0));
	EXPECT_EQ(1U, model.ContainerInsertionIndexAt(20, 21));
	EXPECT_EQ(1U, model.ContainerInsertionIndexAt(20, 42));
	EXPECT_EQ(2U, model.ContainerInsertionIndexAt(20, 180));
	EXPECT_FALSE(model.ContainerInsertionIndexAt(-1, 20).has_value());
	EXPECT_FALSE(model.ContainerInsertionIndexAt(20, 200).has_value());
	EXPECT_EQ((ActivityBarRect{ 6, 41, 36, 43 }), model.ContainerInsertionMarker(1));
}

TEST(ActivityBarModel, HorizontalDropGapsUseTheCompactContainerAxis)
{
	ActivityBarModel model(ActivityBarOrientation::Horizontal);
	model.SetEntries({ ViewContainer("one"), ViewContainer("two"), GlobalAction("accounts") });
	model.SetViewport(120, 35, 96);

	EXPECT_EQ(0U, model.ContainerInsertionIndexAt(4, 20));
	EXPECT_EQ(1U, model.ContainerInsertionIndexAt(17, 20));
	EXPECT_EQ(2U, model.ContainerInsertionIndexAt(70, 20));
	EXPECT_EQ((ActivityBarRect{ 29, 6, 31, 29 }), model.ContainerInsertionMarker(1));
}

TEST(ActivityBarDrag, NativeMouseGesturePublishesAContainerGapWithoutInvokingTheEntry)
{
	const auto parent = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		100, 100, 100, 200, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, parent);
	int invokeCount = 0;
	POINT dropPoint{};
	{
		std::string draggedContainer;
		CActivityBar bar([&invokeCount](std::string_view) { ++invokeCount; });
		bar.SetContainerDragCallback([&](const std::string_view containerId, const POINT point) {
			draggedContainer = containerId;
			dropPoint = point;
		});
		ASSERT_TRUE(bar.Create(parent, ::GetModuleHandleW(nullptr)));
		bar.SetEntries({ ViewContainer("one"), ViewContainer("two"), GlobalAction("accounts") });
		bar.Layout({ 0, 0, 42, 160 }, 96);

		(void)::SendMessageW(bar.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(21, 21));
		(void)::SendMessageW(bar.GetHwnd(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(21, 84));
		(void)::SendMessageW(bar.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(21, 84));

		EXPECT_EQ("one", draggedContainer);
		EXPECT_EQ(0, invokeCount);
		ASSERT_TRUE(bar.ContainerInsertionIndexAtScreenPoint(dropPoint).has_value());
		EXPECT_EQ(2U, *bar.ContainerInsertionIndexAtScreenPoint(dropPoint));
	}
	EXPECT_TRUE(::DestroyWindow(parent));
}

} // namespace
} // namespace workbench::activity
