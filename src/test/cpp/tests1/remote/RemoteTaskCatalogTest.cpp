/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteFileFixture.h"

#include "remote/identity/RemoteIdentity.h"
#include "remote/tasks/RemoteTaskCatalog.h"

namespace {

using namespace remote;
using namespace remote::test;
constexpr auto kTasksPath = R"("path":".vscode/tasks.json")";
constexpr auto kDocument = R"({"version":"2.0.0","tasks":[{"label":"check","type":"process","command":"make"}]})";

std::string Base64(std::string_view input)
{
	constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string encoded;
	for (std::size_t index = 0; index < input.size(); index += 3) {
		const auto byte = [&](std::size_t offset) -> unsigned {
			return index + offset < input.size() ? static_cast<unsigned char>(input[index + offset]) : 0;
		};
		const auto group = (byte(0) << 16) | (byte(1) << 8) | byte(2);
		encoded += alphabet[(group >> 18) & 63];
		encoded += alphabet[(group >> 12) & 63];
		encoded += index + 1 < input.size() ? alphabet[(group >> 6) & 63] : '=';
		encoded += index + 2 < input.size() ? alphabet[group & 63] : '=';
	}
	return encoded;
}

class RemoteTaskCatalogTest : public RemoteFileFixture {
protected:
	RemoteTaskCatalog catalog{ session, files };

	void Source(std::string_view bytes)
	{
		const auto length = static_cast<int>(bytes.size());
		script->Expect("stat", Entry("tasks.json", "file", length), kTasksPath);
		script->Expect("read", Content(Base64(bytes), length), R"("version":")" + kVersion + '"');
	}

	void TearDown() override
	{
		catalog.Reset();
		RemoteFileFixture::TearDown();
	}
};

TEST_F(RemoteTaskCatalogTest, ExplicitPinnedJsoncReadCarriesLinuxUrisEpochAndMatcher)
{
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(catalog.Busy());
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	const std::string text = "\xef\xbb\xbf" R"json({
		// Commands are declarative until the explicit selection is verified.
		"version":"2.0.0", "tasks":[{
			"label":"Linux build", "type":"process", "command":"/bin/false", "args":["-I","${workspaceFolder}/task.py"],
			"options":{"cwd":"${workspaceFolder}","env":{"Path":"mixed","PATH":"base"}},
			"linux":{"command":"/usr/bin/python3","options":{"env":{"PATH":"linux"}}},
			"windows":{"command":"must-not-run.exe"},
			"group":{"kind":"build","isDefault":true}, "problemMatcher":"$gcc",
		}],
	})json";
	Source(text);
	Capture<std::wstring> loaded;
	catalog.Load(loaded);
	EXPECT_TRUE(catalog.Busy());
	Capture<std::wstring> duplicate;
	catalog.Load(duplicate);
	ASSERT_EQ(1u, duplicate.calls->size());
	EXPECT_EQ(L"busy", duplicate.Get());
	ASSERT_TRUE(Complete(loaded));
	ASSERT_TRUE(loaded.Get().empty()) << loaded.Get();
	EXPECT_FALSE(catalog.Busy());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(1u, snapshot.Definitions().size());
	const auto& task = snapshot.Definitions()[0];
	ASSERT_TRUE(task.SourceUri() && task.FolderUri() && task.Group() && snapshot.SourceUri());
	const auto& scope = session.Snapshot();
	EXPECT_EQ(scope.epoch, snapshot.Generation());
	EXPECT_EQ(scope.epoch, task.Generation());
	EXPECT_EQ(1u, task.Revision());
	EXPECT_EQ(task.Revision(), snapshot.Revision());
	EXPECT_EQ(RemoteFileUri(scope.options)->ToString(), task.FolderUri()->ToString());
	EXPECT_EQ(RemoteFileUri(scope.options, L".vscode/tasks.json")->ToString(), task.SourceUri()->ToString());
	EXPECT_EQ(task.SourceUri()->ToString(), snapshot.SourceUri()->ToString());
	EXPECT_TRUE(task.IsRunnable());
	EXPECT_TRUE(task.Group()->IsDefault());
	EXPECT_EQ(L"/usr/bin/python3", task.Command());
	EXPECT_EQ(L"${workspaceFolder}", task.WorkingDirectory().value_or(L""));
	EXPECT_EQ(L"linux", task.Environment().at(L"PATH"));
	EXPECT_EQ(L"mixed", task.Environment().at(L"Path"));
	EXPECT_EQ((std::vector<std::wstring>{ L"$gcc" }), task.ProblemMatchers());
	script->Expect("stat", Entry("tasks.json", "file", static_cast<int>(text.size())), kTasksPath);
	Capture<int> valid;
	catalog.Validate(task, valid);
	EXPECT_TRUE(catalog.Busy());
	ASSERT_TRUE(Complete(valid));
	EXPECT_EQ(1, valid.Get());
}

TEST_F(RemoteTaskCatalogTest, PromptSelectionCannotCrossReloadReplacementOrChangedCommand)
{
	ASSERT_TRUE(Connect());
	Source(kDocument);
	Capture<std::wstring> first;
	catalog.Load(first);
	ASSERT_TRUE(Complete(first));
	ASSERT_TRUE(first.Get().empty());
	const auto before = catalog.Snapshot().Definitions().at(0);
	Source(kDocument);
	Capture<std::wstring> second;
	catalog.Load(second);
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	ASSERT_TRUE(Complete(second));
	ASSERT_TRUE(second.Get().empty());
	auto selected = catalog.Snapshot().Definitions().at(0);
	EXPECT_EQ(before.Generation(), selected.Generation());
	EXPECT_GT(selected.Revision(), before.Revision());
	Capture<int> stale;
	catalog.Validate(before, stale);
	ASSERT_EQ(1u, stale.calls->size());
	EXPECT_EQ(0, stale.Get());
	workbench::tasks::TaskConfigurationDefinition::Builder alternate(selected);
	alternate.Command(selected.ExecutionKind(), L"substituted", selected.Arguments());
	const auto changed = std::move(alternate).Build();
	Capture<int> forged;
	catalog.Validate(changed, forged);
	ASSERT_EQ(1u, forged.calls->size());
	EXPECT_EQ(0, forged.Get());
	auto metadata = Entry("tasks.json", "file", static_cast<int>(std::string_view(kDocument).size()));
	metadata.replace(metadata.find(kVersion), kVersion.size(), std::string(64, 'd'));
	script->Expect("stat", metadata, kTasksPath);
	Capture<int> replaced;
	catalog.Validate(selected, replaced);
	ASSERT_TRUE(Complete(replaced));
	EXPECT_EQ(0, replaced.Get());
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
}

TEST_F(RemoteTaskCatalogTest, InvalidOrMissingSourceCannotReusePreviousCommands)
{
	ASSERT_TRUE(Connect());
	Source(kDocument);
	Capture<std::wstring> first;
	catalog.Load(first);
	ASSERT_TRUE(Complete(first));
	ASSERT_TRUE(first.Get().empty());
	for (const auto& [text, error] : std::vector<std::pair<std::string, std::wstring>>{
		{ "{", L"invalid_json" }, { std::string(1, '\xff'), L"invalid_json" },
		{ R"({"tasks":[],"tasks":[]})", L"invalid_json" },
		{ R"({"tasks":{}})", L"invalid_schema" },
		{ R"({"tasks":[{"label":"bad","windows":{"command":"win-only"}}]})", L"invalid_schema" },
		{ R"({"tasks":[{"label":"bad","command":"ok","options":{"shell":{"executable":"profile"}}}]})", L"unsupported" }
	}) {
		Source(text);
		Capture<std::wstring> result;
		catalog.Load(result);
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(error, result.Get());
		EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	}
	script->Expect("stat", {}, kTasksPath, "not_found");
	Capture<std::wstring> absent;
	catalog.Load(absent);
	ASSERT_TRUE(Complete(absent));
	EXPECT_EQ(L"not_found", absent.Get());
	script->Expect("stat", Entry("tasks.json", "file", (1 << 20) + 1), kTasksPath);
	Capture<std::wstring> large;
	catalog.Load(large);
	ASSERT_TRUE(Complete(large));
	EXPECT_EQ(L"too_large", large.Get());
	script->Expect("stat", Entry("tasks.json", "symlink"), kTasksPath);
	Capture<std::wstring> link;
	catalog.Load(link);
	ASSERT_TRUE(Complete(link));
	EXPECT_EQ(L"unsupported", link.Get());
	script->Expect("stat", Entry("tasks.json", "file"), kTasksPath);
	script->Expect("read", {}, kTasksPath, "conflict");
	Capture<std::wstring> conflict;
	catalog.Load(conflict);
	ASSERT_TRUE(Complete(conflict));
	EXPECT_EQ(L"conflict", conflict.Get());
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
}

TEST_F(RemoteTaskCatalogTest, NoBrowseOrOfflineFallbackAndNoReplayAfterDisconnect)
{
	Capture<std::wstring> offline;
	catalog.Load(offline);
	ASSERT_EQ(1u, offline.calls->size());
	EXPECT_EQ(L"disconnected", offline.Get());
	ASSERT_TRUE(Connect(true));
	Capture<std::wstring> browsing;
	catalog.Load(browsing);
	ASSERT_EQ(1u, browsing.calls->size());
	EXPECT_EQ(L"disconnected", browsing.Get());
	script->Expect("openFolder", kWorkspace);
	ASSERT_TRUE(session.OpenBrowsedFolder(L"/work"));
	ASSERT_TRUE(Until([&] { return session.IsConnected(); }));
	Source(kDocument);
	Capture<std::wstring> loaded;
	catalog.Load(loaded);
	ASSERT_TRUE(Complete(loaded));
	ASSERT_TRUE(loaded.Get().empty());
	const auto selected = catalog.Snapshot().Definitions().at(0);
	session.Disconnect();
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	ASSERT_TRUE(Until([&] { return session.Snapshot().state == RemoteSessionState::Disconnected; }));
	ASSERT_TRUE(Connect());
	Capture<int> invalid;
	catalog.Validate(selected, invalid);
	ASSERT_EQ(1u, invalid.calls->size());
	EXPECT_EQ(0, invalid.Get());
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
}

TEST_F(RemoteTaskCatalogTest, ResetCancelsPendingReadAndValidationExactlyOnce)
{
	ASSERT_TRUE(Connect());
	script->Expect("stat", Entry("tasks.json", "file", 1), kTasksPath);
	Capture<std::wstring> cancelled;
	catalog.Load(cancelled);
	catalog.Reset();
	catalog.Reset();
	ASSERT_EQ(1u, cancelled.calls->size());
	EXPECT_EQ(L"cancelled", cancelled.Get());
	EXPECT_FALSE(catalog.Busy());
	Source(kDocument);
	Capture<std::wstring> ready;
	catalog.Load(ready);
	ASSERT_TRUE(Complete(ready));
	ASSERT_TRUE(ready.Get().empty());
	EXPECT_EQ(1u, cancelled.calls->size());
	const auto selected = catalog.Snapshot().Definitions().at(0);
	script->Expect("stat", Entry("tasks.json", "file", 1), kTasksPath);
	Capture<int> invalid;
	catalog.Validate(selected, invalid);
	catalog.Reset();
	ASSERT_EQ(1u, invalid.calls->size());
	EXPECT_EQ(0, invalid.Get());
	Source(kDocument);
	Capture<std::wstring> reloaded;
	catalog.Load(reloaded);
	ASSERT_TRUE(Complete(reloaded));
	ASSERT_TRUE(reloaded.Get().empty());
	EXPECT_GT(catalog.Snapshot().Revision(), selected.Revision());
	EXPECT_EQ(1u, invalid.calls->size());
}

} // namespace
