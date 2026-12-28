/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include "RemoteFileFixture.h"

#include "remote/development/RemoteDevelopment.h"
#include "remote/identity/RemoteIdentity.h"
#include "workbench/scm/CScmWorkbenchTool.h"
#include "workbench/commands/ApiCommandArguments.h"
#include "workbench/scm/GitScmPublisher.h"

namespace {

using namespace remote;
using namespace remote::test;
using namespace workbench::scm;

constexpr char kStatus[] =
	R"json({"porcelain":"# branch.oid (initial)\u0000# branch.head main\u0000# branch.upstream origin/main\u0000)json"
	R"json(1 MM N... 100644 100644 100644 a b dir/file a.txt\u0000","truncated":false})json";

class RemoteScmTest : public RemoteFileFixture {
protected:
	RemoteDevelopment development{ session };
	SourceControlService service;
	CScmWorkbenchTool tool;
	Capture<RemoteGitDiff> opened;
	Capture<std::wstring> untracked;
	int localActions{};
	cxx::WindowMessage::Handle parent{};
	std::vector<std::wstring> prompts;
	std::vector<std::wstring> reports;
	std::optional<std::wstring> answer;
	bool consent{};
	bool canChange{};
	bool disconnectInPrompt{};
	std::optional<bool> autoStash{false};
	bool changeAutoStash{};
	int changes{};
	int contexts{};

	void Bind()
	{
		tool.SetRemoteSource(&development, session.Snapshot().epoch, opened, untracked);
		tool.SetSourceControlService(&service);
		tool.SetCommandCallback([this](std::string_view, std::string_view) { ++localActions; return false; });
		tool.SetFileActivationCallback([this](std::wstring_view) { ++localActions; });
		tool.SetStatusBarCommandsCallback([this](const auto& commands) {
			if (!commands.empty()) ++localActions;
		});
	}

	void NativeView()
	{
		ASSERT_TRUE(Connect());
		Bind();
		tool.SetRemoteSource(&development, session.Snapshot().epoch, opened, untracked, &session.Snapshot(), {
			.prompt = [this](auto, auto) { return answer; },
			.showText = [this](auto, auto body) { reports.emplace_back(body); },
			.allowMutation = [this] { return canChange; },
			.changed = [this] { ++changes; },
			.contextChanged = [this] { ++contexts; },
			.autoStash = [this] { return autoStash; },
			.confirm = [this](auto, auto prompt) {
				prompts.emplace_back(prompt);
				EXPECT_TRUE(tool.RemoteGitBusy());
				if (changeAutoStash) autoStash = true;
				if (disconnectInPrompt) tool.SetRemoteSource(&development, 0, {});
				return consent;
			},
		});
		parent = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 500, 500,
			nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, parent);
		script->Expect("gitStatus", kStatus, R"("params":{})");
		ASSERT_TRUE(tool.Create(parent));
		tool.Layout({ 0, 0, 500, 500 }, 96);
		ASSERT_TRUE(Until([&] { return contexts == 1; }));
		ASSERT_TRUE(tool.HasRemoteRepository());
		EXPECT_EQ(0u, tool.OpenRepositoryCount());
	}

	void Authorize()
	{
		consent = true;
		const auto previous = contexts;
		script->Expect("gitAuthorize", R"({"authorized":true})", R"("sessionId":"test")");
		script->Expect("gitStatus", kStatus, R"("native":true)");
		ASSERT_TRUE(tool.RunRemoteGitCommand("sakura.remote.enableGit"));
		EXPECT_TRUE(tool.RemoteGitBusy());
		ASSERT_TRUE(Until([&] { return contexts > previous; }));
		EXPECT_TRUE(development.GitAuthorized());
		EXPECT_FALSE(tool.RemoteGitBusy());
	}

	std::wstring Notice()
	{
		wchar_t text[512]{};
		::GetWindowTextW(tool.GetHwnd(), text, 512);
		return text;
	}

	void TearDown() override
	{
		tool.Close();
		if (parent) ::DestroyWindow(parent);
		development.Shutdown();
		EXPECT_EQ(0, localActions);
		RemoteFileFixture::TearDown();
	}
};

TEST_F(RemoteScmTest, NativeGitNeedsExplicitWorkspaceTrustAndRechecksAfterThePrompt)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	EXPECT_FALSE(development.GitAuthorized());
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.push"));
	EXPECT_TRUE(prompts.empty());
	EXPECT_TRUE(tool.RunRemoteGitCommand("sakura.remote.enableGit"));
	ASSERT_EQ(1u, prompts.size());
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"hooks"));
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"vscode-remote://wsl+Test-Distro/work"));
	EXPECT_FALSE(development.GitAuthorized());
	EXPECT_FALSE(tool.RemoteGitBusy());
	consent = true;
	disconnectInPrompt = true;
	EXPECT_TRUE(tool.RunRemoteGitCommand("sakura.remote.enableGit"));
	EXPECT_FALSE(tool.HasRemoteRepository());
	EXPECT_FALSE(tool.RemoteGitBusy());
	EXPECT_FALSE(development.GitAuthorized());
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.stage"));
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.push"));
	EXPECT_FALSE(tool.RunRemoteGitCommand("workbench.view.search"));
}

TEST_F(RemoteScmTest, OpenChangeUsesTheTwoEndpointsOfTheSelectedGroup)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	std::vector<workbench::commands::ApiDiffArguments> requested;
	tool.SetCommandCallback([&](std::string_view id, std::string_view json) {
		EXPECT_EQ("vscode.diff", id);
		const auto args = workbench::commands::ParseApiDiffArguments(json);
		if (args) requested.push_back(*args);
		return args.has_value();
	});
	const auto list = ::GetDlgItem(tool.GetHwnd(), 1);
	ASSERT_NE(nullptr, list);
	ASSERT_TRUE(tool.RunRemoteGitCommand("git.openChange"));
	EXPECT_TRUE(requested.empty());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	canChange = false;
	for (int item : { 0, 1, 3 }) {
		ASSERT_EQ(item, ::SendMessageW(list, LB_SETCURSEL, item, 0));
		ASSERT_TRUE(tool.RunRemoteGitCommand("git.openChange"));
	}
	ASSERT_EQ(2u, requested.size());
	const auto& options = session.Snapshot().options;
	const auto path = L"dir/file a.txt";
	const auto index = RemoteGitRevisionUri(options, path, L"");
	EXPECT_EQ(RemoteGitRevisionUri(options, path, L"HEAD"), requested[0].originalUri);
	EXPECT_EQ(index, requested[0].modifiedUri);
	EXPECT_EQ(index, requested[1].originalUri);
	EXPECT_EQ(RemoteFileUri(options, path)->ToString(), requested[1].modifiedUri);
	EXPECT_NE(requested[0].title, requested[1].title);
	EXPECT_EQ(1u, prompts.size());
	EXPECT_EQ(0, localActions);
}

TEST_F(RemoteScmTest, OpenHeadFileUsesTheSelectedGroupsLeftUriThroughOpen)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	std::vector<std::wstring> requested;
	tool.SetCommandCallback([&](std::string_view id, std::string_view json) {
		EXPECT_EQ("vscode.open", id);
		const auto args = workbench::commands::ParseApiOpenArguments(json);
		if (args) requested.push_back(args->resourceUri);
		return args.has_value();
	});
	const auto list = ::GetDlgItem(tool.GetHwnd(), 1);
	ASSERT_NE(nullptr, list);
	ASSERT_TRUE(tool.RunRemoteGitCommand("git.openHEADFile"));
	EXPECT_TRUE(requested.empty());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	canChange = false; // A dirty working editor must not be a mutation gate for a read.
	for (int item : { 0, 1, 3 }) {
		ASSERT_EQ(item, ::SendMessageW(list, LB_SETCURSEL, item, 0));
		ASSERT_TRUE(tool.RunRemoteGitCommand("git.openHEADFile"));
	}
	ASSERT_EQ(2u, requested.size());
	const auto& options = session.Snapshot().options;
	EXPECT_EQ(RemoteGitRevisionUri(options, L"dir/file a.txt", L"HEAD"), requested[0]);
	EXPECT_EQ(RemoteGitRevisionUri(options, L"dir/file a.txt", L""), requested[1]);
	EXPECT_EQ(1u, prompts.size());
	EXPECT_EQ(0, localActions);
}

TEST_F(RemoteScmTest, NativeGitStagesTheSelectedAreaAndCommitsOnlyTheRemoteDraft)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	const auto list = ::GetDlgItem(tool.GetHwnd(), 1);
	const auto input = ::GetDlgItem(tool.GetHwnd(), 2);
	ASSERT_NE(nullptr, input);
	ASSERT_EQ(input, ::FindWindowExW(tool.GetHwnd(), nullptr, L"EDIT", nullptr));
	ASSERT_TRUE(::IsWindowEnabled(input));
	ASSERT_EQ(4, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
	ASSERT_EQ(1, ::SendMessageW(list, LB_SETCURSEL, 1, 0));
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.stage")); // Wrong area.
	EXPECT_EQ(1u, prompts.size());
	script->Expect("gitUnstage", "{}", R"("path":"dir/file a.txt")");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.unstage"));
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.unstage")); // No duplicate.
	ASSERT_TRUE(Until([&] { return contexts == 3; }));
	ASSERT_EQ(3, ::SendMessageW(list, LB_SETCURSEL, 3, 0));
	script->Expect("gitStage", "{}", R"("path":"dir/file a.txt")");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.stage"));
	ASSERT_TRUE(Until([&] { return contexts == 4; }));
	ASSERT_TRUE(::SetWindowTextW(input, L"remote only"));
	EXPECT_EQ(L"remote only", tool.CommitMessage());
	consent = false;
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.commit"));
	EXPECT_EQ(L"remote only", tool.CommitMessage());
	consent = true;
	script->Expect("gitCommit", "{}", R"("message":"remote only")");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.commitStaged"));
	ASSERT_TRUE(Until([&] { return contexts == 5; }));
	EXPECT_TRUE(tool.CommitMessage().empty());
	EXPECT_EQ(0, changes);
}

TEST_F(RemoteScmTest, NativeGitSelectsOnlyTheNumberedHunkAndFencesWorkingTreeMutations)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	const auto list = ::GetDlgItem(tool.GetHwnd(), 1);
	ASSERT_EQ(3, ::SendMessageW(list, LB_SETCURSEL, 3, 0));
	script->Expect("gitDiff", R"({"patch":"diff --git a/test b/test\n--- a/test\n+++ b/test\n@@ -1 +1 @@\n-X\n+Y\n@@ -9 +9 @@\n-a\n+b\n"})",
		R"("staged":false)");
	// The wire encoder serializes C0 controls as Unicode escapes.
	script->Expect("gitApplyPatch", "{}", R"(+++ b/test\u000a@@ -9 +9 @@\u000a-a\u000a+b\u000a)");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	answer = L"2";
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.diff.stageHunk"));
	ASSERT_TRUE(Until([&] { return contexts == 3; }));
	ASSERT_EQ(1u, reports.size());
	EXPECT_NE(reports.front().npos, reports.front().find(L"[2] @@ -9"));
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.pull")); // Open editor blocks.
	EXPECT_EQ(0, changes);
	canChange = true;
	script->Expect("gitPull", "{}");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.pull"));
	ASSERT_TRUE(Until([&] { return contexts == 4; }));
	EXPECT_EQ(1, changes);
}

TEST_F(RemoteScmTest, NativeSyncRequiresAnUnchangedSettingAndConfirmedUpload)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	canChange = true;
	autoStash.reset();
	const auto count = prompts.size();
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.sync"));
	EXPECT_EQ(count, prompts.size());
	EXPECT_FALSE(tool.RemoteGitBusy());
	autoStash = false;
	changeAutoStash = true;
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.syncRebase"));
	ASSERT_EQ(count + 1, prompts.size());
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"send data outside"));
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"origin/main"));
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"git.autoStash = false"));
	EXPECT_FALSE(tool.RemoteGitBusy());
	EXPECT_EQ(0, changes);
	changeAutoStash = false;
	consent = false;
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.sync"));
	EXPECT_FALSE(tool.RemoteGitBusy());
	EXPECT_EQ(0, changes);
	consent = true;
	script->Expect("gitSync", "{}", R"("autoStash":true,"branch":"main","rebase":true,"upstream":"origin/main")");
	script->Expect("gitStatus", kStatus, R"("native":true)");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.syncRebase"));
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.sync")); // No second request.
	ASSERT_TRUE(Until([&] { return contexts == 3; }));
	EXPECT_EQ(1, changes);
	EXPECT_NE(prompts.back().npos, prompts.back().find(L"git.autoStash = true"));
	script->Expect("gitPull", "{}", R"("rebase":true)", "git_autostash_conflict");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.pullRebase"));
	ASSERT_TRUE(Until([&] { return !tool.RemoteGitBusy(); }));
	EXPECT_EQ(2, changes);
	EXPECT_NE(Notice().npos, Notice().find(L"git stash list"));
	const auto seen = prompts.size();
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.sync"));
	EXPECT_EQ(seen, prompts.size());
}

TEST_F(RemoteScmTest, RecoveryInstructionsWrapAboveTheDraftUntilManualRefresh)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	canChange = true;
	tool.SetCommitMessage(L"unsent");
	const auto input = ::GetDlgItem(tool.GetHwnd(), 2);
	ASSERT_NE(nullptr, input);
	const auto draftTop = [&](int width) {
		tool.Layout({ 0, 0, width, 500 }, 96);
		RECT bounds{};
		EXPECT_TRUE(::GetWindowRect(input, &bounds));
		return bounds.top;
	};
	const auto normal = draftTop(240);
	script->Expect("gitSync", "{}", {}, "git_sync_push_failed");
	ASSERT_TRUE(tool.RunRemoteGitCommand("git.sync"));
	ASSERT_TRUE(Until([&] { return !tool.RemoteGitBusy(); }));
	EXPECT_NE(Notice().npos, Notice().find(L"Pull completed but push failed"));
	EXPECT_FALSE(::IsWindowEnabled(input));
	const auto narrow = draftTop(240);
	const auto wide = draftTop(500);
	EXPECT_GT(narrow, wide);
	EXPECT_GT(wide, normal);
	EXPECT_EQ(narrow, draftTop(240));
	script->Expect("gitStatus", kStatus, R"("native":true)");
	tool.Refresh();
	ASSERT_TRUE(Until([&] { return contexts == 3; }));
	EXPECT_EQ(normal, draftTop(240));
	EXPECT_EQ(L"Linux Git", Notice());
	EXPECT_TRUE(::IsWindowEnabled(input));
	EXPECT_EQ(L"unsent", tool.CommitMessage());
}

TEST_F(RemoteScmTest, UnknownPushIsNotRetriedAndMissingLinuxGitCannotFallBack)
{
	ASSERT_NO_FATAL_FAILURE(NativeView());
	ASSERT_NO_FATAL_FAILURE(Authorize());
	script->Expect("gitPush", "{}", {}, "outcome_unknown");
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.push"));
	ASSERT_TRUE(Until([&] { return !tool.RemoteGitBusy(); }));
	EXPECT_NE(std::wstring::npos, Notice().find(L"unknown"));
	EXPECT_FALSE(development.GitAuthorized());
	EXPECT_TRUE(tool.RunRemoteGitCommand("git.push"));
	EXPECT_EQ(2u, prompts.size());
	script->Expect("gitStatus", "{}", {}, "git_unavailable");
	tool.Refresh();
	ASSERT_TRUE(Until([&] { return !tool.HasRemoteRepository(); }));
	EXPECT_NE(std::wstring::npos, Notice().find(L"unavailable on Linux"));
	EXPECT_TRUE(service.Snapshot().Providers().empty());
}

TEST_F(RemoteScmTest, PublishesTwoGitAreasWithRemoteIdentityAndNoLocalCommands)
{
	ASSERT_TRUE(Connect());
	Bind();
	script->Expect("gitStatus", kStatus);
	tool.Refresh();
	tool.Refresh(); // Must coalesce an in-flight status request.
	ASSERT_TRUE(Until([&] { return tool.State().IsRepository(); }));
	EXPECT_EQ(L"main", tool.State().Branch());
	EXPECT_EQ(0u, tool.OpenRepositoryCount());
	tool.SetRoot(L"C:\\not-a-remote-folder");
	tool.SetCommitMessage(L"never published");
	EXPECT_TRUE(tool.CommitMessage().empty());
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1u, snapshot.Providers().size());
	const auto& provider = snapshot.Providers()[0];
	EXPECT_EQ("git", provider.Id());
	EXPECT_EQ("work", provider.Name());
	ASSERT_TRUE(provider.RootUri());
	EXPECT_EQ(L"vscode-remote", provider.RootUri()->Scheme());
	EXPECT_EQ(L"/work", provider.RootUri()->Path());
	EXPECT_FALSE(provider.InputBox().Visible());
	EXPECT_FALSE(provider.InputBox().Enabled());
	EXPECT_FALSE(provider.AcceptInputCommand());
	EXPECT_TRUE(provider.StatusBarCommands().empty());
	ASSERT_EQ(4u, provider.Groups().size());
	for (const auto& group : provider.Groups()) {
		if (group.Id() == "index" || group.Id() == "workingTree") {
			ASSERT_EQ(1u, group.Resources().size());
			const auto& row = group.Resources().front();
			EXPECT_EQ(L"/work/dir/file a.txt", row.ResourceUri().Path());
			EXPECT_EQ(L"vscode-remote", row.ResourceUri().Scheme());
			EXPECT_FALSE(row.Command());
		}
		else EXPECT_TRUE(group.Resources().empty());
	}
	tool.SetRemoteSource(&development, 0, opened);
	EXPECT_FALSE(tool.State().IsRepository());
	EXPECT_TRUE(service.Snapshot().Providers().empty());
	tool.Refresh();
	EXPECT_EQ(0u, tool.OpenRepositoryCount());
}

TEST_F(RemoteScmTest, UriResolutionFailureRejectsPublicationWithoutPartialLocalRows)
{
	const RemoteConnectionOptions options{ RemoteKind::Ssh, L"host", L"/work" };
	const GitReadOnlyUriResolver resolver = [&](std::wstring_view path) { return RemoteFileUri(options, path); };
	GitScmPublisher publisher(&service, { "vscode.git", 1 });
	GitScmState git{ true, {}, {}, {}, 0, 0, {
		{ L"regular", L'.', L'M' }, { L"../outside", L'.', L'M' },
	} };
	EXPECT_EQ(EScmOperationStatus::InvalidPayload,
		publisher.Publish(options.workspace, git, EUntrackedChangesPolicy::Mixed, {}, resolver));
	EXPECT_TRUE(service.Snapshot().Providers().empty());
	EXPECT_TRUE(publisher.Operands().empty());
	git = { true, {}, {}, {}, 0, 0, { { L"regular", L'.', L'M' } } };
	EXPECT_EQ(EScmOperationStatus::Succeeded,
		publisher.Publish(options.workspace, git, EUntrackedChangesPolicy::Mixed, {}, resolver));
	EXPECT_TRUE(publisher.Operands().empty());
	EXPECT_EQ(EScmOperationStatus::NotApplicable, publisher.SetInputBoxValue("commit"));
	EXPECT_TRUE(publisher.InputBoxValue().empty());
}

TEST_F(RemoteScmTest, NativeActivationAsksLinuxForStagedAndWorkingPatchesOnly)
{
	ASSERT_TRUE(Connect());
	Bind();
	parent = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 400,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, parent);
	std::string status(kStatus);
	status.insert(status.find(R"(","truncated")"), R"(? dir/new.txt\u0000)");
	script->Expect("gitStatus", status);
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 400, 400 }, 96);
	ASSERT_TRUE(Until([&] { return tool.State().IsRepository(); }));
	const auto list = ::GetDlgItem(tool.GetHwnd(), 1);
	ASSERT_NE(nullptr, list);
	ASSERT_EQ(5, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
	auto open = [&](int index) {
		ASSERT_NE(LB_ERR, ::SendMessageW(list, LB_SETCURSEL, cxx::WindowMessage::ToWord(index), 0));
		::SendMessageW(tool.GetHwnd(), WM_COMMAND, MAKEWPARAM(1, LBN_DBLCLK), cxx::WindowMessage::ToLong(list));
	};
	script->Expect("gitDiff", R"({"patch":"--- a/file\n+++ b/file\n"})",
		R"("path":"dir/file a.txt","staged":true)");
	open(1);
	open(1);
	ASSERT_TRUE(Complete(opened));
	EXPECT_TRUE(opened.Get().staged);
	EXPECT_EQ(L"dir/file a.txt", opened.Get().path);
	EXPECT_EQ(L"--- a/file\n+++ b/file\n", opened.Get().patch);
	script->Expect("gitDiff", R"({"patch":"@@ working @@"})",
		R"("path":"dir/file a.txt","staged":false)");
	open(3);
	ASSERT_TRUE(Until([&] { return opened.calls->size() == 2; }));
	EXPECT_FALSE(opened.calls->back().staged);
	EXPECT_EQ(L"@@ working @@", opened.calls->back().patch);
	open(4);
	ASSERT_EQ(1u, untracked.calls->size());
	EXPECT_EQ(L"dir/new.txt", untracked.Get());
	script->Expect("gitDiff", R"({"patch":"stale"})");
	open(3);
	tool.SetRemoteSource(&development, 0, opened);
	Capture<RemoteMetadata> barrier;
	script->Expect("stat", Entry("file"));
	ASSERT_NE(0u, files.Stat(L"file", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_EQ(2u, opened.calls->size());
	EXPECT_TRUE(service.Snapshot().Providers().empty());
	EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
}

TEST_F(RemoteScmTest, ReadFailureRetainsSameEpochButNonRepositoryRetracts)
{
	ASSERT_TRUE(Connect());
	Bind();
	script->Expect("gitStatus", kStatus);
	tool.Refresh();
	ASSERT_TRUE(Until([&] { return tool.State().IsRepository(); }));
	for (const auto& code : { std::string("permission_denied"), std::string("not_repository") }) {
		script->Expect("gitStatus", "{}", {}, code);
		script->Expect("stat", Entry("file"));
		Capture<RemoteMetadata> barrier;
		tool.Refresh();
		ASSERT_NE(0u, files.Stat(L"file", barrier));
		ASSERT_TRUE(Complete(barrier));
		const bool retained = code == "permission_denied";
		EXPECT_EQ(retained, tool.State().IsRepository());
		EXPECT_EQ(retained, !service.Snapshot().Providers().empty());
	}
}

} // namespace
