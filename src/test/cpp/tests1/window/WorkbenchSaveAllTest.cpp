/*! @file
    Copyright (C) 2026, Sakura Editor Organization
    SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include "env/EditNodeFixture.h"
#include "window/WorkbenchSaveAll.h"

namespace {
using namespace workbench::window;

EditNode Tab(INT_PTR id, int group = 7)
{
	return EditNodeFixture::Node(cxx::WindowMessage::Sender(id), group);
}

TEST(WorkbenchSaveAll, SavesCurrentFirstAndNeverContactsAnotherGroup)
{
	const EditNode nodes[]{ Tab(1), Tab(2, 8), Tab(3) };
	std::vector<cxx::WindowMessage::Handle> visited;
	const auto result = SaveMergedTabs(nodes, nodes[2].GetHwnd(), [&](cxx::WindowMessage::Handle window) {
		EXPECT_EQ(nodes[0].GetHwnd(), window);
		return 345u;
	}, [&](SaveTarget target) {
		EXPECT_EQ(7, target.group);
		EXPECT_EQ(visited.empty() ? ::GetCurrentProcessId() : 345u, target.processId);
		visited.push_back(target.window);
		return SaveReply::SavedOrClean;
	});
	EXPECT_EQ(SaveReply::SavedOrClean, result);
	EXPECT_EQ((std::vector<cxx::WindowMessage::Handle>{ nodes[2].GetHwnd(), nodes[0].GetHwnd() }), visited);
}

TEST(WorkbenchSaveAll, StopsAtTheFirstFailureOrCancelledSaveAs)
{
	const EditNode nodes[]{ Tab(1), Tab(2), Tab(3) };
	for (auto outcome : { SaveReply::Failed, SaveReply::Cancelled }) {
		int calls = 0;
		const auto result = SaveMergedTabs(nodes, nodes[0].GetHwnd(), [](cxx::WindowMessage::Handle) { return 123u; },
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
	const auto owner = [](cxx::WindowMessage::Handle) { return 234u; };
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, Tab(3).GetHwnd(), owner, save));
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].GetHwnd(), [](cxx::WindowMessage::Handle) { return 0u; }, save));
	nodes[1].MarkClosing();
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].GetHwnd(), owner, save));
	nodes[0] = Tab(1, 0);
	EXPECT_EQ(SaveReply::Failed, SaveMergedTabs(nodes, nodes[0].GetHwnd(), owner, save));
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
	node.MarkClosing();
	EXPECT_FALSE(MatchesSaveTarget(&node, 7, pid));
}
} // namespace
