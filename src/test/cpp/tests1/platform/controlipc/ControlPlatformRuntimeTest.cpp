/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/controlipc/ControlPlatformRuntime.h"

#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace platform::controlipc {
namespace {

constexpr char kProfileId[] = "0123456789abcdef0123456789abcdef";

std::string CanonicalPayload(std::string_view profileId, std::uint64_t generation)
{
	return "SakuraProfileAuthority/v1\nprofileId=" + std::string(profileId)
		+ "\ngeneration=" + std::to_string(generation) + "\n";
}

std::string AuthorityRecord(std::string_view profileId, std::uint64_t generation)
{
	const auto payload = CanonicalPayload(profileId, generation);
	std::uint64_t hash = 14695981039346656037ULL;
	for (const unsigned char byte : payload) {
		hash ^= byte;
		hash *= 1099511628211ULL;
	}
	static constexpr char kHex[] = "0123456789abcdef";
	std::string checksum(16, '0');
	for (std::size_t index = 0; index < checksum.size(); ++index) {
		checksum[index] = kHex[(hash >> ((checksum.size() - 1 - index) * 4)) & 0x0f];
	}
	return payload + "checksum=" + checksum + "\n";
}

class FakeAuthorityLock final : public profiles::IProfileAuthorityStoreLock {};

class FakeAuthorityBackend final : public profiles::IProfileAuthorityStoreBackend {
public:
	explicit FakeAuthorityBackend(std::optional<std::string> initial = std::nullopt) : record(std::move(initial)) {}
	[[nodiscard]] bool HasRecord() const noexcept { return record.has_value(); }
	[[nodiscard]] std::size_t WriteCount() const noexcept { return writes; }

	profiles::ProfileAuthorityStoreStatus EnsureMetadataDirectory(const std::filesystem::path&) override
	{
		return profiles::ProfileAuthorityStoreStatus::Succeeded;
	}

	profiles::ProfileAuthorityStoreStatus AcquireExclusiveLock(const std::filesystem::path&,
		std::unique_ptr<profiles::IProfileAuthorityStoreLock>& lock) override
	{
		lock = std::make_unique<FakeAuthorityLock>();
		return profiles::ProfileAuthorityStoreStatus::Succeeded;
	}

	profiles::ProfileAuthorityStoreStatus ReadRecord(const std::filesystem::path&, std::string& bytes,
		bool& exists) override
	{
		exists = record.has_value();
		bytes = record.value_or(std::string{});
		return profiles::ProfileAuthorityStoreStatus::Succeeded;
	}

	profiles::ProfileAuthorityStoreStatus GenerateOpaqueProfileId(
		profiles::ProfileAuthorityProfileId& profileId) override
	{
		profileId = kProfileId;
		return profiles::ProfileAuthorityStoreStatus::Succeeded;
	}

	profiles::ProfileAuthorityStoreStatus WriteRecordAtomically(const std::filesystem::path&,
		std::string_view bytes) override
	{
		++writes;
		record = std::string(bytes);
		return profiles::ProfileAuthorityStoreStatus::Succeeded;
	}

private:
	std::optional<std::string> record;
	std::size_t writes = 0;
};

class FakeStorageAuthority final : public storage::IStorageAuthority {
public:
	enum class Fault { None, Open };
	using SaveAction = std::function<void(const storage::StorageMutationRequest&)>;

	explicit FakeStorageAuthority(storage::StorageAuthorityOpenResult result,
		Fault fault = Fault::None, SaveAction onSave = {})
		: m_result(std::move(result)), m_fault(fault), m_onSave(std::move(onSave)) {}

	storage::StorageAuthorityOpenResult Open() override
	{
		++openCalls;
		if (m_fault == Fault::Open) throw m_fault;
		m_open = m_result.Succeeded();
		return m_result;
	}

	void Close() noexcept override
	{
		++closeCalls;
		m_open = false;
	}

	bool IsOpen() const noexcept override { return m_open; }

	storage::StorageMutationResult Apply(const storage::StorageMutationRequest& request) override
	{
		if (m_onSave) m_onSave(request);
		return { storage::EStorageMutationStatus::Failed, 0, false, "not used by this test" };
	}

	storage::StorageSnapshot Snapshot() const override { return {}; }

	storage::StorageChangeWatch WatchChanges(storage::StorageChangeCallback) override
	{
		return storage::StorageChangeWatch(storage::EStorageWatchRejection::Unsupported);
	}

	[[nodiscard]] int OpenCalls() const noexcept { return openCalls; }
	[[nodiscard]] int CloseCalls() const noexcept { return closeCalls; }

private:
	int openCalls = 0;
	int closeCalls = 0;
	storage::StorageAuthorityOpenResult m_result;
	const Fault m_fault;
	const SaveAction m_onSave;
	bool m_open = false;
};

ControlPlatformRuntimeOptions Options()
{
	return { L"C:\\profile", L"C:\\profile\\.sakura-platform" };
}

TEST(ControlPlatformRuntime, GenerationRollbackRejectsAuthorityCandidateBeforeCommit)
{
	auto backend = std::make_shared<FakeAuthorityBackend>(AuthorityRecord(kProfileId, 6));
	auto storageAuthority = std::make_shared<FakeStorageAuthority>(storage::StorageAuthorityOpenResult{
		storage::EStorageAuthorityOpenStatus::GenerationRollback,
		"profile authority generation is behind durable storage", true });
	std::uint64_t candidateGeneration = 0;
	ControlPlatformRuntimeDependencies dependencies{ backend, [storageAuthority, &candidateGeneration](const std::filesystem::path&,
		std::uint64_t generation, std::size_t) {
		candidateGeneration = generation;
		return storageAuthority;
	} };
	CControlPlatformRuntime runtime(Options(), std::move(dependencies));

	const auto result = runtime.Start();

	EXPECT_EQ(EControlPlatformRuntimeResultCode::StorageOpenFailed, result.Code());
	EXPECT_EQ(EControlPlatformRuntimeState::Stopped, result.State());
	ASSERT_TRUE(result.AuthorityResult().has_value());
	EXPECT_EQ(profiles::ProfileAuthorityStoreStatus::PreCommitRejected, result.AuthorityResult()->Status());
	ASSERT_TRUE(result.StorageOpenResult().has_value());
	EXPECT_EQ(storage::EStorageAuthorityOpenStatus::GenerationRollback, result.StorageOpenResult()->Status());
	EXPECT_EQ(7u, candidateGeneration);
	EXPECT_EQ(0u, backend->WriteCount());
	EXPECT_EQ(1, storageAuthority->OpenCalls());
	EXPECT_EQ(1, storageAuthority->CloseCalls());
}

TEST(ControlPlatformRuntime, SurvivingStorageCannotBeBoundToANewProfileIdentity)
{
	auto backend = std::make_shared<FakeAuthorityBackend>();
	auto storageAuthority = std::make_shared<FakeStorageAuthority>(storage::StorageAuthorityOpenResult{
		storage::EStorageAuthorityOpenStatus::Opened, {}, true });
	std::uint64_t candidateGeneration = 0;
	ControlPlatformRuntimeDependencies dependencies{ backend, [storageAuthority, &candidateGeneration](const std::filesystem::path&,
		std::uint64_t generation, std::size_t) {
		candidateGeneration = generation;
		return storageAuthority;
	} };
	CControlPlatformRuntime runtime(Options(), std::move(dependencies));

	const auto result = runtime.Start();

	EXPECT_EQ(EControlPlatformRuntimeResultCode::StorageOpenFailed, result.Code());
	EXPECT_EQ(EControlPlatformRuntimeState::Stopped, result.State());
	ASSERT_TRUE(result.StorageOpenResult().has_value());
	EXPECT_EQ(storage::EStorageAuthorityOpenStatus::OrphanedState, result.StorageOpenResult()->Status());
	EXPECT_TRUE(result.StorageOpenResult()->PersistedStateFound());
	EXPECT_EQ(1u, candidateGeneration);
	EXPECT_EQ(0u, backend->WriteCount());
	EXPECT_FALSE(backend->HasRecord());
	EXPECT_EQ(1, storageAuthority->CloseCalls());
}

using Lifecycle = ControlPlatformEndpointLifecycle;
enum class Event { Starting, Listen, Accepting, Stopping, Joined, Stopped, Withdrawn, Save };

class Endpoint final : public IControlPlatformServiceEndpoint {
public:
	Endpoint(std::vector<Event>& events, std::optional<Lifecycle> fault) : m_events(events), m_fault(fault) {}
	bool CreateForControl(const std::filesystem::path&, std::wstring&) override { return true; }
	const std::wstring& ProfileHash() const noexcept override { return m_hash; }
	void Close() noexcept override { m_events.push_back(Event::Withdrawn); }
	bool Publish(const ControlPlatformEndpointSnapshot& snapshot, std::wstring&) override
	{
		switch (snapshot.Lifecycle()) {
		case Lifecycle::Starting: m_events.push_back(Event::Starting); break;
		case Lifecycle::Accepting: m_events.push_back(Event::Accepting); break;
		case Lifecycle::Stopping: m_events.push_back(Event::Stopping); break;
		case Lifecycle::Stopped: m_events.push_back(Event::Stopped); break;
		}
		if (snapshot.Lifecycle() == m_fault) throw snapshot.Lifecycle();
		return true;
	}

private:
	std::vector<Event>& m_events;
	const std::optional<Lifecycle> m_fault;
	const std::wstring m_hash = std::wstring(64, L'a');
};

class Server final : public IControlPlatformServicePipeServer {
public:
	explicit Server(std::vector<Event>& events) : m_events(events) {}
	ControlIpcTransportResult Start(const ControlIpcNamedPipeOptions&) override
	{
		m_events.push_back(Event::Listen);
		return { true, EControlIpcTransportDisconnectReason::None, 0, {} };
	}
	void Stop() noexcept override { m_events.push_back(Event::Joined); }
private:
	std::vector<Event>& m_events;
};

TEST(ControlPlatformRuntime, RefusesThrowingStorageBeforeAuthorityCommit)
{
	using Code = EControlPlatformRuntimeResultCode;
	for (const bool failFactory : { true, false }) {
		auto backend = std::make_shared<FakeAuthorityBackend>();
		auto authority = std::make_shared<FakeStorageAuthority>(
			storage::StorageAuthorityOpenResult{ storage::EStorageAuthorityOpenStatus::Opened, {} },
			FakeStorageAuthority::Fault::Open);
		ControlPlatformRuntimeDependencies dependencies{ backend, [authority, failFactory](const std::filesystem::path&, std::uint64_t, std::size_t) {
			if (failFactory) throw 17;
			return authority;
		} };
		CControlPlatformRuntime runtime(Options(), std::move(dependencies));

		const auto failed = runtime.Start();
		EXPECT_EQ(failFactory ? Code::StorageCreateFailed : Code::StorageOpenFailed, failed.Code());
		ASSERT_TRUE(failed.AuthorityResult().has_value());
		EXPECT_EQ(profiles::ProfileAuthorityStoreStatus::PreCommitRejected, failed.AuthorityResult()->Status());
		if (!failFactory) {
			ASSERT_TRUE(failed.StorageOpenResult().has_value());
			EXPECT_EQ(storage::EStorageAuthorityOpenStatus::IoError, failed.StorageOpenResult()->Status());
		}
		EXPECT_EQ(EControlPlatformRuntimeState::Stopped, runtime.State());
		EXPECT_FALSE(runtime.Identity().has_value());
		EXPECT_FALSE(runtime.UserDataProfiles());
		EXPECT_EQ(Code::AlreadyStopped, runtime.Stop().Code());
		EXPECT_FALSE(backend->HasRecord());
		EXPECT_EQ(0U, backend->WriteCount());
		EXPECT_EQ(failFactory ? 0 : 1, authority->OpenCalls());
		EXPECT_EQ(failFactory ? 0 : 1, authority->CloseCalls());
	}
}

TEST(ControlPlatformRuntime, FencesRegistryAndClosesStorageAfterShutdownSaveThrows)
{
	using Code = EControlPlatformRuntimeResultCode;
	using RegistryStatus = profiles::ControlUserDataProfileRegistryStatus;
	for (const bool failPublication : { false, true }) {
		std::vector<Event> events;
		events.reserve(10);
		std::shared_ptr<FakeStorageAuthority> authority;
		authority = std::make_shared<FakeStorageAuthority>(
			storage::StorageAuthorityOpenResult{ storage::EStorageAuthorityOpenStatus::Opened, {} },
			FakeStorageAuthority::Fault::None, [&](const storage::StorageMutationRequest& request) {
				EXPECT_TRUE(authority->IsOpen());
				EXPECT_EQ("profile-registry-shutdown-1", request.OperationId());
				EXPECT_EQ(0U, request.ExpectedRevision());
				events.push_back(Event::Save);
				throw Event::Save;
			});
		const std::optional<Lifecycle> fault = failPublication ? std::optional{ Lifecycle::Accepting } : std::nullopt;
		ControlPlatformServiceHostDependencies host{
			[&] { return std::make_unique<Endpoint>(events, fault); },
			[&](std::shared_ptr<IControlIpcFrameHandler>) { return std::make_unique<Server>(events); },
		};
		ControlPlatformRuntimeDependencies dependencies{ std::make_shared<FakeAuthorityBackend>(),
			[authority](const std::filesystem::path&, std::uint64_t, std::size_t) { return authority; },
			std::move(host) };
		{
			CControlPlatformRuntime runtime(Options(), std::move(dependencies));
			auto result = runtime.Start();
			if (failPublication) {
				EXPECT_EQ(Code::HostStartFailed, result.Code());
				ASSERT_TRUE(result.HostResult().has_value());
				EXPECT_EQ(EControlPlatformServiceHostResultCode::AcceptingPublishFailed, result.HostResult()->Code());
			} else {
				ASSERT_EQ(Code::Running, result.Code());
				const auto retained = runtime.UserDataProfiles();
				ASSERT_TRUE(retained);
				result = runtime.Stop();
				EXPECT_EQ(Code::ProfileRegistrySaveFailed, result.Code());
				EXPECT_EQ(RegistryStatus::NotRunning, retained->Snapshot().Status());
			}
			ASSERT_TRUE(result.ProfileRegistryResult().has_value());
			EXPECT_EQ(RegistryStatus::PersistFailed, result.ProfileRegistryResult()->Status());
			EXPECT_EQ(EControlPlatformRuntimeState::Stopped, result.State());
			EXPECT_FALSE(runtime.Identity().has_value());
			EXPECT_FALSE(runtime.UserDataProfiles());
			EXPECT_EQ(Code::AlreadyStopped, runtime.Stop().Code());
		}
		std::vector<Event> expected{ Event::Starting, Event::Listen, Event::Accepting };
		if (!failPublication) expected.push_back(Event::Stopping);
		expected.insert(expected.end(), { Event::Joined, Event::Stopped, Event::Withdrawn, Event::Save });
		EXPECT_EQ(expected, events);
		EXPECT_EQ(1, authority->CloseCalls());
		EXPECT_FALSE(authority->IsOpen());
	}
}

TEST(ControlPlatformServiceHost, JoinsAndWithdrawsOnceWhenEndpointPublicationThrows)
{
	using Code = EControlPlatformServiceHostResultCode;
	for (const auto fault : { Lifecycle::Accepting, Lifecycle::Stopping, Lifecycle::Stopped }) {
		std::vector<Event> events;
		events.reserve(10);
		const auto authority = std::make_shared<FakeStorageAuthority>(
			storage::StorageAuthorityOpenResult{ storage::EStorageAuthorityOpenStatus::Opened, {} });
		ASSERT_TRUE(authority->Open().Succeeded());
		const auto registry = std::make_shared<profiles::ControlUserDataProfileRegistry>(authority);
		{
			ControlPlatformServiceHostDependencies dependencies{
				[&] { return std::make_unique<Endpoint>(events, fault); },
				[&](std::shared_ptr<IControlIpcFrameHandler>) { return std::make_unique<Server>(events); },
			};
			CControlPlatformServiceHost host({ Options().ProfileDirectory(), kProfileId, 1, {} },
				authority, registry, std::move(dependencies), nullptr);
			if (fault == Lifecycle::Accepting) {
				EXPECT_EQ(Code::AcceptingPublishFailed, host.Start().Code());
			} else {
				ASSERT_EQ(Code::Started, host.Start().Code());
				EXPECT_EQ(Code::UnexpectedFailure, host.Stop().Code());
			}
			EXPECT_EQ(EControlPlatformServiceHostState::Stopped, host.State());
			EXPECT_EQ(Code::AlreadyStopped, host.Stop().Code());
		}
		std::vector<Event> expected{ Event::Starting, Event::Listen, Event::Accepting };
		if (fault != Lifecycle::Accepting) expected.push_back(Event::Stopping);
		expected.insert(expected.end(), { Event::Joined, Event::Stopped, Event::Withdrawn });
		EXPECT_EQ(expected, events);
		EXPECT_TRUE(authority->IsOpen());
		authority->Close();
	}
}

} // namespace
} // namespace platform::controlipc
