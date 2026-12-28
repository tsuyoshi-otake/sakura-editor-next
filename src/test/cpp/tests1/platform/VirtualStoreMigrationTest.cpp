/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <set>
#include <utility>
#include <vector>

#include "platform/VirtualStoreMigration.h"

namespace {

class FakeFileSystem final : public platform::IVirtualStoreMigrationFileSystem {
public:
	void Seed(const std::wstring& path) { m_existing.insert(path); }
	enum class RecordOutcome { Success, Refusal, Exception };
	void SetRecordOutcome(RecordOutcome outcome) { m_recordOutcome = outcome; }
	void RejectCopyTo(const std::wstring& destination) { m_refusedDestination = destination; }
	[[nodiscard]] const auto& Copies() const noexcept { return m_copies; }
	[[nodiscard]] unsigned int RecordCalls() const noexcept { return m_recordCalls; }
	[[nodiscard]] const auto& RecordText() const noexcept { return m_recordText; }

	bool Exists(const std::wstring& path) override { return m_existing.contains(path); }
	bool CopyFileWithoutOverwrite(const std::wstring& sourcePath, const std::wstring& destinationPath) override
	{
		m_copies.emplace_back(sourcePath, destinationPath);
		return destinationPath != m_refusedDestination && m_existing.insert(destinationPath).second;
	}
	bool WriteMigrationRecord(const std::wstring& recordPath, const std::wstring& text) override
	{
		++m_recordCalls;
		m_recordText = text;
		if (m_recordOutcome == RecordOutcome::Exception) throw m_recordOutcome;
		if (m_recordOutcome == RecordOutcome::Refusal) return false;
		m_existing.insert(recordPath);
		return true;
	}

private:
	std::set<std::wstring> m_existing;
	RecordOutcome m_recordOutcome = RecordOutcome::Success;
	std::wstring m_refusedDestination;
	std::vector<std::pair<std::wstring, std::wstring>> m_copies;
	unsigned int m_recordCalls = 0;
	std::wstring m_recordText;
};

class FakePathProvider final : public platform::IVirtualStoreMigrationPathProvider {
public:
	std::wstring GetLocalAppDataPath() override { return L"C:\\Users\\Sakura\\AppData\\Local"; }
	std::wstring GetCurrentUserSakuraIniPath() override { return L"C:\\Users\\Sakura\\AppData\\Roaming\\Sakura\\sakura.ini"; }
	std::wstring GetMigrationRecordPath() override { return L"C:\\Users\\Sakura\\AppData\\Roaming\\Sakura\\VirtualStoreMigration.record"; }
};

platform::VirtualStoreMigrationRequest MakeRequest()
{
	return { L"legacy.ini", L"settings.ini", L"settings.ini.virtualstore.bak", L"migration.record" };
}

} // namespace

TEST(VirtualStoreMigration, BuildsVirtualStorePathForLegacyExecutable)
{
	EXPECT_EQ(
		L"C:\\Users\\Sakura\\AppData\\Local\\VirtualStore\\Program Files\\Sakura Editor\\sakura.ini",
		platform::BuildLegacyVirtualStoreIniPath(
			L"C:\\Users\\Sakura\\AppData\\Local",
			L"C:/Program Files/Sakura Editor/sakura.exe"
		)
	);
	EXPECT_TRUE(platform::BuildLegacyVirtualStoreIniPath(L"C:\\Users\\Sakura", L"\\\\server\\share\\sakura.exe").empty());
}

TEST(VirtualStoreMigration, BuildsRequestThroughInjectablePathProvider)
{
	FakePathProvider provider;
	const auto request = platform::BuildVirtualStoreMigrationRequest(
		L"C:\\Program Files\\Sakura Editor\\sakura.exe", provider);

	EXPECT_EQ(L"C:\\Users\\Sakura\\AppData\\Local\\VirtualStore\\Program Files\\Sakura Editor\\sakura.ini", request.legacyIniPath);
	EXPECT_EQ(L"C:\\Users\\Sakura\\AppData\\Roaming\\Sakura\\sakura.ini", request.destinationIniPath);
	EXPECT_EQ(L"C:\\Users\\Sakura\\AppData\\Roaming\\Sakura\\sakura.ini.virtualstore.bak", request.backupIniPath);
	EXPECT_EQ(L"C:\\Users\\Sakura\\AppData\\Roaming\\Sakura\\VirtualStoreMigration.record", request.migrationRecordPath);
}

TEST(VirtualStoreMigration, ReportsNoLegacyWithoutWriting)
{
	FakeFileSystem fileSystem;
	EXPECT_EQ(platform::VirtualStoreMigrationResult::NoLegacy, platform::MigrateVirtualStoreIni(MakeRequest(), fileSystem));
	EXPECT_EQ(0u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, ReportsFailedWhenDestinationIsUnavailable)
{
	FakeFileSystem fileSystem;
	const auto source = MakeRequest();
	const platform::VirtualStoreMigrationRequest request{ source.legacyIniPath, {}, {}, source.migrationRecordPath };

	EXPECT_EQ(platform::VirtualStoreMigrationResult::Failed, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_EQ(0u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, KeepsExistingDestinationUntouched)
{
	FakeFileSystem fileSystem;
	const auto request = MakeRequest();
	fileSystem.Seed(request.legacyIniPath);
	fileSystem.Seed(request.destinationIniPath);

	EXPECT_EQ(platform::VirtualStoreMigrationResult::DestinationExists, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_EQ(0u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, MigrationRecordMakesOperationIdempotent)
{
	FakeFileSystem fileSystem;
	const auto request = MakeRequest();
	fileSystem.Seed(request.legacyIniPath);
	fileSystem.Seed(request.migrationRecordPath);

	EXPECT_EQ(platform::VirtualStoreMigrationResult::AlreadyMigrated, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_EQ(0u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, CopiesWithoutDeletingLegacyAndWritesRecord)
{
	FakeFileSystem fileSystem;
	const auto request = MakeRequest();
	fileSystem.Seed(request.legacyIniPath);

	EXPECT_EQ(platform::VirtualStoreMigrationResult::Copied, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_TRUE(fileSystem.Exists(request.legacyIniPath));
	EXPECT_TRUE(fileSystem.Exists(request.destinationIniPath));
	EXPECT_TRUE(fileSystem.Exists(request.backupIniPath));
	EXPECT_TRUE(fileSystem.Exists(request.migrationRecordPath));
	ASSERT_EQ(2u, fileSystem.Copies().size());
	EXPECT_EQ(std::make_pair(request.legacyIniPath, request.backupIniPath), fileSystem.Copies()[0]);
	EXPECT_EQ(std::make_pair(request.legacyIniPath, request.destinationIniPath), fileSystem.Copies()[1]);
	EXPECT_EQ(request.legacyIniPath, fileSystem.RecordText());

	EXPECT_EQ(platform::VirtualStoreMigrationResult::AlreadyMigrated, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_EQ(2u, fileSystem.Copies().size());
}

TEST(VirtualStoreMigration, ReportsFailedBackupWithoutCreatingDestination)
{
	FakeFileSystem fileSystem;
	const auto request = MakeRequest();
	fileSystem.Seed(request.legacyIniPath);
	fileSystem.RejectCopyTo(request.backupIniPath);

	EXPECT_EQ(platform::VirtualStoreMigrationResult::Failed, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_FALSE(fileSystem.Exists(request.destinationIniPath));
	EXPECT_FALSE(fileSystem.Exists(request.backupIniPath));
	EXPECT_EQ(1u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, KeepsBackupWhenDestinationCopyFails)
{
	FakeFileSystem fileSystem;
	const auto request = MakeRequest();
	fileSystem.Seed(request.legacyIniPath);
	fileSystem.RejectCopyTo(request.destinationIniPath);

	EXPECT_EQ(platform::VirtualStoreMigrationResult::Failed, platform::MigrateVirtualStoreIni(request, fileSystem));
	EXPECT_TRUE(fileSystem.Exists(request.legacyIniPath));
	EXPECT_TRUE(fileSystem.Exists(request.backupIniPath));
	EXPECT_FALSE(fileSystem.Exists(request.destinationIniPath));
	EXPECT_EQ(2u, fileSystem.Copies().size());
	EXPECT_EQ(0u, fileSystem.RecordCalls());
}

TEST(VirtualStoreMigration, ReportsFailedRecordAfterNonOverwritingCopy)
{
	for (const auto outcome : { FakeFileSystem::RecordOutcome::Refusal, FakeFileSystem::RecordOutcome::Exception }) {
		SCOPED_TRACE(static_cast<int>(outcome));
		FakeFileSystem fileSystem;
		const auto request = MakeRequest();
		fileSystem.Seed(request.legacyIniPath);
		fileSystem.SetRecordOutcome(outcome);

		EXPECT_EQ(platform::VirtualStoreMigrationResult::Failed, platform::MigrateVirtualStoreIni(request, fileSystem));
		EXPECT_TRUE(fileSystem.Exists(request.legacyIniPath));
		EXPECT_TRUE(fileSystem.Exists(request.destinationIniPath));
		EXPECT_TRUE(fileSystem.Exists(request.backupIniPath));
		EXPECT_FALSE(fileSystem.Exists(request.migrationRecordPath));
		EXPECT_EQ(2u, fileSystem.Copies().size());
		EXPECT_EQ(1u, fileSystem.RecordCalls());
		EXPECT_EQ(platform::VirtualStoreMigrationResult::DestinationExists,
			platform::MigrateVirtualStoreIni(request, fileSystem));
		EXPECT_EQ(2u, fileSystem.Copies().size());
		EXPECT_EQ(1u, fileSystem.RecordCalls());
	}
}
