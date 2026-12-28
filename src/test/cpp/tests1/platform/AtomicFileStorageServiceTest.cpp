/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/storage/CAtomicFileStorageService.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace platform::storage {
namespace {

StorageAddress ProfileAddress(std::string key, std::string owner = "workbench.layout")
{
	return { EStorageScope::Profile, "profile-a", std::move(owner), std::move(key) };
}

StorageMutationRequest Put(std::string operationId, StorageAddress address, std::string value,
	std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { std::move(operationId), expectedRevision,
		{ StorageMutation{ std::move(address), EStorageTarget::Machine, std::move(value) } } };
}

class FakeFileState final {
	friend class FakeWriterLock;
	friend class FakeFileOperations;
	std::function<void()> onRelease;
	std::function<void()> onRead;
	std::function<void()> onWrite;
	bool writerLocked = false;
	bool failWrite = false;
	std::size_t writeCount = 0;
	std::map<std::wstring, std::vector<std::uint8_t>> files;
};

class FakeWriterLock final : public IAtomicFileStorageWriterLock {
public:
	explicit FakeWriterLock(std::shared_ptr<FakeFileState> state) : m_state(std::move(state)) {}
	~FakeWriterLock() override
	{
		m_state->writerLocked = false;
		if (m_state->onRelease) m_state->onRelease();
	}
private:
	std::shared_ptr<FakeFileState> m_state;
};

class FakeFileOperations final : public IAtomicFileStorageFileOperations {
public:
	FakeFileOperations() : state(std::make_shared<FakeFileState>()) {}
	bool PrepareDirectory(const std::filesystem::path&, std::string&) override { return true; }
	AtomicFileStorageWriterLockResult AcquireWriterLock(const std::filesystem::path&) override
	{
		if (state->writerLocked) return { EAtomicFileStorageWriterLockStatus::Busy, nullptr, "writer is already locked" };
		state->writerLocked = true;
		return { EAtomicFileStorageWriterLockStatus::Acquired, std::make_unique<FakeWriterLock>(state), {} };
	}
	bool ReadFile(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes, bool& found, std::string&) override
	{
		if (state->onRead) state->onRead();
		const auto file = state->files.find(path.wstring());
		if (file == state->files.end()) { found = false; bytes.clear(); return true; }
		found = true;
		bytes = file->second;
		return true;
	}
	bool WriteFileAtomically(const std::filesystem::path& path, std::span<const std::uint8_t> bytes, std::string& diagnostic) override
	{
		if (state->onWrite) state->onWrite();
		if (state->failWrite) { diagnostic = "injected write/flush/replace failure"; return false; }
		++state->writeCount;
		state->files[path.wstring()] = { bytes.begin(), bytes.end() };
		return true;
	}

	void FailWrites(bool fail) noexcept { state->failWrite = fail; }
	[[nodiscard]] std::size_t WriteCount() const noexcept { return state->writeCount; }
	void Seed(const std::filesystem::path& path, std::vector<std::uint8_t> bytes)
	{
		state->files[path.wstring()] = std::move(bytes);
	}
	void OnRead(std::function<void()> action) { state->onRead = std::move(action); }
	void OnWrite(std::function<void()> action) { state->onWrite = std::move(action); }
	void OnRelease(std::function<void()> action) { state->onRelease = std::move(action); }

private:
	const std::shared_ptr<FakeFileState> state;
};

TEST(AtomicFileStorageService, ThrownIoAndListenerFailuresPreservePublicationAndWriterOwnership)
{
	auto files = std::make_shared<FakeFileOperations>();
	int releases{};
	CAtomicFileStorageService storage(L"throwing-test", 11, 64, files);
	files->OnRelease([&] {
		++releases;
		EXPECT_FALSE(storage.IsOpen());
		EXPECT_TRUE(storage.Snapshot().Entries().empty());
	});
	files->OnRead([] { throw 7; });
	EXPECT_EQ(EAtomicFileStorageOpenStatus::IoError, storage.Open().Status());
	EXPECT_EQ(1, releases);
	EXPECT_FALSE(storage.IsOpen());
	files->OnRead({});
	ASSERT_TRUE(storage.Open().Succeeded());

	const auto address = ProfileAddress("saved-value");
	const auto request = Put("same-operation", address, "committed", 0);
	std::vector<std::uint64_t> deliveries;
	const auto throwing = storage.WatchChanges([](const StorageChangeBatch&) { throw 11; });
	const auto observing = storage.WatchChanges([&](const StorageChangeBatch& batch) {
		deliveries.push_back(batch.Revision());
		EXPECT_EQ(batch.Revision(), storage.Snapshot().Revision());
	});
	ASSERT_TRUE(throwing.IsSubscribed());
	ASSERT_TRUE(observing.IsSubscribed());
	files->OnWrite([&] {
		EXPECT_TRUE(storage.IsOpen());
		EXPECT_EQ(0u, storage.Snapshot().Revision());
		EXPECT_FALSE(storage.Find(address));
		throw 9;
	});
	const auto failed = storage.Apply(request);
	EXPECT_EQ(EStorageMutationStatus::Failed, failed.Status());
	EXPECT_EQ(0u, failed.Revision());
	EXPECT_TRUE(deliveries.empty());
	EXPECT_EQ(0u, files->WriteCount());

	files->OnWrite({});
	const auto accepted = storage.Apply(request);
	EXPECT_EQ(EStorageMutationStatus::Succeeded, accepted.Status());
	EXPECT_FALSE(accepted.Replayed());
	EXPECT_TRUE(storage.Apply(request).Replayed());
	EXPECT_EQ((std::vector<std::uint64_t>{ 1 }), deliveries);
	EXPECT_EQ(1u, files->WriteCount());
	storage.Close();
	storage.Close();
	EXPECT_EQ(2, releases);
}

TEST(AtomicFileStorageService, FaultBeforeAtomicReplacePreservesLastCommittedState)
{
	auto files = std::make_shared<FakeFileOperations>();
	CAtomicFileStorageService storage(L"durable-test", 11, 64, files);
	ASSERT_EQ(EAtomicFileStorageOpenStatus::Opened, storage.Open().Status());
	const auto address = ProfileAddress("saved-value");
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(Put("first", address, "committed", 0)).Status());

	files->FailWrites(true);
	const auto failed = storage.Apply(Put("second", address, "not-published", 1));
	EXPECT_EQ(EStorageMutationStatus::Failed, failed.Status());
	EXPECT_EQ(1u, storage.Snapshot().Revision());
	const auto beforeReopen = storage.Find(address);
	ASSERT_TRUE(beforeReopen);
	EXPECT_EQ("committed", beforeReopen->Value());

	files->FailWrites(false);
	storage.Close();
	CAtomicFileStorageService reopened(L"durable-test", 12, 64, files);
	ASSERT_EQ(EAtomicFileStorageOpenStatus::Opened, reopened.Open().Status());
	const auto afterReopen = reopened.Find(address);
	ASSERT_TRUE(afterReopen);
	EXPECT_EQ("committed", afterReopen->Value());
}

TEST(AtomicFileStorageService, CompletedOperationReplaysAfterReopenAndRejectsMismatchedReuse)
{
	auto files = std::make_shared<FakeFileOperations>();
	const auto address = ProfileAddress("replay");
	const auto request = Put("operation-1", address, "true", 0);
	{
		CAtomicFileStorageService storage(L"replay-test", 3, 64, files);
		ASSERT_TRUE(storage.Open().Succeeded());
		EXPECT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(request).Status());
	}

	CAtomicFileStorageService reopened(L"replay-test", 4, 64, files);
	ASSERT_TRUE(reopened.Open().Succeeded());
	const auto replay = reopened.Apply(request);
	EXPECT_EQ(EStorageMutationStatus::Succeeded, replay.Status());
	EXPECT_TRUE(replay.Replayed());
	EXPECT_EQ(1u, replay.Revision());
	ASSERT_TRUE(replay.ChangeBatch());
	EXPECT_EQ(4u, replay.ChangeBatch()->Generation());
	EXPECT_EQ(EStorageMutationStatus::Failed, reopened.Apply(Put("operation-1", address, "false", 1)).Status());
}

TEST(AtomicFileStorageService, InvalidRequestIsNotPersistedButEmptyNoOpIsReplayable)
{
	auto files = std::make_shared<FakeFileOperations>();
	CAtomicFileStorageService storage(L"validation-replay-test", 8, 64, files);
	ASSERT_TRUE(storage.Open().Succeeded());
	const auto address = ProfileAddress("duplicate");
	StorageMutationRequest invalid{ "reusable-operation", std::nullopt, {
		{ address, EStorageTarget::Machine, "one" },
		{ address, EStorageTarget::Machine, "two" },
	} };
	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(invalid).Status());
	EXPECT_EQ(0u, files->WriteCount());
	EXPECT_EQ(EStorageMutationStatus::Succeeded,
		storage.Apply(Put("reusable-operation", address, "valid", 0)).Status());

	StorageMutationRequest empty{ "empty-operation" };
	const auto noOp = storage.Apply(empty);
	EXPECT_EQ(EStorageMutationStatus::NotApplicable, noOp.Status());
	storage.Close();

	CAtomicFileStorageService reopened(L"validation-replay-test", 9, 64, files);
	ASSERT_TRUE(reopened.Open().Succeeded());
	const auto replay = reopened.Apply(empty);
	EXPECT_EQ(EStorageMutationStatus::NotApplicable, replay.Status());
	EXPECT_TRUE(replay.Replayed());
}

TEST(AtomicFileStorageService, RejectsPersistedGenerationAheadOfCurrentAuthority)
{
	auto files = std::make_shared<FakeFileOperations>();
	const auto address = ProfileAddress("generation");
	{
		CAtomicFileStorageService storage(L"generation-test", 12, 64, files);
		ASSERT_TRUE(storage.Open().Succeeded());
		ASSERT_EQ(EStorageMutationStatus::Succeeded,
			storage.Apply(Put("generation-operation", address, "value", 0)).Status());
	}

	CAtomicFileStorageService rolledBackAuthority(L"generation-test", 11, 64, files);
	const auto opened = rolledBackAuthority.Open();
	EXPECT_EQ(EAtomicFileStorageOpenStatus::GenerationRollback, opened.Status());
	EXPECT_EQ("profile authority generation is behind durable storage", opened.Diagnostic());
	EXPECT_TRUE(opened.PersistedStateFound());
	EXPECT_FALSE(rolledBackAuthority.IsOpen());
}

TEST(AtomicFileStorageService, CorruptPersistedStateHasExplicitOpenOutcome)
{
	auto files = std::make_shared<FakeFileOperations>();
	CAtomicFileStorageService storage(L"corrupt-test", 1, 64, files);
	files->Seed(storage.StatePath(), { 'n', 'o', 't', '-', 'a', '-', 's', 't', 'o', 'r', 'e' });

	const auto opened = storage.Open();
	EXPECT_EQ(EAtomicFileStorageOpenStatus::CorruptData, opened.Status());
	EXPECT_FALSE(storage.IsOpen());
}

TEST(AtomicFileStorageService, EnforcesIpcLimitsAndRejectsSecretNamespace)
{
	auto files = std::make_shared<FakeFileOperations>();
	CAtomicFileStorageService storage(L"limit-test", 1, 64, files);
	ASSERT_TRUE(storage.Open().Succeeded());

	std::vector<StorageMutation> mutations;
	for (std::size_t index = 0; index <= CAtomicFileStorageService::kMaximumItems; ++index) {
		mutations.emplace_back(ProfileAddress("key-" + std::to_string(index)), EStorageTarget::Machine, "x");
	}
	const StorageMutationRequest oversized{ "too-many", std::nullopt, std::move(mutations) };
	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(oversized).Status());
	EXPECT_EQ(EStorageMutationStatus::Failed,
		storage.Apply(Put("too-large-value", ProfileAddress("large"), std::string(CAtomicFileStorageService::kMaximumStringBytes + 1, 'x'))).Status());
	EXPECT_EQ(EStorageMutationStatus::Failed,
		storage.Apply(Put("secret-value", ProfileAddress("access-token", "secrets.extension"), "must-use-secret-storage")).Status());
	EXPECT_TRUE(storage.Snapshot().Entries().empty());
}

TEST(AtomicFileStorageService, HoldsAnExclusiveWriterLockForOpenLifetime)
{
	auto files = std::make_shared<FakeFileOperations>();
	CAtomicFileStorageService first(L"lock-test", 1, 64, files);
	CAtomicFileStorageService second(L"lock-test", 2, 64, files);
	EXPECT_EQ(EAtomicFileStorageOpenStatus::Opened, first.Open().Status());
	EXPECT_EQ(EAtomicFileStorageOpenStatus::WriterBusy, second.Open().Status());
	first.Close();
	EXPECT_EQ(EAtomicFileStorageOpenStatus::Opened, second.Open().Status());
}

} // namespace
} // namespace platform::storage
