/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/controlipc/ControlStorageRpcServerAdapter.h"
#include "platform/storage/CInMemoryStorageService.h"

#include <future>
#include <memory>
#include <condition_variable>
#include <chrono>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace platform::controlipc {
namespace {

const ControlStorageRpcSessionIdentity kIdentity{ "profile-a", 9 };

ControlIpcFrame Request(EControlIpcKind kind, std::uint64_t requestId, std::uint64_t generation,
	std::vector<std::uint8_t> payload = {})
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind, EControlIpcFlags::Request,
		requestId, generation }, std::move(payload) };
}

storage::StorageAddress Address(std::string key)
{
	return { storage::EStorageScope::Profile, "profile-a", "adapter-tests", std::move(key) };
}

storage::StorageMutationRequest Put(std::string operationId, std::string key, std::string value,
	std::optional<std::uint64_t> expected = std::nullopt)
{
	return { std::move(operationId), expected,
		{ { Address(std::move(key)), storage::EStorageTarget::User, std::move(value) } } };
}

ControlIpcFrameDispatchResult Dispatch(IControlIpcSessionHandler& session, const ControlIpcFrame& request)
{
	auto result = session.HandleFrame({ 1, 42 }, request);
	EXPECT_EQ(1u, result.ResponseFrames().size());
	if (result.ResponseFrames().size() == 1) {
		EXPECT_EQ(request.Header().RequestId(), result.ResponseFrames().front().Header().RequestId());
		EXPECT_TRUE(HasFlag(result.ResponseFrames().front().Header().Flags(), EControlIpcFlags::Terminal));
	}
	return result;
}

void Handshake(IControlIpcSessionHandler& session, std::uint64_t requestId = 1)
{
	const auto payload = EncodeControlStorageHello("profile-a");
	ASSERT_TRUE(payload);
	const auto response = Dispatch(session, Request(EControlIpcKind::Hello, requestId, 0, *payload));
	ASSERT_EQ(1u, response.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::HelloAck, response.ResponseFrames().front().Header().Kind());
	EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, response.Decision());
}

class CThrowingStorage final : public storage::IStorageAuthority {
public:
	storage::StorageAuthorityOpenResult Open() override
	{
		return { storage::EStorageAuthorityOpenStatus::AlreadyOpen, "test storage is already open" };
	}
	void Close() noexcept override {}
	[[nodiscard]] bool IsOpen() const noexcept override { return true; }
	storage::StorageMutationResult Apply(const storage::StorageMutationRequest&) override { throw 42; }
	storage::StorageSnapshot Snapshot() const override { throw std::runtime_error("snapshot"); }
	storage::StorageChangeWatch WatchChanges(storage::StorageChangeCallback) override
	{
		return storage::StorageChangeWatch(storage::EStorageWatchRejection::Unsupported);
	}
};

class CBlockingStorage final : public storage::IStorageAuthority {
public:
	CBlockingStorage(std::promise<void>& entered, std::shared_future<void> release)
		: m_entered(entered), m_release(std::move(release)) {}

	storage::StorageAuthorityOpenResult Open() override
	{
		return { storage::EStorageAuthorityOpenStatus::AlreadyOpen, "test storage is already open" };
	}
	void Close() noexcept override {}
	[[nodiscard]] bool IsOpen() const noexcept override { return true; }
	storage::StorageMutationResult Apply(const storage::StorageMutationRequest&) override { return {}; }

	storage::StorageSnapshot Snapshot() const override
	{
		m_entered.set_value();
		if (m_release.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
			throw std::runtime_error("test did not release snapshot");
		}
		return {};
	}

	storage::StorageChangeWatch WatchChanges(storage::StorageChangeCallback) override
	{
		return storage::StorageChangeWatch(storage::EStorageWatchRejection::Unsupported);
	}

private:
	std::promise<void>& m_entered;
	const std::shared_future<void> m_release;
};

TEST(ControlStorageRpcServerAdapter, ValidatesConstructorInputsBeforeSessionsCanBeCreated)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	EXPECT_THROW(CControlStorageRpcServerAdapter({ "", 9 }, storage), std::invalid_argument);
	EXPECT_THROW(CControlStorageRpcServerAdapter({ "profile-a", 0 }, storage), std::invalid_argument);
	EXPECT_THROW(CControlStorageRpcServerAdapter(kIdentity, nullptr), std::invalid_argument);
}

TEST(ControlStorageRpcServerAdapter, CreatesIndependentSessionsWithIndependentHelloState)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto first = adapter.CreateSession({ 101, 1001 });
	auto second = adapter.CreateSession({ 102, 1002 });
	ASSERT_NE(nullptr, first);
	ASSERT_NE(nullptr, second);

	const auto beforeHello = Dispatch(*first, Request(EControlIpcKind::StorageSnapshotRequest, 2, 9));
	ASSERT_EQ(1u, beforeHello.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::Error, beforeHello.ResponseFrames().front().Header().Kind());
	EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, beforeHello.Decision());
	Handshake(*first, 3);

	const auto secondBeforeHello = Dispatch(*second, Request(EControlIpcKind::StorageSnapshotRequest, 4, 9));
	ASSERT_EQ(1u, secondBeforeHello.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::Error, secondBeforeHello.ResponseFrames().front().Header().Kind());
	Handshake(*second, 5);
}

TEST(ControlStorageRpcServerAdapter, PreservesHelloSnapshotApplyReplayAndConflictProtocolMapping)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto session = adapter.CreateSession({ 103, 1003 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);

	const auto snapshot = Dispatch(*session, Request(EControlIpcKind::StorageSnapshotRequest, 11, 9));
	ASSERT_EQ(EControlIpcKind::StorageSnapshotResponse, snapshot.ResponseFrames().front().Header().Kind());
	ASSERT_TRUE(DecodeControlStorageSnapshotResponse(snapshot.ResponseFrames().front().Payload()));

	const auto request = EncodeControlStorageApplyRequest(Put("operation-a", "layout", "wide", 0));
	ASSERT_TRUE(request);
	const auto applied = Dispatch(*session, Request(EControlIpcKind::StorageApplyRequest, 12, 9, *request));
	ASSERT_EQ(EControlIpcKind::StorageApplyResponse, applied.ResponseFrames().front().Header().Kind());
	const auto appliedResult = DecodeControlStorageApplyResponse(applied.ResponseFrames().front().Payload());
	ASSERT_TRUE(appliedResult);
	EXPECT_EQ(storage::EStorageMutationStatus::Succeeded, appliedResult->Status());
	EXPECT_FALSE(appliedResult->Replayed());

	const auto replay = Dispatch(*session, Request(EControlIpcKind::StorageApplyRequest, 13, 9, *request));
	const auto replayResult = DecodeControlStorageApplyResponse(replay.ResponseFrames().front().Payload());
	ASSERT_TRUE(replayResult);
	EXPECT_EQ(storage::EStorageMutationStatus::Succeeded, replayResult->Status());
	EXPECT_TRUE(replayResult->Replayed());
	EXPECT_EQ(appliedResult->Revision(), replayResult->Revision());

	const auto conflictRequest = EncodeControlStorageApplyRequest(Put("operation-b", "layout", "narrow", 0));
	ASSERT_TRUE(conflictRequest);
	const auto conflict = Dispatch(*session, Request(EControlIpcKind::StorageApplyRequest, 14, 9, *conflictRequest));
	const auto conflictResult = DecodeControlStorageApplyResponse(conflict.ResponseFrames().front().Payload());
	ASSERT_TRUE(conflictResult);
	EXPECT_EQ(storage::EStorageMutationStatus::Conflict, conflictResult->Status());
}

TEST(ControlStorageRpcServerAdapter, ClosingGateRejectsNewSessionsAndClosesExistingSessionsWithServerStopping)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto session = adapter.CreateSession({ 104, 1004 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);
	EXPECT_TRUE(adapter.BeginStopping());
	EXPECT_FALSE(adapter.IsAccepting());
	EXPECT_EQ(EControlStorageRpcServerAdapterState::Stopping, adapter.State());
	EXPECT_EQ(nullptr, adapter.CreateSession({ 105, 1005 }));

	const auto stopping = Dispatch(*session, Request(EControlIpcKind::StorageSnapshotRequest, 21, 9));
	ASSERT_EQ(1u, stopping.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::Error, stopping.ResponseFrames().front().Header().Kind());
	EXPECT_EQ(EControlIpcSessionDecision::Close, stopping.Decision());
	const auto error = DecodeControlIpcError(stopping.ResponseFrames().front().Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(EControlIpcTerminalStatus::ServerStopping, error->Status());

	adapter.Stop();
	EXPECT_EQ(EControlStorageRpcServerAdapterState::Stopped, adapter.State());
	EXPECT_FALSE(adapter.BeginStopping());
	EXPECT_EQ(nullptr, adapter.CreateSession({ 106, 1006 }));
}

TEST(ControlStorageRpcServerAdapter, BeginStoppingWaitsForAnActiveFrameBeforeReturning)
{
	std::promise<void> entered;
	std::promise<void> release;
	auto ready = entered.get_future();
	auto storage = std::make_shared<CBlockingStorage>(entered, release.get_future().share());
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto session = adapter.CreateSession({ 109, 1009 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);

	std::optional<ControlIpcFrameDispatchResult> frameResult;
	std::thread frameThread([&] {
		frameResult = session->HandleFrame({ 109, 1009 }, Request(EControlIpcKind::StorageSnapshotRequest, 51, 9));
	});
	const bool frameEntered = ready.wait_for(std::chrono::seconds(5)) == std::future_status::ready;

	std::mutex stopMutex;
	std::condition_variable stopCondition;
	bool stopStarted = false;
	bool stopReturned = false;
	bool stopResult = false;
	std::thread stopThread([&] {
		{
			std::lock_guard lock(stopMutex);
			stopStarted = true;
		}
		stopCondition.notify_all();
		const bool result = adapter.BeginStopping();
		{
			std::lock_guard lock(stopMutex);
			stopResult = result;
			stopReturned = true;
		}
		stopCondition.notify_all();
	});

	bool stopStartedObserved = false;
	bool stopReturnedBeforeRelease = false;
	{
		std::unique_lock lock(stopMutex);
		stopStartedObserved = stopCondition.wait_for(lock, std::chrono::seconds(5), [&] { return stopStarted; });
		if (stopStartedObserved) {
			stopReturnedBeforeRelease = stopCondition.wait_for(lock, std::chrono::milliseconds(100), [&] { return stopReturned; });
		}
	}

	release.set_value();
	frameThread.join();
	stopThread.join();

	EXPECT_TRUE(frameEntered);
	EXPECT_TRUE(stopStartedObserved);
	EXPECT_FALSE(stopReturnedBeforeRelease);
	EXPECT_TRUE(stopResult);
	EXPECT_TRUE(stopReturned);
	ASSERT_TRUE(frameResult.has_value());
	ASSERT_EQ(1u, frameResult->ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::StorageSnapshotResponse, frameResult->ResponseFrames().front().Header().Kind());
	EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, frameResult->Decision());
	EXPECT_EQ(EControlStorageRpcServerAdapterState::Stopping, adapter.State());

	adapter.Stop();
}

TEST(ControlStorageRpcServerAdapter, DelegatesServiceExceptionsToTheRpcInternalErrorResponse)
{
	auto storage = std::make_shared<CThrowingStorage>();
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto session = adapter.CreateSession({ 107, 1007 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);
	const auto response = Dispatch(*session, Request(EControlIpcKind::StorageSnapshotRequest, 31, 9));
	ASSERT_EQ(1u, response.ResponseFrames().size());
	EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, response.Decision());
	EXPECT_EQ(EControlIpcKind::Error, response.ResponseFrames().front().Header().Kind());
	const auto error = DecodeControlIpcError(response.ResponseFrames().front().Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(EControlIpcTerminalStatus::InternalError, error->Status());

	const auto payload = EncodeControlStorageApplyRequest(Put("throws", "layout", "wide", 0));
	ASSERT_TRUE(payload);
	const auto thrown = Dispatch(*session, Request(EControlIpcKind::StorageApplyRequest, 32, 9, *payload));
	ASSERT_EQ(1u, thrown.ResponseFrames().size());
	EXPECT_EQ(EControlIpcSessionDecision::KeepOpen, thrown.Decision());
	const auto applyError = DecodeControlIpcError(thrown.ResponseFrames().front().Payload());
	ASSERT_TRUE(applyError);
	EXPECT_EQ(EControlIpcTerminalStatus::InternalError, applyError->Status());
	EXPECT_TRUE(adapter.IsAccepting());
}

TEST(ControlStorageRpcServerAdapter, ReentrantStopClosesAdmissionAndPreservesTheCommittedResponse)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	CControlStorageRpcServerAdapter adapter(kIdentity, storage);
	auto session = adapter.CreateSession({ 110, 1010 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);
	int calls{};
	const auto watch = storage->WatchChanges([&](const storage::StorageChangeBatch&) {
		++calls;
		EXPECT_TRUE(adapter.IsAccepting());
		EXPECT_TRUE(adapter.BeginStopping());
		adapter.Stop();
		EXPECT_EQ(EControlStorageRpcServerAdapterState::Stopping, adapter.State());
		EXPECT_EQ(nullptr, adapter.CreateSession({ 111, 1011 }));
	});
	ASSERT_TRUE(watch.IsSubscribed());
	const auto payload = EncodeControlStorageApplyRequest(Put("stop", "layout", "wide", 0));
	ASSERT_TRUE(payload);
	const auto committed = Dispatch(*session, Request(EControlIpcKind::StorageApplyRequest, 33, 9, *payload));
	ASSERT_EQ(1u, committed.ResponseFrames().size());
	const auto result = DecodeControlStorageApplyResponse(committed.ResponseFrames().front().Payload());
	ASSERT_TRUE(result);
	EXPECT_EQ(storage::EStorageMutationStatus::Succeeded, result->Status());
	EXPECT_EQ(1, calls);
	EXPECT_EQ(EControlStorageRpcServerAdapterState::Stopped, adapter.State());
	EXPECT_EQ(1u, storage->Snapshot().Revision());
	const auto rejected = Dispatch(*session, Request(EControlIpcKind::StorageSnapshotRequest, 34, 9));
	ASSERT_EQ(1u, rejected.ResponseFrames().size());
	EXPECT_EQ(EControlIpcSessionDecision::Close, rejected.Decision());
	const auto error = DecodeControlIpcError(rejected.ResponseFrames().front().Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(EControlIpcTerminalStatus::ServerStopping, error->Status());
}

TEST(ControlStorageRpcServerAdapter, SessionOwnsItsLocalHandshakeAndServiceLifetime)
{
	auto storage = std::make_shared<storage::CInMemoryStorageService>(9);
	std::weak_ptr<storage::IStorageAuthority> weakStorage = storage;
	auto adapter = std::make_unique<CControlStorageRpcServerAdapter>(kIdentity, storage);
	auto session = adapter->CreateSession({ 108, 1008 });
	ASSERT_NE(nullptr, session);
	Handshake(*session);

	adapter.reset();
	storage.reset();
	EXPECT_FALSE(weakStorage.expired());
	const auto response = Dispatch(*session, Request(EControlIpcKind::StorageSnapshotRequest, 41, 9));
	ASSERT_EQ(1u, response.ResponseFrames().size());
	EXPECT_EQ(EControlIpcKind::Error, response.ResponseFrames().front().Header().Kind());
	EXPECT_EQ(EControlIpcSessionDecision::Close, response.Decision());
	const auto error = DecodeControlIpcError(response.ResponseFrames().front().Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(EControlIpcTerminalStatus::ServerStopping, error->Status());

	session.reset();
	EXPECT_TRUE(weakStorage.expired());
}

} // namespace
} // namespace platform::controlipc
