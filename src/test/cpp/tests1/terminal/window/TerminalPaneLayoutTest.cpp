#include "pch.h"
#include "terminal/presentation/TerminalPaneLayout.h"

#include <array>
#include <span>
#include <vector>

namespace {

TEST(TerminalPaneLayout, SupportsThreeOrMorePanesWithWeightedAllocation)
{
	const std::array weights{ 1, 2, 1, 2 };
	const auto result = terminal::CalculateTerminalPaneLayout({ { 0, 0, 1000, 400 }, 96, 4, weights, false });
	ASSERT_EQ(4u, result.Panes().size());
	ASSERT_EQ(3u, result.PaneDividers().size());
	EXPECT_EQ(nullptr, result.DragTarget(0));
	EXPECT_EQ(terminal::TerminalPaneOrientation::Horizontal, result.Orientation());
	EXPECT_EQ(1000, result.PanesBounds().right);
	EXPECT_EQ(0, result.Panes().front().left);
	EXPECT_EQ(1000, result.Panes().back().right);
	for (std::size_t i = 1; i < result.Panes().size(); ++i) EXPECT_LE(result.Panes()[i - 1].right, result.Panes()[i].left);
	for (const auto& pane : result.Panes()) EXPECT_GE(pane.right - pane.left, 80);
	EXPECT_GT(result.Panes()[1].right - result.Panes()[1].left, result.Panes()[0].right - result.Panes()[0].left);
	EXPECT_GT(result.Panes()[3].right - result.Panes()[3].left, result.Panes()[2].right - result.Panes()[2].left);
}

TEST(TerminalPaneLayout, StacksPanesVerticallyWithoutPaneCountCap)
{
	const std::array weights{ 1, 1, 1, 1, 1 };
	const auto result = terminal::CalculateTerminalPaneLayout({
		{ 0, 0, 500, 500 }, 96, 5, weights, false, terminal::TerminalPaneOrientation::Vertical });
	ASSERT_EQ(5u, result.Panes().size());
	ASSERT_EQ(4u, result.PaneDividers().size());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, result.Orientation());
	EXPECT_EQ(0, result.Panes().front().top);
	EXPECT_EQ(500, result.Panes().back().bottom);
	for (std::size_t i = 1; i < result.Panes().size(); ++i) {
		EXPECT_LE(result.Panes()[i - 1].bottom, result.Panes()[i].top);
		EXPECT_EQ(0, result.Panes()[i].left);
		EXPECT_EQ(500, result.Panes()[i].right);
	}
	for (const auto& pane : result.Panes()) EXPECT_GE(pane.bottom - pane.top, 80);
	for (const auto& divider : result.PaneDividers()) {
		EXPECT_EQ(0, divider.bounds.left);
		EXPECT_EQ(500, divider.bounds.right);
		EXPECT_EQ(4, divider.bounds.bottom - divider.bounds.top);
	}
}

TEST(TerminalPaneLayout, PlacesTerminalListOnTheRightForVerticalPanes)
{
	const auto result = terminal::CalculateTerminalPaneLayout({
		{ 10, 20, 1010, 420 }, 96, 2, {}, true, terminal::TerminalPaneOrientation::Vertical });
	EXPECT_EQ(10, result.PanesBounds().left);
	EXPECT_EQ(889, result.PanesBounds().right);
	EXPECT_EQ(890, result.TabsBounds().left);
	EXPECT_EQ(1010, result.TabsBounds().right);
	ASSERT_EQ(2u, result.Panes().size());
	EXPECT_EQ(20, result.Panes()[0].top);
	EXPECT_EQ(result.PanesBounds().right, result.Panes()[0].right);
	EXPECT_LE(result.Panes()[0].bottom, result.Panes()[1].top);
}

TEST(TerminalPaneLayout, PlacesTerminalListOnTheRight)
{
	const auto result = terminal::CalculateTerminalPaneLayout({ { 10, 20, 1010, 420 }, 96, 2, {}, true });
	EXPECT_EQ(10, result.PanesBounds().left);
	EXPECT_EQ(889, result.PanesBounds().right);
	EXPECT_EQ(889, result.TabsDivider().left);
	EXPECT_EQ(890, result.TabsDivider().right);
	EXPECT_EQ(890, result.TabsBounds().left);
	EXPECT_EQ(1010, result.TabsBounds().right);
}

TEST(TerminalPaneLayout, PlacesTerminalListOnTheLeftWithoutOverlap)
{
	const auto result = terminal::CalculateTerminalPaneLayout({
		{ 10, 20, 1010, 420 }, 96, 2, {}, true,
		terminal::TerminalPaneOrientation::Horizontal, terminal::TerminalTabsLocation::Left });
	EXPECT_EQ(10, result.TabsBounds().left);
	EXPECT_EQ(130, result.TabsBounds().right);
	EXPECT_EQ(130, result.TabsDivider().left);
	EXPECT_EQ(131, result.TabsDivider().right);
	EXPECT_EQ(131, result.PanesBounds().left);
	EXPECT_EQ(1010, result.PanesBounds().right);
	ASSERT_EQ(2u, result.Panes().size());
	for (const auto& pane : result.Panes()) {
		EXPECT_GE(pane.left, result.PanesBounds().left);
		EXPECT_LE(pane.right, result.PanesBounds().right);
	}
}

TEST(TerminalPaneLayout, ScalesPolicyDimensionsByDpi)
{
	const auto result = terminal::CalculateTerminalPaneLayout({ { 0, 0, 1200, 300 }, 192, 1, {}, true });
	EXPECT_EQ(958, result.PanesBounds().right);
	EXPECT_EQ(958, result.TabsDivider().left);
	EXPECT_EQ(960, result.TabsDivider().right);
}

TEST(TerminalPaneLayout, OmitsListAndKeepsRectsValidWhenNarrow)
{
	const auto result = terminal::CalculateTerminalPaneLayout({ { 0, 0, 100, 50 }, 96, 8, {}, true });
	EXPECT_EQ(0, result.TabsBounds().left);
	EXPECT_EQ(0, result.TabsBounds().right);
	ASSERT_EQ(8u, result.Panes().size());
	for (const auto& pane : result.Panes()) EXPECT_LE(pane.left, pane.right);
	for (const auto& divider : result.PaneDividers()) EXPECT_LE(divider.bounds.left, divider.bounds.right);
}

TEST(TerminalPaneLayout, FallsBackToUniformForMissingOrMalformedWeights)
{
	const std::array weights{ 10, -1 };
	const auto result = terminal::CalculateTerminalPaneLayout({ { 0, 0, 400, 100 }, 96, 2, weights, false });
	ASSERT_EQ(2u, result.Panes().size());
	EXPECT_EQ(198, result.Panes()[0].right);
	EXPECT_EQ(400, result.Panes()[1].right);
}

TEST(TerminalPaneLayout, SupportsNestedOrthogonalSplits)
{
	using Node = terminal::TerminalPaneLayoutTreeNode;
	const std::vector<Node> nodes{
		Node::Split(terminal::TerminalPaneOrientation::Horizontal, { 1, 2 }, { 1, 1 }),
		Node::Leaf(1),
		Node::Split(terminal::TerminalPaneOrientation::Vertical, { 3, 4 }, { 1, 1 }),
		Node::Leaf(2), Node::Leaf(3),
	};

	const auto result = terminal::CalculateTerminalPaneTreeLayout({
		{ 0, 0, 900, 400 }, 96, std::span<const terminal::TerminalPaneLayoutTreeNode>(nodes), 0, false });
	ASSERT_EQ(3u, result.Panes().size());
	ASSERT_EQ(2u, result.PaneDividers().size());
	const auto* horizontal = result.DragTarget(0);
	const auto* vertical = result.DragTarget(1);
	ASSERT_NE(nullptr, horizontal);
	ASSERT_NE(nullptr, vertical);
	EXPECT_EQ(0u, horizontal->nodeIndex);
	EXPECT_EQ(2u, vertical->nodeIndex);
	EXPECT_EQ(0u, horizontal->childPosition);
	EXPECT_EQ(0u, vertical->childPosition);
	EXPECT_EQ(horizontal->firstPane.right, result.PaneDividers()[0].bounds.left);
	EXPECT_EQ(horizontal->secondPane.left, result.PaneDividers()[0].bounds.right);
	EXPECT_EQ(vertical->firstPane.bottom, result.PaneDividers()[1].bounds.top);
	EXPECT_EQ(vertical->secondPane.top, result.PaneDividers()[1].bounds.bottom);
	EXPECT_EQ(nullptr, result.DragTarget(2));
	EXPECT_EQ(448, result.Panes()[0].right - result.Panes()[0].left);
	EXPECT_EQ(result.Panes()[0].right, result.Panes()[1].left - 4);
	EXPECT_EQ(result.Panes()[1].left, result.Panes()[2].left);
	EXPECT_EQ(result.Panes()[1].right, result.Panes()[2].right);
	EXPECT_EQ(198, result.Panes()[1].bottom - result.Panes()[1].top);
	EXPECT_EQ(result.Panes()[1].bottom, result.Panes()[2].top - 4);
	EXPECT_EQ(result.Panes()[2].bottom, result.PanesBounds().bottom);
}

} // namespace
