/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "platform/controlipc/ControlPlatformRpcServerAdapter.h"
#include "platform/profiles/ControlUserDataProfileRegistry.h"
#include "platform/storage/CInMemoryStorageService.h"

namespace platform::controlipc {
namespace {
constexpr char kProfile[] = "0123456789abcdef0123456789abcdef";
constexpr ControlIpcSessionContext kPeer{ 31, 1701 };

ControlIpcFrame Request(EControlIpcKind kind = EControlIpcKind::SenpRequest)
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind,
		EControlIpcFlags::Request, 41, 9 }, { 1, 0 } };
}

void Hello(IControlIpcSessionHandler& session, ControlIpcSessionContext peer = kPeer)
{
	const ControlIpcFrame frame{ { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::Hello,
		EControlIpcFlags::Request, 41, 0 }, *EncodeControlStorageHello(kProfile) };
	const auto result = session.HandleFrame(peer, frame);
	ASSERT_EQ(1U, result.ResponseFrames().size());
	ASSERT_EQ(EControlIpcKind::HelloAck, result.ResponseFrames().front().Header().Kind());
}

void ExpectError(const ControlIpcFrameDispatchResult& result, EControlIpcTerminalStatus status,
	EControlIpcSessionDecision decision = EControlIpcSessionDecision::Close)
{
	ASSERT_EQ(1U, result.ResponseFrames().size());
	const auto& frame = result.ResponseFrames().front();
	EXPECT_EQ(EControlIpcKind::Error, frame.Header().Kind());
	EXPECT_EQ(EControlIpcFlags::Response | EControlIpcFlags::Terminal, frame.Header().Flags());
	EXPECT_EQ(9U, frame.Header().Generation());
	const auto error = DecodeControlIpcError(frame.Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(status, error->Status());
	EXPECT_TRUE(error->Diagnostic().empty());
	EXPECT_EQ(decision, result.Decision());
}

enum class Failure { None, Refuse, FactoryThrow, DispatchThrow, Empty, Multiple,
	Kind, Generation, RequestId, Version, Flags, Oversize, MalformedError, Decision, Close };

class SenpHandler final : public IControlIpcFrameHandler {
public:
	explicit SenpHandler(Failure failure = Failure::None) : m_failure(failure) {}
	std::unique_ptr<IControlIpcSessionHandler> CreateSession(const ControlIpcSessionContext& context) override
	{
		++m_created;
		m_peer = context;
		if (m_failure == Failure::Refuse) return {};
		if (m_failure == Failure::FactoryThrow) throw std::runtime_error("private failure must not escape");
		return std::make_unique<Session>(*this, context);
	}
	unsigned Created() const noexcept { return m_created; }
	unsigned Destroyed() const noexcept { return m_destroyed; }
	unsigned Calls() const noexcept { return m_calls; }
	ControlIpcSessionContext Peer() const noexcept { return m_peer; }
private:
	class Session final : public IControlIpcSessionHandler {
	public:
		Session(SenpHandler& owner, ControlIpcSessionContext context) : m_owner(owner), m_context(context) {}
		~Session() override { ++m_owner.m_destroyed; }
		ControlIpcFrameDispatchResult HandleFrame(const ControlIpcSessionContext& peer, const ControlIpcFrame& request) override
		{
			++m_owner.m_calls;
			EXPECT_EQ(m_context.SessionId(), peer.SessionId());
			EXPECT_EQ(m_context.ClientProcessId(), peer.ClientProcessId());
			if (m_owner.m_failure == Failure::DispatchThrow) throw std::runtime_error("private tool result");
			const auto& header = request.Header();
			auto major = header.MajorVersion();
			auto generation = header.Generation();
			auto id = header.RequestId();
			auto kind = EControlIpcKind::SenpResponse;
			auto flags = EControlIpcFlags::Response | EControlIpcFlags::Terminal;
			auto payload = request.Payload();
			switch (m_owner.m_failure) {
			case Failure::Kind: kind = EControlIpcKind::ProfileResponse; break;
			case Failure::Generation: ++generation; break;
			case Failure::RequestId: ++id; break;
			case Failure::Version: ++major; break;
			case Failure::Flags: flags = EControlIpcFlags::Response; break;
			case Failure::Oversize: payload.resize(kControlIpcMaximumFrameBytes); break;
			case Failure::MalformedError: kind = EControlIpcKind::Error; break;
			default: break;
			}
			ControlIpcFrame response{ { major, header.MinorVersion(), kind, flags, id, generation }, std::move(payload) };
			if (m_owner.m_failure == Failure::Empty) return {};
			if (m_owner.m_failure == Failure::Multiple) return { { response, response }, EControlIpcSessionDecision::KeepOpen };
			if (m_owner.m_failure == Failure::Decision) return { { response }, static_cast<EControlIpcSessionDecision>(99) };
			return { { std::move(response) }, m_owner.m_failure == Failure::Close
				? EControlIpcSessionDecision::Close : EControlIpcSessionDecision::KeepOpen };
		}
	private:
		SenpHandler& m_owner;
		const ControlIpcSessionContext m_context;
	};
	Failure m_failure;
	ControlIpcSessionContext m_peer{};
	unsigned m_created{}, m_destroyed{}, m_calls{};
};

std::unique_ptr<CControlPlatformRpcServerAdapter> Adapter(std::shared_ptr<SenpHandler> senp = {})
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	auto profiles = std::make_shared<profiles::ControlUserDataProfileRegistry>(storage);
	return std::make_unique<CControlPlatformRpcServerAdapter>(
		ControlStorageRpcSessionIdentity{ kProfile, 9 }, storage, profiles, std::move(senp));
}

TEST(ControlPlatformSenpRpc, HelloPrecedesOneLazySessionAndPipeDestructionReleasesIt)
{
	auto handler = std::make_shared<SenpHandler>();
	auto adapter = Adapter(handler);
	auto session = adapter->CreateSession(kPeer);
	ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::InvalidRequest, EControlIpcSessionDecision::KeepOpen);
	EXPECT_EQ(0U, handler->Created());
	Hello(*session);
	EXPECT_EQ(0U, handler->Created());
	for (int call = 0; call < 2; ++call) {
		const auto result = session->HandleFrame(kPeer, Request());
		ASSERT_EQ(1U, result.ResponseFrames().size());
		EXPECT_EQ(EControlIpcKind::SenpResponse, result.ResponseFrames().front().Header().Kind());
		EXPECT_EQ(41U, result.ResponseFrames().front().Header().RequestId());
		EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, result.Decision());
	}
	EXPECT_EQ(1U, handler->Created());
	EXPECT_EQ(2U, handler->Calls());
	EXPECT_EQ(kPeer.SessionId(), handler->Peer().SessionId());
	EXPECT_EQ(kPeer.ClientProcessId(), handler->Peer().ClientProcessId());
	session.reset();
	EXPECT_EQ(1U, handler->Destroyed());
}

TEST(ControlPlatformSenpRpc, MissingCompositionIsExplicitlyUnsupportedWithoutBreakingStorage)
{
	auto adapter = Adapter();
	auto session = adapter->CreateSession(kPeer);
	Hello(*session);
	ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::UnsupportedVersion, EControlIpcSessionDecision::KeepOpen);
	const ControlIpcFrame request{ Request(EControlIpcKind::StorageSnapshotRequest).Header(), {} };
	const auto result = session->HandleFrame(kPeer, request);
	ASSERT_EQ(1U, result.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::StorageSnapshotResponse, result.ResponseFrames().front().Header().Kind());
}

TEST(ControlPlatformSenpRpc, InvalidEnvelopeOrPeerCannotCreateOrRetryAHandler)
{
	for (int variant = 0; variant < 8; ++variant) {
		SCOPED_TRACE(variant);
		auto handler = std::make_shared<SenpHandler>();
		auto adapter = Adapter(handler);
		auto session = adapter->CreateSession(kPeer);
		Hello(*session);
		const ControlIpcSessionContext peer{ kPeer.SessionId() + (variant == 0 ? 1U : 0U),
			kPeer.ClientProcessId() + (variant == 1 ? 1U : 0U) };
		const auto base = Request();
		auto major = base.Header().MajorVersion();
		auto generation = base.Header().Generation();
		auto id = base.Header().RequestId();
		auto flags = base.Header().Flags();
		auto payload = base.Payload();
		auto status = EControlIpcTerminalStatus::InvalidRequest;
		switch (variant) {
		case 0: status = EControlIpcTerminalStatus::AccessDenied; break;
		case 1: status = EControlIpcTerminalStatus::AccessDenied; break;
		case 2: ++generation; status = EControlIpcTerminalStatus::GenerationMismatch; break;
		case 3: ++major; status = EControlIpcTerminalStatus::UnsupportedVersion; break;
		case 4: id = 0; break;
		case 5: flags = EControlIpcFlags::Request | EControlIpcFlags::Terminal; break;
		case 6: flags = EControlIpcFlags::Response; break;
		case 7: payload.resize(kControlIpcMaximumFrameBytes); break;
		}
		const ControlIpcFrame request{ { major, base.Header().MinorVersion(), base.Header().Kind(), flags, id, generation },
			std::move(payload) };
		ExpectError(session->HandleFrame(peer, request), status);
		ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::ServerStopping);
		EXPECT_EQ(0U, handler->Created());
	}
}

TEST(ControlPlatformSenpRpc, FactoryFailureIsTerminalAndNeverRetried)
{
	for (const auto failure : { Failure::Refuse, Failure::FactoryThrow }) {
		auto handler = std::make_shared<SenpHandler>(failure);
		auto adapter = Adapter(handler);
		auto session = adapter->CreateSession(kPeer);
		Hello(*session);
		ExpectError(session->HandleFrame(kPeer, Request()), failure == Failure::Refuse
			? EControlIpcTerminalStatus::ResourceExhausted : EControlIpcTerminalStatus::InternalError);
		ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::ServerStopping);
		EXPECT_EQ(1U, handler->Created());
		EXPECT_EQ(0U, handler->Calls());
	}
}

TEST(ControlPlatformSenpRpc, DispatchExceptionAndInvalidTerminalDestroyConnectionOwnerOnce)
{
	for (const auto failure : { Failure::DispatchThrow, Failure::Empty, Failure::Multiple,
		Failure::Kind, Failure::Generation, Failure::RequestId, Failure::Version, Failure::Flags, Failure::Oversize,
		Failure::MalformedError, Failure::Decision }) {
		SCOPED_TRACE(static_cast<int>(failure));
		auto handler = std::make_shared<SenpHandler>(failure);
		auto adapter = Adapter(handler);
		auto session = adapter->CreateSession(kPeer);
		Hello(*session);
		ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::InternalError);
		EXPECT_EQ(1U, handler->Destroyed());
		ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::ServerStopping);
		session.reset();
		EXPECT_EQ(1U, handler->Created());
		EXPECT_EQ(1U, handler->Calls());
		EXPECT_EQ(1U, handler->Destroyed());
	}
}

TEST(ControlPlatformSenpRpc, ExplicitCloseReleasesSessionBeforeReturningTerminal)
{
	auto handler = std::make_shared<SenpHandler>(Failure::Close);
	auto adapter = Adapter(handler);
	auto session = adapter->CreateSession(kPeer);
	Hello(*session);
	const auto result = session->HandleFrame(kPeer, Request());
	EXPECT_EQ(EControlIpcSessionDecision::Close, result.Decision());
	EXPECT_EQ(1U, handler->Destroyed());
	ExpectError(session->HandleFrame(kPeer, Request()), EControlIpcTerminalStatus::ServerStopping);
	EXPECT_EQ(1U, handler->Calls());
}

TEST(ControlPlatformSenpRpc, IndependentConnectionsRetainTheirOwnLifetimeAndStopFencesDispatch)
{
	auto handler = std::make_shared<SenpHandler>();
	auto adapter = Adapter(handler);
	auto first = adapter->CreateSession(kPeer);
	const ControlIpcSessionContext otherPeer{ 32, 1702 };
	auto second = adapter->CreateSession(otherPeer);
	Hello(*first);
	Hello(*second, otherPeer);
	(void)first->HandleFrame(kPeer, Request());
	(void)second->HandleFrame(otherPeer, Request());
	first.reset();
	EXPECT_EQ(1U, handler->Destroyed());
	(void)second->HandleFrame(otherPeer, Request());
	EXPECT_EQ(3U, handler->Calls());
	ASSERT_TRUE(adapter->BeginStopping());
	EXPECT_EQ(nullptr, adapter->CreateSession(kPeer));
	ExpectError(second->HandleFrame(otherPeer, Request()), EControlIpcTerminalStatus::ServerStopping);
	EXPECT_EQ(2U, handler->Destroyed());
	EXPECT_EQ(3U, handler->Calls());
	adapter.reset();
	second.reset();
	EXPECT_EQ(2U, handler->Destroyed());
}

} // namespace
} // namespace platform::controlipc
