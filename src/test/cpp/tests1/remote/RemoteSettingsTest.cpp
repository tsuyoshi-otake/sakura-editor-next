/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteFileFixture.h"

#include "config/BuiltinConfigurationDescriptors.h"
#include "config/CConfigurationService.h"
#include "remote/config/RemoteSettings.h"

namespace {

using namespace remote;
using namespace remote::test;
using Scope = config::EConfigurationScope;
using Outcome = config::EConfigurationOutcome;

constexpr auto kProfile = L"profile-1";
constexpr auto kEnabled = "editor.minimap.enabled";
constexpr auto kGuides = "editor.guides.indentation";
constexpr auto kScale = "editor.minimap.scale";
constexpr auto kPath = R"("path":".vscode/settings.json")";

std::string AsBase64(std::string_view bytes)
{
	constexpr auto alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string encoded;
	std::uint32_t buffer = 0;
	unsigned bits = 0;
	for (const unsigned char value : bytes) {
		buffer = (buffer << 8) | value;
		bits += 8;
		while (bits >= 6) {
			bits -= 6;
			encoded += alphabet[(buffer >> bits) & 63];
		}
	}
	if (bits) encoded += alphabet[(buffer << (6 - bits)) & 63];
	while (encoded.size() % 4) encoded += '=';
	return encoded;
}

class RemoteSettingsTest : public RemoteFileFixture {
protected:
	config::CConfigurationService profiles{ config::BuiltinConfigurationDescriptors() };
	RemoteSettings settings{ session, files, profiles };
	int changes{};

	bool Bind(std::wstring profileId = kProfile)
	{
		return settings.Bind(std::move(profileId), [this] { ++changes; });
	}

	void Settings(std::string_view document)
	{
		const auto size = static_cast<int>(document.size());
		script->Expect("stat", Entry("settings.json", "file", size), kPath);
		script->Expect("read", Content(AsBase64(document), size), R"("version":")" + kVersion + '"');
	}

	void ExpectValues(bool enabled, bool guides, int scale)
	{
		const auto result = settings.ReadSnapshot({ kEnabled, kGuides, kScale });
		ASSERT_TRUE(result.snapshot);
		ASSERT_EQ(3u, result.snapshot->values.size());
		EXPECT_EQ(config::ConfigurationValue(enabled), result.snapshot->values[0]);
		EXPECT_EQ(config::ConfigurationValue(guides), result.snapshot->values[1]);
		EXPECT_EQ(config::ConfigurationValue(scale), result.snapshot->values[2]);
	}

	void TearDown() override
	{
		settings.Reset();
		RemoteFileFixture::TearDown();
	}
};

TEST_F(RemoteSettingsTest, FiltersBeforeLanguageExpansionAndNeverPublishesIntoSharedTargets)
{
	ASSERT_TRUE(Connect());
	const auto revision = profiles.ReadSnapshot({ kEnabled }, {}).snapshot->revision;
	Settings(R"json({
		// Only reviewed folder options are admitted.
		"editor.minimap.enabled": false,
		"editor.minimap.scale": 3,
		"editor.guides.indentation": false,
		"editor.minimap.notYetReviewed": true,
		"security.workspace.trust.enabled": false,
		"terminal.integrated.defaultProfile.windows": "unsafe",
		"workbench.colorTheme": "unsafe",
		"http.proxy": "unsafe",
		"command": "unsafe",
		"[python][js]": { "editor.minimap.enabled": true },
	})json");
	ASSERT_TRUE(Bind());
	EXPECT_EQ(nullptr, settings.Target());
	ExpectValues(true, true, 1);
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	ASSERT_NE(nullptr, settings.Target());
	const auto target = *settings.Target();
	ASSERT_TRUE(target.workspaceUri);
	ASSERT_TRUE(target.folderUri);
	EXPECT_EQ(kProfile, target.profileId);
	EXPECT_EQ(L"vscode-remote", target.folderUri->Scheme());
	EXPECT_EQ(L"/work", target.folderUri->Path());
	EXPECT_EQ(target.workspaceUri->ToString(), target.folderUri->ToString());
	EXPECT_FALSE(target.languageId);
	EXPECT_TRUE(settings.Diagnostic().empty());
	ExpectValues(false, false, 3);
	for (const auto* key : { "security.workspace.trust.enabled", "terminal.integrated.defaultProfile.windows",
		"workbench.colorTheme", "http.proxy", "command", "editor.minimap.notYetReviewed" }) {
		EXPECT_EQ(Outcome::InvalidKey, settings.ReadSnapshot({ kEnabled, key }).outcome);
	}
	const auto untouched = profiles.ReadSnapshot({ kEnabled }, target);
	ASSERT_TRUE(untouched.snapshot);
	EXPECT_EQ(revision, untouched.snapshot->revision);
	EXPECT_EQ(config::ConfigurationValue(true), untouched.snapshot->values.front());
}

TEST_F(RemoteSettingsTest, ReadsCurrentProfileButNeverLocalFolderOverrides)
{
	ASSERT_TRUE(Connect());
	const config::ConfigurationTarget user{ kProfile };
	config::ConfigurationSource source{ Scope::Profile, user, "test.profile" };
	ASSERT_EQ(Outcome::Applied, profiles.Update({ source, kScale, config::ConfigurationValue(2), "profile.init" }).outcome);
	const auto folder = platform::uri::Uri::FromWindowsPath(L"C:\\work").ToOptional();
	ASSERT_TRUE(folder);
	const config::ConfigurationTarget local{ kProfile, folder, folder };
	ASSERT_EQ(Outcome::Applied, profiles.Update({ { Scope::Folder, local, "test.folder" },
		kGuides, config::ConfigurationValue(false), "local.guides" }).outcome);
	Settings(R"({"editor.minimap.enabled":false})");
	ASSERT_TRUE(Bind());
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	ExpectValues(false, true, 2);
	ASSERT_EQ(Outcome::Applied, profiles.Update({ source, kScale, config::ConfigurationValue(3), "profile.update" }).outcome);
	ExpectValues(false, true, 3);
	script->Expect("stat", "{}", kPath, "not_found");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	EXPECT_TRUE(settings.Diagnostic().empty());
	ExpectValues(true, true, 3);
}

TEST_F(RemoteSettingsTest, GitAutoStashIsBoundToReadyFolderAndCurrentProfile)
{
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(settings.GitAutoStash().has_value());
	script->Expect("stat", "{}", kPath, "not_found");
	ASSERT_TRUE(Bind());
	EXPECT_FALSE(settings.GitAutoStash().has_value());
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	EXPECT_EQ(false, settings.GitAutoStash());
	const config::ConfigurationTarget user{ kProfile };
	const config::ConfigurationSource source{ Scope::Profile, user, "test.profile" };
	ASSERT_EQ(Outcome::Applied, profiles.Update({ source, "git.autoStash",
		config::ConfigurationValue(true), "user.autoStash" }).outcome);
	EXPECT_EQ(true, settings.GitAutoStash());
	Settings(R"({"git.autoStash":false,"[python]":{"git.autoStash":true}})");
	settings.Reload();
	EXPECT_FALSE(settings.GitAutoStash().has_value());
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	EXPECT_EQ(false, settings.GitAutoStash());
	Settings(R"({"git.autoStash":"true"})");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 3; }));
	EXPECT_FALSE(settings.Diagnostic().empty());
	EXPECT_FALSE(settings.GitAutoStash().has_value());
	Settings(R"({"git.autoStash":true})");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 4; }));
	EXPECT_EQ(true, settings.GitAutoStash());
	settings.Reset();
	EXPECT_FALSE(settings.GitAutoStash().has_value());
}

TEST_F(RemoteSettingsTest, InvalidDocumentAndChangedReadRetainLastGoodUntilRecovery)
{
	ASSERT_TRUE(Connect());
	Settings(R"({"editor.guides.indentation":false})");
	ASSERT_TRUE(Bind());
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	Settings(R"({"editor.guides.indentation":true,"editor.minimap.scale":4})");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	ASSERT_NE(nullptr, settings.Target());
	EXPECT_FALSE(settings.Diagnostic().empty());
	ExpectValues(true, false, 1);
	script->Expect("stat", Entry("settings.json", "file", 2), kPath);
	script->Expect("read", "{}", kVersion, "not_found");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 3; }));
	EXPECT_FALSE(settings.Diagnostic().empty());
	ExpectValues(true, false, 1);
	Settings(R"({"injected-label":"private-name",)");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 4; }));
	EXPECT_EQ(std::wstring::npos, settings.Diagnostic().find(L"private-name"));
	ExpectValues(true, false, 1);
	Settings(R"({"editor.minimap.scale":2})");
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 5; }));
	EXPECT_TRUE(settings.Diagnostic().empty());
	ExpectValues(true, true, 2);
}

TEST_F(RemoteSettingsTest, RejectsOversizeLinkedAndUnauthorizedSourcesWithoutARead)
{
	ASSERT_TRUE(Connect());
	script->Expect("stat", Entry("settings.json", "file", 1048577), kPath);
	ASSERT_TRUE(Bind());
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	EXPECT_EQ(nullptr, settings.Target());
	EXPECT_FALSE(settings.Diagnostic().empty());
	script->Expect("stat", Entry("settings.json", "symlink"), kPath);
	settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	EXPECT_EQ(nullptr, settings.Target());
	script->Expect("stat", "{}", kPath, "permission_denied");
	script->Expect("stat", Entry("barrier"));
	settings.Reload();
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"barrier", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_EQ(2, changes); // Same diagnostic, no notification storm.
	EXPECT_EQ(nullptr, settings.Target());
	ExpectValues(true, true, 1);
}

TEST_F(RemoteSettingsTest, ThrowingObserverCannotCancelItsReentrantReload)
{
	ASSERT_TRUE(Connect());
	script->Expect("stat", "{}", kPath, "not_found");
	Settings(R"({"editor.minimap.scale":3})");
	ASSERT_TRUE(settings.Bind(kProfile, [this] {
		if (++changes == 1) {
			settings.Reload();
			throw 1;
		}
	}));
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	EXPECT_TRUE(settings.Diagnostic().empty());
	ExpectValues(true, true, 3);
}

TEST_F(RemoteSettingsTest, CoalescesWhileReadingAndDropsCancelledCallbacks)
{
	ASSERT_TRUE(Connect());
	Settings(R"({"editor.minimap.scale":2})");
	Settings(R"({"editor.minimap.scale":3})");
	ASSERT_TRUE(Bind());
	// The stat callback enqueues the first pinned read. Leave its reply
	// pending while requesting the newest version repeatedly.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!session.Poll()) {
		ASSERT_LT(std::chrono::steady_clock::now(), deadline);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(0, changes);
	for (int i = 0; i != 10; ++i) settings.Reload();
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	ExpectValues(true, true, 3);
	script->Expect("stat", Entry("settings.json"), kPath);
	script->Expect("stat", Entry("barrier"));
	settings.Reload();
	settings.Reset();
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"barrier", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_EQ(1, changes);
	EXPECT_EQ(nullptr, settings.Target());
	ExpectValues(true, true, 1);
}

TEST_F(RemoteSettingsTest, DisconnectAndRebindNeverCarryForwardAnOldFolderSource)
{
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(Bind(L"bad/profile"));
	EXPECT_FALSE(settings.ReadSnapshot({ kEnabled }).snapshot);
	Settings(R"({"editor.minimap.enabled":false})");
	ASSERT_TRUE(Bind());
	ASSERT_TRUE(Until([&] { return changes == 1; }));
	ExpectValues(false, true, 1);
	session.Disconnect();
	EXPECT_EQ(nullptr, settings.Target());
	ExpectValues(true, true, 1);
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_TRUE(Connect());
	EXPECT_EQ(nullptr, settings.Target());
	script->Expect("stat", "{}", kPath, "permission_denied");
	ASSERT_TRUE(Bind());
	ASSERT_TRUE(Until([&] { return changes == 2; }));
	EXPECT_EQ(nullptr, settings.Target());
	ExpectValues(true, true, 1);
	script->Expect("stat", "{}", kPath, "not_found");
	ASSERT_TRUE(Bind(L"profile-2"));
	ASSERT_TRUE(Until([&] { return changes == 3; }));
	ASSERT_NE(nullptr, settings.Target());
	EXPECT_EQ(L"profile-2", settings.Target()->profileId);
	EXPECT_TRUE(settings.Diagnostic().empty());
}
} // namespace
