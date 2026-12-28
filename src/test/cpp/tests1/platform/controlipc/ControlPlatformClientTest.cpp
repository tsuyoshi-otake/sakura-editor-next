/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/controlipc/ControlIpcSecurity.h>
#include "platform/controlipc/ControlPlatformClient.h"

#include <chrono>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace platform::controlipc {
namespace {

constexpr wchar_t kProfileHash[] = L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kProfileAuthorityId[] = "0123456789abcdef0123456789abcdef";
constexpr char kOtherProfileAuthorityId[] = "fedcba9876543210fedcba9876543210";

ControlPlatformEndpointSnapshot Endpoint(std::uint64_t generation = 7, std::string authority = kProfileAuthorityId)
{
	return { ::GetCurrentProcessId(), generation, ControlPlatformEndpointLifecycle::Accepting,
		kProfileHash, BuildControlPipeName(kProfileHash), std::move(authority) };
}

ControlIpcFrame Response(const ControlIpcFrame& request, EControlIpcKind kind, std::uint64_t generation,
	std::vector<std::uint8_t> payload = {})
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, request.Header().RequestId(), generation }, std::move(payload) };
}

std::vector<std::uint8_t> ProfileResponsePayload(const ControlProfileRpcResponse& response)
{
	const auto encoded = EncodeControlProfileRpcResponse(response);
	EXPECT_TRUE(encoded.has_value());
	if (!encoded) return {};
	const auto fields = EncodeControlIpcFields({ { static_cast<std::uint16_t>(EControlIpcFieldTag::ProfilePayload), *encoded } });
	EXPECT_TRUE(fields.has_value());
	return fields.value_or(std::vector<std::uint8_t>{});
}

ControlProfileRpcRequest ResolveProfileRequest()
{
	return { EControlProfileRpcOperation::Resolve, {}, {}, L"profile-a" };
}

ControlProfileRpcRequest RenameProfileRequest(std::string operationId = "profile-operation-a")
{
	return { EControlProfileRpcOperation::Rename, { std::move(operationId), 1 }, {}, L"profile-a", L"Renamed" };
}

class Script final {
	friend class CScriptedChannel;

public:
	void Queue(std::vector<ControlIpcFrame> frames) { responses.push_back(std::move(frames)); }
	void OnConnect(std::function<void()> callback) { onConnect = std::move(callback); }
	using ReplyObserver = std::function<void(const ControlIpcFrame&, std::vector<ControlIpcFrame>&)>;
	void OnReply(ReplyObserver callback) { onReply = std::move(callback); }
	void FailConnect(EControlIpcTransportDisconnectReason reason, std::uint32_t error, std::wstring diagnostic)
	{
		connectResult = { false, reason, error, std::move(diagnostic) };
	}
	[[nodiscard]] const std::vector<ControlIpcFrame>& Requests() const noexcept { return requests; }
	[[nodiscard]] int ConnectCount() const noexcept { return connectCalls; }
	[[nodiscard]] int CloseCount() const noexcept { return closeCalls; }
	[[nodiscard]] int LastClosedConnection() const noexcept { return lastClosed; }

private:
	std::deque<std::vector<ControlIpcFrame>> responses;
	std::vector<ControlIpcFrame> requests;
	ControlIpcTransportResult connectResult{ true, EControlIpcTransportDisconnectReason::None, 0, L"" };
	int connectCalls = 0;
	int closeCalls = 0;
	int lastClosed = 0;
	std::function<void()> onConnect;
	ReplyObserver onReply;
};

class CScriptedEndpointReader final : public IControlPlatformEndpointReader {
public:
	void Publish(ControlPlatformEndpointSnapshot value) { endpoint = std::move(value); }
	void FailRead() noexcept { throwOnRead = true; }
	void Reject(EControlPlatformEndpointDiscoveryDisposition reason, std::uint32_t error)
	{
		detailedResult = { reason, std::nullopt, error, L"untrusted diagnostic" };
	}
	[[nodiscard]] std::uint64_t LastMinimumGeneration() const noexcept { return lastMinimumGeneration; }

	std::optional<ControlPlatformEndpointSnapshot> Read(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		lastMinimumGeneration = requirements.minimumGeneration;
		if (throwOnRead) throw std::runtime_error("endpoint reader failed");
		return endpoint;
	}

	ControlPlatformEndpointDiscoveryResult ReadDetailed(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		if (detailedResult) {
			lastMinimumGeneration = requirements.minimumGeneration;
			return *detailedResult;
		}
		return IControlPlatformEndpointReader::ReadDetailed(requirements);
	}

private:
	std::optional<ControlPlatformEndpointSnapshot> endpoint = Endpoint();
	std::uint64_t lastMinimumGeneration = 0;
	bool throwOnRead = false;
	std::optional<ControlPlatformEndpointDiscoveryResult> detailedResult;
};

class CScriptedChannel final : public IControlPlatformClientChannel {
public:
	explicit CScriptedChannel(std::shared_ptr<Script> script) : m_script(std::move(script)) {}

	ControlIpcTransportResult Connect(const ControlPlatformEndpointSnapshot&, std::chrono::milliseconds) override
	{
		m_connection = ++m_script->connectCalls;
		if (m_script->onConnect) m_script->onConnect();
		return m_script->connectResult;
	}

	ControlIpcTransportResult Exchange(const ControlIpcFrame& request, std::vector<ControlIpcFrame>& responses,
		std::chrono::milliseconds) override
	{
		m_script->requests.push_back(request);
		if (m_script->responses.empty()) return { false, EControlIpcTransportDisconnectReason::IoError, 0, L"script exhausted" };
		responses = std::move(m_script->responses.front());
		m_script->responses.pop_front();
		for (auto& response : responses) {
			// Tests describe only kind/generation/payload; request correlation is owned by the fake transport.
			response = std::move(response).ForRequest(request.Header().RequestId());
		}
		if (m_script->onReply) m_script->onReply(request, responses);
		return { true, EControlIpcTransportDisconnectReason::None, 0, L"" };
	}

	void Close() noexcept override
	{
		++m_script->closeCalls;
		m_script->lastClosed = m_connection;
	}

private:
	int m_connection = 0;
	std::shared_ptr<Script> m_script;
};

ControlPlatformClientOptions Options(std::shared_ptr<Script> script,
	std::chrono::steady_clock::time_point& now, std::uint32_t retries = 3,
	std::uint64_t minimumGeneration = 0, ControlPlatformConnectionPolicy::Clock clock = {})
{
	if (!clock) clock = [&now] { return now; };
	const ControlPlatformRetryPolicy retry{ 0, retries, std::chrono::milliseconds(10), std::chrono::milliseconds(40) };
	return { kProfileAuthorityId, kProfileHash, minimumGeneration,
		{ retry, std::chrono::milliseconds(10), [script] { return std::make_unique<CScriptedChannel>(script); },
			std::move(clock) } };
}

storage::StorageSnapshot Snapshot(std::uint64_t generation, std::uint64_t entryRevision = 1)
{
	return { generation, 1, { { { storage::EStorageScope::Profile, "profile-a", "tests", "theme" },
		storage::EStorageTarget::User, "dark", entryRevision } } };
}

void QueueHealthyBootstrap(const std::shared_ptr<Script>& script, std::uint64_t generation = 7)
{
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto snapshot = EncodeControlStorageSnapshotResponse(Snapshot(generation));
	ASSERT_TRUE(hello);
	ASSERT_TRUE(snapshot);
	// request IDs are filled by CScriptedChannel on exchange.
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 1, generation }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageSnapshotResponse,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2, generation }, *snapshot } });
}

TEST(ControlPlatformClient, DiscoversPinsGenerationAndReplacesCacheFromOneFullSnapshot)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);

	const auto result = client.EnsureReady();
	EXPECT_EQ(EControlPlatformClientOutcome::Ready, result.Outcome());
	EXPECT_EQ(EControlPlatformClientState::Ready, client.GetState());
	EXPECT_EQ(7u, client.GetPinnedGeneration());
	EXPECT_EQ(7u, cache.GetGeneration());
	EXPECT_EQ(1u, cache.GetRevision());
	EXPECT_EQ(1, script->ConnectCount());
	EXPECT_EQ(2u, script->Requests().size());
	EXPECT_EQ(EControlPlatformClientOutcome::AlreadyReady, client.EnsureReady().Outcome());
}

TEST(ControlPlatformClient, AppliesFrozenDescriptorGenerationAsTheInitialAntiRollbackFloor)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 9);
	CScriptedEndpointReader endpointReader;
	endpointReader.Publish(Endpoint(9));
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	auto options = Options(script, now, 3, 9);
	CControlPlatformClient client(std::move(options), endpointReader, cache);

	EXPECT_EQ(EControlPlatformClientOutcome::Ready, client.EnsureReady().Outcome());
	EXPECT_EQ(9u, endpointReader.LastMinimumGeneration());
	EXPECT_EQ(9u, client.GetPinnedGeneration());
	EXPECT_EQ(9u, cache.GetGeneration());
}

TEST(ControlPlatformClient, RejectsProfileMismatchAndInvalidatesOnGenerationMismatch)
{
	auto now = std::chrono::steady_clock::time_point{};
	{
		auto script = std::make_shared<Script>();
		const auto wrongProfile = EncodeControlStorageHello(kOtherProfileAuthorityId);
		ASSERT_TRUE(wrongProfile);
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 1, 7 }, *wrongProfile } });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		cache.Replace(Snapshot(6));
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
		EXPECT_EQ(0u, cache.GetGeneration());
	}
	{
		auto script = std::make_shared<Script>();
		const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
		const auto mismatchedSnapshot = EncodeControlStorageSnapshotResponse(Snapshot(8));
		ASSERT_TRUE(hello);
		ASSERT_TRUE(mismatchedSnapshot);
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 1, 7 }, *hello } });
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageSnapshotResponse,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2, 7 }, *mismatchedSnapshot } });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		cache.Replace(Snapshot(6));
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, client.EnsureReady().Outcome());
		EXPECT_EQ(EControlPlatformClientState::ReconnectRequired, client.GetState());
		EXPECT_TRUE(client.GetNextRetryTime().has_value());
		EXPECT_EQ(0u, cache.GetGeneration());
		EXPECT_EQ(0u, cache.GetRevision());
	}
}

TEST(ControlPlatformClient, RejectsEndpointProfileMismatchOrMalformedIdentityBeforePipeConnection)
{
	for (const std::string endpointProfileId : {
		std::string(kOtherProfileAuthorityId),
		std::string("0123456789abcdef0123456789abcdeF"),
		std::string{},
	}) {
		auto script = std::make_shared<Script>();
		CScriptedEndpointReader endpointReader;
		endpointReader.Publish(Endpoint(7, endpointProfileId));
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), endpointReader, cache);

		const auto result = client.EnsureReady();
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, result.Outcome());
		EXPECT_EQ(EControlIpcTerminalStatus::ProfileMismatch, result.TerminalStatus());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
		EXPECT_EQ(0, script->ConnectCount());
		EXPECT_EQ(0u, script->Requests().size());
	}
}

TEST(ControlPlatformClient, DeduplicatesReentrantCallersAndShutdownWinsOverInFlightWork)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	auto client = std::make_unique<CControlPlatformClient>(Options(script, now), endpointReader, cache);
	ControlPlatformClientResult second;
	script->OnConnect([&] { second = client->EnsureReady(); });
	EXPECT_EQ(EControlPlatformClientOutcome::Ready, client->EnsureReady().Outcome());
	EXPECT_EQ(EControlPlatformClientOutcome::ConnectionInFlight, second.Outcome());
	EXPECT_EQ(1, script->ConnectCount());

	auto stoppingScript = std::make_shared<Script>();
	CScriptedEndpointReader stoppingReader;
	storage::CStorageSnapshotCache stoppingCache;
	auto stoppingClient = std::make_unique<CControlPlatformClient>(Options(stoppingScript, now), stoppingReader, stoppingCache);
	stoppingScript->OnConnect([&] { stoppingClient->Stop(); });
	EXPECT_EQ(EControlPlatformClientOutcome::Stopped, stoppingClient->EnsureReady().Outcome());
	EXPECT_EQ(EControlPlatformClientState::Stopped, stoppingClient->GetState());
	EXPECT_GE(stoppingScript->CloseCount(), 1);
	EXPECT_FALSE(stoppingClient->GetNextRetryTime().has_value());
	EXPECT_EQ(EControlPlatformClientOutcome::Stopped, stoppingClient->EnsureReady().Outcome());
}

TEST(ControlPlatformClient, ActiveResnapshotFencesTheOldAttemptBeforeItCanPublishReady)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	cache.Replace(Snapshot(6));
	auto now = std::chrono::steady_clock::time_point{};
	auto client = std::make_unique<CControlPlatformClient>(Options(script, now), endpointReader, cache);
	ControlPlatformClientResult resnapshot;
	script->OnConnect([&] { resnapshot = client->RequireResnapshot(8); });

	const auto result = client->EnsureReady();

	EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, resnapshot.Outcome());
	EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, result.Outcome());
	EXPECT_EQ(EControlPlatformClientState::ReconnectRequired, client->GetState());
	EXPECT_EQ(0u, client->GetPinnedGeneration());
	EXPECT_EQ(0u, cache.GetGeneration());
	EXPECT_EQ(0u, script->Requests().size());
	EXPECT_GE(script->CloseCount(), 1);
}

TEST(ControlPlatformClient, RejectsMalformedSnapshotBeforeTheCacheCanBecomeReady)
{
	auto script = std::make_shared<Script>();
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto malformed = Snapshot(7, 0);
	const auto encoded = EncodeControlStorageSnapshotResponse(malformed);
	ASSERT_TRUE(hello);
	ASSERT_TRUE(encoded);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 1, 7 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageSnapshotResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2, 7 }, *encoded } });
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);

	const auto result = client.EnsureReady();

	EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, result.Outcome());
	EXPECT_EQ(EControlIpcTerminalStatus::ProtocolError, result.TerminalStatus());
	EXPECT_EQ(0u, cache.GetGeneration());
	EXPECT_EQ(0u, cache.GetRevision());
}

TEST(ControlPlatformClient, PreservesTypedDiscoveryAndTransportFailuresWithoutDiagnosticParsing)
{
	auto now = std::chrono::steady_clock::time_point{};
	for (const auto disposition : {
		EControlPlatformEndpointDiscoveryDisposition::NotPublished,
		EControlPlatformEndpointDiscoveryDisposition::NotAccepting,
		EControlPlatformEndpointDiscoveryDisposition::DeadOrStale,
		EControlPlatformEndpointDiscoveryDisposition::Busy,
		EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
	}) {
		auto script = std::make_shared<Script>();
		CScriptedEndpointReader endpointReader;
		endpointReader.Reject(disposition, ERROR_RETRY);
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);

		const auto result = client.EnsureReady();
		EXPECT_EQ(EControlPlatformClientOutcome::RetryScheduled, result.Outcome());
		EXPECT_EQ(disposition, result.DiscoveryDisposition());
		EXPECT_EQ(EControlIpcTransportDisconnectReason::None, result.TransportReason());
		EXPECT_TRUE(client.GetNextRetryTime().has_value());
		EXPECT_EQ(0, script->ConnectCount());
	}
	for (const auto disposition : {
		EControlPlatformEndpointDiscoveryDisposition::InvalidDescriptor,
		EControlPlatformEndpointDiscoveryDisposition::Closed,
		EControlPlatformEndpointDiscoveryDisposition::AccessDenied,
		EControlPlatformEndpointDiscoveryDisposition::SecurityRejected,
		EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi,
	}) {
		auto script = std::make_shared<Script>();
		CScriptedEndpointReader endpointReader;
		endpointReader.Reject(disposition, ERROR_ACCESS_DENIED);
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);

		const auto result = client.EnsureReady();
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, result.Outcome());
		EXPECT_EQ(disposition, result.DiscoveryDisposition());
		EXPECT_FALSE(client.GetNextRetryTime().has_value());
		EXPECT_EQ(0, script->ConnectCount());
	}
	for (const auto [reason, expected] : {
		std::pair{ EControlIpcTransportDisconnectReason::PeerClosed, EControlPlatformClientOutcome::RetryScheduled },
		std::pair{ EControlIpcTransportDisconnectReason::AccessDenied, EControlPlatformClientOutcome::Unavailable },
		std::pair{ EControlIpcTransportDisconnectReason::ProtocolError, EControlPlatformClientOutcome::Unavailable },
	}) {
		auto script = std::make_shared<Script>();
		script->FailConnect(reason, ERROR_ACCESS_DENIED, L"untrusted diagnostic");
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);

		const auto result = client.EnsureReady();
		EXPECT_EQ(expected, result.Outcome());
		EXPECT_EQ(reason, result.TransportReason());
		EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::Discovered, result.DiscoveryDisposition());
	}
}

TEST(ControlPlatformClient, ReconnectRequiredSchedulesABoundedRetryDeadline)
{
	auto script = std::make_shared<Script>();
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 1, 8 }, *hello } });
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);

	const auto first = client.EnsureReady();
	EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, first.Outcome());
	const auto retry = client.GetNextRetryTime();
	ASSERT_TRUE(retry);
	EXPECT_GT(*retry, now);
	EXPECT_EQ(EControlPlatformClientOutcome::RetryScheduled, client.EnsureReady().Outcome());
	EXPECT_EQ(1, script->ConnectCount());
}

TEST(ControlPlatformClient, InjectedExceptionsReachUnavailableAndClearInFlightState)
{
	auto now = std::chrono::steady_clock::time_point{};
	{
		auto script = std::make_shared<Script>();
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		cache.Replace(Snapshot(6));
		auto options = Options(script, now, 3, 0, []() -> std::chrono::steady_clock::time_point {
			throw std::runtime_error("clock");
		});
		CControlPlatformClient client(std::move(options), endpointReader, cache);
		EXPECT_EQ(0u, cache.GetGeneration());
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
	}
	{
		auto script = std::make_shared<Script>();
		CScriptedEndpointReader endpointReader;
		endpointReader.FailRead();
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
	}
	{
		auto script = std::make_shared<Script>();
		script->OnConnect([] { throw std::runtime_error("connect failed unexpectedly"); });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
	}
	{
		auto script = std::make_shared<Script>();
		script->OnConnect([] { throw 42; });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		const auto failed = client.EnsureReady();
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, failed.Outcome());
		EXPECT_EQ(EControlIpcTerminalStatus::InternalError, failed.TerminalStatus());
		EXPECT_GE(script->CloseCount(), 1);
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(1, script->ConnectCount());
	}
}

TEST(ControlPlatformClient, BoundsRetryWithoutSleepingAndRejectsMultipleTerminalFrames)
{
	auto now = std::chrono::steady_clock::time_point{};
	{
		auto script = std::make_shared<Script>();
		script->FailConnect(EControlIpcTransportDisconnectReason::ConnectFailed, 0, L"unavailable");
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now, 2), endpointReader, cache);
		EXPECT_EQ(EControlPlatformClientOutcome::RetryScheduled, client.EnsureReady().Outcome());
		const auto firstRetry = client.GetNextRetryTime();
		ASSERT_TRUE(firstRetry);
		EXPECT_EQ(EControlPlatformClientOutcome::RetryScheduled, client.EnsureReady().Outcome());
		EXPECT_EQ(1, script->ConnectCount());
		now = *firstRetry;
		EXPECT_EQ(EControlPlatformClientOutcome::RetryScheduled, client.EnsureReady().Outcome());
		const auto secondRetry = client.GetNextRetryTime();
		ASSERT_TRUE(secondRetry);
		EXPECT_GT(*secondRetry, *firstRetry);
		now = *secondRetry;
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, client.EnsureReady().Outcome());
		EXPECT_EQ(3, script->ConnectCount());
	}
	{
		auto script = std::make_shared<Script>();
		const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
		ASSERT_TRUE(hello);
		auto one = Response({ { 1, 0, EControlIpcKind::Hello, EControlIpcFlags::Request, 1, 0 }, {} }, EControlIpcKind::HelloAck, 7, *hello);
		auto two = one;
		script->Queue({ one, two });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		const auto result = client.EnsureReady();
		EXPECT_EQ(EControlPlatformClientOutcome::Unavailable, result.Outcome());
		EXPECT_EQ(EControlIpcTerminalStatus::ProtocolError, result.TerminalStatus());
		EXPECT_EQ(EControlPlatformClientState::Unavailable, client.GetState());
	}
}

TEST(ControlPlatformClient, ExposesMutationReplayContractWithoutTransportReplay)
{
	storage::StorageMutationRequest request{ "operation-a", 0,
		{ { { storage::EStorageScope::Profile, "profile-a", "tests", "key" }, storage::EStorageTarget::User, "value" } } };
	EXPECT_TRUE(CControlPlatformClient::IsMutationRequestReplaySafe(request));
	EXPECT_EQ(EControlPlatformRetryClass::MutationRetryWithSameOperationId,
		CControlPlatformClient::ClassifyAmbiguousMutationTransportFailure(request));
	EXPECT_EQ(EControlPlatformRetryClass::None,
		CControlPlatformClient::ClassifyMutationResult(request,
			storage::StorageMutationResult{ storage::EStorageMutationStatus::Failed }));
	EXPECT_EQ(EControlPlatformRetryClass::MutationConflictDoNotRetry,
		CControlPlatformClient::ClassifyMutationResult(request,
			storage::StorageMutationResult{ storage::EStorageMutationStatus::Conflict }));
	const storage::StorageMutationRequest missingId{ {}, 0, request.Mutations() };
	EXPECT_FALSE(CControlPlatformClient::IsMutationRequestReplaySafe(missingId));
	EXPECT_EQ(EControlPlatformRetryClass::None,
		CControlPlatformClient::ClassifyAmbiguousMutationTransportFailure(missingId));

	EXPECT_FALSE(CControlPlatformClient::IsMutationRequestReplaySafe({
		std::string(storage::kMaximumStorageOperationIdBytes + 1, 'x'), 0, request.Mutations() }));
	const auto& item = request.Mutations().front();
	EXPECT_FALSE(CControlPlatformClient::IsMutationRequestReplaySafe({ "operation-b", 0, { item, item } }));
	EXPECT_FALSE(CControlPlatformClient::IsMutationRequestReplaySafe({
		"operation-b", 0, { { item.Address(), item.Target(), std::string("\xff", 1) } } }));
}

TEST(ControlPlatformClient, AppliesReadyOnlyMutationOverFreshHelloChannelAndUpdatesCache)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	storage::StorageMutationRequest request{ "layout-operation-a", 1,
		{ { { storage::EStorageScope::Profile, "profile-a", "workbench.layout", "state" },
			storage::EStorageTarget::User, "{\"version\":1}" } } };
	const auto& item = request.Mutations().front();
	const storage::StorageMutationResult storageResult{ storage::EStorageMutationStatus::Succeeded, 2, false, {},
		storage::StorageChangeBatch{ 7, 1, 2, { { item.Address(), storage::EStorageTarget::User,
			storage::StorageEntry{ item.Address(), storage::EStorageTarget::User, *item.Value(), 2 } } } } };
	const auto apply = EncodeControlStorageApplyResponse(storageResult);
	ASSERT_TRUE(apply);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageApplyResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 7 }, *apply } });
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);
	ASSERT_TRUE(client.EnsureReady().IsReady());

	const auto result = client.Apply(request);
	EXPECT_EQ(EControlPlatformMutationOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(storage::EStorageMutationStatus::Succeeded, result.Received().Status());
	EXPECT_EQ(2u, cache.GetRevision());
	const auto stored = cache.Find(item.Address());
	ASSERT_TRUE(stored.has_value());
	EXPECT_EQ(*item.Value(), stored->Value());
	ASSERT_EQ(4u, script->Requests().size());
	EXPECT_EQ(EControlIpcKind::Hello, script->Requests()[2].Header().Kind());
	EXPECT_EQ(EControlIpcKind::StorageApplyRequest, script->Requests()[3].Header().Kind());
	EXPECT_EQ(7u, script->Requests()[3].Header().Generation());
	const auto decodedRequest = DecodeControlStorageApplyRequest(script->Requests()[3].Payload());
	ASSERT_TRUE(decodedRequest.has_value());
	EXPECT_EQ(request, *decodedRequest);
}

TEST(ControlPlatformClient, ReturnsSameOperationRetryOnlyWhenApplyExchangeIsAmbiguous)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	storage::StorageMutationRequest request{ "layout-operation-b", 1,
		{ { { storage::EStorageScope::Profile, "profile-a", "workbench.layout", "state" },
			storage::EStorageTarget::User, "{\"version\":1}" } } };

	const auto result = client.Apply(request);
	EXPECT_EQ(EControlPlatformMutationOutcome::RetryWithSameOperationId, result.Outcome());
	EXPECT_EQ(EControlIpcTransportDisconnectReason::IoError, result.TransportReason());
	ASSERT_EQ(4u, script->Requests().size());
	const auto decodedRequest = DecodeControlStorageApplyRequest(script->Requests().back().Payload());
	ASSERT_TRUE(decodedRequest.has_value());
	EXPECT_EQ(request, *decodedRequest);
}

TEST(ControlPlatformClient, ExecutesGenerationPinnedProfileReadAfterFreshHelloAndReturnsOneDecodedResponse)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	const ControlProfileRpcResponse profile{ EControlIpcTerminalStatus::Succeeded,
		{ profiles::ControlUserDataProfileRegistryStatus::Resolved, 1, std::nullopt, std::nullopt,
			profiles::UserDataProfileResolveResult{ profiles::UserDataProfileResolveStatus::Resolved, 0,
				profiles::UserDataProfileResolveSource::ExplicitProfile,
				profiles::UserDataProfileDescriptor{ L"profile-a", L"Profile A", profiles::UserDataProfileKind::Normal } } } };
	const auto payload = ProfileResponsePayload(profile);
	ASSERT_FALSE(payload.empty());
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 7 }, payload } });
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);
	EXPECT_EQ(EControlPlatformProfileOutcome::NotReady, client.ExecuteProfile(ResolveProfileRequest()).Outcome());
	ASSERT_TRUE(client.EnsureReady().IsReady());
	std::optional<EControlPlatformProfileOutcome> nestedOutcome;
	script->OnConnect([&] { nestedOutcome = client.ExecuteProfile(ResolveProfileRequest()).Outcome(); });

	const auto result = client.ExecuteProfile(ResolveProfileRequest());
	ASSERT_EQ(EControlPlatformProfileOutcome::Succeeded, result.Outcome());
	ASSERT_TRUE(result.Received().has_value());
	ASSERT_TRUE(result.Received()->Result().Resolution().has_value());
	ASSERT_TRUE(result.Received()->Result().Resolution()->Profile().has_value());
	EXPECT_EQ(L"profile-a", result.Received()->Result().Resolution()->Profile()->ProfileId());
	ASSERT_TRUE(nestedOutcome.has_value());
	EXPECT_EQ(EControlPlatformProfileOutcome::OperationInFlight, *nestedOutcome);
	ASSERT_EQ(4u, script->Requests().size());
	EXPECT_EQ(EControlIpcKind::Hello, script->Requests()[2].Header().Kind());
	EXPECT_EQ(EControlIpcKind::ProfileRequest, script->Requests()[3].Header().Kind());
	EXPECT_EQ(7u, script->Requests()[3].Header().Generation());
	const auto outer = DecodeControlIpcFields(script->Requests()[3].Payload());
	ASSERT_EQ(EControlIpcFieldDecodeOutcome::Decoded, outer.Outcome());
	ASSERT_EQ(1u, outer.Fields().size());
	const auto sent = DecodeControlProfileRpcRequest(outer.Fields().front().Value());
	ASSERT_TRUE(sent.has_value());
	EXPECT_EQ(ResolveProfileRequest().Operation(), sent->Operation());
}

TEST(ControlPlatformClient, RejectsProfileGenerationMismatchAndMultipleTerminalResponses)
{
	for (const bool multiple : { false, true }) {
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
		ASSERT_TRUE(hello);
		const ControlProfileRpcResponse profile{ EControlIpcTerminalStatus::Succeeded,
			{ profiles::ControlUserDataProfileRegistryStatus::Resolved, 0 } };
		const auto payload = ProfileResponsePayload(profile);
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
		if (multiple) {
			script->Queue({
				{ { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
					EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 7 }, payload },
				{ { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
					EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 7 }, payload } });
		}
		else {
			script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
				EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 8 }, payload } });
		}
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		const auto result = client.ExecuteProfile(ResolveProfileRequest());
		EXPECT_EQ(multiple ? EControlPlatformProfileOutcome::Failed : EControlPlatformProfileOutcome::ResnapshotRequired,
			result.Outcome());
		EXPECT_EQ(multiple ? EControlIpcTerminalStatus::ProtocolError : EControlIpcTerminalStatus::GenerationMismatch,
			result.TerminalStatus());
	}
}

TEST(ControlPlatformClient, ResnapshotClosesAnActiveProfileChannelBeforeItCanDispatchHello)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader endpointReader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), endpointReader, cache);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	std::optional<ControlPlatformClientResult> resnapshot;
	script->OnConnect([&] { resnapshot = client.RequireResnapshot(7); });

	const auto result = client.ExecuteProfile(ResolveProfileRequest());
	ASSERT_TRUE(resnapshot.has_value());
	EXPECT_EQ(EControlPlatformProfileOutcome::ResnapshotRequired, result.Outcome());
	EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, resnapshot->Outcome());
	EXPECT_EQ(2u, script->Requests().size()); // no profile Hello or ProfileRequest after the fence
	EXPECT_GE(script->CloseCount(), 1);
}

TEST(ControlPlatformClient, ProfileMutationConflictAndAmbiguousLossPreserveTypedReplayContract)
{
	{
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
		ASSERT_TRUE(hello);
		const ControlProfileRpcResponse profile{ EControlIpcTerminalStatus::InvalidRequest,
			{ profiles::ControlUserDataProfileRegistryStatus::PersistConflict, 2 } };
		const auto payload = ProfileResponsePayload(profile);
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 4, 7 }, payload } });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		const auto result = client.ExecuteProfile(RenameProfileRequest());
		EXPECT_EQ(EControlPlatformProfileOutcome::Conflict, result.Outcome());
		ASSERT_TRUE(result.Received().has_value());
		EXPECT_EQ(profiles::ControlUserDataProfileRegistryStatus::PersistConflict, result.Received()->Result().Status());
	}
	{
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
		ASSERT_TRUE(hello);
		script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal, 3, 7 }, *hello } });
		CScriptedEndpointReader endpointReader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), endpointReader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		const auto request = RenameProfileRequest("profile-operation-replay");
		const auto result = client.ExecuteProfile(request);
		EXPECT_EQ(EControlPlatformProfileOutcome::RetryWithSameOperationId, result.Outcome());
		EXPECT_EQ(EControlIpcTransportDisconnectReason::IoError, result.TransportReason());
		ASSERT_EQ(4u, script->Requests().size());
		const auto fields = DecodeControlIpcFields(script->Requests().back().Payload());
		ASSERT_EQ(EControlIpcFieldDecodeOutcome::Decoded, fields.Outcome());
		const auto sent = DecodeControlProfileRpcRequest(fields.Fields().front().Value());
		ASSERT_TRUE(sent.has_value());
		EXPECT_EQ(request.Mutation().OperationId(), sent->Mutation().OperationId());
	}
}

void QueueLaunchHello(const std::shared_ptr<Script>& script, std::string_view authority = kProfileAuthorityId)
{
	const auto payload = EncodeControlStorageHello(authority);
	ASSERT_TRUE(payload);
	script->Queue({ Response(ControlIpcFrame{}, EControlIpcKind::HelloAck, 7, *payload) });
}

TEST(ControlPlatformClient, ProjectLaunchSharesAdmissionAndAuthenticatesEachSingleUseRequest)
{
	auto script = std::make_shared<Script>();
	CScriptedEndpointReader reader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), reader, cache);
	const ProjectLaunchTarget target{ L"Test_User-1", "{}" };
	ProjectLaunchPublication publication;
	const ProjectLaunchRequest publish{ EProjectLaunchOperation::Publish, 123, 456, target };
	const ProjectLaunchRequest take{ EProjectLaunchOperation::Take };
	const ProjectLaunchRequest revoke{ EProjectLaunchOperation::Revoke, 123, 456 };
	EXPECT_FALSE(client.ExecuteProjectLaunch(take));
	EXPECT_EQ(0, script->ConnectCount());
	QueueHealthyBootstrap(script);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	EXPECT_FALSE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Take, 123, 456 }));
	EXPECT_FALSE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Publish, 123, 456 }, &publication));
	EXPECT_FALSE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Revoke, 123, 456, target }));
	EXPECT_EQ(1, script->ConnectCount());

	const auto ok = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 7);
	const auto taken = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded, target }, 1, 7);
	const auto denied = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::AccessDenied }, 1, 7);
	ASSERT_TRUE(ok && taken && denied);
	for (const auto* frame : { &*ok, &*taken, &*denied, &*ok }) {
		QueueLaunchHello(script);
		script->Queue({ *frame });
	}
	bool entered = false;
	script->OnConnect([&] {
		if (entered) return;
		entered = true;
		EXPECT_FALSE(client.ExecuteProjectLaunch(take));
		EXPECT_EQ(EControlPlatformProfileOutcome::OperationInFlight, client.ExecuteProfile(ResolveProfileRequest()).Outcome());
	});
	const auto published = client.ExecuteProjectLaunch(publish, &publication);
	ASSERT_TRUE(published);
	EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, published->Status());
	EXPECT_FALSE(published->Target());
	const auto result = client.ExecuteProjectLaunch(take);
	ASSERT_TRUE(result && result->Target());
	EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, result->Status());
	EXPECT_EQ(target.SelectedProfileId(), result->Target()->SelectedProfileId());
	EXPECT_EQ(target.IdentityJson(), result->Target()->IdentityJson());
	const auto rejected = client.ExecuteProjectLaunch(take);
	ASSERT_TRUE(rejected);
	EXPECT_EQ(EControlIpcTerminalStatus::AccessDenied, rejected->Status());
	EXPECT_FALSE(rejected->Target());
	const auto revoked = client.ExecuteProjectLaunch(revoke);
	ASSERT_TRUE(revoked);
	EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, revoked->Status());
	EXPECT_FALSE(revoked->Target());
	EXPECT_TRUE(entered);
	EXPECT_EQ(5, script->ConnectCount());
	EXPECT_EQ(7u, reader.LastMinimumGeneration());
	EXPECT_EQ(7u, cache.GetGeneration());

	const auto& sent = script->Requests();
	ASSERT_EQ(10u, sent.size());
	std::size_t index = 2;
	for (const auto* original : { &publish, &take, &take, &revoke }) {
		const auto& hello = sent[index];
		const auto& launch = sent[index + 1];
		EXPECT_EQ(EControlIpcKind::Hello, hello.Header().Kind());
		EXPECT_EQ(0u, hello.Header().Generation());
		EXPECT_EQ(kProfileAuthorityId, DecodeControlStorageHello(hello.Payload()).value_or(""));
		EXPECT_GT(hello.Header().RequestId(), sent[index - 1].Header().RequestId());
		EXPECT_GT(launch.Header().RequestId(), hello.Header().RequestId());
		EXPECT_EQ(EControlIpcKind::ProjectLaunchRequest, launch.Header().Kind());
		EXPECT_EQ(7u, launch.Header().Generation());
		const auto decoded = DecodeProjectLaunchRequest(launch);
		ASSERT_TRUE(decoded);
		EXPECT_EQ(original->Operation(), decoded->Operation());
		EXPECT_EQ(original->ChildPid(), decoded->ChildPid());
		EXPECT_EQ(original->CreationTicks(), decoded->CreationTicks());
		ASSERT_EQ(original->Target().has_value(), decoded->Target().has_value());
		if (decoded->Target()) {
			EXPECT_EQ(target.SelectedProfileId(), decoded->Target()->SelectedProfileId());
			EXPECT_EQ(target.IdentityJson(), decoded->Target()->IdentityJson());
		}
		index += 2;
	}
}

TEST(ControlPlatformClient, ProjectLaunchRejectsWrongTerminalAndOperationSpecificTarget)
{
	const ProjectLaunchTarget target{ L"default", "{}" };
	const auto ok = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 7);
	const auto taken = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded, target }, 1, 7);
	ASSERT_TRUE(ok && taken);
	enum class Fault { Missing, Duplicate, WrongId, WrongKind, WrongGeneration, NotTerminal, Malformed, MissingTarget, PublishTarget, RevokeTarget };
	for (const auto fault : { Fault::Missing, Fault::Duplicate, Fault::WrongId, Fault::WrongKind,
			Fault::WrongGeneration, Fault::NotTerminal, Fault::Malformed, Fault::MissingTarget, Fault::PublishTarget, Fault::RevokeTarget }) {
		SCOPED_TRACE(static_cast<int>(fault));
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		CScriptedEndpointReader reader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), reader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		QueueLaunchHello(script);
		switch (fault) {
		case Fault::Missing: script->Queue({}); break;
		case Fault::Duplicate: script->Queue({ *taken, *taken }); break;
		case Fault::WrongKind: script->Queue({ Response(*taken, EControlIpcKind::ProfileResponse, 7, taken->Payload()) }); break;
		case Fault::WrongGeneration: script->Queue({ Response(*taken, EControlIpcKind::ProjectLaunchResponse, 8, taken->Payload()) }); break;
		case Fault::NotTerminal:
			script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProjectLaunchResponse,
				EControlIpcFlags::Response, 1, 7 }, taken->Payload() } });
			break;
		case Fault::Malformed: script->Queue({ Response(*taken, EControlIpcKind::ProjectLaunchResponse, 7) }); break;
		case Fault::MissingTarget: script->Queue({ *ok }); break;
		case Fault::WrongId:
			script->OnReply([](const ControlIpcFrame& sent, std::vector<ControlIpcFrame>& replies) {
				if (sent.Header().Kind() == EControlIpcKind::ProjectLaunchRequest) {
					replies.front() = std::move(replies.front()).ForRequest(sent.Header().RequestId() + 1);
				}
			});
			script->Queue({ *taken });
			break;
		case Fault::PublishTarget:
		case Fault::RevokeTarget:
			script->Queue({ *taken });
			break;
		}
		const auto request = fault == Fault::PublishTarget ? ProjectLaunchRequest{ EProjectLaunchOperation::Publish, 12, 34, target }
			: fault == Fault::RevokeTarget ? ProjectLaunchRequest{ EProjectLaunchOperation::Revoke, 12, 34 }
			: ProjectLaunchRequest{ EProjectLaunchOperation::Take };
		ProjectLaunchPublication publication;
		EXPECT_FALSE(client.ExecuteProjectLaunch(request, fault == Fault::PublishTarget ? &publication : nullptr));
		EXPECT_EQ(4u, script->Requests().size());
		EXPECT_EQ(2, script->ConnectCount());
		EXPECT_EQ(7u, cache.GetGeneration());
	}
}

TEST(ControlPlatformClient, ProjectLaunchFencesDiscoveryHelloAndLateCompletion)
{
	enum class Fence { Profile, Generation, Hello, Deadline, Resnapshot, Stopped, Exception };
	for (const auto fence : { Fence::Profile, Fence::Generation, Fence::Hello, Fence::Deadline, Fence::Resnapshot, Fence::Stopped, Fence::Exception }) {
		SCOPED_TRACE(static_cast<int>(fence));
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		CScriptedEndpointReader reader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), reader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		if (fence == Fence::Profile) reader.Publish(Endpoint(7, kOtherProfileAuthorityId));
		if (fence == Fence::Generation) reader.Publish(Endpoint(8));
		QueueLaunchHello(script, fence == Fence::Hello ? kOtherProfileAuthorityId : kProfileAuthorityId);
		const auto taken = EncodeProjectLaunchResponse(ProjectLaunchResponse{
			EControlIpcTerminalStatus::Succeeded, ProjectLaunchTarget{ L"default", "{}" } }, 1, 7);
		ASSERT_TRUE(taken);
		script->Queue({ *taken });
		script->OnReply([&](const ControlIpcFrame& sent, std::vector<ControlIpcFrame>&) {
			if (sent.Header().Kind() == EControlIpcKind::Hello) {
				if (fence == Fence::Deadline) now += std::chrono::milliseconds(10);
				if (fence == Fence::Resnapshot) (void)client.RequireResnapshot(8);
			} else if (fence == Fence::Stopped) {
				client.Stop();
			} else if (fence == Fence::Exception) {
				throw std::runtime_error("lost terminal");
			}
		});
		EXPECT_FALSE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Take }));
		const bool preConnect = fence == Fence::Profile || fence == Fence::Generation;
		const bool postDispatch = fence == Fence::Stopped || fence == Fence::Exception;
		EXPECT_EQ(preConnect ? 1 : 2, script->ConnectCount());
		EXPECT_EQ(preConnect ? 2u : postDispatch ? 4u : 3u, script->Requests().size());
		if (fence == Fence::Stopped) EXPECT_EQ(EControlPlatformClientState::Stopped, client.GetState());
		if (fence == Fence::Resnapshot) EXPECT_EQ(EControlPlatformClientState::ReconnectRequired, client.GetState());
		if (fence == Fence::Stopped || fence == Fence::Resnapshot) EXPECT_EQ(0u, cache.GetGeneration());
	}
}

TEST(ControlPlatformClient, ProjectLaunchLossIsNotReplayedDuringReconnect)
{
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader reader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), reader, cache);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	QueueLaunchHello(script);
	// No scripted reply. The fake records dispatch before reporting loss.
	EXPECT_FALSE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Take }));
	ASSERT_EQ(4u, script->Requests().size());
	EXPECT_EQ(EControlIpcKind::ProjectLaunchRequest, script->Requests().back().Header().Kind());
	EXPECT_EQ(EControlPlatformClientOutcome::ReconnectRequired, client.RequireResnapshot(8).Outcome());
	reader.Publish(Endpoint(8));
	QueueHealthyBootstrap(script, 8);
	now += std::chrono::seconds(1);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	ASSERT_EQ(6u, script->Requests().size());
	EXPECT_EQ(EControlIpcKind::Hello, script->Requests()[4].Header().Kind());
	EXPECT_EQ(EControlIpcKind::StorageSnapshotRequest, script->Requests()[5].Header().Kind());
	EXPECT_EQ(8u, cache.GetGeneration());
}

TEST(ControlPlatformClient, ProjectLaunchPublicationOwnsTheOriginalPipeUntilItsCallerLeaves)
{
	static_assert(std::is_default_constructible_v<ProjectLaunchPublication>);
	static_assert(!std::is_copy_constructible_v<ProjectLaunchPublication>);
	static_assert(!std::is_copy_assignable_v<ProjectLaunchPublication>);
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script);
	CScriptedEndpointReader reader;
	storage::CStorageSnapshotCache cache;
	auto now = std::chrono::steady_clock::time_point{};
	CControlPlatformClient client(Options(script, now), reader, cache);
	ASSERT_TRUE(client.EnsureReady().IsReady());
	const auto connects = script->ConnectCount();
	const auto closes = script->CloseCount();
	const ProjectLaunchRequest publish{ EProjectLaunchOperation::Publish, 12, 34, ProjectLaunchTarget{ L"default", "{}" } };
	const ProjectLaunchRequest take{ EProjectLaunchOperation::Take };
	const auto accepted = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 7);
	const auto denied = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::AccessDenied }, 1, 7);
	ASSERT_TRUE(accepted && denied);
	{
		ProjectLaunchPublication publication;
		EXPECT_FALSE(client.ExecuteProjectLaunch(publish));
		EXPECT_FALSE(client.ExecuteProjectLaunch(take, &publication));
		EXPECT_EQ(connects, script->ConnectCount());
		QueueLaunchHello(script);
		script->Queue({ *accepted });
		const auto result = client.ExecuteProjectLaunch(publish, &publication);
		ASSERT_TRUE(result);
		EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, result->Status());
		EXPECT_EQ(closes, script->CloseCount());
		EXPECT_FALSE(client.ExecuteProjectLaunch(publish, &publication));
		EXPECT_EQ(connects + 1, script->ConnectCount());
		// The publication is live but no longer owns the admission gate.
		QueueLaunchHello(script);
		script->Queue({ *denied });
		const auto other = client.ExecuteProjectLaunch(take);
		ASSERT_TRUE(other);
		EXPECT_EQ(EControlIpcTerminalStatus::AccessDenied, other->Status());
		EXPECT_EQ(closes + 1, script->CloseCount());
		EXPECT_EQ(connects + 2, script->LastClosedConnection());
	}
	EXPECT_EQ(closes + 2, script->CloseCount());
	EXPECT_EQ(connects + 1, script->LastClosedConnection());
	client.Stop();
	EXPECT_EQ(closes + 2, script->CloseCount());
}

TEST(ControlPlatformClient, ProjectLaunchPublicationIsWithdrawnAtEverySessionFence)
{
	enum class Fence { Stop, Resnapshot, ClockFailure };
	for (const auto fence : { Fence::Stop, Fence::Resnapshot, Fence::ClockFailure }) {
		SCOPED_TRACE(static_cast<int>(fence));
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		CScriptedEndpointReader reader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		bool failClock = false;
		const auto clock = [&] {
			if (failClock) throw std::runtime_error("no clock");
			return now;
		};
		CControlPlatformClient client(Options(script, now, 3, 0, clock), reader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		const auto closes = script->CloseCount();
		const auto accepted = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 7);
		ASSERT_TRUE(accepted);
		{
			ProjectLaunchPublication first;
			ProjectLaunchPublication second;
			const ProjectLaunchTarget target{ L"default", "{}" };
			QueueLaunchHello(script);
			script->Queue({ *accepted });
			ASSERT_TRUE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Publish, 12, 34, target }, &first));
			QueueLaunchHello(script);
			script->Queue({ *accepted });
			ASSERT_TRUE(client.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Publish, 13, 35, target }, &second));
			EXPECT_EQ(closes, script->CloseCount());
			if (fence == Fence::Stop) {
				client.Stop();
				EXPECT_EQ(EControlPlatformClientState::Stopped, client.GetState());
			} else {
				failClock = fence == Fence::ClockFailure;
				const auto fenced = client.RequireResnapshot(8);
				EXPECT_EQ(failClock ? EControlPlatformClientOutcome::Unavailable : EControlPlatformClientOutcome::ReconnectRequired,
					fenced.Outcome());
			}
			EXPECT_EQ(closes + 2, script->CloseCount());
			EXPECT_EQ(0u, cache.GetGeneration());
		}
		client.Stop();
		EXPECT_EQ(closes + 2, script->CloseCount());
		EXPECT_EQ(6u, script->Requests().size());
	}
}

TEST(ControlPlatformClient, ProjectLaunchPublicationClosesRejectedAmbiguousAndInterruptedPipesExactlyOnce)
{
	enum class Failure { Refused, Lost, Threw, Stop, Resnapshot };
	for (const auto failure : { Failure::Refused, Failure::Lost, Failure::Threw, Failure::Stop, Failure::Resnapshot }) {
		SCOPED_TRACE(static_cast<int>(failure));
		auto script = std::make_shared<Script>();
		QueueHealthyBootstrap(script);
		CScriptedEndpointReader reader;
		storage::CStorageSnapshotCache cache;
		auto now = std::chrono::steady_clock::time_point{};
		CControlPlatformClient client(Options(script, now), reader, cache);
		ASSERT_TRUE(client.EnsureReady().IsReady());
		const auto closes = script->CloseCount();
		QueueLaunchHello(script);
		if (failure != Failure::Lost) {
			const auto status = failure == Failure::Refused ? EControlIpcTerminalStatus::AccessDenied : EControlIpcTerminalStatus::Succeeded;
			const auto reply = EncodeProjectLaunchResponse(ProjectLaunchResponse{ status }, 1, 7);
			ASSERT_TRUE(reply);
			script->Queue({ *reply });
		}
		script->OnReply([&](const ControlIpcFrame& sent, std::vector<ControlIpcFrame>&) {
			if (sent.Header().Kind() != EControlIpcKind::ProjectLaunchRequest) return;
			if (failure == Failure::Threw) throw std::runtime_error("interrupted publish");
			if (failure == Failure::Stop) client.Stop();
			if (failure == Failure::Resnapshot) (void)client.RequireResnapshot(8);
		});
		{
			ProjectLaunchPublication publication;
			const ProjectLaunchRequest publish{ EProjectLaunchOperation::Publish, 12, 34, ProjectLaunchTarget{ L"default", "{}" } };
			const auto result = client.ExecuteProjectLaunch(publish, &publication);
			if (failure == Failure::Refused) {
				ASSERT_TRUE(result);
				EXPECT_EQ(EControlIpcTerminalStatus::AccessDenied, result->Status());
			} else {
				EXPECT_FALSE(result);
			}
			EXPECT_EQ(closes + 1, script->CloseCount());
		}
		EXPECT_EQ(closes + 1, script->CloseCount());
		EXPECT_EQ(2, script->ConnectCount());
		EXPECT_EQ(4u, script->Requests().size());
	}
}

} // namespace
} // namespace platform::controlipc
