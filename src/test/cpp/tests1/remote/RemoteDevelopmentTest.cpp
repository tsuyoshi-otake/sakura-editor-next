/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "remote/development/RemoteDevelopment.h"
#include "remote/development/RemoteReplace.h"
#include "workbench/search/WorkspaceSearchEngine.h"
#include "charset/CCodeFactory.h"
#include "remote/config/RemoteSettings.h"
#include "remote/editor/RemoteEditor.h"
#include "outline/CFuncInfo.h"
#include "outline/CFuncInfoArr.h"
#include "remote/identity/RemoteIdentity.h"
#include "window/EditorTestSuite.hpp"
#include "workbench/editor/CEditDocLegacyEditorBackend.h"
#include "config/BuiltinConfigurationDescriptors.h"
#include "config/CConfigurationService.h"
#include "RemoteLiveFixture.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;

const RemoteConnectionOptions kOptions{ RemoteKind::Wsl, L"Fixture", L"/test" };

class DevelopmentWire final : public IRemoteTransport {
public:
	explicit DevelopmentWire(std::vector<std::string> bodies) : m_bodies(std::move(bodies)) {}
	RemoteTransportResult Open(const RemoteConnectionOptions&, std::stop_token, RemoteDeadline) override { return {}; }

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token, RemoteDeadline) override
	{
		++m_count;
		std::string body;
		if (m_count == 1) body = R"({"agentVersion":1,"sessionId":"test","maxChunkBytes":393216,"os":"Linux",)"
			R"("capabilities":["openFolder","gitStatus","gitDiff","search"]})";
		else if (m_count == 2) body = R"({"path":"/test","version":"v1","device":2,"inode":42})";
		else if (m_count - 3 < m_bodies.size()) body = m_bodies[m_count - 3];
		else return { L"protocol_error", L"Unexpected RPC", {} };
		if (frame.find(R"("method":"gitDiff")") != frame.npos && frame.find(R"("staged":true)") == frame.npos)
			return { L"protocol_error", L"Staged diff scope lost.", {} };
		if (frame.find(R"("method":"search")") != frame.npos && frame.find(R"("caseSensitive":true)") == frame.npos)
			return { L"protocol_error", L"Case-sensitive search scope lost.", {} };
		const auto prefix = R"({"v":1,"id":)" + std::to_string(m_count);
		if (body == "error") return { {}, {},
			prefix + R"(,"ok":false,"error":{"code":"git_unavailable","message":"No Linux Git"}})" "\n" };
		return { {}, {}, prefix + R"(,"ok":true,"result":)" + body + "}\n" };
	}

	RemoteTransportResult CheckIdle() override { return {}; }
	bool Close() noexcept override { return true; }

private:
	std::size_t m_count = 0;
	std::vector<std::string> m_bodies;
};

RemoteSession::TransportFactory Wire(std::vector<std::string> bodies)
{
	return [bodies = std::move(bodies)] { return std::make_unique<DevelopmentWire>(bodies); };
}

workbench::search::SearchQuery Literal(std::wstring text)
{
	workbench::search::SearchQuery query;
	query.SetText(std::move(text));
	query.SetMatchCase(true);
	return query;
}

std::string Hit(const std::string& path, char token)
{
	return R"({"path":")" + path + R"(","line":3,"column":3,"length":6,"preview":"\ud83d\ude00needle",)"
		R"("previewOffset":2,"version":")" + std::string(64, token) + "\"}";
}

TEST(RemoteDevelopmentTest, LinuxPorcelainPreservesIndexWorktreeAndStagedDiff)
{
	RemoteSession session(Wire({
		R"({"porcelain":"# branch.oid 0000000000000000000000000000000000000000\u0000# branch.head main\u0000)"
		R"(1 MM N... 100644 100644 100644 abc def src/code.cpp\u0000? src/Code.cpp\u0000","truncated":false})",
		R"({"patch":"diff --git a/src/code.cpp b/src/code.cpp\n+staged\n"})",
		"error"
	}));
	std::optional<RemoteGitStatus> status;
	std::optional<RemoteGitDiff> diff;
	RemoteDevelopment service(session);
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	ASSERT_TRUE(session.CanSend(L"gitStatus"));
	EXPECT_FALSE(session.CanSend(L"gitCommit"));
	ASSERT_NE(0u, service.GitStatus([&](RemoteGitStatus value) { status = std::move(value); }));
	ASSERT_NE(0u, service.GitDiff(L"src/code.cpp", true, [&](RemoteGitDiff value) { diff = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return status && diff; }));
	ASSERT_TRUE(status->Succeeded());
	EXPECT_EQ(kOptions.workspace, status->options.workspace);
	EXPECT_EQ(L"main", status->state.Branch());
	ASSERT_EQ(2u, status->state.Changes().size());
	EXPECT_EQ(L'M', status->state.Changes()[0].IndexStatus());
	EXPECT_EQ(L'M', status->state.Changes()[0].WorktreeStatus());
	EXPECT_TRUE(status->state.Changes()[1].Untracked());
	EXPECT_EQ(L"src/Code.cpp", status->state.Changes()[1].Path());
	ASSERT_TRUE(diff->Succeeded());
	EXPECT_EQ(L"src/code.cpp", diff->path);
	EXPECT_TRUE(diff->staged);
	EXPECT_NE(std::wstring::npos, diff->patch.find(L"+staged"));
	status.reset();
	ASSERT_NE(0u, service.GitStatus([&](RemoteGitStatus value) { status = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return status.has_value(); }));
	EXPECT_EQ(L"git_unavailable", status->errorCode);
	EXPECT_FALSE(status->state.IsRepository());
}

TEST(RemoteDevelopmentTest, SearchGroupsExactCasePathsAndBindsTheSelectedFileVersion)
{
	RemoteSession session(Wire({
		R"({"matches":[)" + Hit("src/Test.txt", 'a') + "," + Hit("src/test.txt", 'b') + "," +
			Hit("src/Test.txt", 'a') + R"(],"truncated":true,"skipped":2})"
	}));
	std::optional<RemoteSearchResults> found;
	RemoteDevelopment service(session);
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	ASSERT_NE(0u, service.Search(Literal(L"needle"), [&](RemoteSearchResults value) { found = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return found.has_value(); }));
	ASSERT_TRUE(found->Succeeded());
	EXPECT_EQ(2u, found->skipped);
	EXPECT_EQ(3u, found->results.MatchCount());
	EXPECT_EQ(workbench::search::ESearchCompletion::LimitHit, found->results.Completion());
	ASSERT_EQ(2u, found->paths.size());
	ASSERT_EQ(2u, found->versions.size());
	ASSERT_EQ(2u, found->results.Files().size());
	const auto& file = found->results.Files()[0];
	EXPECT_TRUE(file.FullPath().starts_with(L"vscode-remote://"));
	EXPECT_EQ(L"src", file.FolderLabel());
	EXPECT_EQ(L"Test.txt", file.FileName());
	ASSERT_EQ(2u, file.Matches().size());
	EXPECT_EQ(3, file.Matches()[0].Column());
	EXPECT_EQ(2, file.Matches()[0].PreviewOffset());
	EXPECT_EQ(6, file.Matches()[0].PreviewLength());
	EXPECT_TRUE(found->versions[0].Matches(session.Snapshot(), found->paths[0]));
	EXPECT_FALSE(found->versions[0].Matches(session.Snapshot(), found->paths[1]));
	session.Disconnect();
	EXPECT_FALSE(found->versions[0].Matches(session.Snapshot(), found->paths[0]));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	EXPECT_FALSE(found->versions[0].Matches(session.Snapshot(), found->paths[0]));
}

TEST(RemoteDevelopmentTest, InvalidScopeAndUnsupportedSearchNeverReachTheTransport)
{
	RemoteSession session(Wire({}));
	std::vector<std::wstring> errors;
	RemoteDevelopment service(session);
	const auto record = [&](const RemoteFileResult& result) { errors.push_back(result.errorCode); };
	EXPECT_EQ(0u, service.GitStatus(record));
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	EXPECT_EQ(0u, service.GitDiff(L"../elsewhere", true, record));
	EXPECT_EQ(0u, service.Search(Literal(L"two\nlines"), record));
	EXPECT_EQ(0u, service.Search(Literal(std::wstring(129, L'x')), record));
	auto query = Literal(L"needle");
	query.SetUseRegex(true);
	EXPECT_EQ(0u, service.Search(query, record));
	query.SetUseRegex(false);
	query.SetWholeWord(true);
	// There is no initialized native editor profile in this headless service.
	EXPECT_EQ(0u, service.Search(query, record));
	query.SetWholeWord(false);
	query.SetReplaceText(L"replacement");
	EXPECT_EQ(0u, service.Search(query, record));
	EXPECT_EQ((std::vector<std::wstring>{ L"disconnected", L"invalid_params", L"invalid_params",
		L"invalid_params", L"unsupported", L"unsupported", L"unsupported" }), errors);
}

TEST(RemoteDevelopmentTest, MalformedResultsNeverPublishPartialRows)
{
	const auto valid = Hit("one", 'c');
	RemoteSession session(Wire({
		R"({"matches":[)" + valid + "," + Hit("../outside", 'd') + R"(],"truncated":false,"skipped":0})",
		R"({"matches":[)" + valid + "," + Hit("one", 'd') + R"(],"truncated":false,"skipped":0})",
		R"({"porcelain":"# branch.oid (initial)\u0000# branch.head main\u00001 MM\u0000","truncated":false})",
		R"({"patch":"a\u0000b"})"
	}));
	int completed = 0;
	RemoteDevelopment service(session);
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	for (int index = 0; index < 2; ++index) {
		ASSERT_NE(0u, service.Search(Literal(L"needle"), [&](RemoteSearchResults value) {
			EXPECT_EQ(L"invalid_response", value.errorCode);
			EXPECT_TRUE(value.paths.empty());
			EXPECT_TRUE(value.results.Files().empty());
			EXPECT_TRUE(value.versions.empty());
			++completed;
		}));
	}
	auto fail = [&](const RemoteFileResult& value) {
		EXPECT_EQ(L"invalid_response", value.errorCode);
		++completed;
	};
	ASSERT_NE(0u, service.GitStatus(fail));
	ASSERT_NE(0u, service.GitDiff(L"one", true, fail));
	ASSERT_TRUE(Until(session, [&] { return completed == 4; }));
}

TEST(RemoteDevelopmentTest, CancelShutdownAndLateRepliesHaveSingleTerminalOutcomes)
{
	RemoteSession session(Wire({ "{}", "{}", R"({"patch":"ok"})" }));
	ASSERT_TRUE(session.Connect(kOptions));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	std::vector<std::wstring> outcomes;
	auto record = [&](const RemoteFileResult& result) { outcomes.push_back(result.errorCode); };
	{
		RemoteDevelopment service(session);
		const auto id = service.Search(Literal(L"needle"), record);
		ASSERT_NE(0u, id);
		EXPECT_TRUE(service.Cancel(id));
		EXPECT_FALSE(service.Cancel(id));
		ASSERT_NE(0u, service.GitStatus(record));
		service.Shutdown();
		service.Shutdown();
		EXPECT_EQ(0u, service.GitStatus(record));
	}
	RemoteDevelopment next(session);
	ASSERT_NE(0u, next.GitDiff(L"one", true, record));
	ASSERT_TRUE(Until(session, [&] { return outcomes.size() >= 4; }));
	EXPECT_EQ((std::vector<std::wstring>{ L"cancelled", L"cancelled", L"cancelled", L"" }), outcomes);
}

void LiveDevelopment(RemoteKind kind)
{
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	const auto path = FixtureVariable(L"SAKURA_REMOTE_TEST_GIT_FILE");
	const auto query = FixtureVariable(L"SAKURA_REMOTE_TEST_QUERY");
	const bool ssh = kind == RemoteKind::Ssh;
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || folder.empty() || path.empty() || query.empty() || (ssh && config.empty()))
		GTEST_SKIP() << "Explicit disposable Git and search fixture required";
	RemoteSession session([config] {
		return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config);
	});
	ASSERT_TRUE(session.Connect({ kind, target, folder }));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	std::optional<RemoteGitStatus> status;
	std::optional<RemoteGitDiff> diff;
	std::optional<RemoteSearchResults> found;
	RemoteDevelopment service(session);
	ASSERT_NE(0u, service.GitStatus([&](RemoteGitStatus value) { status = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return status.has_value(); }, 35s));
	ASSERT_TRUE(status->Succeeded()) << status->errorCode;
	EXPECT_TRUE(std::ranges::any_of(status->state.Changes(), [&](const auto& change) {
		return change.Path() == path && change.WorktreeStatus() == L'M';
	}));
	ASSERT_NE(0u, service.GitDiff(path, false, [&](RemoteGitDiff value) { diff = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return diff.has_value(); }, 35s));
	ASSERT_TRUE(diff->Succeeded()) << diff->errorCode;
	EXPECT_NE(std::wstring::npos, diff->patch.find(query));
	ASSERT_NE(0u, service.Search(Literal(query), [&](RemoteSearchResults value) { found = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return found.has_value(); }, 35s));
	ASSERT_TRUE(found->Succeeded()) << found->errorCode;
	const auto it = std::ranges::find(found->paths, path);
	ASSERT_NE(found->paths.end(), it);
	const auto index = static_cast<std::size_t>(it - found->paths.begin());
	EXPECT_TRUE(found->versions.at(index).Matches(session.Snapshot(), path));
	EXPECT_TRUE(std::ranges::any_of(found->results.Files().at(index).Matches(), [&](const auto& match) {
		return match.Preview().substr(match.PreviewOffset(), match.PreviewLength()) == query;
	}));
	service.Shutdown();
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
}

TEST(RemoteDevelopmentLiveTest, Ssh) { LiveDevelopment(RemoteKind::Ssh); }
TEST(RemoteDevelopmentLiveTest, Wsl) { LiveDevelopment(RemoteKind::Wsl); }

// A separate explicit opt-in for index mutations. Check the reproducible
// disposable seed and the complete initial status before touching the index.
// No remote network, merge, commit or push is part of this runner.
void LiveGit(RemoteKind kind)
{
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_GIT_FOLDER");
	const bool ssh = kind == RemoteKind::Ssh;
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.ends_with(L"/senext-git-fixture") || (ssh && config.empty()))
		GTEST_SKIP() << "Explicit disposable Git fixture required";
	RemoteSession session([config] {
		return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config);
	});
	ASSERT_TRUE(session.Connect({ kind, target, folder }));
	ASSERT_TRUE(Until(session, [&] { return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed; }, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	RemoteDevelopment service(session);
	const auto captured = session.Snapshot();
	ASSERT_EQ(folder, captured.canonicalPath);
	const auto status = [&] {
		std::optional<RemoteGitStatus> result;
		service.GitStatus([&](RemoteGitStatus value) { result = std::move(value); });
		if (!Until(session, [&] { return result.has_value(); }, 35s)) service.Shutdown();
		return result.value_or(RemoteGitStatus{});
	};
	const auto initial = status();
	ASSERT_TRUE(initial.Succeeded()) << initial.errorCode;
	ASSERT_FALSE(initial.native);
	ASSERT_FALSE(initial.truncated);
	ASSERT_EQ(L"06672d7c6859cae0fb2c6b18b08bbf7c83df0ba0", initial.state.Commit());
	ASSERT_EQ(L"main", initial.state.Branch());
	ASSERT_EQ(2u, initial.state.Changes().size());
	ASSERT_TRUE(std::ranges::any_of(initial.state.Changes(), [](const auto& file) {
		return file.Path() == L"Hello.txt" && file.IndexStatus() == L'.' && file.WorktreeStatus() == L'M';
	}));
	ASSERT_TRUE(std::ranges::any_of(initial.state.Changes(), [](const auto& file) {
		return file.Path() == L"to-stage.txt" && file.Untracked();
	}));
	std::optional<RemoteGitResult> authorization;
	service.GitAuthorize(captured, true, [&](RemoteGitResult value) { authorization = std::move(value); });
	ASSERT_TRUE(Until(session, [&] { return authorization.has_value(); }, 35s));
	ASSERT_TRUE(authorization->Succeeded()) << authorization->errorCode;
	ASSERT_TRUE(service.GitAuthorized());
	const auto trusted = status();
	ASSERT_TRUE(trusted.Succeeded() && trusted.native && !trusted.truncated);
	ASSERT_EQ(initial.state.Changes(), trusted.state.Changes());
	using Action = RemoteGitAction;
	const auto invoke = [&](Action action, std::wstring path = {}, std::wstring text = {}, bool reverse = false) {
		std::optional<RemoteGitResult> result;
		service.GitCommand({ action, captured.epoch, std::move(path), std::move(text), 0, reverse },
			[&](RemoteGitResult value) { result = std::move(value); });
		if (!Until(session, [&] { return result.has_value(); }, 35s)) service.Shutdown();
		return result.value_or(RemoteGitResult{});
	};
	for (auto action : { Action::History, Action::Branches, Action::Worktrees, Action::Submodules, Action::StashList }) {
		const auto list = invoke(action);
		ASSERT_TRUE(list.Succeeded()) << static_cast<int>(action) << " " << list.errorCode;
		if (action == Action::History) EXPECT_NE(list.text.npos, list.text.find(L"Seed disposable"));
	}
	const auto revision = [&](std::wstring_view path, std::wstring_view ref) {
		std::optional<RemoteGitRevision> result;
		service.GitRevision(RemoteGitRevisionUri(captured.options, path, ref),
			[&](const RemoteGitRevision& value) { result.emplace(value); });
		if (!Until(session, [&] { return result.has_value(); }, 35s)) service.Shutdown();
		return result.value_or(RemoteGitRevision{});
	};
	const auto committed = revision(L"Hello.txt", initial.state.Commit());
	ASSERT_TRUE(committed.Succeeded()) << committed.errorCode;
	EXPECT_EQ(L"Tracked fixture\n", committed.text);
	EXPECT_EQ(L"Lowercase fixture\n", revision(L"hello.txt", L"HEAD").text);
	EXPECT_EQ(L"not_found", revision(L"to-stage.txt", L"").errorCode);
	const auto compare = [&](std::wstring_view a, std::wstring_view b, std::optional<RemoteGitBuffer> buffer = {}) {
		std::optional<RemoteGitComparison> result;
		service.GitCompare(a, b, std::move(buffer), [&](const RemoteGitComparison& value) { result.emplace(value); });
		if (!Until(session, [&] { return result.has_value(); }, 35s)) service.Shutdown();
		return result.value_or(RemoteGitComparison{});
	};
	const auto work = RemoteFileUri(captured.options, L"Hello.txt")->ToString();
	const auto baseline = RemoteGitRevisionUri(captured.options, L"Hello.txt", L"~");
	const auto disk = compare(baseline, work);
	ASSERT_TRUE(disk.Succeeded()) << disk.errorCode;
	EXPECT_EQ(committed.text, disk.original.text);
	EXPECT_EQ(L"HEAD", disk.original.ref.value_or(L"?"));
	EXPECT_EQ(L"Tracked fixture\nsenext-on-linux\n", disk.modified.text);
	EXPECT_FALSE(disk.modified.ref);
	const auto dirty = compare(baseline, work, RemoteGitBuffer{ work, L"only in this tab\n" });
	ASSERT_TRUE(dirty.Succeeded()) << dirty.errorCode;
	EXPECT_EQ(L"only in this tab\n", dirty.modified.text);
	EXPECT_EQ(disk.modified.text, compare(baseline, work).modified.text);
	const auto missing = compare(RemoteGitRevisionUri(captured.options, L"to-stage.txt", L"HEAD"), work);
	EXPECT_EQ(L"not_found", missing.errorCode);
	EXPECT_TRUE(missing.original.uri.empty() && missing.modified.uri.empty());
	const auto stage = invoke(Action::Stage, L"to-stage.txt");
	ASSERT_TRUE(stage.Succeeded()) << stage.errorCode;
	const auto added = status();
	EXPECT_TRUE(std::ranges::any_of(added.state.Changes(), [](const auto& file) {
		return file.Path() == L"to-stage.txt" && file.IndexStatus() == L'A' && !file.Untracked();
	}));
	EXPECT_EQ(L"Stage this fixture\n", revision(L"to-stage.txt", L"").text);
	EXPECT_EQ(L"not_found", revision(L"to-stage.txt", L"HEAD").errorCode);
	const auto unstage = invoke(Action::Unstage, L"to-stage.txt");
	ASSERT_TRUE(unstage.Succeeded()) << unstage.errorCode;
	ASSERT_EQ(trusted.state, status().state);
	for (const bool reverse : { false, true }) {
		std::optional<RemoteGitDiff> diff;
		service.GitDiff(L"Hello.txt", reverse, [&](RemoteGitDiff value) { diff = std::move(value); });
		ASSERT_TRUE(Until(session, [&] { return diff.has_value(); }, 35s));
		ASSERT_TRUE(diff->Succeeded() && diff->native) << diff->errorCode;
		ASSERT_NE(diff->patch.npos, diff->patch.find(L"+senext-on-linux"));
		if (reverse) {
			const auto staged = revision(diff->path, L"~");
			EXPECT_EQ(L"Tracked fixture\nsenext-on-linux\n", staged.text);
			const auto pair = compare(committed.resourceUri, baseline);
			ASSERT_TRUE(pair.Succeeded()) << pair.errorCode;
			EXPECT_EQ(committed.text, pair.original.text);
			EXPECT_EQ(staged.text, pair.modified.text);
			EXPECT_EQ(staged.resourceUri, pair.modified.uri);
			EXPECT_EQ(L"Hello.txt (Index)", staged.title);
			EXPECT_EQ(committed.text, revision(diff->path, L"HEAD").text);
		}
		const auto apply = invoke(Action::ApplyPatch, diff->path, diff->patch, reverse);
		ASSERT_TRUE(apply.Succeeded()) << apply.errorCode;
	}
	const auto after = status();
	EXPECT_TRUE(after.native && after.Succeeded());
	EXPECT_EQ(trusted.state, after.state);
	service.Shutdown();
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_FALSE(service.GitAuthorized());
}

TEST(RemoteGitLiveTest, Wsl) { LiveGit(RemoteKind::Wsl); }
TEST(RemoteGitLiveTest, Ssh) { LiveGit(RemoteKind::Ssh); }

// Callbacks can run inline, or after a timeout while the session is closing.
template<class Result, class Start>
Result AwaitLiveEdit(RemoteSession& session, Start start)
{
	auto value = std::make_shared<std::optional<Result>>();
	start([value](Result result) {
		EXPECT_FALSE(value->has_value());
		*value = std::move(result);
	});
	if (!Until(session, [&] { return value->has_value(); }, 25s)) {
		ADD_FAILURE() << "Timed out waiting for the remote edit operation";
		return {};
	}
	return std::move(**value);
}

// Only an exclusive create or a confirmed update of a fixture-owned version
// can give this guard a deletion pin. Never recover missing evidence by stat.
struct LiveSaveTarget {
	LiveSaveTarget(RemoteSession& live, RemoteFiles& remoteFiles, std::wstring target,
		std::optional<RemoteVersion> expected = {})
		: session(live), files(remoteFiles), path(std::move(target)), pin(std::move(expected)) {}
	LiveSaveTarget(const LiveSaveTarget&) = delete;
	LiveSaveTarget& operator=(const LiveSaveTarget&) = delete;
	RemoteSession& session;
	RemoteFiles& files;
	const std::wstring path;
	std::optional<RemoteVersion> pin{};

	~LiveSaveTarget()
	{
		if (!pin) return;
		const auto removed = AwaitLiveEdit<RemoteFileResult>(session, [&](auto done) {
			files.Delete(path, *pin, std::move(done));
		});
		EXPECT_TRUE(removed.Succeeded()) << removed.errorCode;
	}

	void Write(std::string_view bytes)
	{
		auto written = AwaitLiveEdit<RemoteMetadata>(session, [&](auto done) {
			files.Write(path, pin, { bytes.begin(), bytes.end() }, std::move(done));
		});
		ASSERT_TRUE(written.Succeeded()) << written.errorCode;
		ASSERT_TRUE(written.entry.version.Matches(session.Snapshot(), path));
		pin = written.entry.version;
	}

	void CheckBytes(std::string_view expected, bool acknowledgedSave = false)
	{
		if (acknowledgedSave) {
			pin.reset();
		} else {
			ASSERT_TRUE(pin);
		}
		const auto read = AwaitLiveEdit<RemoteContent>(session, [&](auto done) {
			files.Read(path, pin, 4096, std::move(done));
		});
		ASSERT_TRUE(read.Succeeded()) << read.errorCode;
		ASSERT_TRUE(read.version.Matches(session.Snapshot(), path));
		ASSERT_EQ(expected, std::string(read.bytes.begin(), read.bytes.end()));
		if (pin) {
			ASSERT_EQ(*pin, read.version);
		}
		pin = read.version;
	}
};

// A batch may only include the three exclusively created, still pinned files.
// The scan order is the host's, including on case-sensitive directories.
void ExerciseLiveReplaceAll(RemoteSession& session, RemoteFiles& files, RemoteDevelopment& search,
	RemoteReplace& replace)
{
	const auto nonce = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
	const std::wstring suffix(nonce.begin(), nonce.end());
	const auto stem = L"Bulk \u540d-" + suffix;
	LiveSaveTarget lower{ session, files, stem + L".txt", {} };
	LiveSaveTarget upper{ session, files, stem + L".TXT", {} };
	LiveSaveTarget last{ session, files, stem + L".txt2", {} };
	const std::string prefix = "\xef\xbb\xbf\xf0\x9f\x98\x80 ";
	const auto input = prefix + "senext" + nonce + "\r\nSENEXT" + nonce + "\n";
	const auto expected = prefix + "newword\r\nNEWWORD\n";
	auto query = Literal(L"senext" + suffix);
	query.SetMatchCase(false);
	query.SetPreserveCase(true);
	query.SetReplaceText(L"newWord");
	enum class Trial { All, Conflict, Cancel };
	for (const auto trial : {Trial::All, Trial::Conflict, Trial::Cancel}) {
		const bool conflict = trial == Trial::Conflict;
		const bool partial = trial != Trial::All;
		std::vector<LiveSaveTarget*> order{ &lower, &upper, &last };
		for (auto* file : order) {
			ASSERT_NO_FATAL_FAILURE(file->Write(input));
		}
		auto request = Literal(query.Text());
		request.SetMatchCase(false);
		const auto matches = AwaitLiveEdit<RemoteSearchResults>(session, [&](auto done) {
			search.Search(request, std::move(done));
		});
		ASSERT_TRUE(matches.Succeeded()) << matches.errorCode;
		ASSERT_EQ(order.size(), matches.paths.size());
		ASSERT_EQ(order.size(), matches.versions.size());
		ASSERT_EQ(6u, matches.results.MatchCount());
		for (std::size_t i = 0; i < order.size(); ++i) {
			auto found = std::find_if(order.begin() + i, order.end(), [&](const auto* item) {
				return item->path == matches.paths[i];
			});
			ASSERT_NE(order.end(), found);
			std::swap(order[i], *found);
			ASSERT_EQ(*order[i]->pin, matches.versions[i]);
		}
		if (conflict) {
			ASSERT_NO_FATAL_FAILURE(order[1]->Write("changed after search"));
		}
		// A timeout can outlive this stack frame. The observer owns the id
		// and refers only to the service that stores it.
		const auto id = std::make_shared<RemoteReplace::Id>();
		const auto result = AwaitLiveEdit<RemoteReplaceResult>(session, [&](auto done) {
			*id = replace.Replace(matches, {}, {}, query, true, std::move(done),
				[id, trial, &replace](std::size_t confirmed) {
					if (trial == Trial::Cancel && confirmed == 1) EXPECT_TRUE(replace.Cancel(*id));
				});
		});
		for (std::size_t i = 0; i < result.Completed().size(); ++i) {
			ASSERT_LT(i, order.size());
			const auto& receipt = result.Completed()[i];
			ASSERT_EQ(order[i]->path, receipt.Path());
			ASSERT_TRUE(receipt.Version().Matches(session.Snapshot(), receipt.Path()));
			order[i]->pin = receipt.Version();
			EXPECT_EQ(2u, receipt.Replaced());
		}
		ASSERT_EQ(partial ? 1u : 3u, result.Completed().size()) << result.errorCode;
		EXPECT_EQ(partial ? 2u : 6u, result.replaced);
		if (partial) {
			EXPECT_EQ(conflict ? L"conflict" : L"cancelled", result.errorCode);
			EXPECT_EQ(order[1]->path, result.path);
		} else {
			EXPECT_TRUE(result.Succeeded()) << result.errorCode;
		}
		ASSERT_NO_FATAL_FAILURE(order[0]->CheckBytes(expected));
		const auto& remaining = partial ? input : expected;
		ASSERT_NO_FATAL_FAILURE(order[1]->CheckBytes(conflict ? "changed after search" : remaining));
		ASSERT_NO_FATAL_FAILURE(order[2]->CheckBytes(remaining));
	}
}

// Search exactly the same bytes with Sakura's native engine and the
// Linux scanner. Only write the version returned by our exclusive create.
void ExerciseLiveWordParity(RemoteSession& session, RemoteFiles& files, RemoteDevelopment& search,
	RemoteReplace& replace)
{
	using Native = ::window::EditorTestSuite;
	ASSERT_NO_FATAL_FAILURE(Native::SetUpEditor());
	struct ReleaseEditor { ~ReleaseEditor() { Native::TearDownEditor(); } } release;
	const auto stamp = std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
	const auto root = std::filesystem::temp_directory_path() / (L"senext-words-" + stamp);
	ASSERT_TRUE(std::filesystem::create_directory(root));
	const auto local = root / L"words.txt";
	struct Cleanup {
		const std::filesystem::path& file;
		~Cleanup() {
			std::error_code ec;
			std::filesystem::remove(file, ec);
			EXPECT_FALSE(ec) << ec.message();
			EXPECT_TRUE(std::filesystem::remove(file.parent_path(), ec)) << ec.message();
		}
	} cleanup{ local };
	LiveSaveTarget target{ session, files, L"Remote Words " + stamp + L".txt", {} };
	constexpr std::wstring_view original =
		L"\ufeff\U0001f331 Needle a_NEEDLE needle2\r\n\u6771\u4eac\u90fd \u6771\u4eac\r"
		L"\u30ab\u30ca \u30ab\u30ca\u30c5\u30c1 Needle\nNEEDLE";
	constexpr std::wstring_view expected =
		L"\ufeff\U0001f331 \u6b21\U0001f31f a_NEEDLE needle2\r\n\u6771\u4eac\u90fd \u6b21\U0001f31f\r"
		L"\u6b21\U0001f31f \u30ab\u30ca\u30c5\u30c1 \u6b21\U0001f31f\n\u6b21\U0001f31f";
	for (auto encoding : {CODE_UTF8, CODE_UNICODE, CODE_UNICODEBE}) {
		SCOPED_TRACE(static_cast<int>(encoding));
		const auto sample = CCodeFactory::ConvertToCode(encoding, original);
		const auto wanted = CCodeFactory::ConvertToCode(encoding, expected);
		ASSERT_TRUE(sample);
		ASSERT_TRUE(wanted);
		{
			std::ofstream output(local, std::ios::binary | std::ios::trunc);
			output << sample.Destination();
			output.close();
			ASSERT_FALSE(output.fail());
		}
		ASSERT_NO_FATAL_FAILURE(target.Write(sample.Destination()));
		auto query = Literal(L"needle \u6771\u4eac \u30ab\u30ca");
		query.SetMatchCase(false);
		query.SetWholeWord(true);
		const auto native = workbench::search::RunWorkspaceSearch(root.wstring(), query, {});
		ASSERT_EQ(workbench::search::ESearchCompletion::Complete, native.Completion());
		ASSERT_EQ(1u, native.Files().size());
		ASSERT_EQ(5u, native.MatchCount());
		const auto remote = AwaitLiveEdit<RemoteSearchResults>(session, [&](auto done) {
			search.Search(query, std::move(done));
		});
		ASSERT_TRUE(remote.Succeeded()) << remote.errorCode << remote.message;
		ASSERT_EQ(workbench::search::ESearchCompletion::Complete, remote.results.Completion());
		const auto found = std::ranges::find(remote.paths, target.path);
		ASSERT_NE(remote.paths.end(), found);
		const auto index = static_cast<std::size_t>(found - remote.paths.begin());
		ASSERT_LT(index, remote.versions.size());
		ASSERT_EQ(*target.pin, remote.versions[index]);
		ASSERT_LT(index, remote.results.Files().size());
		ASSERT_EQ(native.Files().front().Matches(), remote.results.Files()[index].Matches());
		query.SetReplaceText(L"\u6b21\U0001f31f");
		const auto localOutcome = workbench::search::ReplaceMatches(native.Files(), query, {});
		ASSERT_TRUE(localOutcome.FailedFiles().empty());
		ASSERT_EQ(5u, localOutcome.ReplacedMatches());
		std::ifstream input(local, std::ios::binary);
		ASSERT_TRUE(input.is_open());
		ASSERT_EQ(wanted.Destination(), std::string(std::istreambuf_iterator<char>(input), {}));
		const auto saved = AwaitLiveEdit<RemoteReplaceResult>(session, [&](auto done) {
			replace.Replace(remote, index, {}, query, true, std::move(done));
		});
		ASSERT_TRUE(saved.Succeeded()) << saved.errorCode << saved.message;
		ASSERT_TRUE(saved.version.Matches(session.Snapshot(), target.path));
		target.pin = saved.version;
		EXPECT_EQ(5u, saved.replaced);
		ASSERT_NO_FATAL_FAILURE(target.CheckBytes(wanted.Destination()));
	}
}

void ExerciseLiveSaveAs(RemoteSession& session, RemoteFiles& files, const std::wstring& source,
	const RemoteContent& original)
{
	using Native = ::window::EditorTestSuite;
	ASSERT_NO_FATAL_FAILURE(Native::SetUpEditor());
	struct ReleaseEditor { ~ReleaseEditor() { Native::TearDownEditor(); } } release;
	ASSERT_NE(nullptr, Native::pcEditDoc);
	auto& document = *Native::pcEditDoc;
	const auto& type = document.m_cDocType.GetDocumentAttribute();
	document.m_cLayoutMgr.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), type.Layout().TsvMode(),
		CKetaXInt(80), CLayoutXInt(1), nullptr);
	const auto stem = L"Save As \u540d-" + std::to_wstring(::GetCurrentProcessId()) + L"-"
		+ std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
	LiveSaveTarget lower{ session, files, stem + L".txt", {} };
	LiveSaveTarget upper{ session, files, stem + L".TXT", {} };
	workbench::editor::CEditDocLegacyEditorBackend adoption(document);
	int adoptions = 0;
	RemoteEditor editor(document, session, files);
	const auto adopt = [&] {
		++adoptions;
		return adoption.PrepareFileInput();
	};
	const auto checkBinding = [&](const std::wstring& path) {
		const auto uri = RemoteFileUri(session.Snapshot().options, path);
		ASSERT_TRUE(uri);
		EXPECT_EQ(path, editor.Path());
		EXPECT_EQ(uri->ToString(), editor.Uri());
		EXPECT_EQ(uri->ToString(), document.GetRemoteResourceUri());
		const auto current = adoption.TryGetCurrentDocument();
		ASSERT_TRUE(current && current->identity.Resource());
		EXPECT_EQ(uri->ToString(), current->identity.Resource()->ToString());
		EXPECT_FALSE(document.m_cDocFile.GetFilePathClass().IsValidPath());
	};
	const auto append = [&](std::wstring_view text) {
		CDocEditAgent(&document.m_cDocLineMgr).AddLineStrX(text.data(), static_cast<int>(text.size()));
		document.m_cDocEditor.SetModified(true, false);
	};
	const auto saveAs = [&](const LiveSaveTarget& target, std::optional<RemoteVersion> expected) {
		return AwaitLiveEdit<RemoteFileResult>(session, [&](auto done) {
			editor.SaveAs(target.path, expected, true, adopt, std::move(done));
		});
	};
	const auto uri = RemoteFileUri(session.Snapshot().options, source);
	ASSERT_TRUE(uri);
	const auto opened = editor.Open(source, *uri, original, adopt);
	ASSERT_TRUE(opened.Succeeded()) << opened.errorCode;
	append(L"save-as\n");
	const std::string first = std::string(original.bytes.begin(), original.bytes.end()) + "save-as\n";

	ASSERT_NO_FATAL_FAILURE(lower.Write("before\n"));
	const auto stale = lower.pin;
	ASSERT_EQ(L"exists", saveAs(lower, std::nullopt).errorCode);
	ASSERT_NO_FATAL_FAILURE(lower.CheckBytes("before\n"));
	ASSERT_NO_FATAL_FAILURE(lower.Write("after\n"));
	ASSERT_NE(stale, lower.pin);
	ASSERT_EQ(L"conflict", saveAs(lower, stale).errorCode);
	ASSERT_NO_FATAL_FAILURE(lower.CheckBytes("after\n"));
	EXPECT_EQ(1, adoptions);
	EXPECT_TRUE(document.m_cDocEditor.IsModified());
	ASSERT_NO_FATAL_FAILURE(checkBinding(source));

	const auto created = saveAs(upper, std::nullopt);
	ASSERT_TRUE(created.Succeeded()) << created.errorCode;
	ASSERT_NO_FATAL_FAILURE(upper.CheckBytes(first, true));
	ASSERT_NO_FATAL_FAILURE(checkBinding(upper.path));
	EXPECT_EQ(2, adoptions);
	EXPECT_FALSE(document.m_cDocEditor.IsModified());
	append(L"ordinary\n");
	const auto saved = AwaitLiveEdit<RemoteFileResult>(session, [&](auto done) { editor.Save(true, std::move(done)); });
	ASSERT_TRUE(saved.Succeeded()) << saved.errorCode;
	ASSERT_NO_FATAL_FAILURE(upper.CheckBytes(first + "ordinary\n", true));
	ASSERT_NO_FATAL_FAILURE(lower.CheckBytes("after\n"));
	EXPECT_FALSE(document.m_cDocEditor.IsModified());
	ASSERT_NO_FATAL_FAILURE(checkBinding(upper.path));

	append(L"confirmed\n");
	const auto overwritten = saveAs(lower, lower.pin);
	ASSERT_TRUE(overwritten.Succeeded()) << overwritten.errorCode;
	ASSERT_NO_FATAL_FAILURE(lower.CheckBytes(first + "ordinary\nconfirmed\n", true));
	ASSERT_NO_FATAL_FAILURE(upper.CheckBytes(first + "ordinary\n"));
	ASSERT_NO_FATAL_FAILURE(checkBinding(lower.path));
	EXPECT_EQ(3, adoptions);
	EXPECT_FALSE(document.m_cDocEditor.IsModified());

	// Resolve Markdown from the new Linux resource and parse the live
	// working copy. The unsaved child heading must never reach the agent.
	LiveSaveTarget markdown{ session, files, stem + L".md", {} };
	append(L"# Published\n");
	const auto notes = saveAs(markdown, {});
	ASSERT_TRUE(notes.Succeeded()) << notes.errorCode;
	const auto markdownBytes = first + "ordinary\nconfirmed\n# Published\n";
	ASSERT_NO_FATAL_FAILURE(markdown.CheckBytes(markdownBytes, true));
	ASSERT_NO_FATAL_FAILURE(checkBinding(markdown.path));
	append(L"## Unsaved\n");
	CFuncInfoArr outline;
	document.m_cDocOutline.MakeTopicList_txt(&outline);
	ASSERT_EQ(2, outline.GetNum());
	EXPECT_STREQ(L"# Published", outline.GetAt(0)->m_cmemFuncName.GetStringPtr());
	EXPECT_EQ(0, outline.GetAt(0)->m_nDepth);
	EXPECT_STREQ(L"## Unsaved", outline.GetAt(1)->m_cmemFuncName.GetStringPtr());
	EXPECT_EQ(1, outline.GetAt(1)->m_nDepth);
	EXPECT_EQ(CLogicInt(7), outline.GetAt(1)->m_nFuncLineCRLF);
	EXPECT_TRUE(document.m_cDocEditor.IsModified());
	ASSERT_NO_FATAL_FAILURE(markdown.CheckBytes(markdownBytes));
	const auto unchanged = AwaitLiveEdit<RemoteContent>(session, [&](auto done) {
		files.Read(source, original.version, 4096, std::move(done));
	});
	ASSERT_TRUE(unchanged.Succeeded()) << unchanged.errorCode;
	EXPECT_EQ(original.version, unchanged.version);
	EXPECT_EQ(original.bytes, unchanged.bytes);
}

// Drop one successful Linux writeCommit reply at the transport boundary.
// Keep the observer connection separate so cleanup cannot reuse stale pins.
struct CommitProbe {
	std::atomic_uint submitted{};
	std::atomic_bool dropped{};
};

class DropCommitReply final : public IRemoteTransport {
public:
	DropCommitReply(std::unique_ptr<IRemoteTransport> transport, CommitProbe& probe)
		: m_transport(std::move(transport)), m_probe(probe) {}

	RemoteTransportResult Open(const RemoteConnectionOptions& options, std::stop_token stop, RemoteDeadline deadline) override
	{
		return m_transport->Open(options, stop, deadline);
	}

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token stop, RemoteDeadline deadline) override
	{
		const bool commit = frame.find(R"("method":"writeCommit")") != frame.npos;
		if (commit) ++m_probe.submitted;
		auto reply = m_transport->Exchange(frame, stop, deadline);
		if (commit && reply.errorCode.empty() && reply.frame.find(R"("result":)") != frame.npos &&
			!m_probe.dropped.exchange(true)) {
			return { L"transport_error", L"Lost commit reply in test", {} };
		}
		return reply;
	}

	RemoteTransportResult CheckIdle() override { return m_transport->CheckIdle(); }
	bool Close() noexcept override { return m_transport->Close(); }

private:
	std::unique_ptr<IRemoteTransport> m_transport;
	CommitProbe& m_probe;
};

void ExerciseLiveLostSaveAs(RemoteSession& observer, RemoteFiles& observedFiles, const std::wstring& configPath,
	const std::wstring& source, const RemoteContent& original)
{
	const auto options = observer.Snapshot().options;
	CommitProbe probe;
	RemoteSession session([&] {
		return std::make_unique<DropCommitReply>(
			configPath.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(configPath), probe);
	});
	const auto connect = [&] {
		ASSERT_TRUE(session.Connect(options));
		ASSERT_TRUE(Until(session, [&] {
			return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
		}, 35s));
		ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	};
	ASSERT_NO_FATAL_FAILURE(connect());
	RemoteFiles files(session);
	auto input = AwaitLiveEdit<RemoteContent>(session, [&](auto done) {
		files.Read(source, std::nullopt, 4096, std::move(done));
	});
	ASSERT_TRUE(input.Succeeded()) << input.errorCode;
	ASSERT_EQ(original.bytes, input.bytes);
	using Native = ::window::EditorTestSuite;
	ASSERT_NO_FATAL_FAILURE(Native::SetUpEditor());
	struct ReleaseEditor { ~ReleaseEditor() { Native::TearDownEditor(); } } release;
	ASSERT_NE(nullptr, Native::pcEditDoc);
	auto& document = *Native::pcEditDoc;
	const auto& type = document.m_cDocType.GetDocumentAttribute();
	document.m_cLayoutMgr.SetLayoutInfo(true, false, type, type.Layout().TabWidth(), type.Layout().TsvMode(),
		CKetaXInt(80), CLayoutXInt(1), nullptr);
	workbench::editor::CEditDocLegacyEditorBackend adoption(document);
	const auto adopt = [&] { return adoption.PrepareFileInput(); };
	const auto uri = RemoteFileUri(options, source);
	ASSERT_TRUE(uri);
	RemoteEditor editor(document, session, files);
	ASSERT_TRUE(editor.Open(source, *uri, std::move(input), adopt).Succeeded());
	LiveSaveTarget destination{ observer, observedFiles, source + L".lost-"
		+ std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()), {} };
	const auto append = [&](std::wstring_view text) {
		CDocEditAgent(&document.m_cDocLineMgr).AddLineStrX(text.data(), static_cast<int>(text.size()));
		document.m_cDocEditor.SetModified(true, false);
	};
	append(L"sent\n");
	const auto lost = AwaitLiveEdit<RemoteFileResult>(session, [&](auto done) {
		editor.SaveAs(destination.path, {}, true, adopt, std::move(done));
		append(L"later\n");
	});
	ASSERT_TRUE(probe.dropped.load()) << lost.errorCode;
	const auto published = std::string(original.bytes.begin(), original.bytes.end()) + "sent\n";
	ASSERT_NO_FATAL_FAILURE(destination.CheckBytes(published, true));
	ASSERT_TRUE(lost.OutcomeUnknown()) << lost.errorCode;
	EXPECT_TRUE(editor.OutcomeUnknown());
	EXPECT_EQ(destination.path, editor.PendingSaveAsPath());
	EXPECT_EQ(source, editor.Path());
	EXPECT_TRUE(document.m_cDocEditor.IsModified());
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
	ASSERT_TRUE(session.Snapshot().localCleanupConfirmed);
	ASSERT_NO_FATAL_FAILURE(connect());
	const auto rebound = AwaitLiveEdit<RemoteFileResult>(session, [&](auto done) {
		editor.Rebind(std::move(done), adopt);
	});
	ASSERT_TRUE(rebound.Succeeded()) << rebound.errorCode;
	EXPECT_EQ(destination.path, editor.Path());
	EXPECT_FALSE(editor.OutcomeUnknown());
	EXPECT_TRUE(editor.PendingSaveAsPath().empty());
	EXPECT_TRUE(document.m_cDocEditor.IsModified());
	EXPECT_EQ(CLogicInt(4), document.m_cDocLineMgr.GetLineCount());
	ASSERT_NO_FATAL_FAILURE(destination.CheckBytes(published));
	EXPECT_EQ(1u, probe.submitted.load());
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
}

// Separate opt-in from the read-only search fixture. Never edit an existing
// file: create exclusively and remove only by the acknowledged version.
void LiveFileKinds(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto configPath = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.ends_with(L"/senext-edit-fixture") || (ssh && configPath.empty()))
		GTEST_SKIP() << "Explicit disposable remote editing fixture required";
	RemoteSession session([configPath] {
		return configPath.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(configPath);
	});
	ASSERT_TRUE(session.Connect({ kind, target, folder + L"/file-kinds" }));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	RemoteFiles files(session);
	const auto metadata = [&](const std::wstring& path) {
		return AwaitLiveEdit<RemoteMetadata>(session, [&](auto done) { files.Stat(path, std::move(done)); });
	};
	const auto check = [&](const std::wstring& path, const wchar_t* type, unsigned mode,
		unsigned links, const wchar_t* error) {
		SCOPED_TRACE(::testing::Message() << path);
		const auto before = metadata(path);
		ASSERT_TRUE(before.Succeeded()) << before.errorCode;
		ASSERT_EQ(type, before.entry.type);
		EXPECT_EQ(mode, before.entry.mode);
		ASSERT_EQ(links, before.entry.links);
		const auto read = AwaitLiveEdit<RemoteContent>(session, [&](auto done) {
			files.Read(path, before.entry.version, 4096, std::move(done));
		});
		EXPECT_EQ(error, read.errorCode);
		EXPECT_TRUE(read.bytes.empty());
		// Only this exclusively created file can acquire a deletion pin.
		LiveSaveTarget source{ session, files, L"exclusive-" + path };
		ASSERT_NO_FATAL_FAILURE(source.Write("preserve\r\n"));
		const auto collision = AwaitLiveEdit<RemoteMetadata>(session, [&](auto done) {
			files.Rename(source.path, path, *source.pin, std::move(done));
		});
		ASSERT_EQ(L"exists", collision.errorCode);
		ASSERT_NO_FATAL_FAILURE(source.CheckBytes("preserve\r\n"));
		const auto after = metadata(path);
		ASSERT_TRUE(after.Succeeded()) << after.errorCode;
		EXPECT_EQ(before.entry.version, after.entry.version);
	};
	ASSERT_NO_FATAL_FAILURE(check(L"target", L"file", 0640, 2, L"unsupported"));
	ASSERT_NO_FATAL_FAILURE(check(L"alias", L"file", 0640, 2, L"unsupported"));
	ASSERT_NO_FATAL_FAILURE(check(L"symlink", L"symlink", 0777, 1, L"outside_root"));
	ASSERT_NO_FATAL_FAILURE(check(L"pipe", L"other", 0600, 1, L"not_file"));
	session.Disconnect();
	EXPECT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
}

TEST(RemoteFileKindsLiveTest, Wsl) { LiveFileKinds(RemoteKind::Wsl); }
TEST(RemoteFileKindsLiveTest, Ssh) { LiveFileKinds(RemoteKind::Ssh); }

void LiveEdit(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto configPath = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.ends_with(L"/senext-edit-fixture") || (ssh && configPath.empty()))
		GTEST_SKIP() << "Explicit disposable remote editing fixture required";
	RemoteSession session([configPath] {
		return configPath.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(configPath);
	});
	ASSERT_TRUE(session.Connect({ kind, target, folder }));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	config::CConfigurationService profile(config::BuiltinConfigurationDescriptors());
	std::optional<RemoteMetadata> created;
	std::optional<RemoteSearchResults> results;
	std::optional<RemoteReplaceResult> replaced;
	std::optional<RemoteContent> read;
	std::optional<RemoteFileResult> removed;
	RemoteFiles files(session);
	RemoteSettings settings(session, files, profile);
	ASSERT_TRUE(settings.Bind(L"fixture", [] {}));
	ASSERT_TRUE(Until(session, [&] { return settings.Target() || !settings.Diagnostic().empty(); }, 20s));
	ASSERT_NE(nullptr, settings.Target()) << settings.Diagnostic();
	const std::vector<std::string> keys{ "editor.minimap.enabled", "editor.guides.indentation" };
	auto snapshot = settings.ReadSnapshot(keys);
	ASSERT_TRUE(snapshot.snapshot);
	ASSERT_EQ(2u, snapshot.snapshot->values.size());
	for (const auto& option : snapshot.snapshot->values) EXPECT_FALSE(std::get<bool>(option.Value()));
	RemoteDevelopment search(session);
	RemoteReplace replace(session, files);
	const std::wstring path = ssh ? L"SSH edit \u540d.txt" : L"WSL edit \u540d.txt";
	const std::string prefix = "\xef\xbb\xbf\xf0\x9f\x98\x80 ";
	const auto input = prefix + "first_token\r\nfirst_token\n";
	const auto expected = prefix + "first_token\r\nsecond_token\n";
	ASSERT_NE(0u, files.Write(path, std::nullopt, { input.begin(), input.end() },
		[&](auto result) { created = std::move(result); }));
	ASSERT_TRUE(Until(session, [&] { return created.has_value(); }, 25s));
	ASSERT_TRUE(created->Succeeded()) << created->errorCode;
	auto query = Literal(L"first_token");
	ASSERT_NE(0u, search.Search(query, [&](auto value) { results = std::move(value); }));
	ASSERT_TRUE(Until(session, [&] { return results.has_value(); }, 20s));
	ASSERT_TRUE(results->Succeeded()) << results->errorCode;
	const auto found = std::ranges::find(results->paths, path);
	ASSERT_NE(results->paths.end(), found);
	const auto index = static_cast<std::size_t>(found - results->paths.begin());
	query.SetReplaceText(L"second_token");
	const auto id = replace.Replace(*results, index, 1, query, true,
		[&](auto result) { replaced = std::move(result); });
	ASSERT_TRUE(Until(session, [&] { return replaced.has_value(); }, 30s));
	ASSERT_TRUE(replaced->Succeeded()) << replaced->errorCode;
	EXPECT_NE(0u, id);
	EXPECT_EQ(1u, replaced->replaced);
	ASSERT_NE(0u, files.Read(path, replaced->version, 4096, [&](auto content) { read = std::move(content); }));
	ASSERT_TRUE(Until(session, [&] { return read.has_value(); }, 20s));
	ASSERT_TRUE(read->Succeeded()) << read->errorCode;
	ASSERT_EQ(expected, std::string(read->bytes.begin(), read->bytes.end()));
	// Keep the original version-guarded removal below, even if Save As fails.
	ExerciseLiveSaveAs(session, files, path, *read);
	ExerciseLiveLostSaveAs(session, files, configPath, path, *read);
	ASSERT_NE(0u, files.Delete(path, read->version, [&](auto status) { removed = std::move(status); }));
	ASSERT_TRUE(Until(session, [&] { return removed.has_value(); }, 20s));
	ASSERT_TRUE(removed->Succeeded()) << removed->errorCode;
	ExerciseLiveReplaceAll(session, files, search, replace);
	ExerciseLiveWordParity(session, files, search, replace);
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_EQ(nullptr, settings.Target());
	const auto disconnected = settings.ReadSnapshot(keys);
	ASSERT_TRUE(disconnected.snapshot);
	ASSERT_EQ(2u, disconnected.snapshot->values.size());
	for (const auto& option : disconnected.snapshot->values) EXPECT_TRUE(std::get<bool>(option.Value()));
	for (const auto& option : snapshot.snapshot->values) EXPECT_FALSE(std::get<bool>(option.Value()));
}

TEST(RemoteEditLiveTest, Wsl) { LiveEdit(RemoteKind::Wsl); }
TEST(RemoteEditLiveTest, Ssh) { LiveEdit(RemoteKind::Ssh); }

} // namespace
