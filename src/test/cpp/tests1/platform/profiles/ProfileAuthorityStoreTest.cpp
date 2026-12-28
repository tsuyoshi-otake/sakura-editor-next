/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include "cxx/ResourceHolder.hpp"

#include "platform/profiles/ProfileAuthorityStore.h"

#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>

namespace platform::profiles {
namespace {

constexpr char kProfileId[] = "0123456789abcdef0123456789abcdef";
constexpr wchar_t kUnicodeLegacyAlias[] = L"\x65e2\x5b9a \u043f\u0440\u043e\u0444\u0456\u043b\u044c";

std::string CanonicalPayload(std::string_view profileId, std::uint64_t generation)
{
	return "SakuraProfileAuthority/v1\nprofileId=" + std::string(profileId)
		+ "\ngeneration=" + std::to_string(generation) + "\n";
}

std::string PayloadChecksum(std::string_view payload)
{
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
	return checksum;
}

std::string Record(std::string_view profileId, std::uint64_t generation)
{
	const auto payload = CanonicalPayload(profileId, generation);
	return payload + "checksum=" + PayloadChecksum(payload) + "\n";
}

class FakeLock final : public IProfileAuthorityStoreLock {};

class FakeProfileAuthorityStoreBackend final : public IProfileAuthorityStoreBackend {
public:
	void Seed(std::string bytes) { durableRecord = std::move(bytes); }
	void FailWith(ProfileAuthorityStoreStatus status) noexcept { fault = status; }
	[[nodiscard]] const auto& RecordBytes() const noexcept { return durableRecord; }
	[[nodiscard]] std::size_t Writes() const noexcept { return writes; }

	ProfileAuthorityStoreStatus EnsureMetadataDirectory(const std::filesystem::path&) override
	{
		return Step(ProfileAuthorityStoreStatus::MetadataDirectoryFailed);
	}

	ProfileAuthorityStoreStatus AcquireExclusiveLock(
		const std::filesystem::path&,
		std::unique_ptr<IProfileAuthorityStoreLock>& lock) override
	{
		const auto lockStatus = Step(ProfileAuthorityStoreStatus::LockUnavailable);
		if (lockStatus == ProfileAuthorityStoreStatus::Succeeded) lock = std::make_unique<FakeLock>();
		return lockStatus;
	}

	ProfileAuthorityStoreStatus ReadRecord(const std::filesystem::path&, std::string& bytes, bool& exists) override
	{
		if (fault == ProfileAuthorityStoreStatus::RecordReadFailed) return fault;
		exists = durableRecord.has_value();
		bytes = durableRecord.value_or(std::string{});
		return ProfileAuthorityStoreStatus::Succeeded;
	}

	ProfileAuthorityStoreStatus GenerateOpaqueProfileId(ProfileAuthorityProfileId& profileId) override
	{
		const auto randomStatus = Step(ProfileAuthorityStoreStatus::RandomFailed);
		if (randomStatus == ProfileAuthorityStoreStatus::Succeeded) profileId = kProfileId;
		return randomStatus;
	}

	ProfileAuthorityStoreStatus WriteRecordAtomically(const std::filesystem::path&, std::string_view bytes) override
	{
		++writes;
		if (fault == ProfileAuthorityStoreStatus::WriteFailed || fault == ProfileAuthorityStoreStatus::FlushFailed
			|| fault == ProfileAuthorityStoreStatus::ReplaceFailed) return fault;
		durableRecord = std::string(bytes);
		return ProfileAuthorityStoreStatus::Succeeded;
	}

private:
	ProfileAuthorityStoreStatus Step(ProfileAuthorityStoreStatus failure) const noexcept
	{
		return fault == failure ? fault : ProfileAuthorityStoreStatus::Succeeded;
	}
	ProfileAuthorityStoreStatus fault = ProfileAuthorityStoreStatus::Succeeded;
	std::optional<std::string> durableRecord;
	std::size_t writes = 0;
};

} // namespace

TEST(ProfileAuthorityStore, CreatesOpaqueIdentityForDefaultAndUnicodeLegacyAlias)
{
	auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	ProfileAuthorityStore store(L"C:\\test-profile", backend);

	const auto result = store.Acquire(kUnicodeLegacyAlias);

	ASSERT_TRUE(result.Succeeded());
	EXPECT_EQ(kProfileId, result.ProfileId());
	EXPECT_EQ(1u, result.AuthorityGeneration());
	ASSERT_TRUE(backend->RecordBytes().has_value());
	EXPECT_EQ(std::string::npos, backend->RecordBytes()->find("test-profile"));
	EXPECT_EQ(Record(kProfileId, 1), *backend->RecordBytes());
}

TEST(ProfileAuthorityStore, SuccessiveStoreLifetimesRetainIdentityAndAdvanceGeneration)
{
	auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	ProfileAuthorityStore firstLifetime(L"C:\\legacy-profile", backend);
	const auto first = firstLifetime.Acquire(L"-PROF:BeforeRename");

	ProfileAuthorityStore secondLifetime(L"C:\\legacy-profile", backend);
	const auto second = secondLifetime.Acquire(L"-PROF:\x540d\x524d\x5909\x66f4\x5f8c");

	ASSERT_TRUE(first.Succeeded());
	ASSERT_TRUE(second.Succeeded());
	EXPECT_EQ(first.ProfileId(), second.ProfileId());
	EXPECT_EQ(1u, first.AuthorityGeneration());
	EXPECT_EQ(2u, second.AuthorityGeneration());
	EXPECT_EQ(2u, backend->Writes());
}

TEST(ProfileAuthorityStore, FailureInjectionDoesNotPublishAnUncommittedGeneration)
{
	for (const auto failure : { ProfileAuthorityStoreStatus::WriteFailed, ProfileAuthorityStoreStatus::FlushFailed,
		ProfileAuthorityStoreStatus::ReplaceFailed }) {
		auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
		backend->Seed(Record(kProfileId, 7));
		backend->FailWith(failure);
		const std::string before = *backend->RecordBytes();
		ProfileAuthorityStore store(L"C:\\profile", backend);

		const auto result = store.Acquire();

		EXPECT_EQ(failure, result.Status());
		EXPECT_FALSE(result.Succeeded());
		EXPECT_TRUE(result.ProfileId().empty());
		EXPECT_EQ(0u, result.AuthorityGeneration());
		EXPECT_EQ(before, *backend->RecordBytes());
		EXPECT_EQ(1u, backend->Writes());
	}
}

TEST(ProfileAuthorityStore, PreCommitRejectionPreservesExistingAuthorityGeneration)
{
	auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	backend->Seed(Record(kProfileId, 7));
	const std::string before = *backend->RecordBytes();
	ProfileAuthorityStore store(L"C:\\profile", backend);
	std::optional<ProfileAuthorityCandidate> candidate;

	const auto result = store.Acquire({}, [&candidate](const ProfileAuthorityCandidate& value) {
		candidate = value;
		return false;
	});

	EXPECT_EQ(ProfileAuthorityStoreStatus::PreCommitRejected, result.Status());
	ASSERT_TRUE(candidate.has_value());
	EXPECT_EQ(kProfileId, candidate->ProfileId());
	EXPECT_EQ(8u, candidate->AuthorityGeneration());
	EXPECT_TRUE(candidate->ExistingIdentity());
	EXPECT_EQ(before, *backend->RecordBytes());
	EXPECT_EQ(0u, backend->Writes());

	const auto failed = store.Acquire({}, [](const ProfileAuthorityCandidate&) -> bool {
		throw std::runtime_error("pre-commit check failed");
	});
	EXPECT_EQ(ProfileAuthorityStoreStatus::UnexpectedFailure, failed.Status());
	EXPECT_TRUE(failed.ProfileId().empty());
	EXPECT_EQ(0u, failed.AuthorityGeneration());
	EXPECT_EQ(before, *backend->RecordBytes());
	EXPECT_EQ(0u, backend->Writes());
}

TEST(ProfileAuthorityStore, PreCommitRejectionDoesNotPublishANewIdentity)
{
	auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	ProfileAuthorityStore store(L"C:\\profile", backend);
	std::optional<ProfileAuthorityCandidate> candidate;

	const auto result = store.Acquire({}, [&candidate](const ProfileAuthorityCandidate& value) {
		candidate = value;
		return false;
	});

	EXPECT_EQ(ProfileAuthorityStoreStatus::PreCommitRejected, result.Status());
	ASSERT_TRUE(candidate.has_value());
	EXPECT_EQ(kProfileId, candidate->ProfileId());
	EXPECT_EQ(1u, candidate->AuthorityGeneration());
	EXPECT_FALSE(candidate->ExistingIdentity());
	EXPECT_FALSE(backend->RecordBytes().has_value());
	EXPECT_EQ(0u, backend->Writes());
}

TEST(ProfileAuthorityStore, CreateLoadAndLockFailureInjectionAreExplicitTerminalResults)
{
	for (const auto failure : { ProfileAuthorityStoreStatus::MetadataDirectoryFailed,
		ProfileAuthorityStoreStatus::LockUnavailable, ProfileAuthorityStoreStatus::RecordReadFailed,
		ProfileAuthorityStoreStatus::RandomFailed }) {
		auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
		backend->FailWith(failure);
		ProfileAuthorityStore store(L"C:\\profile", backend);

		const auto result = store.Acquire();

		EXPECT_EQ(failure, result.Status());
		EXPECT_FALSE(result.Succeeded());
		EXPECT_TRUE(result.ProfileId().empty());
		EXPECT_EQ(0u, result.AuthorityGeneration());
	}

	// A rejected oversized read must release its shared file handle. Only then
	// can a native deny-sharing lock open the same file.
	wchar_t record[MAX_PATH]{};
	ASSERT_NE(0u, ::GetTempFileNameW(std::filesystem::temp_directory_path().c_str(), L"spa", 0, record));
	cxx::ResourceHolder<&::DeleteFileW> cleanup{ record };
	std::filesystem::resize_file(record, 1025);
	const auto native = CreateWin32ProfileAuthorityStoreBackend();
	std::string bytes = "stale";
	bool exists = true;
	EXPECT_EQ(ProfileAuthorityStoreStatus::RecordTooLarge, native->ReadRecord(record, bytes, exists));
	EXPECT_TRUE(bytes.empty());
	EXPECT_FALSE(exists);
	std::unique_ptr<IProfileAuthorityStoreLock> lock;
	ASSERT_EQ(ProfileAuthorityStoreStatus::Succeeded, native->AcquireExclusiveLock(record, lock));
	ASSERT_TRUE(lock);
	EXPECT_EQ(ProfileAuthorityStoreStatus::RecordReadFailed, native->ReadRecord(record, bytes, exists));
	EXPECT_FALSE(exists);
	lock.reset();
	EXPECT_EQ(ProfileAuthorityStoreStatus::RecordTooLarge, native->ReadRecord(record, bytes, exists));
	EXPECT_EQ(1025u, std::filesystem::file_size(record));
	cleanup.reset(nullptr);
	ASSERT_FALSE(std::filesystem::exists(record));
	EXPECT_EQ(ProfileAuthorityStoreStatus::Succeeded, native->ReadRecord(record, bytes, exists));
	EXPECT_FALSE(exists);
	EXPECT_TRUE(bytes.empty());
}

TEST(ProfileAuthorityStore, TornOldAndDuplicateRecordsAreFailClosedWithoutReset)
{
	const std::string valid = Record(kProfileId, 1);
	std::string validLookingBitFlip = valid;
	validLookingBitFlip[std::string_view("SakuraProfileAuthority/v1\nprofileId=").size()] = '1';
	const std::string records[] = {
		"SakuraProfileAuthority/v1\nprofileId=" + std::string(kProfileId) + "\ngeneration=1\n",
		valid.substr(0, valid.size() - 1),
		"SakuraProfileAuthority/v1\nprofileId=" + std::string(kProfileId) + "\nprofileId=" + kProfileId + "\ngeneration=1\nchecksum=0000000000000000\n",
		validLookingBitFlip,
		std::string("SakuraProfileAuthority/v1\nprofileId=") + kProfileId + "\ngeneration=1\nchecksum=0000000000000000\n\xff",
	};
	const ProfileAuthorityStoreStatus expected[] = {
		ProfileAuthorityStoreStatus::CorruptRecord,
		ProfileAuthorityStoreStatus::CorruptRecord,
		ProfileAuthorityStoreStatus::CorruptRecord,
		ProfileAuthorityStoreStatus::CorruptRecord,
		ProfileAuthorityStoreStatus::InvalidUtf8,
	};
	for (std::size_t index = 0; index < std::size(records); ++index) {
		auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
		backend->Seed(records[index]);
		ProfileAuthorityStore store(L"C:\\profile", backend);

		const auto result = store.Acquire();

		EXPECT_EQ(expected[index], result.Status());
		EXPECT_EQ(records[index], *backend->RecordBytes());
		EXPECT_EQ(0u, backend->Writes());
	}
}

TEST(ProfileAuthorityStore, RejectsUnsupportedSchemaAndGenerationOverflow)
{
	auto unsupportedBackend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	unsupportedBackend->Seed("SakuraProfileAuthority/v2\nprofileId=" + std::string(kProfileId) + "\ngeneration=1\nchecksum=0000000000000000\n");
	ProfileAuthorityStore unsupportedStore(L"C:\\profile", unsupportedBackend);
	EXPECT_EQ(ProfileAuthorityStoreStatus::UnsupportedSchema, unsupportedStore.Acquire().Status());

	auto overflowBackend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	overflowBackend->Seed(Record(kProfileId, (std::numeric_limits<std::uint64_t>::max)()));
	ProfileAuthorityStore overflowStore(L"C:\\profile", overflowBackend);
	const auto result = overflowStore.Acquire();
	EXPECT_EQ(ProfileAuthorityStoreStatus::GenerationOverflow, result.Status());
	EXPECT_EQ(0u, overflowBackend->Writes());
}

TEST(ProfileAuthorityStore, RejectsInvalidAliasBeforeItCanReachPersistence)
{
	auto backend = std::make_shared<FakeProfileAuthorityStoreBackend>();
	ProfileAuthorityStore store(L"C:\\profile", backend);
	const std::wstring malformedAlias(1, static_cast<wchar_t>(0xd800));

	const auto result = store.Acquire(malformedAlias);

	EXPECT_EQ(ProfileAuthorityStoreStatus::InvalidArgument, result.Status());
	EXPECT_EQ(0u, backend->Writes());
}

} // namespace platform::profiles
