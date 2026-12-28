/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "../FixtureTree.h"

#include "remote/editor/RemoteRecovery.h"

#include <Windows.h>
#include <dpapi.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace remote::test {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;

// A frozen v1 layout, independent of the production writer. Only ciphertext
// ever reaches the fixture directory. A deliberately wrong tag or field can
// still have valid DPAPI authentication, exercising the record decoder.
struct Record {
	Bytes bytes{};

	void Number(std::uint64_t value)
	{
		for (int i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
	}

	void Field(const Bytes& value)
	{
		Number(value.size());
		bytes.insert(bytes.end(), value.begin(), value.end());
	}

	void Text(std::wstring_view value)
	{
		Number(value.size() * 2);
		for (const auto unit : value) {
			bytes.push_back(static_cast<std::uint8_t>(unit));
			bytes.push_back(static_cast<std::uint8_t>(unit >> 8));
		}
	}
};

struct Blob {
	DATA_BLOB data{};
	~Blob()
	{
		if (data.pbData) {
			::SecureZeroMemory(data.pbData, data.cbData);
			::LocalFree(data.pbData);
		}
	}
};

Bytes ReadCiphertext(const fs::path& file)
{
	std::ifstream input(file, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

Bytes Plaintext(const fs::path& file)
{
	auto bytes = ReadCiphertext(file);
	DATA_BLOB input{ static_cast<DWORD>(bytes.size()), bytes.data() };
	Blob output;
	if (bytes.empty() || !::CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
		CRYPTPROTECT_UI_FORBIDDEN, &output.data)) return {};
	return { output.data.pbData, output.data.pbData + output.data.cbData };
}

bool Install(const fs::path& file, Bytes bytes)
{
	DATA_BLOB input{ static_cast<DWORD>(bytes.size()), bytes.data() };
	Blob output;
	if (!::CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr,
		CRYPTPROTECT_UI_FORBIDDEN, &output.data)) return false;
	std::ofstream stream(file, std::ios::binary | std::ios::trunc);
	stream.write(reinterpret_cast<const char*>(output.data.pbData), output.data.cbData);
	stream.close();
	return stream.good();
}

RemoteDraft Draft()
{
	return { L"src/Original.txt", { 'o', 'l', 'd', '\n' }, {}, L"later \u685c\n", 4, false, 2, {} };
}

// RemoteRecovery accepts a drive path and stores files using an extended
// path. The independent record reader and cleanup must reach the same files.
fs::path Extended(const fs::path& path)
{
	return fs::path(LR"(\\?\)" + path.lexically_normal().native());
}

class RemoteRecoveryTest : public ::testing::Test {
protected:
	fs::path profile;
	RemoteProjectIdentity project;
	std::unique_ptr<RemoteRecovery> store;
	RecoveryLease lease;

	void SetUp() override
	{
		std::wstring home(32768, L'\0');
		const auto count = ::GetEnvironmentVariableW(L"USERPROFILE", home.data(), static_cast<DWORD>(home.size()));
		ASSERT_GT(count, 0u);
		ASSERT_LT(count, home.size());
		home.resize(count);
		const auto root = fs::path(home) / L"tmp";
		ASSERT_TRUE(root.is_absolute());
		ASSERT_EQ(2u, root.root_name().native().size());
		fs::create_directories(Extended(root));
		const auto candidate = root / (L"sakura-recovery-" + std::to_wstring(::GetCurrentProcessId()) +
			L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
		ASSERT_TRUE(fs::create_directory(Extended(candidate)));
		profile = candidate;
		project.options = { RemoteKind::Wsl, L"Test-Distro", L"/work" };
		const auto uri = RemoteFileUri(project.options);
		ASSERT_TRUE(uri);
		project.uri = uri->ToString();
		project.user = L"test";
		project.uid = 1000;
		project.machineId = std::wstring(64, L'1');
		project.device = 1;
		project.inode = 3;
		store = std::make_unique<RemoteRecovery>(profile);
	}

	void TearDown() override
	{
		store.reset();
		lease.reset();
		if (profile.empty()) return;
		const auto error = fixture_tree::Remove(Extended(profile));
		EXPECT_FALSE(error) << error.message();
	}

	template<class Submit>
	RecoveryResult Await(Submit submit)
	{
		auto delivered = std::make_shared<std::optional<RecoveryResult>>();
		if (!submit([delivered](RecoveryResult result) { *delivered = std::move(result); })) {
			ADD_FAILURE() << "Recovery operation rejected";
			return {};
		}
		const auto deadline = std::chrono::steady_clock::now() + 10s;
		do {
			store->Poll();
			if (*delivered) return std::move(**delivered);
			std::this_thread::sleep_for(1ms);
		} while (std::chrono::steady_clock::now() < deadline);
		ADD_FAILURE() << "Recovery operation timed out";
		return {};
	}

	RecoveryResult Write(RemoteDraft draft)
	{
		return Await([&](auto done) { return store->Write(project, lease, std::move(draft), std::move(done)); });
	}

	RecoveryResult Probe()
	{
		lease.reset();
		return Await([&](auto done) { return store->Probe(project, std::move(done)); });
	}

	fs::path RecordPath() const
	{
		fs::path record;
		const auto error = fixture_tree::Visit(Extended(profile), [&](const fs::path& file, DWORD attributes) {
			if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) && file.extension() == L".bin") {
				EXPECT_TRUE(record.empty());
				record = file;
			}
			return std::error_code{};
		});
		EXPECT_FALSE(error) << error.message();
		return record;
	}

	Bytes Layout(const RemoteDraft& draft, std::uint64_t tag) const
	{
		Record scope;
		scope.Text(L"sakura.remote.draft.v1");
		scope.Text(Extended(profile).native());
		scope.Number(1); // WSL
		scope.Text(project.options.target);
		scope.Text(project.options.workspace);
		scope.Text(project.uri);
		scope.Text(project.user);
		scope.Number(project.uid);
		scope.Text(project.machineId);
		scope.Number(project.device);
		scope.Number(project.inode);

		Record record;
		record.Field(scope.bytes);
		record.Text(draft.path);
		record.Field(draft.original);
		record.Number(tag);
		if (draft.submitted) record.Field(*draft.submitted);
		if (draft.saveAsPath) record.Text(*draft.saveAsPath);
		record.Text(draft.edited);
		record.Number(draft.encoding);
		record.Number(draft.bom);
		record.Number(draft.eol);
		return std::move(record.bytes);
	}

	void ExpectDraft(const RemoteDraft& expected)
	{
		const auto result = Probe();
		ASSERT_TRUE(result.status.Succeeded()) << result.status.errorCode;
		ASSERT_TRUE(result.draft && result.lease);
		EXPECT_EQ(expected.path, result.draft->path);
		EXPECT_EQ(expected.original, result.draft->original);
		EXPECT_EQ(expected.submitted, result.draft->submitted);
		EXPECT_EQ(expected.edited, result.draft->edited);
		EXPECT_EQ(expected.encoding, result.draft->encoding);
		EXPECT_EQ(expected.bom, result.draft->bom);
		EXPECT_EQ(expected.eol, result.draft->eol);
		EXPECT_EQ(expected.saveAsPath, result.draft->saveAsPath);
	}
};

TEST_F(RemoteRecoveryTest, RejectedWriteRetainsNoCallbackOrNewLease)
{
	std::size_t callbacks{};
	for (unsigned i = 0; i < 3; ++i) {
		ASSERT_TRUE(store->Probe(project, [&](RecoveryResult result) {
			EXPECT_TRUE(result.status.Succeeded());
			++callbacks;
		}));
	}
	// Even finished work retains its UI slot until Poll delivers it.
	auto captured = std::make_shared<int>(1);
	std::weak_ptr<int> lifetime = captured;
	EXPECT_FALSE(store->Write(project, lease, Draft(), [captured](RecoveryResult) {
		(void)captured;
		ADD_FAILURE() << "Rejected write was delivered";
	}));
	captured.reset();
	EXPECT_TRUE(lifetime.expired());
	EXPECT_FALSE(lease);
	const auto deadline = std::chrono::steady_clock::now() + 10s;
	while (store->Busy() && std::chrono::steady_clock::now() < deadline) {
		store->Poll();
		std::this_thread::sleep_for(1ms);
	}
	ASSERT_FALSE(store->Busy());
	EXPECT_EQ(3U, callbacks);
	EXPECT_TRUE(Write(Draft()).status.Succeeded());
	EXPECT_TRUE(lease);
}

TEST_F(RemoteRecoveryTest, MalformedJobAllowsReentrantProbe)
{
	const auto draft = Draft();
	ASSERT_TRUE(Write(draft).status.Succeeded());
	lease.reset();
	const auto file = RecordPath();
	ASSERT_FALSE(file.empty());
	auto damaged = Layout(draft, 0);
	damaged.pop_back();
	ASSERT_TRUE(Install(file, std::move(damaged)));
	unsigned failures{};
	const auto restored = Await([&](auto done) {
		return store->Probe(project, [&, done](RecoveryResult result) {
			++failures;
			EXPECT_EQ(L"recovery_failed", result.status.errorCode);
			EXPECT_FALSE(result.lease);
			EXPECT_FALSE(result.draft);
			EXPECT_FALSE(store->Busy());
			if (!Install(file, Layout(draft, 0)) || !store->Probe(project, done)) {
				ADD_FAILURE() << "Recovery retry failed";
				done({});
				return;
			}
			store->Poll();
		});
	});
	EXPECT_EQ(1U, failures);
	ASSERT_TRUE(restored.status.Succeeded());
	ASSERT_TRUE(restored.draft);
	EXPECT_EQ(draft.edited, restored.draft->edited);
	EXPECT_FALSE(store->Busy());
}

TEST_F(RemoteRecoveryTest, ThrowingCallbackDoesNotBlockFollowingEntry)
{
	unsigned delivered{};
	ASSERT_TRUE(store->Probe(project, [](RecoveryResult) { throw std::runtime_error("UI callback"); }));
	ASSERT_TRUE(store->Probe(project, [&](RecoveryResult result) {
		EXPECT_TRUE(result.status.Succeeded());
		++delivered;
	}));
	const auto deadline = std::chrono::steady_clock::now() + 10s;
	unsigned errors{};
	while (store->Busy() && std::chrono::steady_clock::now() < deadline) {
		try {
			store->Poll();
		} catch (const std::runtime_error& failure) {
			EXPECT_STREQ("UI callback", failure.what());
			++errors;
		}
		std::this_thread::sleep_for(1ms);
	}
	EXPECT_FALSE(store->Busy());
	EXPECT_EQ(1U, errors);
	EXPECT_EQ(1U, delivered);
}

TEST_F(RemoteRecoveryTest, OrdinaryDraftBytesAndBothLegacySubmissionTagsRemainCompatible)
{
	auto draft = Draft();
	ASSERT_TRUE(Write(draft).status.Succeeded());
	const auto record = RecordPath();
	ASSERT_FALSE(record.empty());
	EXPECT_EQ(Layout(draft, 0), Plaintext(record));
	draft.submitted = Bytes{ 's', 'a', 'v', 'e' };
	ASSERT_TRUE(Write(draft).status.Succeeded());
	EXPECT_EQ(Layout(draft, 1), Plaintext(record));
	lease.reset();
	// Install older-style data independently of the application serializer.
	draft.edited = L"legacy text\n";
	ASSERT_TRUE(Install(record, Layout(draft, 1)));
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(draft));
	draft.submitted.reset();
	ASSERT_TRUE(Install(record, Layout(draft, 0)));
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(draft));
}

TEST_F(RemoteRecoveryTest, SaveAsPreservesOldBaselineDestinationSubmittedBytesAndNewerEdits)
{
	auto draft = Draft();
	draft.saveAsPath = L"other/new \u685c.txt";
	draft.submitted = Bytes{ 'n', 'e', 'w', '\n' };
	ASSERT_TRUE(Write(draft).status.Succeeded());
	const auto record = RecordPath();
	ASSERT_FALSE(record.empty());
	EXPECT_EQ(Layout(draft, 2), Plaintext(record));
	lease.reset();
	store = std::make_unique<RemoteRecovery>(profile);
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(draft));
}

TEST_F(RemoteRecoveryTest, EmptySubmissionAndCaseDistinctDestinationAreValid)
{
	auto draft = Draft();
	draft.saveAsPath = L"src/original.txt";
	draft.submitted = Bytes{};
	ASSERT_TRUE(Write(draft).status.Succeeded());
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(draft));
}

TEST_F(RemoteRecoveryTest, LongProfileRoundTripsBeyondTheLegacyPathLimit)
{
	const auto nested = profile / std::wstring(160, L'x');
	ASSERT_TRUE(fs::create_directory(Extended(nested)));
	store = std::make_unique<RemoteRecovery>(nested);
	const auto draft = Draft();
	ASSERT_TRUE(Write(draft).status.Succeeded());
	const auto file = RecordPath();
	ASSERT_GT(file.native().size(), MAX_PATH + 4u);
	ASSERT_FALSE(Plaintext(file).empty());
	lease.reset();
	store = std::make_unique<RemoteRecovery>(nested);
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(draft));
}

TEST_F(RemoteRecoveryTest, InvalidSaveAsCannotReplaceTheLastGoodCheckpoint)
{
	const auto good = Draft();
	ASSERT_TRUE(Write(good).status.Succeeded());
	const auto file = RecordPath();
	ASSERT_FALSE(file.empty());
	const auto existing = ReadCiphertext(file);
	ASSERT_FALSE(existing.empty());
	auto invalid = good;
	invalid.saveAsPath = L"dst/new.txt";
	EXPECT_EQ(L"recovery_failed", Write(invalid).status.errorCode); // No submitted bytes.
	invalid.submitted = Bytes{ 'x' };
	for (const auto& destination : std::vector<std::wstring>{
		L"", good.path, L"/absolute", L"../escape", L"dst/../outside", L"dst//file",
		L"dst/./file", L"dst/", std::wstring(L"x\0y", 3), std::wstring(256, L'x'),
		std::wstring(1, static_cast<wchar_t>(0xd800)) }) {
		invalid.saveAsPath = destination;
		EXPECT_EQ(L"recovery_failed", Write(invalid).status.errorCode);
	}
	EXPECT_EQ(existing, ReadCiphertext(file));
	ASSERT_NO_FATAL_FAILURE(ExpectDraft(good));
}

TEST_F(RemoteRecoveryTest, MalformedAuthenticatedRecordsFailClosedWithoutRemovalOrRetargeting)
{
	auto draft = Draft();
	ASSERT_TRUE(Write(draft).status.Succeeded());
	lease.reset();
	const auto file = RecordPath();
	ASSERT_FALSE(file.empty());
	const auto reject = [&](Bytes bytes) {
		ASSERT_TRUE(Install(file, std::move(bytes)));
		const auto original = ReadCiphertext(file);
		const auto result = Probe();
		EXPECT_EQ(L"recovery_failed", result.status.errorCode);
		EXPECT_FALSE(result.draft);
		EXPECT_FALSE(result.lease);
		EXPECT_EQ(original, ReadCiphertext(file));
	};
	reject(Layout(draft, 3));
	draft.saveAsPath = L"dst/new.txt";
	reject(Layout(draft, 2)); // Save As tag with missing submitted field.
	draft.submitted = Bytes{ 'x' };
	reject(Layout(draft, 1)); // Legacy tag must not tolerate an extra destination.
	auto truncated = Layout(draft, 2);
	truncated.pop_back();
	reject(std::move(truncated));
	auto trailing = Layout(draft, 2);
	trailing.push_back(0);
	reject(std::move(trailing));
	for (const auto* path : { L"", L"src/Original.txt", L"../other", L"/root" }) {
		draft.saveAsPath = path;
		reject(Layout(draft, 2));
	}
	draft.saveAsPath.reset();
	reject(Layout(draft, 2));
}

} // namespace
} // namespace remote::test
