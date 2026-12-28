/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/tmux/TmuxArgumentParser.h"
#include "terminal/tmux/TmuxCli.h"
#include "terminal/tmux/TmuxCommandDispatcher.h"
#include "terminal/tmux/TmuxFormatEvaluator.h"
#include "terminal/tmux/TmuxTargetResolver.h"

#include <string>

namespace {

using namespace terminal::tmux;

template<typename Id>
Id MakeId(std::uint64_t value)
{
	Id id;
	id.value = value;
	return id;
}

class FakeRuntimePort final : public ITmuxRuntimePort {
public:
	enum class Topology { Dev, DevAndAgent };

	explicit FakeRuntimePort(Topology topology = Topology::Dev)
		: m_snapshot(MakeSnapshot(topology))
	{
	}

	[[nodiscard]] const TmuxRuntimeSnapshot& View() const noexcept { return m_snapshot; }

	[[nodiscard]] TmuxRuntimeSnapshot Snapshot() const override { return m_snapshot; }

	[[nodiscard]] TmuxRuntimeResult CreateSession(const TmuxCreateSessionRequest&) override
	{
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult CreateTerminalWindow(const TmuxCreateWindowRequest&) override
	{
		++createWindowCalls;
		return WithWindow(20);
	}
	[[nodiscard]] TmuxRuntimeResult SplitWindow(const TmuxSplitWindowRequest&) override
	{
		++splitCalls;
		return WithPane(5);
	}
	[[nodiscard]] TmuxRuntimeResult SelectWindow(const TmuxSelectRequest&) override
	{
		++selectWindowCalls;
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult SelectPane(const TmuxSelectRequest&) override
	{
		++selectPaneCalls;
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult ClosePane(const TmuxCloseRequest&) override
	{
		++closePaneCalls;
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult CloseWindow(const TmuxCloseRequest&) override
	{
		++closeWindowCalls;
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult CloseSession(const TmuxCloseRequest&) override
	{
		++closeSessionCalls;
		return Success();
	}
	[[nodiscard]] TmuxRuntimeResult SendKeys(const TmuxInputBatch& batch) override
	{
		m_lastInput.emplace(batch);
		return Success();
	}
	[[nodiscard]] TmuxCaptureResult CapturePane(const TmuxCaptureRequest&) override
	{
		if (captureIncomplete) return TmuxCaptureResult{ TmuxRuntimeCode::Succeeded, {}, false, false, true };
		return TmuxCaptureResult{ TmuxRuntimeCode::Succeeded, { { "alpha" }, { "beta" } }, true, false, false };
	}
	[[nodiscard]] TmuxRuntimeResult WaitFor(const TmuxWaitRequest& request) override
	{
		m_lastWait.emplace(request);
		return Success();
	}

	static TmuxRuntimeResult Success()
	{
		return { TmuxRuntimeCode::Succeeded, {}, {}, {}, {} };
	}
	static TmuxRuntimeResult WithWindow(std::uint64_t id)
	{
		return { TmuxRuntimeCode::Succeeded, {}, {}, MakeId<terminal::TerminalWindowId>(id), {} };
	}
	static TmuxRuntimeResult WithPane(std::uint64_t id)
	{
		return { TmuxRuntimeCode::Succeeded, {}, {}, {}, MakeId<terminal::TerminalPaneId>(id) };
	}

	[[nodiscard]] const TmuxInputBatch& LastInput() const { return m_lastInput.value(); }
	[[nodiscard]] const TmuxWaitRequest& LastWait() const { return m_lastWait.value(); }
	bool captureIncomplete{};
	int createWindowCalls{};
	int splitCalls{};
	int selectWindowCalls{};
	int selectPaneCalls{};
	int closePaneCalls{};
	int closeWindowCalls{};
	int closeSessionCalls{};

private:
	static TmuxRuntimeSnapshot MakeSnapshot(Topology topology)
	{
		const auto dev = MakeId<terminal::TerminalSessionId>(1);
		std::vector<TmuxSessionView> sessions;
		sessions.push_back(MakeSession(dev, MakeId<terminal::TerminalWindowId>(2), true));
		if (topology == Topology::DevAndAgent) {
			// The inactive agent session ($5) has window @6 with panes %7 and %8.
			sessions.push_back(MakeSession(MakeId<terminal::TerminalSessionId>(5),
				MakeId<terminal::TerminalWindowId>(6), false));
		}
		return { { 1 }, dev, std::move(sessions) };
	}

	static TmuxSessionView MakeSession(terminal::TerminalSessionId session,
		terminal::TerminalWindowId window, bool active)
	{
		std::vector<TmuxPaneView> panes;
		for (std::size_t index = 0; index < 2; ++index) {
			terminal::TerminalTargetCoordinate coordinate;
			coordinate.sessionId = session;
			coordinate.windowId = window;
			coordinate.paneId = MakeId<terminal::TerminalPaneId>((active ? 3u : 7u) + index);
			coordinate.instanceId = MakeId<terminal::TerminalInstanceId>((active ? 10u : 17u) + index);
			panes.push_back({ coordinate.paneId, coordinate.instanceId, coordinate,
				active ? "PowerShell" : "", active ? (index == 0 ? "pwsh" : "cmd") : "",
				{}, index, 0, 0, 0, 0, index == 0, false });
		}
		TmuxWindowView view{ window, active ? "main" : "work", 0, 0, 0, {}, true, std::move(panes) };
		return { session, active ? "dev" : "agent", active ? 0u : 1u, 0, 0, active, active, { view } };
	}

	const TmuxRuntimeSnapshot m_snapshot;
	std::optional<TmuxInputBatch> m_lastInput;
	std::optional<TmuxWaitRequest> m_lastWait;
};

TEST(TmuxCompatibility, ParserAcceptsCanonicalAliasesAndRejectsUnsupportedSurface)
{
	TmuxCommand command;
	EXPECT_EQ(TmuxParseCode::Succeeded, TmuxArgumentParser::Parse({ "ls" }, command).code);
	EXPECT_EQ(TmuxCommandKind::ListSessions, command.Kind());
	EXPECT_EQ("list-sessions", command.CanonicalName());

	EXPECT_EQ(TmuxParseCode::Succeeded,
		TmuxArgumentParser::Parse({ "send", "-l", "-t%3", "hello world" }, command).code);
	EXPECT_EQ(TmuxCommandKind::SendKeys, command.Kind());
	ASSERT_TRUE(command.Literal());
	ASSERT_TRUE(command.Target());
	EXPECT_EQ("%3", *command.Target());
	ASSERT_EQ(1u, command.Operands().size());

	EXPECT_EQ(TmuxParseCode::UnsupportedSurface,
		TmuxArgumentParser::Parse({ "capture-pane", "-t", "%3" }, command).code);
	EXPECT_TRUE(command.CanonicalName().empty());
	EXPECT_TRUE(command.Operands().empty());
	EXPECT_FALSE(command.Target());
	EXPECT_EQ(TmuxParseCode::Succeeded, TmuxArgumentParser::Parse({ "-V" }, command).code);
}

TEST(TmuxCompatibility, RepeatCountIsCommittedOnlyWithTheCompleteCommand)
{
	TmuxCommand command;
	ASSERT_EQ(TmuxParseCode::Succeeded, TmuxArgumentParser::Parse({ "send", "-N", "012", "x" }, command).code);
	EXPECT_EQ(12u, command.RepeatCount());
	EXPECT_EQ(TmuxParseCode::InvalidUsage, TmuxArgumentParser::Parse({ "send", "-N", "9x", "x" }, command).code);
	EXPECT_EQ(1u, command.RepeatCount());
	EXPECT_TRUE(command.Operands().empty());
}

TEST(TmuxCompatibility, ResolverUsesExactStableIdsAndScopedIndexes)
{
	FakeRuntimePort fake;
	const auto& snapshot = fake.View();

	const auto pane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "%4");
	ASSERT_TRUE(pane.Succeeded());
	EXPECT_TRUE(pane.Target().usedStableIdentity);
	EXPECT_EQ(4u, pane.Target().paneId.value);

	const auto scoped = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "dev:main.1");
	ASSERT_TRUE(scoped.Succeeded());
	EXPECT_FALSE(scoped.Target().usedStableIdentity);
	EXPECT_EQ(4u, scoped.Target().paneId.value);

	const auto stale = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "%99");
	EXPECT_EQ(TmuxTargetCode::TargetMissing, stale.code);
}

TEST(TmuxCompatibility, FormatSubsetExpandsEscapesAndFiltersWithoutExecution)
{
	FakeRuntimePort fake;
	const auto& session = fake.View().sessions.front();
	const auto& window = session.windows.front();
	const auto& pane = window.panes.front();
	const TmuxFormatContext context{ &session, &window, &pane };

	const auto rendered = TmuxFormatEvaluator::Evaluate(
		"#{session_name}:#{window_id}:#{pane_id} ##", context);
	ASSERT_TRUE(rendered.Succeeded());
	EXPECT_EQ("dev:@2:%3 #", rendered.value);

	const auto filter = TmuxFormatEvaluator::EvaluateFilter(
		"#{==:#{pane_current_command},pwsh}", context);
	ASSERT_TRUE(filter.Succeeded());
	EXPECT_TRUE(filter.value);

	EXPECT_EQ(TmuxFormatCode::UnknownVariable,
		TmuxFormatEvaluator::Evaluate("#{not_a_variable}", context).code);
	EXPECT_EQ(TmuxFormatCode::InvalidFormat,
		TmuxFormatEvaluator::Evaluate("#(echo unsafe)", context).code);
	const TmuxFormatLimits limits{ .maximumExpandedBytes = 4 };
	EXPECT_EQ("dev#", TmuxFormatEvaluator::Evaluate("#{session_name}##", context, limits).value);
	const auto oversized = TmuxFormatEvaluator::Evaluate("xx#{session_name}", context, limits);
	EXPECT_EQ(TmuxFormatCode::ResourceExhausted, oversized.code);
	EXPECT_TRUE(oversized.value.empty());
	EXPECT_EQ(TmuxFormatCode::ResourceExhausted,
		TmuxFormatEvaluator::EvaluateFilter("abcde", context, limits).code);
}

TEST(TmuxCompatibility, DispatcherTargetsNonActivePaneAndMapsCaptureBoundedFailure)
{
	FakeRuntimePort fake;
	TmuxCommand command;
	ASSERT_EQ(TmuxParseCode::Succeeded,
		TmuxArgumentParser::Parse({ "send-keys", "-t", "%4", "C-c", "Enter" }, command).code);
	TmuxCommandDispatcher dispatcher(fake);
	const auto sent = dispatcher.Dispatch(command);
	ASSERT_TRUE(sent.Succeeded());
	ASSERT_EQ(2u, fake.LastInput().tokens.size());
	EXPECT_EQ(TmuxInputTokenKind::NamedKey, fake.LastInput().tokens.front().kind);
	EXPECT_EQ("C-c", fake.LastInput().tokens.front().text);
	EXPECT_EQ(4u, fake.LastInput().target.paneId.value);

	ASSERT_EQ(TmuxParseCode::Succeeded,
		TmuxArgumentParser::Parse({ "capturep", "-p", "-t", "%3" }, command).code);
	const auto captured = dispatcher.Dispatch(command);
	ASSERT_TRUE(captured.Succeeded());
	EXPECT_EQ("alpha\nbeta\n", captured.StdoutText());

	fake.captureIncomplete = true;
	const auto bounded = dispatcher.Dispatch(command);
	EXPECT_EQ(TmuxCommandResultCode::ResourceExhausted, bounded.code);
	EXPECT_TRUE(bounded.StdoutText().empty());
}

TEST(TmuxCompatibility, CliVersionAndFailureMappingAreHonestAndContentFree)
{
	FakeRuntimePort fake;
	const auto version = TmuxCli::Run({ "-V" }, fake);
	EXPECT_EQ(0, version.ExitCode());
	EXPECT_EQ("sakura-tmux 0.1 (tmux 3.7c command subset; not upstream tmux)\n", version.StdoutText());
	EXPECT_TRUE(version.StderrText().empty());

	const auto missing = TmuxCli::Run({ "has", "-t", "$99" }, fake);
	EXPECT_EQ(1, missing.ExitCode());
	EXPECT_TRUE(missing.StdoutText().empty());
	EXPECT_EQ("sakura-tmux: target-missing\n", missing.StderrText());

	const auto attach = TmuxCli::Run({ "new" }, fake);
	EXPECT_EQ(1, attach.ExitCode());
	EXPECT_EQ("sakura-tmux: attach-unsupported\n", attach.StderrText());
}

TEST(TmuxCompatibility, WaitAliasesPreserveOperationAndChannel)
{
	FakeRuntimePort fake;
	const auto response = TmuxCli::Run({ "wait", "-S", "ready" }, fake);
	EXPECT_EQ(0, response.ExitCode());
	EXPECT_EQ(TmuxWaitOperation::Signal, fake.LastWait().operation);
	EXPECT_EQ("ready", fake.LastWait().channel);
}


TEST(TmuxCompatibility, ImplicitTargetIsTheCallersPaneNotTheActiveOne)
{
	FakeRuntimePort fake(FakeRuntimePort::Topology::DevAndAgent);
	const auto& snapshot = fake.View();
	const TmuxCallerContext caller{ MakeId<terminal::TerminalPaneId>(8) };

	const auto pane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, std::nullopt, caller);
	ASSERT_TRUE(pane.Succeeded());
	EXPECT_EQ(8u, pane.Target().paneId.value);
	EXPECT_EQ(5u, pane.Target().sessionId.value);
	EXPECT_TRUE(pane.Target().usedStableIdentity);

	const auto window = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, std::nullopt, caller);
	ASSERT_TRUE(window.Succeeded());
	EXPECT_EQ(6u, window.Target().windowId.value);

	const auto session = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Session, std::nullopt, caller);
	ASSERT_TRUE(session.Succeeded());
	EXPECT_EQ(5u, session.Target().sessionId.value);

	// A bare pane index is scoped to the caller's window.
	const auto indexed = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "0", caller);
	ASSERT_TRUE(indexed.Succeeded());
	EXPECT_EQ(7u, indexed.Target().paneId.value);

	// An explicitly named window still means that window's active pane.
	const auto named = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "agent:0", caller);
	ASSERT_TRUE(named.Succeeded());
	EXPECT_EQ(7u, named.Target().paneId.value);

	// No caller, or a caller whose pane has closed, keeps the old fallback.
	const auto none = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane);
	ASSERT_TRUE(none.Succeeded());
	EXPECT_EQ(3u, none.Target().paneId.value);
	EXPECT_FALSE(none.Target().usedStableIdentity);
	const TmuxCallerContext gone{ MakeId<terminal::TerminalPaneId>(99) };
	const auto stale = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, std::nullopt, gone);
	ASSERT_TRUE(stale.Succeeded());
	EXPECT_EQ(3u, stale.Target().paneId.value);
}

TEST(TmuxCompatibility, CommandsWithoutTargetActOnTheCallingPane)
{
	FakeRuntimePort fake(FakeRuntimePort::Topology::DevAndAgent);
	const TmuxCallerContext caller{ MakeId<terminal::TerminalPaneId>(8) };

	const auto display = TmuxCli::Run({ "display-message", "-p", "#{session_name}:#{pane_id}" }, fake, {}, {}, caller);
	EXPECT_EQ(0, display.ExitCode());
	EXPECT_EQ("agent:%8\n", display.StdoutText());

	const auto sent = TmuxCli::Run({ "send-keys", "echo", "Enter" }, fake, {}, {}, caller);
	EXPECT_EQ(0, sent.ExitCode());
	EXPECT_EQ(8u, fake.LastInput().target.paneId.value);

	const auto listed = TmuxCli::Run({ "list-panes", "-F", "#{pane_id}" }, fake, {}, {}, caller);
	EXPECT_EQ(0, listed.ExitCode());
	EXPECT_EQ("%7\n%8\n", listed.StdoutText());

	// Without a caller the same command still reaches the active session.
	const auto fallback = TmuxCli::Run({ "display-message", "-p", "#{pane_id}" }, fake);
	EXPECT_EQ("%3\n", fallback.StdoutText());
}

TEST(TmuxCompatibility, WindowIdsReachOtherSessionsAndWindowDotPaneNeedsNoSession)
{
	FakeRuntimePort fake(FakeRuntimePort::Topology::DevAndAgent);
	const auto& snapshot = fake.View();
	const TmuxCallerContext caller{ MakeId<terminal::TerminalPaneId>(3) };

	// @N names one window everywhere, like %N names one pane: an agent in
	// session dev reaches window @6 of session agent without naming it.
	const auto window = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, "@6", caller);
	ASSERT_TRUE(window.Succeeded());
	EXPECT_EQ(5u, window.Target().sessionId.value);
	EXPECT_EQ(6u, window.Target().windowId.value);
	EXPECT_TRUE(window.Target().usedStableIdentity);
	const auto activePane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "@6", caller);
	ASSERT_TRUE(activePane.Succeeded());
	EXPECT_EQ(7u, activePane.Target().paneId.value);
	const auto indexedPane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "@6.1", caller);
	ASSERT_TRUE(indexedPane.Succeeded());
	EXPECT_EQ(8u, indexedPane.Target().paneId.value);
	EXPECT_EQ(5u, indexedPane.Target().sessionId.value);

	// An explicit session still scopes the window ID, and unknown IDs stay missing.
	EXPECT_EQ(TmuxTargetCode::TargetMissing,
		TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, "dev:@6", caller).code);
	EXPECT_EQ(TmuxTargetCode::TargetMissing,
		TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, "@99", caller).code);

	// window.pane without a session is read in the caller's session.
	const auto devPane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "0.1", caller);
	ASSERT_TRUE(devPane.Succeeded());
	EXPECT_EQ(4u, devPane.Target().paneId.value);
	EXPECT_FALSE(devPane.Target().usedStableIdentity);
	const TmuxCallerContext agentCaller{ MakeId<terminal::TerminalPaneId>(7) };
	const auto agentPane = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "0.1", agentCaller);
	ASSERT_TRUE(agentPane.Succeeded());
	EXPECT_EQ(8u, agentPane.Target().paneId.value);
	EXPECT_EQ(TmuxTargetCode::InvalidSyntax,
		TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, "0.1.2", caller).code);

	// The commands agents send reach those panes through the CLI.
	const auto sent = TmuxCli::Run({ "send-keys", "-t", "@6.1", "echo", "Enter" }, fake, {}, {}, caller);
	EXPECT_EQ(0, sent.ExitCode());
	EXPECT_EQ(8u, fake.LastInput().target.paneId.value);
	const auto selected = TmuxCli::Run({ "select-window", "-t", "@6" }, fake, {}, {}, caller);
	EXPECT_EQ(0, selected.ExitCode());
	EXPECT_EQ(1, fake.selectWindowCalls);
}

} // namespace
