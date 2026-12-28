/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>
#include "senp/SenpManagementService.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>

// Every embedded built-in is installed by default (#337), so startup brings a
// built-in the profile lacks into a fresh profile and into one an update
// reaches alike: both arrive here with no installed copy and no tombstone.
TEST(SenpBuiltInStartup, InstallsEveryEmbeddedBuiltInTheProfileLacks)
{
	for (const auto id : senp::EmbeddedBuiltInExtensionIds()) {
		EXPECT_TRUE(senp::StartupInstallsBuiltIn(id, false, false)) << std::wstring(id);
		EXPECT_TRUE(senp::StartupInstallsBuiltIn(id, false, true)) << std::wstring(id);
	}
}

// The GitHub packages are named so that moving them back to offered fails here
// rather than only in the loop above.
TEST(SenpBuiltInStartup, InstallsTheGitHubBuiltInsWithoutAGitHubConnection)
{
	EXPECT_TRUE(senp::StartupInstallsBuiltIn(L"sakura-github-pull-requests", false, false));
	EXPECT_TRUE(senp::StartupInstallsBuiltIn(L"sakura-github-actions", false, false));
}

// An explicit uninstall survives product updates; only an explicit reinstall
// clears its tombstone.
TEST(SenpBuiltInStartup, HonorsAnUninstallTombstoneForEveryEmbeddedBuiltIn)
{
	for (const auto id : senp::EmbeddedBuiltInExtensionIds()) {
		EXPECT_FALSE(senp::StartupInstallsBuiltIn(id, true, false)) << std::wstring(id);
		EXPECT_FALSE(senp::StartupInstallsBuiltIn(id, true, true)) << std::wstring(id);
	}
}

TEST(SenpBuiltInStartup, NeverInstallsAnIdTheExecutableDoesNotEmbed)
{
	EXPECT_FALSE(senp::StartupInstallsBuiltIn(L"sample.extension", false, false));
	EXPECT_FALSE(senp::StartupInstallsBuiltIn(L"sample.extension", false, true));
	EXPECT_FALSE(senp::StartupInstallsBuiltIn(L"", false, true));
}

namespace {

std::string ManifestJson(std::string_view id)
{
	return std::string(R"json({"schemaVersion":1,"id":")json") + std::string(id)
		+ R"json(","displayName":")json" + std::string(id)
		+ R"json(","version":"1.0.0","publisher":"sakura.builtin","description":"x",)json"
		+ R"json("engines":{"sakura":">=0.0.0"},)json"
		+ R"json("activationEvents":[],"capabilities":[],)json"
		+ R"json("contributes":{"editorDecorations":[],"languages":[],"grammars":[],)json"
		+ R"json("viewsContainers":{"activitybar":[]},"views":{}}})json";
}

std::string CatalogJson(std::string_view id)
{
	return std::string(R"json({"archiveSha256":")json") + std::string(64, 'a')
		+ R"json(","signed":false,"manifest":)json" + ManifestJson(id) + "}";
}

std::string InstalledLine(std::string_view id, std::string_view trust = "builtin")
{
	return std::string(R"json({"kind":"installed","archiveSha256":")json") + std::string(64, 'a')
		+ R"json(","enabled":true,"signed":false,"trust":")json" + std::string(trust)
		+ R"json(","compatible":true,)json"
		+ R"json("extensionPath":"C:/senp/content","moduleSha256":null,"manifest":)json"
		+ ManifestJson(id) + "}\n";
}

//! The staging path `<installRoot>/staging/<id>.<pid>.senp` carries the id.
std::wstring StagedId(const std::wstring& path)
{
	const auto name = path.substr(path.find_last_of(L"\\/") + 1);
	const auto first = name.find(L'.');
	return name.substr(0, first);
}

class FakeTool final {
public:
	void FailInstall(std::wstring id) { failId = std::move(id); }
	void AllowInstall() { failId.clear(); }
	void FailMutations() { failMutators = true; }
	void SeedInstalled(std::string id) { installedIds.insert(std::move(id)); }
	void AddListingRow(std::string row) { extraRows.push_back(std::move(row)); }
	void ClearInstallHistory() { installCalls.clear(); }
	[[nodiscard]] auto InstalledCount() const { return installedIds.size(); }
	[[nodiscard]] const auto& InstallCalls() const { return installCalls; }
	[[nodiscard]] const auto& SetEnabledCalls() const { return setEnabledCalls; }
	[[nodiscard]] const auto& UninstallCalls() const { return uninstallCalls; }

	senp::detail::ToolResult operator()(const std::vector<std::wstring>& arguments)
	{
		const auto& verb = arguments.at(0);
		if (verb == L"inspect-builtin") {
			return { 0, CatalogJson(WideToUtf8(StagedId(arguments.at(1)))) };
		}
		if (verb == L"install-builtin") {
			const auto id = StagedId(arguments.at(1));
			installCalls.push_back(id);
			if (id == failId) return { 1, {}, "install failed" };
			installedIds.insert(WideToUtf8(id));
			return { 0, {} };
		}
		if (verb == L"set-enabled") {
			setEnabledCalls.push_back(arguments.at(2) + L"=" + arguments.at(3));
			if (failMutators) return { 1, {}, "Busy: another mutator holds the install root lock" };
			return { 0, {} };
		}
		if (verb == L"uninstall") {
			uninstallCalls.push_back(arguments.at(2));
			if (failMutators) return { 1, {}, "Busy: another mutator holds the install root lock" };
			return { 0, {} };
		}
		if (verb == L"list") {
			std::string output;
			for (const auto& id : installedIds) output += InstalledLine(id);
			for (const auto& line : extraRows) output += line;
			return { 0, std::move(output) };
		}
		if (verb == L"list-uninstalled") return { 0, "[]" };
		return { 2, {} };
	}

private:
	static std::string WideToUtf8(std::wstring_view value)
	{
		std::string text;
		std::ranges::transform(value, std::back_inserter(text),
			[](const auto& item) { return static_cast<char>(item); });
		return text;
	}

	std::wstring failId;
	bool failMutators = false;
	std::set<std::string> installedIds;
	std::vector<std::string> extraRows;
	std::vector<std::wstring> installCalls;
	std::vector<std::wstring> setEnabledCalls;
	std::vector<std::wstring> uninstallCalls;
};

TEST(SenpBuiltInStartup, OneFailedInstallStopsNoOtherAndTheNextStartRetriesOnlyIt)
{
	auto fake = std::make_shared<FakeTool>();
	fake->FailInstall(L"sakura-shell-language-basics");
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [fake](const auto& args) { return (*fake)(args); },
		.embeddedResource = [](int id) {
			// Package resource ids are even, hash resource ids odd; the staged
			// hash must be exactly 64 hex characters.
			if (id % 2 == 1) {
				std::vector<std::byte> hash(64, std::byte{ 'a' });
				return std::optional(std::move(hash));
			}
			return std::optional(std::vector<std::byte>{ std::byte{ 0x7f } });
		},
	});
	const auto first = service.Start();
	EXPECT_TRUE(first.Succeeded());
	EXPECT_EQ(senp::EManagementState::ReadyWithDiagnostics, first.Snapshot().State());
	EXPECT_NE(std::wstring::npos,
		first.Snapshot().Diagnostic().find(L"sakura-shell-language-basics"));
	// Every other built-in was still attempted and installed.
	const auto builtInCount = senp::EmbeddedBuiltInExtensionIds().size();
	EXPECT_EQ(builtInCount, fake->InstallCalls().size());
	EXPECT_EQ(builtInCount - 1, fake->InstalledCount());
	EXPECT_TRUE(std::ranges::none_of(first.Snapshot().Extensions(),
		[](const auto& extension) { return extension.Id() == L"sakura-shell-language-basics"
			&& extension.Installed(); }));

	// A later Start retries exactly the failed id, never answering AlreadyReady.
	fake->ClearInstallHistory();
	const auto second = service.Start();
	EXPECT_EQ(senp::EManagementOperationStatus::Succeeded, second.Status());
	ASSERT_EQ(1U, fake->InstallCalls().size());
	EXPECT_EQ(L"sakura-shell-language-basics", fake->InstallCalls().front());
	EXPECT_EQ(senp::EManagementState::ReadyWithDiagnostics, second.Snapshot().State());

	// Once the failure clears, reconciliation completes and Start settles.
	fake->AllowInstall();
	fake->ClearInstallHistory();
	const auto third = service.Start();
	EXPECT_EQ(senp::EManagementOperationStatus::Succeeded, third.Status());
	EXPECT_EQ(senp::EManagementState::Ready, third.Snapshot().State());
	EXPECT_EQ(1U, fake->InstallCalls().size());
	const auto fourth = service.Start();
	EXPECT_EQ(senp::EManagementOperationStatus::AlreadyReady, fourth.Status());
}

TEST(SenpBuiltInStartup, ATruncatedListingIsATypedFailureThatKeepsTheSnapshot)
{
	auto fake = std::make_shared<FakeTool>();
	bool truncate = false;
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [fake, &truncate](const auto& args) {
			auto result = (*fake)(args);
			if (truncate && args.at(0) == L"list")
				return senp::detail::ToolResult{ result.ExitCode(), result.Output(), result.Error(),
					result.TimedOut(), true, result.ErrorTruncated() };
			return result;
		},
		.embeddedResource = [](int) { return std::optional<std::vector<std::byte>>{}; },
	});
	// Establish a previous snapshot through the public refresh path.
	fake->SeedInstalled("sakura-indent-rainbow");
	const auto ready = service.Refresh();
	ASSERT_TRUE(ready.Succeeded());
	ASSERT_EQ(1U, ready.Snapshot().Extensions().size());

	truncate = true;
	const auto truncated = service.Refresh();
	EXPECT_EQ(senp::EManagementOperationStatus::Failed, truncated.Status());
	EXPECT_EQ(senp::EManagementState::ReadyWithDiagnostics, truncated.Snapshot().State());
	EXPECT_NE(std::wstring::npos, truncated.Snapshot().Diagnostic().find(L"4 MiB"));
	// The previous snapshot survives; no cut stream was parsed.
	ASSERT_EQ(1U, truncated.Snapshot().Extensions().size());
	EXPECT_EQ(L"sakura-indent-rainbow", truncated.Snapshot().Extensions().front().Id());
}

// A same-id developer or publisher copy of a default-installed built-in is a
// different trust class: identical archive bytes do not make it "current" -
// startup must replace it with the embedded package (#362).
TEST(SenpBuiltInStartup, ADeveloperCopyOfABuiltInIsReplacedAtStart)
{
	auto fake = std::make_shared<FakeTool>();
	// A developer-trust row already holds identical archive bytes of a
	// default-installed built-in. Same sha, different trust class.
	fake->AddListingRow(InstalledLine("sakura-indent-rainbow", "developer"));
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [fake](const auto& args) { return (*fake)(args); },
		.embeddedResource = [](int id) {
			if (id % 2 == 1) {
				std::vector<std::byte> hash(64, std::byte{ 'a' });
				return std::optional(std::move(hash));
			}
			return std::optional(std::vector<std::byte>{ std::byte{ 0x7f } });
		},
	});
	const auto started = service.Start();
	EXPECT_TRUE(started.Succeeded());
	// The developer copy must have been refreshed with the embedded built-in -
	// not accepted as current and left in the wrong trust class.
	EXPECT_TRUE(std::ranges::find(fake->InstallCalls(), L"sakura-indent-rainbow")
		!= fake->InstallCalls().end());
}

// The row-level Install over that same developer copy is not "already
// installed" either: the explicit built-in install must run (#362).
TEST(SenpBuiltInStartup, InstallingABuiltInOverADeveloperCopyIsNotAlreadyReady)
{
	auto fake = std::make_shared<FakeTool>();
	fake->AddListingRow(InstalledLine("sakura-indent-rainbow", "developer"));
	// The startup replacement fails, so the developer copy is still the
	// listed row when the explicit install arrives; the catalog is loaded.
	fake->FailInstall(L"sakura-indent-rainbow");
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [fake](const auto& args) { return (*fake)(args); },
		.embeddedResource = [](int id) {
			if (id % 2 == 1) {
				std::vector<std::byte> hash(64, std::byte{ 'a' });
				return std::optional(std::move(hash));
			}
			return std::optional(std::vector<std::byte>{ std::byte{ 0x7f } });
		},
	});
	(void)service.Start();
	const auto startupInstalls = std::ranges::count(fake->InstallCalls(), L"sakura-indent-rainbow");
	ASSERT_GE(startupInstalls, 1);
	const auto snapshot = service.Snapshot();
	const auto listed = std::ranges::find(snapshot.Extensions(),
		L"sakura-indent-rainbow", &senp::ExtensionDescriptor::Id);
	ASSERT_NE(snapshot.Extensions().end(), listed);
	ASSERT_FALSE(listed->BuiltIn());

	fake->AllowInstall();
	const auto installed = service.InstallBuiltInPackage(L"sakura-indent-rainbow");
	EXPECT_EQ(senp::EManagementOperationStatus::Succeeded, installed.Status());
	EXPECT_EQ(startupInstalls + 1, std::ranges::count(fake->InstallCalls(), L"sakura-indent-rainbow"));
}

namespace {

std::unique_ptr<senp::CWin32SenpManagementService> ServiceWithRows(std::shared_ptr<FakeTool> fake)
{
	return std::make_unique<senp::CWin32SenpManagementService>(L"C:\\senp-test-profile",
		senp::detail::SenpServiceHooks{
			.runTool = [fake](const auto& args) { return (*fake)(args); },
			.embeddedResource = [](int) { return std::optional<std::vector<std::byte>>{}; },
		});
}

} // namespace

TEST(SenpBuiltInStartup, InspectionExceptionRetiresTheStagedArchive)
{
	std::filesystem::path staged;
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [&](const auto& args) -> senp::detail::ToolResult {
			staged = args.at(1);
			EXPECT_TRUE(std::filesystem::is_regular_file(staged));
			throw std::runtime_error("interrupted inspection");
		},
		.embeddedResource = [](int id) {
			return std::optional(std::vector<std::byte>(id % 2 == 1 ? 64 : 1, std::byte{ 'a' }));
		},
	});
	EXPECT_THROW(static_cast<void>(service.Start()), std::runtime_error);
	ASSERT_FALSE(staged.empty());
	EXPECT_FALSE(std::filesystem::exists(staged));
	EXPECT_TRUE(service.Snapshot().Extensions().empty());
}

TEST(SenpBuiltInStartup, StopDuringBuiltInInspectionRejectsTheLateFailure)
{
	int calls = 0;
	senp::CWin32SenpManagementService service(L"C:\\senp-test-profile", {
		.runTool = [&](const auto&) {
			++calls;
			service.Stop();
			return senp::detail::ToolResult{};
		},
		.embeddedResource = [](int id) {
			return std::optional(std::vector<std::byte>(id % 2 == 1 ? 64 : 1, std::byte{ 'a' }));
		},
	});
	const auto result = service.Start();
	EXPECT_EQ(1, calls);
	EXPECT_EQ(senp::EManagementOperationStatus::Stopped, result.Status());
	EXPECT_EQ(senp::EManagementState::Stopped, result.Snapshot().State());
	EXPECT_TRUE(result.Snapshot().Diagnostic().empty());
	const auto revision = service.Revision();
	service.Stop();
	EXPECT_EQ(revision, service.Revision());
	EXPECT_EQ(senp::EManagementOperationStatus::Stopped, service.Start().Status());
	EXPECT_EQ(1, calls);
}

TEST(SenpBuiltInStartup, SetEnabledRunsTheToolAndAFailedRunKeepsTheSnapshot)
{
	auto fake = std::make_shared<FakeTool>();
	fake->AddListingRow(InstalledLine("dev-pkg", "developer"));
	auto service = ServiceWithRows(fake);
	ASSERT_TRUE(service->Refresh().Succeeded());
	ASSERT_EQ(1U, service->Snapshot().Extensions().size());

	const auto disabled = service->SetExtensionEnabled(L"dev-pkg", false);
	EXPECT_TRUE(disabled.Succeeded());
	ASSERT_EQ(1U, fake->SetEnabledCalls().size());
	EXPECT_EQ(L"dev-pkg=false", fake->SetEnabledCalls().front());

	fake->FailMutations();
	const auto failed = service->SetExtensionEnabled(L"dev-pkg", true);
	EXPECT_EQ(senp::EManagementOperationStatus::Failed, failed.Status());
	EXPECT_FALSE(failed.Snapshot().Diagnostic().empty());
	// The snapshot keeps its previous rows on a failed operation.
	ASSERT_EQ(1U, failed.Snapshot().Extensions().size());
	EXPECT_EQ(L"dev-pkg", failed.Snapshot().Extensions().front().Id());

	// A built-in or unknown id is refused before any tool call: only the two
	// real calls above reached the tool.
	EXPECT_EQ(senp::EManagementOperationStatus::InvalidRequest,
		service->SetExtensionEnabled(L"sakura-indent-rainbow", false).Status());
	EXPECT_EQ(2U, fake->SetEnabledCalls().size());
}

TEST(SenpBuiltInStartup, UninstallPackageRunsTheToolByStateNameAndFailsWithADiagnostic)
{
	auto fake = std::make_shared<FakeTool>();
	fake->AddListingRow(InstalledLine("dev-pkg", "developer"));
	auto service = ServiceWithRows(fake);
	ASSERT_TRUE(service->Refresh().Succeeded());

	const auto removed = service->UninstallPackage(L"dev-pkg.json");
	EXPECT_TRUE(removed.Succeeded());
	ASSERT_EQ(1U, fake->UninstallCalls().size());
	EXPECT_EQ(L"dev-pkg.json", fake->UninstallCalls().front());

	fake->FailMutations();
	const auto failed = service->UninstallPackage(L"corrupt.json");
	EXPECT_EQ(senp::EManagementOperationStatus::Failed, failed.Status());
	EXPECT_FALSE(failed.Snapshot().Diagnostic().empty());
	ASSERT_EQ(1U, failed.Snapshot().Extensions().size());
}

} // namespace

// The catalog cache record is read only under the exact key it was written
// for, and only when it is complete (#413).
TEST(SenpBuiltInCatalogCache, RoundTripsUnderItsKeyOnly)
{
	const std::vector<std::string> lines{ "{\"a\":1}", "{\"b\":2}" };
	const auto text = senp::detail::EncodeBuiltInCatalogCache("key|exe=1.2", lines);
	const auto decoded = senp::detail::DecodeBuiltInCatalogCache(text, "key|exe=1.2", 2);
	ASSERT_TRUE(decoded.has_value());
	EXPECT_EQ(*decoded, lines);
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text, "key|exe=1.3", 2).has_value());
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text, "key|exe=1", 2).has_value());
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text, "", 2).has_value());
}

TEST(SenpBuiltInCatalogCache, RejectsACutOrMiscountedRecord)
{
	const std::vector<std::string> lines{ "{\"a\":1}", "{\"b\":2}" };
	const auto text = senp::detail::EncodeBuiltInCatalogCache("key", lines);
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text, "key", 1).has_value());
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text, "key", 3).has_value());
	// The last entry lost its terminating newline: the writer was interrupted.
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache(text.substr(0, text.size() - 1), "key", 2).has_value());
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache("key\n\n{}\n", "key", 2).has_value());
	EXPECT_FALSE(senp::detail::DecodeBuiltInCatalogCache("key", "key", 0).has_value());
}

TEST(SenpInstalledListingsCache, RoundTripsBothOutputsUnderItsKeyOnly)
{
	const std::string installed = "{\"id\":\"a\"}\n{\"id\":\"b\"}\n", uninstalled;
	const auto text = senp::detail::EncodeInstalledListingsCache("key|tool=1.2", installed, uninstalled);
	const auto decoded = senp::detail::DecodeInstalledListingsCache(text, "key|tool=1.2");
	ASSERT_TRUE(decoded.has_value());
	EXPECT_EQ(installed, decoded->first);
	EXPECT_EQ(uninstalled, decoded->second);
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache(text, "key|tool=1.3").has_value());
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache(text, "key|tool=1").has_value());
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache(text, "").has_value());
}

TEST(SenpInstalledListingsCache, RejectsACutPaddedOrMiscountedRecord)
{
	const auto text = senp::detail::EncodeInstalledListingsCache("key", "one\n", "two\n");
	ASSERT_TRUE(senp::detail::DecodeInstalledListingsCache(text, "key").has_value());
	for (std::size_t cut = 1; cut < text.size(); ++cut)
		EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache(text.substr(0, text.size() - cut), "key").has_value()) << cut;
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache(text + "x", "key").has_value());
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache("key\n-1\n0\n", "key").has_value());
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache("key\n4 \none\n0\n", "key").has_value());
	EXPECT_FALSE(senp::detail::DecodeInstalledListingsCache("key\n9999999999\n", "key").has_value());
}

TEST(SenpInstalledListingsCache, StoreStampChangesWithAnyFileTheListingReads)
{
	namespace fs = std::filesystem;
	const auto root = fs::temp_directory_path() / (L"sakura-senp-stamp-" + std::to_wstring(::GetCurrentProcessId()));
	std::error_code error;
	fs::remove_all(root, error);
	const auto write = [](const fs::path& path, std::string_view text) {
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
	};
	// A store with none of the three directories is an empty store, not an unreadable one.
	fs::create_directories(root);
	const auto empty = senp::detail::InstalledStoreStamp(root.native());
	EXPECT_FALSE(empty.empty());
	write(root / L"profiles" / L"a.json", "{\"enabled\":true}");
	write(root / L"content" / L"abc" / L"senp.json", "{}");
	const auto first = senp::detail::InstalledStoreStamp(root.native());
	EXPECT_FALSE(first.empty());
	EXPECT_NE(empty, first);
	EXPECT_EQ(first, senp::detail::InstalledStoreStamp(root.native()));
	// Files beside the three directories, such as the cache records, are not part of it.
	write(root / L"installed-listings.cache", "x");
	EXPECT_EQ(first, senp::detail::InstalledStoreStamp(root.native()));
	write(root / L"profiles" / L"a.json", "{\"enabled\":false}");
	const auto toggled = senp::detail::InstalledStoreStamp(root.native());
	EXPECT_NE(first, toggled);
	write(root / L"content" / L"abc" / L"module" / L"extension.wasm", "wasm");
	const auto added = senp::detail::InstalledStoreStamp(root.native());
	EXPECT_NE(toggled, added);
	write(root / L"uninstalled" / L"b.json", "{}");
	const auto removed = senp::detail::InstalledStoreStamp(root.native());
	EXPECT_NE(added, removed);
	// Same size, later write time: an in-place edit is still another stamp.
	const auto module = root / L"content" / L"abc" / L"module" / L"extension.wasm";
	fs::last_write_time(module, fs::last_write_time(module) + std::chrono::seconds(2));
	EXPECT_NE(removed, senp::detail::InstalledStoreStamp(root.native()));
	fs::remove_all(root, error);
}
