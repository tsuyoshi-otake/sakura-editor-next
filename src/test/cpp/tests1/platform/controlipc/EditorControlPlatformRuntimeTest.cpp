/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/controlipc/ControlIpcSecurity.h>
#include "platform/controlipc/EditorControlPlatformRuntime.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace platform::controlipc {
namespace {

constexpr char kProfileAuthorityId[] = "0123456789abcdef0123456789abcdef";

std::filesystem::path UniqueProfilePath()
{
	static std::atomic_uint64_t sequence{ 0 };
	return std::filesystem::temp_directory_path() /
		("sakura-editor-control-runtime-" + std::to_string(::GetCurrentProcessId()) + "-" +
			std::to_string(::GetTickCount64()) + "-" + std::to_string(sequence.fetch_add(1)));
}

ControlPlatformEndpointSnapshot Endpoint(const std::wstring& hash, std::uint64_t generation)
{
	return { ::GetCurrentProcessId(), generation, ControlPlatformEndpointLifecycle::Accepting,
		hash, BuildControlPipeName(hash), kProfileAuthorityId };
}

ControlIpcFrame Response(const ControlIpcFrame& request, EControlIpcKind kind, std::uint64_t generation,
	std::vector<std::uint8_t> payload)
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

ControlProfileRpcRequest ProfileResolveRequest()
{
	return { EControlProfileRpcOperation::Resolve, {}, {}, L"profile-a" };
}

ControlProfileRpcRequest ProfileRenameRequest()
{
	return { EControlProfileRpcOperation::Rename, { "runtime-profile-operation", 3 }, {}, L"profile-a", L"Renamed" };
}

storage::StorageSnapshot Snapshot(std::uint64_t generation, std::uint64_t revision = 3,
	std::uint64_t entryRevision = 3)
{
	return { generation, revision, { { { storage::EStorageScope::Profile, "profile-a", "editor", "theme" },
		storage::EStorageTarget::User, "dark", entryRevision } } };
}

class Script final {
	friend class CScriptedChannel;

	std::mutex mutex;
	std::deque<ControlIpcTransportResult> connectResults;
	std::deque<std::vector<ControlIpcFrame>> responses;
	int channelCreations = 0;
	int connectCalls = 0;
	int exchangeCalls = 0;
	int closeCalls = 0;
	std::condition_variable condition;

public:
	void QueueConnection(ControlIpcTransportResult result)
	{
		std::scoped_lock lock(mutex);
		connectResults.push_back(std::move(result));
	}

	void Queue(std::vector<ControlIpcFrame> result)
	{
		std::scoped_lock lock(mutex);
		responses.push_back(std::move(result));
	}

	void RecordCreation()
	{
		std::scoped_lock lock(mutex);
		++channelCreations;
	}

	[[nodiscard]] std::pair<int, int> ConnectionCounts()
	{
		std::scoped_lock lock(mutex);
		return { channelCreations, connectCalls };
	}

	[[nodiscard]] int CloseCount()
	{
		std::scoped_lock lock(mutex);
		return closeCalls;
	}

	[[nodiscard]] bool WaitForExchanges(int count)
	{
		std::unique_lock lock(mutex);
		return condition.wait_for(lock, std::chrono::seconds(1), [&] { return exchangeCalls >= count; });
	}

	void BlockConnect()
	{
		std::scoped_lock lock(mutex);
		m_blockConnect = true;
		m_connectEntered = false;
	}

	[[nodiscard]] bool WaitForConnect()
	{
		std::unique_lock lock(mutex);
		return condition.wait_for(lock, std::chrono::seconds(1), [this] { return m_connectEntered; });
	}

	//! Report whether the attempt really reached Connect before it was released.
	[[nodiscard]] bool ReleaseConnect()
	{
		std::scoped_lock lock(mutex);
		m_blockConnect = false;
		condition.notify_all();
		return m_connectEntered;
	}

private:
	//! The channel owns the lock while entering and when it checks for closure.
	void EnterConnect(std::unique_lock<std::mutex>& lock, const bool& closed)
	{
		if (!m_blockConnect) return;
		m_connectEntered = true;
		condition.notify_all();
		condition.wait(lock, [&] { return closed || !m_blockConnect; });
	}

	bool m_blockConnect = false;
	bool m_connectEntered = false;
};

class CScriptedChannel final : public IControlPlatformClientChannel {
public:
	explicit CScriptedChannel(std::shared_ptr<Script> script) : m_script(std::move(script)) {}

	ControlIpcTransportResult Connect(const ControlPlatformEndpointSnapshot&, std::chrono::milliseconds) override
	{
		std::unique_lock lock(m_script->mutex);
		++m_script->connectCalls;
		m_script->EnterConnect(lock, m_closed);
		if (m_closed) {
			return { false, EControlIpcTransportDisconnectReason::Stopped, ERROR_OPERATION_ABORTED, L"cancelled" };
		}
		if (m_script->connectResults.empty()) return { true, EControlIpcTransportDisconnectReason::None, 0, {} };
		auto result = m_script->connectResults.front();
		m_script->connectResults.pop_front();
		return result;
	}

	ControlIpcTransportResult Exchange(const ControlIpcFrame& request, std::vector<ControlIpcFrame>& responses,
		std::chrono::milliseconds) override
	{
		std::scoped_lock lock(m_script->mutex);
		++m_script->exchangeCalls;
		m_script->condition.notify_all();
		if (m_script->responses.empty()) return { false, EControlIpcTransportDisconnectReason::PeerClosed, 0, L"script exhausted" };
		responses = std::move(m_script->responses.front());
		m_script->responses.pop_front();
		for (auto& response : responses) response = std::move(response).ForRequest(request.Header().RequestId());
		return { true, EControlIpcTransportDisconnectReason::None, 0, {} };
	}

	void Close() noexcept override
	{
		std::scoped_lock lock(m_script->mutex);
		++m_script->closeCalls;
		m_closed = true;
		m_script->condition.notify_all();
	}

private:
	std::shared_ptr<Script> m_script;
	//! Close is channel-local; closing a completed bootstrap channel must not
	//! pre-cancel a later resnapshot channel created from the same test script.
	bool m_closed = false;
};

class CScriptedReader final : public IControlPlatformEndpointReader {
public:
	void OnNextRead(std::function<void()> callback)
	{
		std::scoped_lock lock(m_mutex);
		m_beforeRead = std::move(callback);
	}
	ControlPlatformEndpointDiscoveryResult ReadDetailed(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		std::function<void()> callback;
		{
			std::scoped_lock lock(m_mutex);
			callback.swap(m_beforeRead);
		}
		if (callback) callback();
		std::scoped_lock lock(m_mutex);
		requirementsSeen.push_back(requirements);
		if (results.empty()) return { EControlPlatformEndpointDiscoveryDisposition::NotPublished, std::nullopt,
			ERROR_FILE_NOT_FOUND, L"not published" };
		auto result = results.front();
		if (results.size() > 1) results.pop_front();
		return result;
	}

	std::optional<ControlPlatformEndpointSnapshot> Read(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		return ReadDetailed(requirements).TakeSnapshot();
	}

	void Close() noexcept override { ++m_closeCalls; }
	[[nodiscard]] unsigned CloseCalls() const noexcept { return m_closeCalls.load(); }

	void Queue(ControlPlatformEndpointDiscoveryResult result)
	{
		std::scoped_lock lock(m_mutex);
		results.push_back(std::move(result));
	}

	[[nodiscard]] std::vector<ControlPlatformEndpointReadRequirements> Requirements()
	{
		std::scoped_lock lock(m_mutex);
		return requirementsSeen;
	}

private:
	std::deque<ControlPlatformEndpointDiscoveryResult> results;
	std::vector<ControlPlatformEndpointReadRequirements> requirementsSeen;
	std::mutex m_mutex;
	std::function<void()> m_beforeRead;
	std::atomic<unsigned> m_closeCalls{ 0 };
};

void QueueHealthyBootstrap(const std::shared_ptr<Script>& script, std::uint64_t generation,
	std::uint64_t revision = 3, std::uint64_t entryRevision = 3)
{
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto snapshot = EncodeControlStorageSnapshotResponse(Snapshot(generation, revision, entryRevision));
	ASSERT_TRUE(hello);
	ASSERT_TRUE(snapshot);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, generation }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageSnapshotResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, generation }, *snapshot } });
}

EditorControlPlatformRuntimeOptions Options(const std::filesystem::path& profile, const std::shared_ptr<Script>& script,
	std::chrono::milliseconds budget = std::chrono::milliseconds(100), std::uint32_t attempts = 2,
	bool allowDegraded = false)
{
	const auto minimumDelay = std::chrono::milliseconds(allowDegraded ? 50 : 2);
	const auto maximumDelay = std::chrono::milliseconds(allowDegraded ? 50 : 10);
	const ControlPlatformRetryPolicy retry{ 0, attempts, minimumDelay, maximumDelay };
	return { profile, { retry, std::chrono::milliseconds(10), [script] {
		script->RecordCreation();
		return std::make_unique<CScriptedChannel>(script);
	} }, budget, allowDegraded };
}

// The runtime takes ownership of the reader. Share only immutable scripted state between
// the factory copy and the assertions below by using this small forwarding reader instead.
class CSharedScriptedReader final : public IControlPlatformEndpointReader {
public:
	explicit CSharedScriptedReader(std::shared_ptr<CScriptedReader> reader) : m_reader(std::move(reader)) {}
	std::optional<ControlPlatformEndpointSnapshot> Read(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		return m_reader->Read(requirements);
	}
	ControlPlatformEndpointDiscoveryResult ReadDetailed(const ControlPlatformEndpointReadRequirements& requirements) override
	{
		return m_reader->ReadDetailed(requirements);
	}
	void Close() noexcept override { m_reader->Close(); }
private:
	std::shared_ptr<CScriptedReader> m_reader;
};

EditorControlPlatformRuntimeDependencies SharedDependencies(const std::shared_ptr<CScriptedReader>& reader)
{
	return EditorControlPlatformRuntimeDependencies{
		[reader](const std::filesystem::path&, const std::wstring&) {
			return std::make_unique<CSharedScriptedReader>(reader);
		}
	};
}

TEST(EditorControlPlatformRuntime, FreezesInitialIdentityAndPassesItsGenerationAsAntiRollbackFloor)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 7), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 7);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));

	const auto result = runtime.Start();
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, result.Code());
	ASSERT_TRUE(result.Identity().has_value());
	EXPECT_EQ(kProfileAuthorityId, result.Identity()->ProfileId());
	EXPECT_EQ(hash, result.Identity()->ProfileHash());
	EXPECT_EQ(7u, result.Identity()->MinimumGeneration());
	const auto requirements = reader->Requirements();
	ASSERT_GE(requirements.size(), 2u);
	EXPECT_EQ(0u, requirements.front().minimumGeneration);
	EXPECT_EQ(7u, requirements.back().minimumGeneration);
	EXPECT_TRUE(runtime.Stop().Code() == EEditorControlPlatformRuntimeResultCode::Stopped);
}

TEST(EditorControlPlatformRuntime, StorageCacheCoordinatesUseGlobalRevisionAndExposeNothingUntilReady)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 7), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 7), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 8), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 7, 47, 11);
	QueueHealthyBootstrap(script, 8, 48, 12);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());

	const auto ready = runtime.StorageCacheCoordinates();
	ASSERT_EQ(EEditorControlStorageCacheCoordinateCode::Ready, ready.Code());
	ASSERT_TRUE(ready.Coordinates().has_value());
	EXPECT_EQ(kProfileAuthorityId, ready.Coordinates()->ProfileId());
	EXPECT_EQ(7u, ready.Coordinates()->Generation());
	EXPECT_EQ(47u, ready.Coordinates()->StorageRevision());
	EXPECT_NE(11u, ready.Coordinates()->StorageRevision());
	auto writer = *ready.Coordinates();
	writer.Observe({ EEditorControlStorageApplyCode::Succeeded, storage::StorageMutationResult{
		storage::EStorageMutationStatus::Succeeded, 46, true, {}, std::nullopt } });
	EXPECT_EQ(*ready.Coordinates(), writer);
	writer.Observe({ EEditorControlStorageApplyCode::ConflictResnapshotScheduled, storage::StorageMutationResult{
		storage::EStorageMutationStatus::Conflict, 48, false, {}, std::nullopt } });
	EXPECT_EQ(*ready.Coordinates(), writer);
	writer.Observe({ EEditorControlStorageApplyCode::Succeeded, storage::StorageMutationResult{
		storage::EStorageMutationStatus::Succeeded, 48, false, {}, std::nullopt } });
	EXPECT_EQ(48u, writer.StorageRevision());
	EXPECT_EQ(47u, ready.Coordinates()->StorageRevision());
	EXPECT_EQ(7u, writer.Generation());

	script->BlockConnect();
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled, runtime.RequestResnapshot(8).Code());
	const bool connectEntered = script->WaitForConnect();
	if (!connectEntered) (void)runtime.Stop();
	ASSERT_TRUE(connectEntered);
	const auto resynchronizing = runtime.StorageCacheCoordinates();
	EXPECT_EQ(EEditorControlStorageCacheCoordinateCode::Resynchronizing, resynchronizing.Code());
	EXPECT_FALSE(resynchronizing.Coordinates().has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	const auto stopped = runtime.StorageCacheCoordinates();
	EXPECT_EQ(EEditorControlStorageCacheCoordinateCode::Stopped, stopped.Code());
	EXPECT_FALSE(stopped.Coordinates().has_value());
}

TEST(EditorControlPlatformRuntime, NonStartingStorageCacheWaitReachesExistingResnapshotCompletion)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 8), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 5, 17, 4);
	QueueHealthyBootstrap(script, 8, 29, 5);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	script->BlockConnect();
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled, runtime.RequestResnapshot(8).Code());
	const bool connectEntered = script->WaitForConnect();
	if (!connectEntered) (void)runtime.Stop();
	ASSERT_TRUE(connectEntered);

	EditorControlStorageCacheWaitResult result;
	std::thread waiter([&] { result = runtime.WaitForStorageCacheReady(std::chrono::seconds(1)); });
	EXPECT_TRUE(script->ReleaseConnect());
	waiter.join();
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::Ready, result.Code());
	ASSERT_TRUE(result.Coordinates().has_value());
	EXPECT_EQ(8u, result.Coordinates()->Generation());
	EXPECT_EQ(29u, result.Coordinates()->StorageRevision());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, NonStartingStorageCacheWaitTimeoutAndCancellationDoNotCreateWork)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 8), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 5);
	QueueHealthyBootstrap(script, 8);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	script->BlockConnect();
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled, runtime.RequestResnapshot(8).Code());
	const bool connectEntered = script->WaitForConnect();
	const auto beforeWait = script->ConnectionCounts();
	if (!connectEntered) (void)runtime.Stop();
	ASSERT_TRUE(connectEntered);
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::TimedOut,
		runtime.WaitForStorageCacheReady(std::chrono::milliseconds(5)).Code());
	std::stop_source cancellation;
	cancellation.request_stop();
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::Cancelled,
		runtime.WaitForStorageCacheReady(std::chrono::seconds(1), cancellation.get_token()).Code());
	EXPECT_EQ(EEditorControlStorageCacheCoordinateCode::Resynchronizing, runtime.StorageCacheCoordinates().Code());
	EXPECT_EQ(beforeWait, script->ConnectionCounts());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, NonStartingStorageCacheWaitMapsTerminalStatesAndStopWakes)
{
	const auto failedProfile = UniqueProfilePath();
	auto failedReader = std::make_shared<CScriptedReader>();
	failedReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::AccessDenied, std::nullopt,
		ERROR_ACCESS_DENIED, L"denied" });
	auto failedScript = std::make_shared<Script>();
	CEditorControlPlatformRuntime failed(Options(failedProfile, failedScript), SharedDependencies(failedReader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, failed.Start().Code());
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::Failed,
		failed.WaitForStorageCacheReady(std::chrono::seconds(1)).Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, failed.Stop().Code());

	const auto degradedProfile = UniqueProfilePath();
	const auto degradedHash = ComputeCanonicalProfileHash(degradedProfile);
	auto degradedReader = std::make_shared<CScriptedReader>();
	degradedReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered,
		Endpoint(degradedHash, 3), ERROR_SUCCESS, {} });
	auto degradedScript = std::make_shared<Script>();
	degradedScript->QueueConnection({ false, EControlIpcTransportDisconnectReason::ConnectFailed, ERROR_PIPE_BUSY, L"busy" });
	auto degradedOptions = Options(degradedProfile, degradedScript, std::chrono::milliseconds(1), 2, true);
	CEditorControlPlatformRuntime degraded(std::move(degradedOptions), SharedDependencies(degradedReader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::DegradedUnavailable, degraded.Start().Code());
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::DegradedUnavailable,
		degraded.WaitForStorageCacheReady(std::chrono::seconds(1)).Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, degraded.Stop().Code());

	const auto stopProfile = UniqueProfilePath();
	const auto stopHash = ComputeCanonicalProfileHash(stopProfile);
	auto stopReader = std::make_shared<CScriptedReader>();
	stopReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(stopHash, 5), ERROR_SUCCESS, {} });
	stopReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(stopHash, 5), ERROR_SUCCESS, {} });
	stopReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(stopHash, 8), ERROR_SUCCESS, {} });
	auto stopScript = std::make_shared<Script>();
	QueueHealthyBootstrap(stopScript, 5);
	QueueHealthyBootstrap(stopScript, 8);
	CEditorControlPlatformRuntime stopping(Options(stopProfile, stopScript), SharedDependencies(stopReader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, stopping.Start().Code());
	stopScript->BlockConnect();
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled, stopping.RequestResnapshot(8).Code());
	const bool connectEntered = stopScript->WaitForConnect();
	if (!connectEntered) (void)stopping.Stop();
	ASSERT_TRUE(connectEntered);
	EditorControlStorageCacheWaitResult stoppedWait;
	std::thread waiter([&] { stoppedWait = stopping.WaitForStorageCacheReady(std::chrono::seconds(1)); });
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, stopping.Stop().Code());
	waiter.join();
	EXPECT_EQ(EEditorControlStorageCacheWaitCode::Stopped, stoppedWait.Code());
}

TEST(EditorControlPlatformRuntime, RequiresAFullSnapshotBeforePublishingReady)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 4), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 4 }, *hello } });
	auto options = Options(profile, script, std::chrono::milliseconds(100), 0);
	CEditorControlPlatformRuntime runtime(std::move(options), SharedDependencies(reader));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, runtime.Start().Code());
	EXPECT_FALSE(runtime.Identity().has_value());
	EXPECT_FALSE(runtime.Find({ storage::EStorageScope::Profile, "profile-a", "editor", "theme" }).has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, KeepsOneWorkerAndDeduplicatesNonAdvancingResnapshot)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.RequestResnapshot(6).Code());
	EXPECT_EQ(std::make_pair(1, 1), script->ConnectionCounts());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(1u, reader->CloseCalls());
	// A new start after the join must publish a fresh worker, without
	// disturbing the earlier channel's terminal state.
	QueueHealthyBootstrap(script, 6);
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(2u, reader->CloseCalls());
	EXPECT_EQ(std::make_pair(2, 2), script->ConnectionCounts());
}

TEST(EditorControlPlatformRuntime, MutationConflictSchedulesSameGenerationFullResnapshot)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	const storage::StorageMutationResult conflict{ storage::EStorageMutationStatus::Conflict, 4, false,
		"storage revision conflict" };
	const auto conflictPayload = EncodeControlStorageApplyResponse(conflict);
	ASSERT_TRUE(conflictPayload);
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::StorageApplyResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, *conflictPayload } });
	QueueHealthyBootstrap(script, 6);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	storage::StorageMutationRequest request{ "layout-conflict", 3,
		{ { { storage::EStorageScope::Profile, "profile-a", "workbench.layout", "state" },
			storage::EStorageTarget::User, "{\"version\":1}" } } };
	EXPECT_EQ(EEditorControlStorageApplyCode::ConflictResnapshotScheduled, runtime.Apply(request).Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, ProfileFacadeIsReadyOnlyAndKeepsDecodedResponseSeparateFromCacheState)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	EXPECT_EQ(EEditorControlProfileExecuteCode::Stopped, runtime.ExecuteProfile(ProfileResolveRequest()).Code());
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	const ControlProfileRpcResponse profileResponse{ EControlIpcTerminalStatus::Succeeded,
		{ profiles::ControlUserDataProfileRegistryStatus::Resolved, 3 } };
	const auto payload = ProfileResponsePayload(profileResponse);
	ASSERT_FALSE(payload.empty());
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, payload } });
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto result = runtime.ExecuteProfile(ProfileResolveRequest());
	EXPECT_EQ(EEditorControlProfileExecuteCode::Succeeded, result.Code());
	EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, result.TerminalStatus());
	ASSERT_TRUE(result.Response().has_value());
	EXPECT_EQ(profiles::ControlUserDataProfileRegistryStatus::Resolved, result.Response()->Result().Status());

	// The facade, not the retry thread, currently owns this reader call.
	// Asking to stop must return to it before the external owner can drain.
	auto callbackCode = EEditorControlPlatformRuntimeResultCode::HardFailure;
	reader->OnNextRead([&] {
		callbackCode = runtime.Stop().Code();
		throw 17;
	});
	EXPECT_EQ(EEditorControlProfileExecuteCode::Stopped, runtime.ExecuteProfile(ProfileResolveRequest()).Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::StopRequested, callbackCode);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(1u, reader->CloseCalls());
}

TEST(EditorControlPlatformRuntime, ProfileConflictSchedulesResnapshotWithoutDiscardingProfileResponse)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	ASSERT_TRUE(hello);
	const ControlProfileRpcResponse conflict{ EControlIpcTerminalStatus::InvalidRequest,
		{ profiles::ControlUserDataProfileRegistryStatus::PersistConflict, 4 } };
	const auto payload = ProfileResponsePayload(conflict);
	ASSERT_FALSE(payload.empty());
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::HelloAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, *hello } });
	script->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::ProfileResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 0, 6 }, payload } });
	QueueHealthyBootstrap(script, 6);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto result = runtime.ExecuteProfile(ProfileRenameRequest());
	EXPECT_EQ(EEditorControlProfileExecuteCode::ConflictResnapshotScheduled, result.Code());
	ASSERT_TRUE(result.Response().has_value());
	EXPECT_EQ(profiles::ControlUserDataProfileRegistryStatus::PersistConflict, result.Response()->Result().Status());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, StopClosesAndDrainsAnInFlightProfileFacadeCall)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	script->BlockConnect();
	EditorControlProfileExecuteResult result;
	std::thread caller([&] { result = runtime.ExecuteProfile(ProfileResolveRequest()); });
	const bool entered = script->WaitForConnect();
	if (!entered) {
		(void)runtime.Stop();
		caller.join();
	}
	ASSERT_TRUE(entered);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	caller.join();
	EXPECT_EQ(EEditorControlProfileExecuteCode::Stopped, result.Code());
	EXPECT_GE(script->CloseCount(), 1);
}

TEST(EditorControlPlatformRuntime, StartupBudgetAllowsDegradedOnlyWhenExplicitlyEnabled)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 3), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	script->QueueConnection({ false, EControlIpcTransportDisconnectReason::ConnectFailed, ERROR_PIPE_BUSY, L"busy" });
	auto options = Options(profile, script, std::chrono::milliseconds(1), 2, true);
	CEditorControlPlatformRuntime degraded(std::move(options), SharedDependencies(reader));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::DegradedUnavailable, degraded.Start().Code());
	EXPECT_FALSE(degraded.Find({ storage::EStorageScope::Profile, "profile-a", "editor", "theme" }).has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, degraded.Stop().Code());
}

TEST(EditorControlPlatformRuntime, SecurityAndProtocolFailuresFailClosed)
{
	const auto profile = UniqueProfilePath();
	auto deniedReader = std::make_shared<CScriptedReader>();
	deniedReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::AccessDenied, std::nullopt, ERROR_ACCESS_DENIED, L"denied" });
	auto script = std::make_shared<Script>();
	CEditorControlPlatformRuntime denied(Options(profile, script), SharedDependencies(deniedReader));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, denied.Start().Code());
	EXPECT_FALSE(denied.Identity().has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, denied.Stop().Code());

	const auto protocolProfile = UniqueProfilePath();
	const auto protocolHash = ComputeCanonicalProfileHash(protocolProfile);
	auto protocolReader = std::make_shared<CScriptedReader>();
	protocolReader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered,
		Endpoint(protocolHash, 12), ERROR_SUCCESS, {} });
	auto protocolScript = std::make_shared<Script>();
	protocolScript->Queue({ { { kControlIpcMajorVersion, kControlIpcMinorVersion,
		EControlIpcKind::StorageSnapshotResponse, EControlIpcFlags::Response | EControlIpcFlags::Terminal,
		0, 12 }, {} } });
	CEditorControlPlatformRuntime protocol(Options(protocolProfile, protocolScript), SharedDependencies(protocolReader));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, protocol.Start().Code());
	EXPECT_FALSE(protocol.Identity().has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, protocol.Stop().Code());
}

TEST(EditorControlPlatformRuntime, InitialDiscoveryUsesTheWorkerRetryBudgetBeforeReady)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::NotPublished, std::nullopt,
		ERROR_FILE_NOT_FOUND, L"not published" });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 13), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 13);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	ASSERT_GE(reader->Requirements().size(), 3u);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, HigherGenerationResnapshotUsesTheExistingWorkerAndRefreshesCache)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 5), ERROR_SUCCESS, {} });
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 8), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 5);
	QueueHealthyBootstrap(script, 8);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled, runtime.RequestResnapshot(8).Code());
	// The request fences immediately; Start waits for the existing worker's terminal ready publication.
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto value = runtime.Find({ storage::EStorageScope::Profile, "profile-a", "editor", "theme" });
	ASSERT_TRUE(value.has_value());
	EXPECT_EQ("dark", value->Value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, StopCancelsInFlightClientJoinsWorkerAndIsIdempotent)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 11), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	script->BlockConnect();
	auto options = Options(profile, script, std::chrono::seconds(1));
	CEditorControlPlatformRuntime runtime(std::move(options), SharedDependencies(reader));
	EditorControlPlatformRuntimeResult startup;
	std::thread starter([&] { startup = runtime.Start(); });
	const bool connected = script->WaitForConnect();
	if (!connected) {
		(void)runtime.Stop();
		starter.join();
	}
	ASSERT_TRUE(connected);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	starter.join();
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, startup.Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(1u, reader->CloseCalls());
	EXPECT_GE(script->CloseCount(), 1);

	// Cancellation from inside discovery must return to the worker. Only
	// the external owner can wait for ReadDetailed and the worker to exit.
	auto callbackCode = EEditorControlPlatformRuntimeResultCode::HardFailure;
	reader->OnNextRead([&] { callbackCode = runtime.Stop().Code(); });
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Start().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::StopRequested, callbackCode);
	EXPECT_EQ(2u, reader->CloseCalls());
}

TEST(EditorControlPlatformRuntime, StartupTimeoutCannotBeOverwrittenByLateReadyCompletion)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 17), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 17);
	script->BlockConnect();
	// Allow the worker the usual startup budget to enter the blocked Connect.
	// The gate forces the timeout, regardless of the speed of the bootstrap.
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));

	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, runtime.Start().Code());
	EXPECT_TRUE(script->ReleaseConnect());
	const bool lateAttemptFinished = script->WaitForExchanges(2);
	if (!lateAttemptFinished) {
		(void)runtime.Stop();
	}
	ASSERT_TRUE(lateAttemptFinished);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::HardFailure, runtime.Start().Code());
	EXPECT_FALSE(runtime.Identity().has_value());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
}

TEST(EditorControlPlatformRuntime, ProjectLaunchIsReadyOnlyAndLeavesStorageCoordinatesUntouched)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	const ProjectLaunchRequest take{ EProjectLaunchOperation::Take };
	EXPECT_FALSE(runtime.ExecuteProjectLaunch(take));
	EXPECT_EQ(0, script->ConnectionCounts().first);
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto reply = EncodeProjectLaunchResponse(ProjectLaunchResponse{
		EControlIpcTerminalStatus::Succeeded, ProjectLaunchTarget{ L"Test_User-1", "{}" } }, 1, 6);
	ASSERT_TRUE(hello && reply);
	script->Queue({ Response(ControlIpcFrame{}, EControlIpcKind::HelloAck, 6, *hello) });
	script->Queue({ *reply });
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto before = runtime.StorageCacheCoordinates();
	ASSERT_TRUE(before.Coordinates());
	const auto result = runtime.ExecuteProjectLaunch(take);
	ASSERT_TRUE(result && result->Target());
	EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, result->Status());
	EXPECT_EQ(L"Test_User-1", result->Target()->SelectedProfileId());
	EXPECT_EQ("{}", result->Target()->IdentityJson());
	const auto after = runtime.StorageCacheCoordinates();
	ASSERT_TRUE(after.Coordinates());
	EXPECT_EQ(*before.Coordinates(), *after.Coordinates());
	EXPECT_EQ(2, script->ConnectionCounts().first);

	auto callbackCode = EEditorControlPlatformRuntimeResultCode::HardFailure;
	reader->OnNextRead([&] {
		callbackCode = runtime.Stop().Code();
		throw std::runtime_error("reader cancelled");
	});
	EXPECT_FALSE(runtime.ExecuteProjectLaunch(take));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::StopRequested, callbackCode);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(1u, reader->CloseCalls());
	EXPECT_FALSE(runtime.ExecuteProjectLaunch(take));
	EXPECT_EQ(2, script->ConnectionCounts().first);
}

TEST(EditorControlPlatformRuntime, ProjectLaunchStopDrainsTheOnlyBorrowedChannel)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto closes = script->CloseCount();
	script->BlockConnect();
	std::optional<ProjectLaunchResponse> result;
	std::thread caller([&] { result = runtime.ExecuteProjectLaunch(ProjectLaunchRequest{ EProjectLaunchOperation::Take }); });
	const bool entered = script->WaitForConnect();
	const auto stopped = runtime.Stop();
	caller.join();
	EXPECT_TRUE(entered);
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, stopped.Code());
	EXPECT_FALSE(result);
	EXPECT_GT(script->CloseCount(), closes);
	EXPECT_EQ(2, script->ConnectionCounts().first);
	EXPECT_EQ(1u, reader->CloseCalls());
}

TEST(EditorControlPlatformRuntime, ProjectLaunchPublicationIsFencedEvenIfTheOwnerOutlivesTheRuntime)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto ok = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 6);
	ASSERT_TRUE(hello && ok);
	script->Queue({ Response(ControlIpcFrame{}, EControlIpcKind::HelloAck, 6, *hello) });
	script->Queue({ *ok });
	const ProjectLaunchRequest publish{ EProjectLaunchOperation::Publish, 12, 34, ProjectLaunchTarget{ L"default", "{}" } };
	int closes = 0;
	{
		ProjectLaunchPublication publication;
		CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
		EXPECT_FALSE(runtime.ExecuteProjectLaunch(publish, &publication));
		ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
		closes = script->CloseCount();
		EXPECT_FALSE(runtime.ExecuteProjectLaunch(publish));
		const auto result = runtime.ExecuteProjectLaunch(publish, &publication);
		ASSERT_TRUE(result);
		EXPECT_EQ(EControlIpcTerminalStatus::Succeeded, result->Status());
		EXPECT_EQ(closes, script->CloseCount());
		EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
		EXPECT_EQ(closes + 1, script->CloseCount());
	}
	EXPECT_EQ(closes + 1, script->CloseCount());
	EXPECT_EQ(1u, reader->CloseCalls());
}

TEST(EditorControlPlatformRuntime, ProjectLaunchLateReceiptIsWithdrawnBeforeReturningFromAStopCallback)
{
	const auto profile = UniqueProfilePath();
	const auto hash = ComputeCanonicalProfileHash(profile);
	auto reader = std::make_shared<CScriptedReader>();
	reader->Queue({ EControlPlatformEndpointDiscoveryDisposition::Discovered, Endpoint(hash, 6), ERROR_SUCCESS, {} });
	auto script = std::make_shared<Script>();
	QueueHealthyBootstrap(script, 6);
	const auto hello = EncodeControlStorageHello(kProfileAuthorityId);
	const auto ok = EncodeProjectLaunchResponse(ProjectLaunchResponse{ EControlIpcTerminalStatus::Succeeded }, 1, 6);
	ASSERT_TRUE(hello && ok);
	script->Queue({ Response(ControlIpcFrame{}, EControlIpcKind::HelloAck, 6, *hello) });
	script->Queue({ *ok });
	CEditorControlPlatformRuntime runtime(Options(profile, script), SharedDependencies(reader));
	ASSERT_EQ(EEditorControlPlatformRuntimeResultCode::Ready, runtime.Start().Code());
	const auto closes = script->CloseCount();
	auto stopped = EEditorControlPlatformRuntimeResultCode::HardFailure;
	reader->OnNextRead([&] { stopped = runtime.Stop().Code(); });
	ProjectLaunchPublication publication;
	const ProjectLaunchRequest publish{ EProjectLaunchOperation::Publish, 12, 34, ProjectLaunchTarget{ L"default", "{}" } };
	EXPECT_FALSE(runtime.ExecuteProjectLaunch(publish, &publication));
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::StopRequested, stopped);
	EXPECT_EQ(closes + 1, script->CloseCount());
	EXPECT_EQ(EEditorControlPlatformRuntimeResultCode::Stopped, runtime.Stop().Code());
	EXPECT_EQ(closes + 1, script->CloseCount());
}

} // namespace
} // namespace platform::controlipc
