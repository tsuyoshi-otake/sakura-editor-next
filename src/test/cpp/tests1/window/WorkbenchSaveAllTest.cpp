/*! @file
    Copyright (C) 2026, Sakura Editor Organization
    SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "window/WorkbenchSaveAll.h"

namespace {
using namespace workbench::window;

EditNode Tab(INT_PTR id, int group = 7)
{
	EditNode node{};
	node.m_hWnd = reinterpret_cast<HWND>(id);
	node.m_nGroup = group;
	return node;
}

TEST(WorkbenchSaveAll, SavesCurrentFirstAndNeverContactsAnotherGroup)
{
	const EditNode nodes[]{ Tab(1), Tab(2, 8), Tab(3) };
	std::vector<HWND> visited;
	const auto result = SaveMergedTabs(nodes, nodes[2].m_hWnd, [&](HWND window) {
		EXPECT_EQ(nodes[0].m_hWnd, window);
		return 345u;
	}, [&](SaveTarget target) {
		EXPECT_EQ(7, target.group);
		EXPECT_EQ(visited.empty() ? ::GetCurrentProcessId() : 345u, target.processId);
		visited.push_back(target.window);
		return SaveReply::SavedOrClean;
	});
	EXPECT_EQ(SaveReply::SavedOrClean, result);
	EXPECT_EQ((std::vector<HWND>{ nodes[2].m_hWnd, nodes[0].m_hWnd }), visited);
}

TEST(WorkbenchSaveAll, StopsAtTheFirstFailureOrCancelledSaveAs)
{
	const EditNode nodes[]{ Tab(1), Tab(2), Tab(3) };
	for (auto outcome : { SaveReply::Failed, SaveReply::Cancelled }) {
		int calls = 0;
		const auto result = SaveMergedTabs(nodes, nodes[0].m_hWnd, [](HWND) { return 123u; },
			[&](SaveTarget) { return ++calls == 1 ? SaveReply::SavedOrClean : outcome; });
		EXPECT_EQ(outcome, result);
		EXPECT_EQ(2, calls);
	}
}

TEST(WorkbenchSaveAll, UnknownGroupAndVanishedOrClosingPeersCannotReportSuccess)
{
	EditNode nodes[]{ Tab(1), Tab(2) };
	int calls = 0;
	const auto save = [&](SaveTarget) { ++calls; return SaveReply::SavedOrClean; };
	const auto owner = [](HWND) { return 234u; };
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, Tab(3).m_hWnd, owner, save));
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].m_hWnd, [](HWND) { return 0u; }, save));
	nodes[1].m_bClosing = TRUE;
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].m_hWnd, owner, save));
	nodes[0].m_nGroup = 0;
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].m_hWnd, owner, save));
	EXPECT_EQ(0, calls);
}

TEST(WorkbenchSaveAll, RevalidatesTheTargetAfterDialogReentrancy)
{
	auto node = Tab(1);
	const auto pid = ::GetCurrentProcessId();
	EXPECT_TRUE(MatchesSaveTarget(&node, 7, pid));
	EXPECT_FALSE(MatchesSaveTarget(&node, 8, pid));
	EXPECT_FALSE(MatchesSaveTarget(&node, 7, pid + 1));
	EXPECT_FALSE(MatchesSaveTarget(nullptr, 7, pid));
	node.m_bClosing = TRUE;
	EXPECT_FALSE(MatchesSaveTarget(&node, 7, pid));
}
} // namespace
