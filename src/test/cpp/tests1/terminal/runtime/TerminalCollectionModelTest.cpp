/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/runtime/TerminalCollectionModel.h"

#include <optional>
#include <string>

namespace {

using namespace terminal::runtime::topology;
using terminal::TerminalPaneOrientation;
using terminal::TerminalPaneId;
using terminal::TerminalSessionId;
using terminal::TerminalTopologyRevision;
using terminal::TerminalWindowId;

TEST(TerminalCollectionModel, CreatesReadyToProjectSessionWindowAndPaneWithStrongMonotonicIds)
{
	TerminalCollectionModel model;
	const auto first = model.CreateSession({ "first", {}, {}, true });
	ASSERT_TRUE(first.Succeeded());
	ASSERT_TRUE(first.sessionId && first.windowId && first.paneId && first.instanceId);
	EXPECT_EQ(1U, first.sessionId->value);
	EXPECT_EQ(1U, first.windowId->value);
	EXPECT_EQ(1U, first.paneId->value);
	EXPECT_EQ(1U, first.instanceId->value);
	EXPECT_EQ(1U, first.revision.value);
	ASSERT_TRUE(model.ValidateInvariants());

	const auto second = model.CreateSession({ "second", {}, {}, true });
	ASSERT_TRUE(second.Succeeded());
	EXPECT_EQ(2U, second.sessionId->value);
	EXPECT_EQ(2U, second.windowId->value);
	EXPECT_EQ(2U, second.paneId->value);
	EXPECT_EQ(2U, second.instanceId->value);
	EXPECT_EQ(2U, second.revision.value);

	const auto closed = model.CloseSession({ *first.sessionId, model.Revision() });
	ASSERT_TRUE(closed.Succeeded());
	EXPECT_FALSE(model.FindSession(*first.sessionId));
	EXPECT_FALSE(model.FindWindow(*first.sessionId, *first.windowId));
	EXPECT_FALSE(model.FindPane(*first.paneId));
	ASSERT_TRUE(model.ValidateInvariants());

	const auto replacement = model.CreateSession({ "replacement", {}, {}, true });
	ASSERT_TRUE(replacement.Succeeded());
	EXPECT_GT(replacement.sessionId->value, first.sessionId->value);
	EXPECT_GT(replacement.windowId->value, first.windowId->value);
	EXPECT_GT(replacement.paneId->value, first.paneId->value);
	EXPECT_GT(replacement.instanceId->value, first.instanceId->value);
}

TEST(TerminalCollectionModel, SavedSnapshotKeepsTheLayoutAndSelectionOfItsOwnRevision)
{
	TerminalCollectionModel model;
	const auto created = model.CreateSession({ "dev", {}, {}, true });
	ASSERT_TRUE(created.Succeeded());
	const auto before = model.Snapshot();
	ASSERT_EQ(1u, before.Sessions().size());
	const auto& original = before.Sessions().front().Windows().front();
	const auto split = model.SplitPane({ *created.sessionId, *created.windowId, *created.paneId,
		TerminalPaneOrientation::Vertical, before.Revision(), false });
	ASSERT_TRUE(split.Succeeded());
	EXPECT_TRUE(original.Root().IsLeaf());
	EXPECT_EQ(*created.paneId, original.ActivePane());
	const auto stale = model.SelectPane({ *created.paneId, {}, {}, before.Revision() });
	EXPECT_EQ(ETerminalCollectionResultCode::StaleRevision, stale.code);
	EXPECT_EQ(split.revision, model.Revision());
	const auto current = model.FindWindow(*created.sessionId, *created.windowId);
	ASSERT_TRUE(current);
	EXPECT_EQ(*split.paneId, current->ActivePane());
	EXPECT_EQ(2u, current->Root().Children().size());
	EXPECT_TRUE(model.ValidateInvariants());
}

TEST(TerminalCollectionModel, FencesStaleRevisionAndNeverFallsBackFromStaleIdentity)
{
	TerminalCollectionModel model;
	const auto created = model.CreateSession({ "session", {}, {}, true });
	ASSERT_TRUE(created.Succeeded());
	const auto stale = model.CreateTerminalWindow({ *created.sessionId, "stale", TerminalTopologyRevision{ 0 }, false });
	EXPECT_EQ(ETerminalCollectionResultCode::StaleRevision, stale.code);
	EXPECT_EQ(1U, model.Snapshot().Revision().value);

	const auto missing = model.SelectPane({ TerminalPaneId{ 999 }, {}, {}, {} });
	EXPECT_EQ(ETerminalCollectionResultCode::TargetMissing, missing.code);
	const auto oldClose = model.ClosePane({ *created.sessionId, *created.windowId, TerminalPaneId{ 999 }, model.Revision() });
	EXPECT_EQ(ETerminalCollectionResultCode::TargetMissing, oldClose.code);
	EXPECT_EQ(1U, model.Snapshot().Sessions().size());
	ASSERT_TRUE(model.ValidateInvariants());
}

TEST(TerminalCollectionModel, JoinsSameAxisAndNestsOrthogonalSplitsWhileSelectingNewPane)
{
	TerminalCollectionModel model;
	const auto created = model.CreateSession({ "session", {}, {}, true });
	ASSERT_TRUE(created.Succeeded());

	const auto right = model.SplitPane({ *created.sessionId, *created.windowId, *created.paneId,
		TerminalPaneOrientation::Horizontal, model.Revision(), false });
	ASSERT_TRUE(right.Succeeded());
	const auto firstSnapshot = model.FindWindow(*created.sessionId, *created.windowId);
	ASSERT_TRUE(firstSnapshot);
	ASSERT_EQ(TerminalLayoutNodeKind::Split, firstSnapshot->Root().Kind());
	ASSERT_EQ(2U, firstSnapshot->Root().Children().size());
	EXPECT_EQ(TerminalPaneOrientation::Horizontal, firstSnapshot->Root().Orientation());
	EXPECT_EQ(*right.paneId, firstSnapshot->Root().Children()[1].PaneId());
	EXPECT_EQ(*right.paneId, firstSnapshot->ActivePane());

	const auto third = model.SplitPane({ *created.sessionId, *created.windowId, *right.paneId,
		TerminalPaneOrientation::Horizontal, model.Revision(), false });
	ASSERT_TRUE(third.Succeeded());
	const auto joined = model.FindWindow(*created.sessionId, *created.windowId);
	ASSERT_TRUE(joined);
	ASSERT_EQ(3U, joined->Root().Children().size());
	EXPECT_EQ(*third.paneId, joined->Root().Children()[2].PaneId());
	for (const auto weight : joined->Root().Weights()) EXPECT_GT(weight, 0U);

	const auto stacked = model.SplitPane({ *created.sessionId, *created.windowId, *third.paneId,
		TerminalPaneOrientation::Vertical, model.Revision(), false });
	ASSERT_TRUE(stacked.Succeeded());
	const auto nested = model.FindWindow(*created.sessionId, *created.windowId);
	ASSERT_TRUE(nested);
	ASSERT_EQ(3U, nested->Root().Children().size());
	ASSERT_EQ(TerminalLayoutNodeKind::Split, nested->Root().Children()[2].Kind());
	EXPECT_EQ(TerminalPaneOrientation::Vertical, nested->Root().Children()[2].Orientation());
	ASSERT_EQ(2U, nested->Root().Children()[2].Children().size());
	EXPECT_EQ(*stacked.paneId, nested->ActivePane());
	EXPECT_TRUE(model.ValidateInvariants());
}

TEST(TerminalCollectionModel, ClosingActivePaneCollapsesTreeAndChoosesDeterministicFallback)
{
	TerminalCollectionModel model;
	const auto created = model.CreateSession({ "session", {}, {}, true });
	ASSERT_TRUE(created.Succeeded());
	const auto split = model.SplitPane({ *created.sessionId, *created.windowId, *created.paneId,
		TerminalPaneOrientation::Horizontal, model.Revision(), false });
	ASSERT_TRUE(split.Succeeded());
	const auto close = model.ClosePane({ *created.sessionId, *created.windowId, *split.paneId, model.Revision() });
	ASSERT_TRUE(close.Succeeded());
	const auto window = model.FindWindow(*created.sessionId, *created.windowId);
	ASSERT_TRUE(window);
	EXPECT_EQ(TerminalLayoutNodeKind::Pane, window->Root().Kind());
	EXPECT_EQ(*created.paneId, window->ActivePane());
	EXPECT_EQ(1U, window->Panes().size());
	EXPECT_TRUE(model.ValidateInvariants());

	const auto closeLast = model.ClosePane({ *created.sessionId, *created.windowId, *created.paneId, model.Revision() });
	ASSERT_TRUE(closeLast.Succeeded());
	EXPECT_FALSE(model.FindSession(*created.sessionId));
	EXPECT_FALSE(model.Snapshot().ActiveSession());
	EXPECT_TRUE(model.ValidateInvariants());
}

TEST(TerminalCollectionModel, SelectsPaneAcrossWindowsAndSessionsWithoutGeometryOrWindowState)
{
	TerminalCollectionModel model;
	const auto first = model.CreateSession({ "first", {}, {}, true });
	const auto secondWindow = model.CreateTerminalWindow({ *first.sessionId, "second-window", model.Revision(), false });
	ASSERT_TRUE(secondWindow.Succeeded());
	EXPECT_EQ(*secondWindow.sessionId, *first.sessionId);
	const auto selectFirst = model.SelectWindow({ *first.sessionId, *first.windowId, model.Revision() });
	ASSERT_TRUE(selectFirst.Succeeded());
	const auto selectSecondPane = model.SelectPane({ *secondWindow.paneId, {}, {}, model.Revision() });
	ASSERT_TRUE(selectSecondPane.Succeeded());
	const auto snapshot = model.Snapshot();
	ASSERT_TRUE(snapshot.ActiveSession());
	EXPECT_EQ(*first.sessionId, *snapshot.ActiveSession());
	ASSERT_EQ(1U, snapshot.Sessions().size());
	EXPECT_EQ(*secondWindow.windowId, snapshot.Sessions().front().ActiveWindow());
	EXPECT_TRUE(model.ValidateInvariants());
}

TEST(TerminalCollectionModel, RejectsInvalidNamesDuplicatesAndIdentityExhaustion)
{
	TerminalCollectionLimits limits;
	limits.maximumSessionId = 1;
	limits.maximumNameBytes = 4;
	TerminalCollectionModel model(limits);
	EXPECT_EQ(ETerminalCollectionResultCode::InvalidRequest, model.CreateSession({ "bad\x01", {}, {}, true }).code);
	const auto first = model.CreateSession({ "one", {}, {}, true });
	ASSERT_TRUE(first.Succeeded());
	EXPECT_EQ(ETerminalCollectionResultCode::NameConflict, model.CreateSession({ "one", {}, {}, true }).code);
	EXPECT_EQ(ETerminalCollectionResultCode::IdentityExhausted, model.CreateSession({ "two", {}, {}, true }).code);
	EXPECT_TRUE(model.ValidateInvariants());
}


TEST(TerminalCollectionModel, DetachedWindowAndSplitLeaveTheCurrentSelectionAlone)
{
	TerminalCollectionModel model;
	const auto first = model.CreateSession({ "first", {}, {}, true });
	const auto other = model.CreateSession({ "other", {}, {}, true });
	ASSERT_TRUE(first.Succeeded() && other.Succeeded());

	const TerminalCollectionWindowCreateRequest window{ *first.sessionId, "background", {}, true };
	const auto created = model.CreateTerminalWindow(window);
	ASSERT_TRUE(created.Succeeded());
	auto snapshot = model.Snapshot();
	ASSERT_TRUE(snapshot.ActiveSession());
	EXPECT_EQ(*other.sessionId, *snapshot.ActiveSession());
	const auto session = model.FindSession(*first.sessionId);
	ASSERT_TRUE(session.has_value());
	EXPECT_EQ(*first.windowId, session->ActiveWindow());

	const TerminalCollectionPaneSplitRequest split{ *first.sessionId, *first.windowId, *first.paneId,
		TerminalPaneOrientation::Horizontal, {}, true };
	const auto right = model.SplitPane(split);
	ASSERT_TRUE(right.Succeeded());
	snapshot = model.Snapshot();
	EXPECT_EQ(*other.sessionId, *snapshot.ActiveSession());
	auto splitWindow = model.FindWindow(*first.sessionId, *first.windowId);
	ASSERT_TRUE(splitWindow.has_value());
	EXPECT_EQ(*first.paneId, splitWindow->ActivePane());

	// Without -d the new pane becomes current, as before.
	const auto attached = model.SplitPane({ split.sessionId, split.windowId, split.paneId,
		split.orientation, split.expectedRevision, false });
	ASSERT_TRUE(attached.Succeeded());
	snapshot = model.Snapshot();
	EXPECT_EQ(*first.sessionId, *snapshot.ActiveSession());
	splitWindow = model.FindWindow(*first.sessionId, *first.windowId);
	ASSERT_TRUE(splitWindow.has_value());
	EXPECT_EQ(*attached.paneId, splitWindow->ActivePane());
	EXPECT_TRUE(model.ValidateInvariants());
}

} // namespace
