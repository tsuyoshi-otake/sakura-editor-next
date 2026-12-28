#include "pch.h"

#include <iterator>
#include <sakura/harnessbridge/HarnessBridgeAuthenticatedSession.h>
#include <sakura/harnessbridge/HarnessBridgeClientSession.h>

#include <array>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace platform::harnessbridge {
namespace {

HarnessBridgeTargetDescriptor Target()
{
	return { "default", 2, { 3 }, 4, 5, 6, 7, 8, 9, 10 };
}

HarnessBridgeFrame Hello(const HarnessCapabilityCredential& credential,
	const HarnessBridgeTargetDescriptor& target, const std::array<std::uint8_t, 16>& nonce)
{
	const auto encodedTarget = EncodeHarnessTargetEnvironment(target);
	EXPECT_TRUE(encodedTarget);
	std::string targetBytes;
	std::ranges::transform(*encodedTarget, std::back_inserter(targetBytes),
		[](const auto& item) { return static_cast<char>(item); });
	HarnessBridgeFields fields{
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::Payload),
			std::vector<std::uint8_t>(credential.id.value.begin(), credential.id.value.end()) },
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::CurrentTarget),
			std::vector<std::uint8_t>(targetBytes.begin(), targetBytes.end()) },
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::ClientNonce),
			std::vector<std::uint8_t>(nonce.begin(), nonce.end()) },
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::Grants), { 7, 0, 0, 0 } },
	};
	const auto payload = EncodeHarnessBridgeFields(fields);
	EXPECT_TRUE(payload);
	return { { kHarnessBridgeMajorVersion, kHarnessBridgeMinorVersion,
		EHarnessBridgeFrameKind::Hello, EHarnessBridgeFrameFlags::Request, 11, 0 }, *payload };
}

HarnessBridgeFrame Authenticate(const std::array<std::uint8_t, 32>& digest)
{
	HarnessBridgeFields fields{
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::AuthenticationDigest),
			std::vector<std::uint8_t>(digest.begin(), digest.end()) },
	};
	const auto payload = EncodeHarnessBridgeFields(fields);
	EXPECT_TRUE(payload);
	return { { kHarnessBridgeMajorVersion, kHarnessBridgeMinorVersion,
		EHarnessBridgeFrameKind::Authenticate, EHarnessBridgeFrameFlags::Request, 11, 4 }, *payload };
}

std::vector<std::uint8_t> Transcript(const HarnessBridgeTargetDescriptor& target,
	const std::array<std::uint8_t, 16>& bridgeId, const std::array<std::uint8_t, 16>& clientNonce,
	const std::array<std::uint8_t, 16>& serverNonce)
{
	return BuildHarnessBridgeAuthenticationTranscript(11, 42, bridgeId, target,
		clientNonce, serverNonce, EHarnessGrant::Message | EHarnessGrant::ConsoleRead | EHarnessGrant::SendInput);
}

void ExpectTerminal(const std::vector<HarnessBridgeFrame>& responses, std::uint64_t requestId,
	EHarnessBridgeFrameKind kind, EHarnessTerminalStatus status)
{
	ASSERT_EQ(1u, responses.size());
	const auto& response = responses.front();
	EXPECT_EQ(requestId, response.Header().RequestId());
	EXPECT_EQ(kind, response.Header().Kind());
	EXPECT_EQ(EHarnessBridgeFrameFlags::Response | EHarnessBridgeFrameFlags::Terminal, response.Header().Flags());
	const auto decoded = DecodeHarnessBridgeFields(response.Payload());
	ASSERT_EQ(EHarnessBridgeFieldDecodeOutcome::Decoded, decoded.outcome);
	const auto* field = FindHarnessBridgeField(decoded.Fields(), EHarnessBridgeFieldTag::TerminalStatus);
	ASSERT_NE(nullptr, field);
	ASSERT_EQ(2u, field->Value().size());
	EXPECT_EQ(static_cast<std::uint16_t>(status),
		static_cast<std::uint16_t>(field->Value()[0] | (field->Value()[1] << 8)));
	const auto* payload = FindHarnessBridgeField(decoded.Fields(), EHarnessBridgeFieldTag::Payload);
	if (status == EHarnessTerminalStatus::Succeeded) {
		ASSERT_NE(nullptr, payload);
		ASSERT_EQ(1u, payload->Value().size());
		EXPECT_EQ(0x41u, payload->Value().front());
	} else {
		EXPECT_EQ(nullptr, payload);
	}
}

class FakeDispatcher final : public IHarnessBridgeOperationDispatcher {
public:
	enum class Mode { Succeed, Throw };
	explicit FakeDispatcher(Mode mode) noexcept : m_mode(mode) {}

	HarnessBridgeOperationResponseDto Dispatch(const HarnessBridgeSessionContext&,
		const HarnessBridgeOperationRequestDto& request) override
	{
		++m_dispatchCount;
		m_lastOperation = request.operation;
		if (m_mode == Mode::Throw) throw std::runtime_error("dispatch detail");
		return { EHarnessTerminalStatus::Succeeded, { 0x41 } };
	}
	void Cancel(std::uint64_t) noexcept override {}
	int DispatchCount() const noexcept { return m_dispatchCount; }
	EHarnessOperationKind LastOperation() const noexcept { return m_lastOperation; }

private:
	const Mode m_mode;
	int m_dispatchCount = 0;
	EHarnessOperationKind m_lastOperation = EHarnessOperationKind::QueryOperation;
};

void ExerciseDeduplicatedDispatch(FakeDispatcher::Mode mode, EHarnessTerminalStatus expected)
{
	const auto target = Target();
	// Before CreateProcess returns, the job owns the capability. The session
	// must separately prove the connecting descendant belongs to that job.
	const auto context = HarnessCapabilityContext::ForTerminalJob(target);
	CHarnessBridgeCapabilityStore store;
	const auto credential = store.Issue(context,
		EHarnessGrant::Message | EHarnessGrant::ConsoleRead | EHarnessGrant::SendInput, {});
	ASSERT_TRUE(credential);
	const HarnessBridgeSessionFences fences{ target, { 12 } };
	HarnessBridgePeerProcessCallbacks callbacks;
	callbacks.queryCreationTime = [](std::uint32_t pid) -> std::optional<std::uint64_t> {
		return pid == 42 ? std::optional<std::uint64_t>{ 99 } : std::nullopt;
	};
	callbacks.isJobMember = [](const HarnessBridgeTargetDescriptor&, std::uint32_t pid,
		std::uint64_t creation) { return pid == 42 && creation == 99; };
	auto dispatcher = std::make_shared<FakeDispatcher>(mode);
	CHarnessBridgeAuthenticatedSession session(fences, store, callbacks, dispatcher, {});
	const HarnessBridgeSessionContext peer{ 123, 42 };
	std::array<std::uint8_t, 16> clientNonce{};
	clientNonce[0] = 21;
	std::vector<HarnessBridgeFrame> responses;
	EXPECT_TRUE(session.HandleFrame(peer, Hello(*credential, target, clientNonce), responses).success);
	ASSERT_EQ(EHarnessBridgeAuthenticationState::ChallengeSent, session.State());
	ASSERT_EQ(1u, responses.size());
	const auto challengeFields = DecodeHarnessBridgeFields(responses[0].Payload());
	ASSERT_EQ(EHarnessBridgeFieldDecodeOutcome::Decoded, challengeFields.outcome);
	const auto* serverField = FindHarnessBridgeField(challengeFields.Fields(), EHarnessBridgeFieldTag::ServerNonce);
	ASSERT_NE(nullptr, serverField);
	ASSERT_EQ(16u, serverField->Value().size());
	std::array<std::uint8_t, 16> serverNonce{};
	std::copy(serverField->Value().begin(), serverField->Value().end(), serverNonce.begin());
	const auto digest = store.ComputeAuthenticationDigest(credential->id,
		Transcript(target, fences.bridgeId, clientNonce, serverNonce), std::chrono::steady_clock::now());
	ASSERT_TRUE(digest);
	responses.clear();
	EXPECT_TRUE(session.HandleFrame(peer, Authenticate(*digest), responses).success);
	ASSERT_EQ(EHarnessBridgeAuthenticationState::Ready, session.State());
	ASSERT_EQ(1u, responses.size());

	HarnessOpaqueId operationId;
	operationId.value[0] = 88;
	HarnessBridgeFields fields{
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::OperationKind), { static_cast<std::uint8_t>(EHarnessOperationKind::Capture), static_cast<std::uint8_t>(static_cast<std::uint16_t>(EHarnessOperationKind::Capture) >> 8) } },
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::OperationId), { operationId.value.begin(), operationId.value.end() } },
		{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::TimeoutMs), { 0xe8, 0x03, 0, 0 } },
	};
	const auto operationPayload = EncodeHarnessBridgeFields(fields);
	ASSERT_TRUE(operationPayload);
	const auto operation = [&](std::uint64_t requestId) {
		return HarnessBridgeFrame::Request(EHarnessBridgeFrameKind::OperationRequest, requestId, 4, *operationPayload);
	};
	responses.clear();
	EXPECT_TRUE(session.HandleFrame(peer, operation(12), responses).success);
	ASSERT_EQ(1, dispatcher->DispatchCount());
	ASSERT_EQ(EHarnessOperationKind::Capture, dispatcher->LastOperation());
	ExpectTerminal(responses, 12, EHarnessBridgeFrameKind::OperationResponse, expected);
	ASSERT_TRUE(session.IsReady());

	// A duplicate preserves the first result under the new correlation ID.
	EXPECT_TRUE(session.HandleFrame(peer, operation(13), responses).success);
	ExpectTerminal(responses, 13, EHarnessBridgeFrameKind::OperationResponse, expected);
	EXPECT_EQ(1, dispatcher->DispatchCount());

	store.Revoke(credential->id);
	EXPECT_TRUE(session.HandleFrame(peer, operation(14), responses).success);
	ExpectTerminal(responses, 14, EHarnessBridgeFrameKind::Error, EHarnessTerminalStatus::AccessDenied);
	EXPECT_EQ(EHarnessBridgeAuthenticationState::Closed, session.State());
	EXPECT_EQ(1, dispatcher->DispatchCount());
	EXPECT_FALSE(session.HandleFrame(peer, operation(14), responses).success);
	EXPECT_TRUE(responses.empty());
}

TEST(HarnessBridgeAuthenticatedSession, PerformsChallengeHmacReadyAndDeduplicatedDispatch)
{
	ExerciseDeduplicatedDispatch(FakeDispatcher::Mode::Succeed, EHarnessTerminalStatus::Succeeded);
}

TEST(HarnessBridgeAuthenticatedSession, DispatcherExceptionHasOneCachedTerminalResponse)
{
	ExerciseDeduplicatedDispatch(FakeDispatcher::Mode::Throw, EHarnessTerminalStatus::InternalError);
}

TEST(HarnessBridgeAuthenticatedSession, PeerLookupFailureClosesWithOneTerminalError)
{
	const auto target = Target();
	const HarnessBridgeSessionFences fences{ target, { 13 } };
	CHarnessBridgeCapabilityStore store;
	HarnessBridgePeerProcessCallbacks callbacks{
		[](std::uint32_t) -> std::optional<std::uint64_t> { throw std::runtime_error("lookup detail"); },
		[](const HarnessBridgeTargetDescriptor&, std::uint32_t, std::uint64_t) { return true; },
	};
	CHarnessBridgeAuthenticatedSession session(fences, store, callbacks, nullptr, {});
	const HarnessCapabilityCredential credential{ HarnessOpaqueId{ { 1 } }, {}, EHarnessGrant::None };
	std::array<std::uint8_t, 16> nonce{};
	nonce[0] = 1;
	const auto hello = Hello(credential, target, nonce);
	std::vector<HarnessBridgeFrame> responses;
	ASSERT_TRUE(session.HandleFrame({ 1, 42 }, hello, responses).success);
	ExpectTerminal(responses, 11, EHarnessBridgeFrameKind::Error, EHarnessTerminalStatus::InternalError);
	EXPECT_EQ(EHarnessBridgeAuthenticationState::Closed, session.State());
	EXPECT_FALSE(session.HandleFrame({ 1, 42 }, hello, responses).success);
	EXPECT_TRUE(responses.empty());
}

TEST(HarnessBridgeAuthenticatedSession, DispatcherFactoryExceptionCreatesNoSession)
{
	CHarnessBridgeCapabilityStore store;
	int calls = 0;
	CHarnessBridgeAuthenticatedSessionFactory factory({ Target(), {} }, store, {},
		[&](const HarnessBridgeSessionContext&, const HarnessBridgeFrame&)
			-> std::shared_ptr<IHarnessBridgeOperationDispatcher> {
			++calls;
			throw std::runtime_error("factory detail");
		}, {});
	const auto hello = HarnessBridgeFrame::Request(EHarnessBridgeFrameKind::Hello, 0, 0, {});
	EXPECT_FALSE(factory.CreateSession({ 1, 42 }, hello));
	EXPECT_EQ(1, calls);
}

TEST(HarnessBridgeAuthenticatedSession, RevocationRetiresOnlyTheNamedGrantUntilRevokeAll)
{
	const auto target = Target();
	HarnessCapabilityContext context{ target.bridgeEpoch, target.runtimeGeneration, target.sessionId,
		target.paneId, 42, 99 };
	CHarnessBridgeCapabilityStore store;
	const auto first = store.Issue(context, EHarnessGrant::ConsoleRead, {});
	const auto second = store.Issue(context, EHarnessGrant::ConsoleRead, {});
	ASSERT_TRUE(first && second);
	const auto& reader = store;
	const auto now = std::chrono::steady_clock::now();
	EXPECT_EQ(2u, reader.Size());
	store.Revoke(first->id);
	store.Revoke(first->id);
	EXPECT_EQ(1u, reader.Size());
	EXPECT_EQ(EHarnessCapabilityCheck::Invalid, reader.Check(*first, context, EHarnessGrant::ConsoleRead, now));
	EXPECT_EQ(EHarnessCapabilityCheck::Granted, reader.Check(*second, context, EHarnessGrant::ConsoleRead, now));
	store.RevokeAll();
	EXPECT_EQ(0u, reader.Size());
	EXPECT_EQ(EHarnessCapabilityCheck::Invalid, reader.Check(*second, context, EHarnessGrant::ConsoleRead, now));
}

TEST(HarnessBridgeAuthenticatedSession, ClientRejectsMalformedMetadataBeforeOpeningAPipe)
{
	CHarnessBridgeClientSession client;
	const auto result = client.Connect(L"", L"", L"");
	EXPECT_FALSE(result.succeeded);
	EXPECT_EQ(EHarnessTerminalStatus::InvalidRequest, result.status);
	EXPECT_FALSE(client.IsReady());
	client.Close();
	client.Close();
	EXPECT_FALSE(client.IsReady());
	const auto operation = client.Execute(EHarnessOperationKind::QueryOperation, {}, std::chrono::seconds(1));
	EXPECT_EQ(EHarnessTerminalStatus::AccessDenied, operation.Status());
	EXPECT_TRUE(operation.Payload().empty());
}

TEST(HarnessBridgeAuthenticatedSession, AuthenticationFailureIsTerminalAndClosed)
{
	const auto target = Target();
	HarnessCapabilityContext context{ target.bridgeEpoch, target.runtimeGeneration, target.sessionId,
		target.paneId, 42, 99 };
	CHarnessBridgeCapabilityStore store;
	const auto credential = store.Issue(context, EHarnessGrant::ConsoleRead, {});
	ASSERT_TRUE(credential);
	const HarnessBridgeSessionFences fences{ target, { 13 } };
	HarnessBridgePeerProcessCallbacks callbacks{
		[](std::uint32_t) -> std::optional<std::uint64_t> { return 99; },
		[](const HarnessBridgeTargetDescriptor&, std::uint32_t, std::uint64_t) { return true; },
	};
	CHarnessBridgeAuthenticatedSession session(fences, store, callbacks, nullptr, {});
	std::vector<HarnessBridgeFrame> responses;
	std::array<std::uint8_t, 16> nonce{};
	nonce[0] = 1;
	ASSERT_TRUE(session.HandleFrame({ 1, 42 }, Hello(*credential, target, nonce), responses).success);
	std::array<std::uint8_t, 32> badDigest{};
	responses.clear();
	EXPECT_TRUE(session.HandleFrame({ 1, 42 }, Authenticate(badDigest), responses).success);
	EXPECT_EQ(EHarnessBridgeAuthenticationState::Closed, session.State());
	ASSERT_EQ(1u, responses.size());
	EXPECT_EQ(EHarnessBridgeFrameKind::Error, responses[0].Header().Kind());
	EXPECT_NE(EHarnessBridgeFrameFlags::None, responses[0].Header().Flags() & EHarnessBridgeFrameFlags::Terminal);
}

} // namespace
} // namespace platform::harnessbridge
