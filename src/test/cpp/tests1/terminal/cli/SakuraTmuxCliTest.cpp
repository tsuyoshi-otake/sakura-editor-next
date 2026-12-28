/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/cli/SakuraTmuxCli.h"
#include "terminal/tmux/TmuxCommandTypes.h"

#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>

#include <array>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace terminal::cli;
using namespace platform::harnessbridge;

class FakeTmuxBridge final : public ISakuraTmuxBridgeClient {
public:
	enum class Mode { Normal, ThrowOnConnect, ThrowOnExecute };
	explicit FakeTmuxBridge(Mode mode = Mode::Normal) noexcept : m_mode(mode) {}

	HarnessBridgeClientConnectResult Connect(const SakuraTmuxEnvironment&) override
	{
		++m_connectCalls;
		if (m_mode == Mode::ThrowOnConnect) throw std::runtime_error("connect detail");
		if (m_denied) return { false, EHarnessTerminalStatus::AccessDenied, 5 };
		return { true, EHarnessTerminalStatus::Succeeded, 0 };
	}

	HarnessBridgeClientOperationResult ExecuteTmux(
		const std::span<const std::uint8_t> value, const std::chrono::milliseconds valueTimeout) override
	{
		++m_executeCalls;
		if (m_mode == Mode::ThrowOnExecute) throw std::runtime_error("operation detail");
		m_lastPayload.assign(value.begin(), value.end());
		m_lastTimeout = valueTimeout;
		return m_operationResult;
	}

	void Close() noexcept override { ++m_closeCalls; }

	void ReplyWith(std::vector<std::uint8_t> payload)
	{
		m_operationResult = { EHarnessTerminalStatus::Succeeded, std::move(payload), 0 };
	}
	void DenyAccess() noexcept { m_denied = true; }
	const auto& LastPayload() const noexcept { return m_lastPayload; }
	std::chrono::milliseconds LastTimeout() const noexcept { return m_lastTimeout; }
	int ConnectCalls() const noexcept { return m_connectCalls; }
	int ExecuteCalls() const noexcept { return m_executeCalls; }
	int CloseCalls() const noexcept { return m_closeCalls; }

private:
	const Mode m_mode;
	bool m_denied{};
	HarnessBridgeClientOperationResult m_operationResult;
	std::vector<std::uint8_t> m_lastPayload;
	std::chrono::milliseconds m_lastTimeout{};
	int m_connectCalls{};
	int m_executeCalls{};
	int m_closeCalls{};
};

SakuraTmuxEnvironment CompleteEnvironment()
{
	return { L"she1.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
		L"sht1.valid-target", L"shc1.valid-capability" };
}

std::vector<wchar_t> EnvironmentBlock(std::initializer_list<std::wstring_view> entries)
{
	std::vector<wchar_t> block;
	for (const auto entry : entries) {
		block.insert(block.end(), entry.begin(), entry.end());
		block.push_back(L'\0');
	}
	block.push_back(L'\0');
	return block;
}

TEST(SakuraTmuxCli, VersionDoesNotRequireBridgeOrEnvironment)
{
	FakeTmuxBridge bridge;
	const std::wstring_view arguments[] = { L"-V" };
	const auto result = RunSakuraTmuxCli(arguments, {}, bridge);
	EXPECT_EQ(0, result.ExitCode());
	EXPECT_EQ("sakura-tmux 0.1 (tmux 3.7c command subset; not upstream tmux)\n", result.StdoutText());
	EXPECT_TRUE(result.StderrText().empty());
	EXPECT_EQ(0, bridge.ConnectCalls());
	EXPECT_EQ(0, bridge.ExecuteCalls());
}

TEST(SakuraTmuxCli, ConvertsUtf16StrictlyAndPreservesServerResponse)
{
	FakeTmuxBridge bridge;
	const auto encoded = EncodeHarnessBridgeTmuxResponse({ 0, "data\n", "" });
	ASSERT_TRUE(encoded.has_value());
	bridge.ReplyWith(*encoded);
	const std::wstring_view arguments[] = { L"display-message", L"--", L"\u65e5\u672c\U0001f600" };
	const auto environment = CompleteEnvironment();
	const auto result = RunSakuraTmuxCli(
		std::span<const std::wstring_view>(arguments),
		environment, bridge, std::chrono::seconds(4));
	EXPECT_EQ(0, result.ExitCode());
	EXPECT_EQ("data\n", result.StdoutText());
	EXPECT_TRUE(result.StderrText().empty());
	EXPECT_EQ(1, bridge.ConnectCalls());
	EXPECT_EQ(1, bridge.ExecuteCalls());
	EXPECT_EQ(1, bridge.CloseCalls());
	EXPECT_EQ(std::chrono::seconds(4), bridge.LastTimeout());
	const auto decoded = DecodeHarnessBridgeTmuxArgv(bridge.LastPayload());
	ASSERT_EQ(EHarnessBridgePayloadDecodeOutcome::Decoded, decoded.outcome);
	ASSERT_EQ(3u, decoded.argv.size());
	EXPECT_EQ("display-message", decoded.argv[0]);
	EXPECT_EQ("--", decoded.argv[1]);
	EXPECT_EQ("\xE6\x97\xA5\xE6\x9C\xAC\xF0\x9F\x98\x80", decoded.argv[2]);
}

TEST(SakuraTmuxCli, RejectsMalformedSurrogatesAndEnvironmentDuplicates)
{
	FakeTmuxBridge bridge;
	const std::wstring malformedText(1, static_cast<wchar_t>(0xd800));
	const std::wstring_view malformed[] = { L"list-panes", malformedText };
	const auto malformedResult = RunSakuraTmuxCli(
		std::span<const std::wstring_view>(malformed),
		CompleteEnvironment(), bridge);
	EXPECT_EQ(1, malformedResult.ExitCode());
	EXPECT_EQ("sakura-tmux: invalid-argument\n", malformedResult.StderrText());
	EXPECT_EQ(0, bridge.ConnectCalls());

	const auto duplicate = EnvironmentBlock({
		L"SAKURA_HARNESS_ENDPOINT_V1=one",
		L"sakura_harness_endpoint_v1=two",
		L"SAKURA_TERMINAL_TARGET_V1=target",
		L"SAKURA_HARNESS_CAPABILITY_V1=cap",
	});
	EXPECT_FALSE(ParseSakuraTmuxEnvironmentBlock(duplicate).has_value());
}

TEST(SakuraTmuxCli, RejectsMissingEnvironmentAndKeepsBridgeFailuresContentFree)
{
	FakeTmuxBridge bridge;
	const std::wstring_view arguments[] = { L"list-panes" };
	const auto missing = RunSakuraTmuxCli(std::span<const std::wstring_view>(arguments), {}, bridge);
	EXPECT_EQ(1, missing.ExitCode());
	EXPECT_EQ("sakura-tmux: invalid-environment\n", missing.StderrText());
	EXPECT_EQ(0, bridge.ConnectCalls());

	bridge.DenyAccess();
	const auto denied = RunSakuraTmuxCli(arguments, CompleteEnvironment(), bridge);
	EXPECT_EQ(1, denied.ExitCode());
	EXPECT_EQ("sakura-tmux: access-denied\n", denied.StderrText());
	EXPECT_EQ(1, bridge.CloseCalls());
}

TEST(SakuraTmuxCli, BridgeExceptionsCloseExactlyOnceAndKeepDiagnosticsMetadataOnly)
{
	using Mode = FakeTmuxBridge::Mode;
	const std::wstring_view arguments[] = { L"list-panes" };
	for (const auto mode : { Mode::ThrowOnConnect, Mode::ThrowOnExecute }) {
		FakeTmuxBridge bridge(mode);
		const auto result = RunSakuraTmuxCli(arguments, CompleteEnvironment(), bridge);
		EXPECT_EQ(1, result.ExitCode());
		EXPECT_TRUE(result.StdoutText().empty());
		EXPECT_EQ("sakura-tmux: internal-error\n", result.StderrText());
		EXPECT_EQ(1, bridge.ConnectCalls());
		EXPECT_EQ(mode == Mode::ThrowOnExecute ? 1 : 0, bridge.ExecuteCalls());
		EXPECT_EQ(1, bridge.CloseCalls());
	}
}

TEST(SakuraTmuxCli, NativeArgumentsRejectNullAndOversizedEntriesBeforeConnect)
{
	FakeTmuxBridge bridge;
	const auto run = [&](int count, wchar_t* const* values) {
		return RunSakuraTmuxCli(count, values, CompleteEnvironment(), bridge);
	};
	wchar_t program[] = L"tool";
	wchar_t version[] = L"-V";
	wchar_t* arguments[] = { program, nullptr };
	const auto missing = run(2, arguments);
	EXPECT_EQ(1, missing.ExitCode());
	EXPECT_EQ("sakura-tmux: invalid-argument\n", missing.StderrText());
	std::wstring oversized(kSakuraTmuxMaximumArgumentWideChars + 1, L'x');
	arguments[1] = oversized.data();
	const auto rejected = run(2, arguments);
	EXPECT_EQ(1, rejected.ExitCode());
	EXPECT_EQ("sakura-tmux: resource-exhausted\n", rejected.StderrText());
	arguments[1] = version;
	EXPECT_EQ(0, run(2, arguments).ExitCode());
	EXPECT_EQ(0, bridge.ConnectCalls());
	EXPECT_EQ(0, bridge.CloseCalls());
}

} // namespace
