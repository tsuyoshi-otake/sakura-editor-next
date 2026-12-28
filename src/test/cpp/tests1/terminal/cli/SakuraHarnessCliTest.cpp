#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/cli/SakuraHarnessCli.h"

#include <array>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace terminal::cli;
using namespace platform::harnessbridge;

class FakeHarnessBridge final : public ISakuraHarnessBridgeClient {
public:
	enum class Mode { Normal, ThrowOnConnect, ThrowOnExecute };
	explicit FakeHarnessBridge(Mode mode = Mode::Normal) noexcept : m_mode(mode) {}

	HarnessBridgeClientConnectResult Connect(const SakuraHarnessEnvironment&) override
	{
		++m_connectCalls;
		if (m_mode == Mode::ThrowOnConnect) throw std::runtime_error("connect detail");
		return m_connectResult;
	}

	HarnessBridgeClientOperationResult Execute(const EHarnessOperationKind operation,
		const std::span<const std::uint8_t> payload, const std::chrono::milliseconds timeout) override
	{
		++m_executeCalls;
		if (m_mode == Mode::ThrowOnExecute) throw std::runtime_error("operation detail");
		m_lastOperation = operation;
		m_lastPayload.assign(payload.begin(), payload.end());
		m_lastTimeout = timeout;
		return m_operationResult;
	}

	void Close() noexcept override { ++m_closeCalls; }

	void ReplyWith(std::vector<std::uint8_t> payload)
	{
		m_operationResult = { EHarnessTerminalStatus::Succeeded, std::move(payload), 0 };
	}
	EHarnessOperationKind LastOperation() const noexcept { return m_lastOperation; }
	const auto& LastPayload() const noexcept { return m_lastPayload; }
	std::chrono::milliseconds LastTimeout() const noexcept { return m_lastTimeout; }
	int ConnectCalls() const noexcept { return m_connectCalls; }
	int ExecuteCalls() const noexcept { return m_executeCalls; }
	int CloseCalls() const noexcept { return m_closeCalls; }

private:
	const Mode m_mode;
	HarnessBridgeClientConnectResult m_connectResult{ true, EHarnessTerminalStatus::Succeeded, 0 };
	HarnessBridgeClientOperationResult m_operationResult;
	EHarnessOperationKind m_lastOperation = EHarnessOperationKind::QueryOperation;
	std::vector<std::uint8_t> m_lastPayload;
	std::chrono::milliseconds m_lastTimeout{};
	int m_connectCalls = 0;
	int m_executeCalls = 0;
	int m_closeCalls = 0;
};

class FixedHarnessIds final : public ISakuraHarnessIdSource {
public:
	std::optional<HarnessOpaqueId> NextId() noexcept override
	{
		HarnessOpaqueId result;
		result.value[0] = m_nextByte++;
		return result;
	}

private:
	std::uint8_t m_nextByte = 0x40;
};

SakuraHarnessEnvironment CompleteEnvironment(std::optional<HarnessEndpointId> endpointId = {})
{
	return { L"she1.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
		L"sht1.valid-target", L"shc1.valid-capability", endpointId };
}

HarnessOpaqueId Id(const std::uint8_t first)
{
	HarnessOpaqueId result;
	result.value[0] = first;
	return result;
}

std::vector<std::wstring_view> Args(std::initializer_list<std::wstring_view> values)
{
	return { values.begin(), values.end() };
}

TEST(SakuraHarnessCli, VersionAndParserAreBridgeIndependent)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	const auto arguments = Args({ L"-V" });
	const auto result = RunSakuraHarnessCli(arguments, {}, bridge, ids);
	EXPECT_EQ(0, result.ExitCode());
	EXPECT_NE(std::string::npos, result.StdoutText().find("\"version\":1"));
	EXPECT_NE(std::string::npos, result.StdoutText().find("\"product\":\"sakura-harness\""));
	EXPECT_TRUE(result.StderrText().empty());
	EXPECT_EQ(0, bridge.ConnectCalls());

	const auto parsed = ParseSakuraHarnessArguments(Args({ L"message", L"send", L"--to",
		L"01000000000000000000000000000000", L"--from",
		L"02000000000000000000000000000000", L"--type", L"event", L"--payload-stdin" }));
	ASSERT_EQ(SakuraHarnessParseOutcome::Parsed, parsed.outcome);
	EXPECT_EQ(SakuraHarnessCommandKind::MessageSend, parsed.Command().Kind());
}

TEST(SakuraHarnessCli, OmittedWaitAndExplicitZeroStayDistinctAndDuplicatesFail)
{
	const auto omitted = ParseSakuraHarnessArguments(Args({ L"message", L"receive", L"--endpoint",
		L"01000000000000000000000000000000" }));
	ASSERT_EQ(SakuraHarnessParseOutcome::Parsed, omitted.outcome);
	EXPECT_FALSE(omitted.Command().RequestedWait());
	const auto zero = ParseSakuraHarnessArguments(Args({ L"message", L"receive", L"--endpoint",
		L"01000000000000000000000000000000", L"--wait", L"0s" }));
	ASSERT_EQ(SakuraHarnessParseOutcome::Parsed, zero.outcome);
	ASSERT_TRUE(zero.Command().RequestedWait());
	EXPECT_EQ(std::chrono::milliseconds::zero(), *zero.Command().RequestedWait());
	const auto repeated = ParseSakuraHarnessArguments(Args({ L"run", L"wait", L"--run",
		L"01000000000000000000000000000000", L"--timeout", L"0s", L"--timeout", L"1s" }));
	EXPECT_EQ(SakuraHarnessParseOutcome::InvalidUsage, repeated.outcome);
}

TEST(SakuraHarnessCli, RegisterAndListUseBoundedPublicBrokerCodecs)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	bridge.ReplyWith({});
	const auto registerArguments = Args({ L"endpoint", L"register", L"--name", L"worker",
		L"--capabilities", L"message,manage-terminal" });
	const auto registered = RunSakuraHarnessCli(registerArguments, CompleteEnvironment(), bridge, ids);
	ASSERT_EQ(0, registered.ExitCode());
	EXPECT_EQ(EHarnessOperationKind::RegisterEndpoint, bridge.LastOperation());
	HarnessEndpointRegistration registration;
	ASSERT_TRUE(DecodeHarnessBridgeEndpointRegistration(bridge.LastPayload(), registration));
	EXPECT_EQ("worker", registration.DisplayName());
	EXPECT_TRUE(HasGrant(registration.Grants(), EHarnessGrant::Message));
	EXPECT_TRUE(HasGrant(registration.Grants(), EHarnessGrant::ManageTerminal));
	EXPECT_NE(std::string::npos, registered.StdoutText().find("\"endpoint_id\":\""));

	const auto listed = std::vector<HarnessEndpointInfo>{
		{ Id(0x11), "worker", "terminal", EHarnessGrant::Message },
	};
	bridge.ReplyWith(*EncodeHarnessBridgeEndpointList(listed));
	const auto listArguments = Args({ L"endpoint", L"list" });
	const auto listResult = RunSakuraHarnessCli(listArguments, CompleteEnvironment(), bridge, ids);
	ASSERT_EQ(0, listResult.ExitCode());
	EXPECT_EQ(EHarnessOperationKind::ListEndpoints, bridge.LastOperation());
	EXPECT_NE(std::string::npos, listResult.StdoutText().find("worker"));
	EXPECT_NE(std::string::npos, listResult.StdoutText().find("endpoint_ids"));
}

TEST(SakuraHarnessCli, MessageSendReceiveAndAckPreservePayloadAsHex)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	const auto environment = CompleteEnvironment(Id(0x20));
	bridge.ReplyWith({});
	const std::array<std::uint8_t, 3> payload{ 0x00, 0x7f, 0xff };
	const auto sendArguments = Args({ L"message", L"send", L"--to",
		L"21000000000000000000000000000000", L"--from",
		L"20000000000000000000000000000000", L"--type", L"event", L"--payload-stdin" });
	const auto sent = RunSakuraHarnessCli(sendArguments, environment, bridge, ids, payload);
	ASSERT_EQ(0, sent.ExitCode());
	HarnessMessage message;
	ASSERT_TRUE(DecodeHarnessBridgeMessage(bridge.LastPayload(), message));
	EXPECT_EQ(EHarnessOperationKind::SendEndpointMessage, bridge.LastOperation());
	EXPECT_EQ(payload.size(), message.Payload().size());
	EXPECT_TRUE(std::equal(payload.begin(), payload.end(), message.Payload().begin()));
	EXPECT_EQ(environment.EndpointId(), message.Sender());

	HarnessMessageDelivery delivery{ message, 2 };
	bridge.ReplyWith(*EncodeHarnessBridgeDeliveries({ delivery }));
	const auto receiveArguments = Args({ L"message", L"receive", L"--endpoint",
		L"20000000000000000000000000000000", L"--wait", L"1s" });
	const auto received = RunSakuraHarnessCli(receiveArguments, environment, bridge, ids);
	ASSERT_EQ(0, received.ExitCode());
	EXPECT_EQ(EHarnessOperationKind::ReceiveMessages, bridge.LastOperation());
	EXPECT_NE(std::string::npos, received.StdoutText().find("\"payload_hex\":\"007fff\""));

	const auto ackArguments = Args({ L"message", L"ack", L"--endpoint",
		L"20000000000000000000000000000000", L"--message",
		L"40000000000000000000000000000000" });
	const auto acknowledged = RunSakuraHarnessCli(ackArguments, environment, bridge, ids);
	ASSERT_EQ(0, acknowledged.ExitCode());
	HarnessEndpointId recipient;
	HarnessMessageId acknowledgedId;
	ASSERT_TRUE(DecodeHarnessBridgeAcknowledgeRequest(bridge.LastPayload(), recipient, acknowledgedId));
	EXPECT_EQ(environment.EndpointId(), recipient);
	EXPECT_EQ(Id(0x40), acknowledgedId);
}

TEST(SakuraHarnessCli, RunPublishAndWaitHaveTypedStatusAndDeadline)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	bridge.ReplyWith({});
	const auto runArguments = Args({ L"run", L"publish", L"--run",
		L"55000000000000000000000000000000", L"--status", L"failed" });
	const auto published = RunSakuraHarnessCli(runArguments, CompleteEnvironment(), bridge, ids);
	ASSERT_EQ(0, published.ExitCode());
	HarnessRunResult run;
	bool begin = true;
	ASSERT_TRUE(DecodeHarnessBridgeRunPublish(bridge.LastPayload(), begin, run));
	EXPECT_FALSE(begin);
	EXPECT_EQ(EHarnessRunTerminalStatus::Failed, run.Status());

	run = { Id(0x55), EHarnessRunTerminalStatus::Succeeded };
	bridge.ReplyWith(*EncodeHarnessBridgeRun(run));
	const auto waitArguments = Args({ L"run", L"wait", L"--run",
		L"55000000000000000000000000000000", L"--timeout", L"2s" });
	const auto waited = RunSakuraHarnessCli(waitArguments, CompleteEnvironment(), bridge, ids);
	ASSERT_EQ(0, waited.ExitCode());
	EXPECT_EQ(EHarnessOperationKind::WaitRun, bridge.LastOperation());
	EXPECT_EQ(std::chrono::seconds(2), bridge.LastTimeout());
	EXPECT_NE(std::string::npos, waited.StdoutText().find("\"run_status\":\"succeeded\""));
}

TEST(SakuraHarnessCli, UnsupportedAndOversizedInputFailClosed)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	const auto unsupportedArguments = Args({ L"run", L"cancel", L"--run",
		L"01000000000000000000000000000000" });
	const auto unsupported = RunSakuraHarnessCli(unsupportedArguments, {}, bridge, ids);
	EXPECT_EQ(10, unsupported.ExitCode());
	EXPECT_EQ("sakura-harness: unsupported-operation\n", unsupported.StderrText());
	EXPECT_EQ(0, bridge.ConnectCalls());

	const std::vector<std::uint8_t> oversized(kSakuraHarnessMaximumInputBytes + 1, 0x41);
	const auto environment = CompleteEnvironment(Id(0x20));
	const auto sendArguments = Args({ L"message", L"send", L"--to",
		L"21000000000000000000000000000000", L"--from",
		L"20000000000000000000000000000000", L"--type", L"event", L"--payload-stdin" });
	const auto result = RunSakuraHarnessCli(sendArguments, environment, bridge, ids, oversized);
	EXPECT_EQ(7, result.ExitCode());
	EXPECT_EQ("sakura-harness: resource-exhausted\n", result.StderrText());
}

TEST(SakuraHarnessCli, BridgeExceptionsCloseExactlyOnceAndKeepDiagnosticsMetadataOnly)
{
	using Mode = FakeHarnessBridge::Mode;
	const std::wstring_view arguments[] = { L"endpoint", L"list" };
	for (const auto mode : { Mode::ThrowOnConnect, Mode::ThrowOnExecute }) {
		FakeHarnessBridge bridge(mode);
		FixedHarnessIds ids;
		const auto result = RunSakuraHarnessCli(arguments, CompleteEnvironment(), bridge, ids);
		EXPECT_EQ(10, result.ExitCode());
		EXPECT_TRUE(result.StdoutText().empty());
		EXPECT_EQ("sakura-harness: internal-error\n", result.StderrText());
		EXPECT_EQ(1, bridge.ConnectCalls());
		EXPECT_EQ(mode == Mode::ThrowOnExecute ? 1 : 0, bridge.ExecuteCalls());
		EXPECT_EQ(1, bridge.CloseCalls());
	}
}

TEST(SakuraHarnessCli, NativeArgumentsRejectNullAndOversizedEntriesBeforeConnect)
{
	FakeHarnessBridge bridge;
	FixedHarnessIds ids;
	const auto run = [&](int count, wchar_t* const* values) {
		return RunSakuraHarnessCli(count, values, CompleteEnvironment(), bridge, ids);
	};
	wchar_t program[] = L"tool";
	wchar_t version[] = L"-V";
	wchar_t* arguments[] = { program, nullptr };
	const auto missing = run(2, arguments);
	EXPECT_EQ(2, missing.ExitCode());
	EXPECT_EQ("sakura-harness: invalid-argument\n", missing.StderrText());
	std::wstring oversized(kSakuraHarnessMaximumArgumentWideChars + 1, L'x');
	arguments[1] = oversized.data();
	const auto rejected = run(2, arguments);
	EXPECT_EQ(7, rejected.ExitCode());
	EXPECT_EQ("sakura-harness: resource-exhausted\n", rejected.StderrText());
	arguments[1] = version;
	EXPECT_EQ(0, run(2, arguments).ExitCode());
	EXPECT_EQ(0, bridge.ConnectCalls());
	EXPECT_EQ(0, bridge.CloseCalls());
}

} // namespace
