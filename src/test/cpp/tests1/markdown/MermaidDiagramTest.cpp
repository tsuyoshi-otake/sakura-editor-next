/*!	@file
	@brief Tests for the Mermaid flowchart parser and layered layout

	Copyright (C) 2026, Sakura Editor NEXT

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purposes.

	This software is provided 'as-is', without any express or implied
	warranty. In no event will the authors be held liable for any damages
	arising from the use of this software.

	Permission is granted to anyone to use this software for any purpose,
	including commercial applications, and to alter it and redistribute it
	freely, subject to the following restrictions:

		1. The origin of this software must not be misrepresented;
		   you must not claim that you wrote the original software.
		   If you use this software in a product, an acknowledgment
		   in the product documentation would be appreciated but is
		   not required.

		2. Altered source versions must be plainly marked as such,
		   and must not be misrepresented as being the original software.

		3. This notice may not be removed or altered from any source
		   distribution.
*/
#include "pch.h"

#include <algorithm>
#include <gtest/gtest.h>

#include "markdown/MermaidDiagram.h"

namespace markdown::mermaid {

namespace {

//! A deterministic stand-in for GDI measurement, so layout is testable.
int FixedWidth(std::wstring_view label)
{
	return static_cast<int>(label.size()) * 8;
}

BuildOutcome Build(std::wstring_view source, Diagram* diagram)
{
	return BuildFlowchart(source, LayoutMetrics{}, BuildLimits{}, FixedWidth, diagram);
}

[[nodiscard]] const DiagramNode* FindNode(const Diagram& diagram, std::wstring_view id)
{
	const auto found = std::ranges::find(diagram.Nodes(), id, &DiagramNode::Id);
	return found == diagram.Nodes().end() ? nullptr : &*found;
}

} // namespace

TEST(MermaidDiagram, ParsesNodesShapesAndLabels)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\n"
		L"  A[Start] --> B(Round)\n"
		L"  B --> C{Choice}\n"
		L"  C --> D([Stadium])\n"
		L"  C --> E((Circle))\n"
		L"  C --> F{{Hexagon}}\n",
		&diagram));
	ASSERT_EQ(6u, diagram.Nodes().size());
	EXPECT_EQ(5u, diagram.Edges().size());
	EXPECT_EQ(L"Start", FindNode(diagram, L"A")->Label());
	EXPECT_EQ(NodeShape::Rectangle, FindNode(diagram, L"A")->Shape());
	EXPECT_EQ(NodeShape::Rounded, FindNode(diagram, L"B")->Shape());
	EXPECT_EQ(NodeShape::Rhombus, FindNode(diagram, L"C")->Shape());
	EXPECT_EQ(NodeShape::Stadium, FindNode(diagram, L"D")->Shape());
	EXPECT_EQ(NodeShape::Circle, FindNode(diagram, L"E")->Shape());
	EXPECT_EQ(NodeShape::Hexagon, FindNode(diagram, L"F")->Shape());
	// A node first mentioned bare keeps the shape a later statement gives it.
	EXPECT_EQ(L"Round", FindNode(diagram, L"B")->Label());
}

TEST(MermaidDiagram, ReadsEveryLinkForm)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"graph LR\n"
		L"A --> B\n"
		L"B --- C\n"
		L"C -.-> D\n"
		L"D -.- E\n"
		L"E ==> F\n"
		L"F === G\n",
		&diagram));
	ASSERT_EQ(6u, diagram.Edges().size());
	EXPECT_EQ(EdgeStyle::Solid, diagram.Edges()[0].Style());
	EXPECT_TRUE(diagram.Edges()[0].Arrow());
	EXPECT_EQ(EdgeStyle::Solid, diagram.Edges()[1].Style());
	EXPECT_FALSE(diagram.Edges()[1].Arrow());
	EXPECT_EQ(EdgeStyle::Dotted, diagram.Edges()[2].Style());
	EXPECT_TRUE(diagram.Edges()[2].Arrow());
	EXPECT_EQ(EdgeStyle::Dotted, diagram.Edges()[3].Style());
	EXPECT_FALSE(diagram.Edges()[3].Arrow());
	EXPECT_EQ(EdgeStyle::Thick, diagram.Edges()[4].Style());
	EXPECT_TRUE(diagram.Edges()[4].Arrow());
	EXPECT_EQ(EdgeStyle::Thick, diagram.Edges()[5].Style());
	EXPECT_FALSE(diagram.Edges()[5].Arrow());
}

TEST(MermaidDiagram, ReadsBothEdgeLabelForms)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\n"
		L"A -->|yes| B\n"
		L"A -- no --> C\n"
		L"C -. maybe .-> D\n"
		L"D == heavy ==> E\n",
		&diagram));
	ASSERT_EQ(4u, diagram.Edges().size());
	EXPECT_EQ(L"yes", diagram.Edges()[0].Label());
	EXPECT_EQ(L"no", diagram.Edges()[1].Label());
	EXPECT_EQ(L"maybe", diagram.Edges()[2].Label());
	EXPECT_EQ(L"heavy", diagram.Edges()[3].Label());
}

TEST(MermaidDiagram, ChainsNodesInOneStatement)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"graph TD\nA-->B-->C", &diagram));
	ASSERT_EQ(3u, diagram.Nodes().size());
	ASSERT_EQ(2u, diagram.Edges().size());
	EXPECT_EQ(0u, diagram.Edges()[0].From());
	EXPECT_EQ(1u, diagram.Edges()[0].To());
	EXPECT_EQ(1u, diagram.Edges()[1].From());
	EXPECT_EQ(2u, diagram.Edges()[1].To());
}

TEST(MermaidDiagram, RanksByLongestPath)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\nA --> B\nB --> C\nA --> C\n", &diagram));
	// C must sit below B, not beside it, because the longest path to it is two.
	EXPECT_LT(FindNode(diagram, L"A")->Y(), FindNode(diagram, L"B")->Y());
	EXPECT_LT(FindNode(diagram, L"B")->Y(), FindNode(diagram, L"C")->Y());
}

TEST(MermaidDiagram, MapsDirectionOntoTheFlowAxis)
{
	Diagram down;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"flowchart TD\nA --> B", &down));
	EXPECT_LT(FindNode(down, L"A")->Y(), FindNode(down, L"B")->Y());

	Diagram up;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"flowchart BT\nA --> B", &up));
	EXPECT_GT(FindNode(up, L"A")->Y(), FindNode(up, L"B")->Y());

	Diagram right;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"flowchart LR\nA --> B", &right));
	EXPECT_LT(FindNode(right, L"A")->X(), FindNode(right, L"B")->X());

	Diagram left;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"flowchart RL\nA --> B", &left));
	EXPECT_GT(FindNode(left, L"A")->X(), FindNode(left, L"B")->X());
}

TEST(MermaidDiagram, KeepsSiblingsApartAndInsideTheExtent)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\nA --> B\nA --> C\nA --> D", &diagram));
	const auto* b = FindNode(diagram, L"B");
	const auto* c = FindNode(diagram, L"C");
	const auto* d = FindNode(diagram, L"D");
	ASSERT_NE(nullptr, b);
	EXPECT_EQ(b->Y(), c->Y());
	EXPECT_EQ(c->Y(), d->Y());
	// No overlap along the rank.
	EXPECT_LE(b->X() + b->Width(), c->X());
	EXPECT_LE(c->X() + c->Width(), d->X());
	for (const auto& node : diagram.Nodes()) {
		EXPECT_GE(node.X(), 0);
		EXPECT_GE(node.Y(), 0);
		EXPECT_LE(node.X() + node.Width(), diagram.Width());
		EXPECT_LE(node.Y() + node.Height(), diagram.Height());
	}
}

TEST(MermaidDiagram, RoutesRankSpanningEdgesThroughWaypoints)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\nA --> B\nB --> C\nA --> C", &diagram));
	for (const auto& edge : diagram.Edges()) {
		ASSERT_GE(edge.Points().size(), 2u);
	}
	// The A->C edge skips a rank, so it gains a waypoint rather than cutting
	// straight through the rank B occupies.
	const auto spanning = static_cast<std::size_t>(std::ranges::count_if(diagram.Edges(),
		[](const auto& edge) { return edge.Points().size() > 2; }));
	EXPECT_EQ(1u, spanning);
}

TEST(MermaidDiagram, TerminatesOnACycle)
{
	Diagram diagram;
	EXPECT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\nA --> B\nB --> C\nC --> A", &diagram));
	EXPECT_EQ(3u, diagram.Nodes().size());
	EXPECT_EQ(3u, diagram.Edges().size());
}

TEST(MermaidDiagram, IgnoresCommentsAndSemicolons)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(
		L"flowchart TD\n%% a comment\nA --> B; B --> C\n", &diagram));
	EXPECT_EQ(3u, diagram.Nodes().size());
	EXPECT_EQ(2u, diagram.Edges().size());
}

TEST(MermaidDiagram, FailsClosedOnUnsupportedInput)
{
	Diagram diagram;
	// Other diagram families are not this module's concern.
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax,
		Build(L"sequenceDiagram\nAlice->>Bob: Hi", &diagram));
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax,
		Build(L"classDiagram\nAnimal <|-- Duck", &diagram));
	// Flowchart features that change the meaning must not be silently dropped.
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax,
		Build(L"flowchart TD\nsubgraph one\nA --> B\nend", &diagram));
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax,
		Build(L"flowchart TD\nA --> B\nstyle A fill:#f9f", &diagram));
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax,
		Build(L"flowchart TD\nA --> B\nclick A \"http://example.com\"", &diagram));
	// An unknown direction is a real diagram this module would draw wrongly.
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax, Build(L"flowchart XY\nA --> B", &diagram));
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax, Build(L"", &diagram));
}

TEST(MermaidDiagram, InvalidReplacementLeavesTheCompletedRouteIntact)
{
	Diagram diagram;
	ASSERT_EQ(BuildOutcome::Supported, Build(L"flowchart LR\nA -->|yes| B", &diagram));
	ASSERT_EQ(1u, diagram.Edges().size());
	const auto center = diagram.Edges().front().LabelCenter();
	EXPECT_EQ(BuildOutcome::UnsupportedSyntax, Build(L"flowchart TD\nX --> Y\nY -->|unterminated", &diagram));
	EXPECT_EQ(BuildOutcome::LimitExceeded, BuildFlowchart(L"flowchart TD\nX --> Y",
		LayoutMetrics{}, BuildLimits{ .maximumEdges = 0 }, FixedWidth, &diagram));
	ASSERT_EQ(2u, diagram.Nodes().size());
	ASSERT_EQ(1u, diagram.Edges().size());
	EXPECT_EQ(Direction::LeftRight, diagram.Flow());
	EXPECT_EQ(L"A", diagram.Nodes()[0].Id());
	EXPECT_EQ(L"yes", diagram.Edges()[0].Label());
	EXPECT_EQ(center.x, diagram.Edges()[0].LabelCenter().x);
	EXPECT_EQ(center.y, diagram.Edges()[0].LabelCenter().y);
}

TEST(MermaidDiagram, ReportsLimitsInsteadOfTruncating)
{
	std::wstring source = L"flowchart TD\n";
	for (int index = 0; index < 40; ++index) {
		source += L"N" + std::to_wstring(index) + L" --> N" + std::to_wstring(index + 1) + L"\n";
	}
	const BuildLimits limits{ .maximumNodes = 8 };
	Diagram diagram;
	EXPECT_EQ(BuildOutcome::LimitExceeded,
		BuildFlowchart(source, LayoutMetrics{}, limits, FixedWidth, &diagram));
	EXPECT_TRUE(diagram.Nodes().empty());
}

} // namespace markdown::mermaid
