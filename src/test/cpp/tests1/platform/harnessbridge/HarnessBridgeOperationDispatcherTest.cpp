#include "pch.h"
#include <semaphore>

#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>

#include <gtest/gtest.h>

#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace platform::harnessbridge {
namespace {

void PutU16(std::vector<std::uint8_t>& bytes, const std::uint16_t value)
{
	bytes.push_back(static_cast<std::uint8_t>(value));
	bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}

void PutU32(std::vector<std::uint8_t>& bytes, const std::uint32_t value)
{
	for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void PutU64(std::vector<std::uint8_t>& bytes, const std::uint64_t value)
{
	for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void PutId(std::vector<std::uint8_t>& bytes, const HarnessOpaqueId& id)
{
	bytes.insert(bytes.end(), id.value.begin(), id.value.end());
}

std::vector<std::uint8_t> RegistrationPayload(const HarnessOpaqueId& endpoint, const char* name)
{
	std::vector<std::uint8_t> payload{ 1 };
	const auto nameLength = std::strlen(name);
	PutId(payload, endpoint);
	PutU16(payload, static_cast<std::uint16_t>(nameLength));
	payload.insert(payload.end(), name, name + nameLength);
	PutU16(payload, 6);
	payload.insert(payload.end(), { 's', 'c', 'o', 'p', 'e', '1' });
	PutU32(payload, static_cast<std::uint32_t>(EHarnessGrant::Message));
	PutU32(payload, 2);
	return payload;
}

HarnessBridgeTargetDescriptor Target(const std::uint8_t value, const std::uint64_t pane = 0)
{
	return { "profile", 1, { value }, 1, 1, 1, value, value, pane ? pane : value, value };
}

class NoopTmuxRuntime : public terminal::tmux::ITmuxRuntimePort {
public:
	[[nodiscard]] terminal::tmux::TmuxRuntimeSnapshot Snapshot() const override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult CreateSession(const terminal::tmux::TmuxCreateSessionRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult CreateTerminalWindow(const terminal::tmux::TmuxCreateWindowRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult SplitWindow(const terminal::tmux::TmuxSplitWindowRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult SelectWindow(const terminal::tmux::TmuxSelectRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult SelectPane(const terminal::tmux::TmuxSelectRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult ClosePane(const terminal::tmux::TmuxCloseRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult CloseWindow(const terminal::tmux::TmuxCloseRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult CloseSession(const terminal::tmux::TmuxCloseRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult SendKeys(const terminal::tmux::TmuxInputBatch&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxCaptureResult CapturePane(const terminal::tmux::TmuxCaptureRequest&) override { return {}; }
	[[nodiscard]] terminal::tmux::TmuxRuntimeResult WaitFor(const terminal::tmux::TmuxWaitRequest&) override { return {}; }
};

class BlockingTmuxRuntime final : public NoopTmuxRuntime {
public:
	BlockingTmuxRuntime(std::binary_semaphore& entered, std::binary_semaphore& resume)
		: m_entered(entered), m_resume(resume) {}

	[[nodiscard]] terminal::tmux::TmuxRuntimeSnapshot Snapshot() const override
	{
		m_entered.release();
		if (!m_resume.try_acquire_for(std::chrono::seconds(3))) {
			ADD_FAILURE() << "Cancellation did not release the runtime";
		}
		return {};
	}

private:
	std::binary_semaphore& m_entered;
	std::binary_semaphore& m_resume;
};

TEST(HarnessBridgeOperationDispatcher, TmuxArgvAndResponseCodecsAreBoundedAndRoundTrip)
{
	const std::vector<std::string> argv{ "-V" };
	const auto encoded = EncodeHarnessBridgeTmuxArgv(argv);
	ASSERT_TRUE(encoded);
	const auto decoded = DecodeHarnessBridgeTmuxArgv(*encoded);
	EXPECT_EQ(EHarnessBridgePayloadDecodeOutcome::Decoded, decoded.outcome);
	EXPECT_EQ(argv, decoded.argv);
	EXPECT_FALSE(EncodeHarnessBridgeTmuxArgv({}));
	std::vector<std::uint8_t> oversized{ 1, 1, 0, 0xff, 0xff };
	EXPECT_NE(EHarnessBridgePayloadDecodeOutcome::Decoded, DecodeHarnessBridgeTmuxArgv(oversized).outcome);

	const HarnessBridgeTmuxResponse response{ 3, "stdout", "stderr" };
	const auto encodedResponse = EncodeHarnessBridgeTmuxResponse(response);
	ASSERT_TRUE(encodedResponse);
	const auto decodedResponse = DecodeHarnessBridgeTmuxResponse(*encodedResponse);
	ASSERT_TRUE(decodedResponse);
	EXPECT_EQ(response.ExitCode(), decodedResponse->ExitCode());
	EXPECT_EQ(response.StdoutText(), decodedResponse->StdoutText());
	EXPECT_EQ(response.StderrText(), decodedResponse->StderrText());

	const auto empty = EncodeHarnessBridgeTmuxResponse({ 0, {}, {} });
	ASSERT_TRUE(empty);
	const auto restored = DecodeHarnessBridgeTmuxResponse(*empty);
	ASSERT_TRUE(restored);
	EXPECT_TRUE(restored->StdoutText().empty());
	EXPECT_TRUE(restored->StderrText().empty());
}

TEST(HarnessBridgeOperationDispatcher, ExecutesTmuxThroughInjectedRuntimeAndMapsUnknown)
{
	NoopTmuxRuntime runtime;
	CHarnessBridgeOperationDispatcher dispatcher(nullptr, &runtime, {});
	const HarnessBridgeOperationRequestDto request{ { { 1 } }, EHarnessOperationKind::ExecuteTmux,
		{}, *EncodeHarnessBridgeTmuxArgv({ "-V" }), std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	const auto response = dispatcher.Dispatch({}, request);
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, response.Status());
	const auto decoded = DecodeHarnessBridgeTmuxResponse(response.Payload());
	ASSERT_TRUE(decoded);
	EXPECT_EQ(0, decoded->ExitCode());
	CHarnessBridgeOperationDispatcher limited(nullptr, &runtime, { .maximumResponseBytes = 1 });
	EXPECT_EQ(EHarnessTerminalStatus::ResourceExhausted, limited.Dispatch({}, request).Status());

	const HarnessBridgeOperationRequestDto unknown{ request.operationId, static_cast<EHarnessOperationKind>(0x7fff),
		{}, {}, request.deadline };
	EXPECT_EQ(EHarnessTerminalStatus::OperationUnknown, dispatcher.Dispatch({}, unknown).Status());
	const HarnessBridgeOperationRequestDto expired{ unknown.operationId, unknown.operation, {}, {},
		std::chrono::steady_clock::now() - std::chrono::milliseconds(1) };
	EXPECT_EQ(EHarnessTerminalStatus::DeadlineExceeded, dispatcher.Dispatch({}, expired).Status());

	class FailingRuntime final : public NoopTmuxRuntime {
	public:
		terminal::tmux::TmuxRuntimeSnapshot Snapshot() const override { throw 17; }
	} failing;
	CHarnessBridgeOperationDispatcher faultBoundary(nullptr, &failing, {});
	const HarnessBridgeOperationRequestDto failingRequest{ request.operationId, request.operation, {},
		*EncodeHarnessBridgeTmuxArgv({ "list-sessions" }), std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	const auto failure = faultBoundary.Dispatch({}, failingRequest);
	EXPECT_EQ(EHarnessTerminalStatus::InternalError, failure.Status());
	// The CLI contains the runtime exception before it reaches the bridge.
	// Verify its complete wire response, including the sanitized diagnostic.
	const auto diagnostic = DecodeHarnessBridgeTmuxResponse(failure.Payload());
	ASSERT_TRUE(diagnostic);
	EXPECT_EQ(1, diagnostic->ExitCode());
	EXPECT_TRUE(diagnostic->StdoutText().empty());
	EXPECT_EQ("sakura-tmux: internal-error\n", diagnostic->StderrText());
	const auto expected = EncodeHarnessBridgeTmuxResponse({ 1, {}, "sakura-tmux: internal-error\n" });
	ASSERT_TRUE(expected);
	EXPECT_EQ(*expected, failure.Payload());
}

TEST(HarnessBridgeOperationDispatcher, CancellationBecomesTerminalAfterRuntimeCallQuiesces)
{
	std::binary_semaphore entered{ 0 }, resume{ 0 };
	BlockingTmuxRuntime runtime(entered, resume);
	CHarnessBridgeOperationDispatcher dispatcher(nullptr, &runtime, {});
	const HarnessBridgeOperationRequestDto request{ { { 2 } }, EHarnessOperationKind::ExecuteTmux, {},
		*EncodeHarnessBridgeTmuxArgv({ "list-sessions" }), std::chrono::steady_clock::now() + std::chrono::seconds(2) };
	HarnessBridgeOperationResponseDto response;
	std::thread worker([&] { response = dispatcher.Dispatch({}, request); });
	EXPECT_TRUE(entered.try_acquire_for(std::chrono::seconds(2)));
	dispatcher.Cancel(request.operationId.value[0]);
	resume.release();
	worker.join();
	EXPECT_EQ(EHarnessTerminalStatus::Cancelled, response.Status());
	EXPECT_TRUE(response.Payload().empty());
	const HarnessBridgeOperationRequestDto following{ request.operationId, request.operation, {},
		*EncodeHarnessBridgeTmuxArgv({ "-V" }), std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, following).Status());
}

TEST(HarnessBridgeOperationDispatcher, DecodingCommitsOnlyCompleteMessagesAndPreservesSessionDeadline)
{
	const HarnessOpaqueId sender{ { 1 } }, recipient{ { 2 } }, id{ { 3 } };
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	const HarnessMessage input{ id, {}, sender, recipient, {}, 0, "new", { 4, 5 }, deadline };
	auto bytes = EncodeHarnessBridgeMessage(input);
	ASSERT_TRUE(bytes);
	const auto sessionDeadline = deadline + std::chrono::seconds(5);
	HarnessMessage decoded{ sender, {}, recipient, sender, {}, 1, "previous", { 6 }, sessionDeadline };
	bytes->push_back(0);
	EXPECT_FALSE(DecodeHarnessBridgeMessage(*bytes, decoded));
	EXPECT_EQ("previous", decoded.Type());
	EXPECT_EQ(sender, decoded.MessageId());
	EXPECT_EQ(sessionDeadline, decoded.Deadline());
	bytes->pop_back();
	ASSERT_TRUE(DecodeHarnessBridgeMessage(*bytes, decoded));
	EXPECT_EQ(id, decoded.MessageId());
	EXPECT_EQ("new", decoded.Type());
	EXPECT_EQ(input.Payload(), decoded.Payload());
	EXPECT_EQ(sessionDeadline, decoded.Deadline());
}

TEST(HarnessBridgeOperationDispatcher, DispatchesTypedBrokerRegistrationAndListing)
{
	CHarnessBridgeBroker broker;
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.Start());
	CHarnessBridgeOperationDispatcher dispatcher(&broker, nullptr, {});
	HarnessOpaqueId endpoint;
	endpoint.value[0] = 7;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	const HarnessBridgeOperationRequestDto registerRequest{ { { 1 } }, EHarnessOperationKind::RegisterEndpoint,
		Target(1), RegistrationPayload(endpoint, "test"), deadline };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, registerRequest).Status());
	HarnessOpaqueId recipient;
	recipient.value[0] = 8;
	const HarnessBridgeOperationRequestDto peerRequest{ { { 3 } }, EHarnessOperationKind::RegisterEndpoint,
		Target(2), RegistrationPayload(recipient, "peer"), deadline };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, peerRequest).Status());

	const HarnessBridgeOperationRequestDto listRequest{ { { 2 } }, EHarnessOperationKind::ListEndpoints,
		peerRequest.target, {}, deadline };
	const auto listed = dispatcher.Dispatch({}, listRequest);
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, listed.Status());
	EXPECT_FALSE(listed.Payload().empty());

	HarnessOpaqueId messageId;
	messageId.value[0] = 9;
	HarnessOpaqueId runId;
	runId.value[0] = 10;
	// A malformed suffix must never publish a partially decoded identity.
	auto malformed = EncodeHarnessBridgeReceiveRequest(recipient, 3);
	ASSERT_TRUE(malformed);
	malformed->push_back(0);
	auto previous = endpoint;
	std::uint16_t count = 2;
	EXPECT_FALSE(DecodeHarnessBridgeReceiveRequest(*malformed, previous, count));
	EXPECT_EQ(endpoint, previous);
	EXPECT_EQ(2u, count);
	auto registrationBytes = registerRequest.payload;
	registrationBytes.pop_back();
	HarnessEndpointRegistration registration{ endpoint, "original", "old", EHarnessGrant::Message, 3 };
	EXPECT_FALSE(DecodeHarnessBridgeEndpointRegistration(registrationBytes, registration));
	EXPECT_EQ(endpoint, registration.EndpointId());
	EXPECT_EQ("original", registration.DisplayName());
	EXPECT_EQ("old", registration.Scope());
	const HarnessRunResult terminal{ runId, EHarnessRunTerminalStatus::Succeeded, 0, 19 };
	auto beginBytes = EncodeHarnessBridgeRunPublish(true, terminal);
	ASSERT_TRUE(beginBytes);
	beginBytes->push_back(1);
	bool begin = false;
	HarnessRunResult previousRun{ endpoint, EHarnessRunTerminalStatus::Failed, 1, 17 };
	EXPECT_FALSE(DecodeHarnessBridgeRunPublish(*beginBytes, begin, previousRun));
	EXPECT_FALSE(begin);
	EXPECT_EQ(endpoint, previousRun.RunId());
	std::vector<std::uint8_t> sendBytes{ 1 };
	PutId(sendBytes, messageId);
	PutId(sendBytes, runId);
	PutId(sendBytes, endpoint);
	PutId(sendBytes, recipient);
	PutId(sendBytes, messageId);
	sendBytes.push_back(0);
	PutU16(sendBytes, 4);
	sendBytes.insert(sendBytes.end(), { 't', 'e', 's', 't' });
	PutU32(sendBytes, 2);
	sendBytes.insert(sendBytes.end(), { 1, 2 });
	const HarnessBridgeOperationRequestDto sendRequest{ { { 4 } }, EHarnessOperationKind::SendEndpointMessage,
		Target(1), std::move(sendBytes), std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, sendRequest).Status());

	std::vector<std::uint8_t> startBytes{ 1, 0 };
	PutId(startBytes, runId);
	const HarnessBridgeOperationRequestDto beginRequest{ { { 5 } }, EHarnessOperationKind::PublishRun, {},
		std::move(startBytes), std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, beginRequest).Status());
	std::vector<std::uint8_t> publishBytes{ 1, 1 };
	PutId(publishBytes, runId);
	publishBytes.push_back(0);
	PutU32(publishBytes, 0);
	PutU64(publishBytes, 1);
	const HarnessBridgeOperationRequestDto publishRequest{ { { 6 } }, EHarnessOperationKind::PublishRun, {},
		std::move(publishBytes), beginRequest.deadline };
	EXPECT_EQ(EHarnessTerminalStatus::Succeeded, dispatcher.Dispatch({}, publishRequest).Status());
	broker.Stop();
}


class TwoSessionTmuxRuntime final : public NoopTmuxRuntime {
public:
	[[nodiscard]] terminal::tmux::TmuxRuntimeSnapshot Snapshot() const override
	{
		std::vector<terminal::tmux::TmuxSessionView> sessions;
		for (const std::uint64_t id : { 1u, 2u }) {
			const terminal::tmux::TmuxPaneView pane{
				{ id * 100 }, { id * 100 }, {}, {}, {}, {}, 0, 0, 0, 0, 0, true, false };
			const terminal::tmux::TmuxWindowView window{ { id * 10 }, {}, 0, 0, 0, {}, true, { pane } };
			sessions.push_back({ { id }, id == 1 ? "user" : "agent", 0, 0, 0, id == 1, false, { window } });
		}
		return { { 1 }, terminal::TerminalSessionId{ 1 }, std::move(sessions) };
	}
};

TEST(HarnessBridgeOperationDispatcher, TmuxImplicitTargetIsTheAuthenticatedCallerPane)
{
	TwoSessionTmuxRuntime runtime;
	CHarnessBridgeOperationDispatcher dispatcher(nullptr, &runtime, {});
	const HarnessBridgeOperationRequestDto request{ { { 3 } }, EHarnessOperationKind::ExecuteTmux,
		Target(2, 200), *EncodeHarnessBridgeTmuxArgv({ "display-message", "-p", "#{pane_id}" }),
		std::chrono::steady_clock::now() + std::chrono::seconds(1) };
	const auto response = dispatcher.Dispatch({}, request);
	ASSERT_EQ(EHarnessTerminalStatus::Succeeded, response.Status());
	const auto decoded = DecodeHarnessBridgeTmuxResponse(response.Payload());
	ASSERT_TRUE(decoded);
	EXPECT_EQ("%200\n", decoded->StdoutText());
}

} // namespace
} // namespace platform::harnessbridge
