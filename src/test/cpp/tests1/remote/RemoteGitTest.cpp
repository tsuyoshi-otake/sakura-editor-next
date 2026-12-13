/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteFileFixture.h"
#include "RemoteLiveFixture.h"
#include "config/BuiltinConfigurationDescriptors.h"
#include "config/CConfigurationService.h"
#include "remote/config/RemoteSettings.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/development/RemoteDevelopment.h"

namespace {

using namespace remote;
using namespace remote::test;
using Action = RemoteGitAction;
using Json = platform::serialization::JsoncValue;

const std::string kStatus = R"({"porcelain":"# branch.oid (initial)\u0000# branch.head main\u0000? src/Test.cpp\u0000","truncated":false})";
const std::wstring kPatch = L"diff --git a/src/Test.cpp b/src/Test.cpp\n--- a/src/Test.cpp\n"
	L"+++ b/src/Test.cpp\n@@ -1 +1 @@\n-old\n+new\n";

class RemoteGitTest : public RemoteFileFixture {
protected:
	RemoteDevelopment git{ session };

	RemoteGitRequest Request(Action action, std::wstring path = {}, std::wstring text = {}) const
	{
		RemoteGitRequest request;
		request.action = action;
		request.epoch = session.Snapshot().epoch;
		request.path = std::move(path);
		request.text = std::move(text);
		return request;
	}

	RemoteGitRequest TrackingRequest(Action action, std::wstring upstream, bool autoStash) const
	{
		return { .action = action, .epoch = session.Snapshot().epoch,
			.pull = RemoteGitPull{ L"main", std::move(upstream), autoStash } };
	}

	bool Authorize()
	{
		const auto captured = session.Snapshot();
		script->Expect("gitAuthorize", R"({"authorized":true})", R"("sessionId":"test")");
		Capture<RemoteGitResult> result;
		return git.GitAuthorize(captured, true, result) && git.GitBusy() && !git.GitAuthorized() &&
			Complete(result) && result.Get().Succeeded() && result.Get().action == Action::Authorize &&
			result.Get().epoch == captured.epoch && git.GitAuthorized() && !git.GitBusy();
	}

	void Mutate(RemoteGitRequest request, std::string method, std::string required = {})
	{
		script->Expect(std::move(method), "{}", std::move(required));
		Capture<RemoteGitResult> result;
		const auto id = git.GitCommand(request, result);
		ASSERT_NE(0u, id);
		EXPECT_TRUE(git.GitBusy());
		EXPECT_FALSE(git.Cancel(id));
		ASSERT_TRUE(Complete(result));
		EXPECT_TRUE(result.Get().Succeeded());
		EXPECT_EQ(request.action, result.Get().action);
		EXPECT_EQ(request.epoch, result.Get().epoch);
		EXPECT_EQ(L"/work", result.Get().scope.workspace);
		EXPECT_TRUE(result.Get().text.empty());
		EXPECT_FALSE(git.GitBusy());
	}

	void TearDown() override
	{
		git.Shutdown();
		RemoteFileFixture::TearDown();
	}
};

TEST_F(RemoteGitTest, DefaultSnapshotAndGenericTransportCannotConferTrust)
{
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(git.GitAuthorized());
	EXPECT_FALSE(session.Send(L"gitAuthorize", {}, [](RemoteReply) {}));
	EXPECT_FALSE(session.Send(L"gitCommit", {}, [](RemoteReply) {}));
	EXPECT_FALSE(session.Send(L"gitStatus", {{ L"native", Json(true) }}, [](RemoteReply) {}));
	EXPECT_FALSE(session.CanSend(L"terminalTransferCommit"));
	Capture<RemoteGitResult> declined, denied;
	EXPECT_EQ(0u, git.GitAuthorize(session.Snapshot(), false, declined));
	EXPECT_EQ(L"trust_required", declined.Get().errorCode);
	EXPECT_EQ(0u, git.GitCommand(Request(Action::Stage, L"src/Test.cpp"), denied));
	EXPECT_EQ(L"trust_required", denied.Get().errorCode);
	script->Expect("gitStatus", kStatus, R"("params":{})");
	Capture<RemoteGitStatus> status;
	ASSERT_NE(0u, git.GitStatus(status));
	ASSERT_TRUE(Complete(status));
	EXPECT_TRUE(status.Get().Succeeded());
	EXPECT_FALSE(status.Get().native);
	EXPECT_FALSE(git.GitAuthorized());
}

TEST_F(RemoteGitTest, CompareResolvesBothSidesOrUsesOnlyTheMatchingEditorBuffer)
{
	ASSERT_TRUE(Connect());
	const auto& options = session.Snapshot().options;
	const auto path = L"src/My File";
	const auto head = RemoteGitRevisionUri(options, path, L"HEAD");
	const auto index = RemoteGitRevisionUri(options, path, L"");
	const auto work = RemoteFileUri(options, path)->ToString();
	EXPECT_FALSE(session.Send(L"gitCompare", {}, [](RemoteReply) {}));
	Capture<RemoteGitComparison> denied;
	EXPECT_EQ(0u, git.GitCompare(head, work, {}, denied));
	EXPECT_EQ(L"trust_required", denied.Get().errorCode);
	ASSERT_TRUE(Authorize());

	script->Expect("gitCompare", R"({"original":"a\n","originalRef":"HEAD","modified":"","modifiedRef":""})",
		R"("modifiedRef":"")");
	Capture<RemoteGitComparison> pair, busy;
	ASSERT_NE(0u, git.GitCompare(head, index, {}, pair));
	EXPECT_TRUE(git.GitBusy());
	EXPECT_EQ(0u, git.GitCompare(head, work, {}, busy));
	EXPECT_EQ(L"busy", busy.Get().errorCode);
	ASSERT_TRUE(Complete(pair));
	ASSERT_TRUE(pair.Get().Succeeded()) << pair.Get().errorCode;
	EXPECT_EQ(head, pair.Get().original.uri);
	EXPECT_EQ(L"a\n", pair.Get().original.text);
	EXPECT_EQ(index, pair.Get().modified.uri);
	EXPECT_TRUE(pair.Get().modified.text.empty());
	EXPECT_TRUE(pair.Get().modified.ref && pair.Get().modified.ref->empty());

	const auto baseline = RemoteGitRevisionUri(options, path, L"~");
	script->Expect("gitCompare", R"({"original":"staged","originalRef":"","modified":"disk"})",
		R"("modifiedPath":"src/My File")");
	Capture<RemoteGitComparison> disk;
	ASSERT_NE(0u, git.GitCompare(baseline, work, {}, disk));
	ASSERT_TRUE(Complete(disk) && disk.Get().Succeeded());
	EXPECT_EQ(index, disk.Get().original.uri);
	EXPECT_EQ(work, disk.Get().modified.uri);
	EXPECT_FALSE(disk.Get().modified.ref);
	EXPECT_EQ(L"disk", disk.Get().modified.text);
	for (bool reversed : { false, true }) {
		script->Expect("gitRevision", R"({"text":"staged","ref":""})", R"("ref":"~")");
		Capture<RemoteGitComparison> dirty;
		ASSERT_NE(0u, git.GitCompare(reversed ? work : baseline, reversed ? baseline : work,
			RemoteGitBuffer{ work, L"unsaved" }, dirty));
		ASSERT_TRUE(Complete(dirty) && dirty.Get().Succeeded());
		const auto& a = reversed ? dirty.Get().modified : dirty.Get().original;
		const auto& b = reversed ? dirty.Get().original : dirty.Get().modified;
		EXPECT_EQ(index, a.uri);
		EXPECT_EQ(L"staged", a.text);
		EXPECT_EQ(work, b.uri);
		EXPECT_EQ(L"unsaved", b.text);
		EXPECT_FALSE(b.ref);
	}
}

TEST_F(RemoteGitTest, CompareRejectsForeignPartialAndLateResults)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	const auto& options = session.Snapshot().options;
	const auto head = RemoteGitRevisionUri(options, L"src/File", L"HEAD");
	const auto work = RemoteFileUri(options, L"src/File")->ToString();
	const auto reject = [&](std::wstring_view a, std::wstring_view b, std::optional<RemoteGitBuffer> buffer = {}) {
		Capture<RemoteGitComparison> result;
		EXPECT_EQ(0u, git.GitCompare(a, b, std::move(buffer), result));
		EXPECT_EQ(L"invalid_params", result.Get().errorCode);
		EXPECT_FALSE(git.GitBusy());
	};
	reject(work, work);
	reject(head, L"file:///C:/src/File");
	reject(head + L"#elsewhere", work);
	reject(RemoteGitRevisionUri({ RemoteKind::Ssh, options.target, options.workspace }, L"src/File", L"HEAD"), work);
	reject(head, work, RemoteGitBuffer{ RemoteFileUri(options, L"src/file")->ToString(), L"wrong" });
	reject(head, head, RemoteGitBuffer{ head, L"wrong" });
	Capture<RemoteGitComparison> large;
	EXPECT_EQ(0u, git.GitCompare(head, work, RemoteGitBuffer{ work, std::wstring(131073, L'x') }, large));
	EXPECT_EQ(L"too_large", large.Get().errorCode);

	for (const auto response : { R"({"original":"a","originalRef":"HEAD"})",
		R"({"original":"a","originalRef":"","modified":"b"})",
		R"({"original":"a","originalRef":"HEAD","modified":"b","modifiedRef":""})",
		R"({"original":"a","originalRef":"HEAD","modified":"b\u0000x"})" }) {
		script->Expect("gitCompare", response);
		Capture<RemoteGitComparison> invalid;
		ASSERT_NE(0u, git.GitCompare(head, work, {}, invalid));
		ASSERT_TRUE(Complete(invalid));
		EXPECT_EQ(L"invalid_response", invalid.Get().errorCode);
		EXPECT_TRUE(invalid.Get().original.uri.empty() && invalid.Get().modified.text.empty());
	}
	script->Expect("gitCompare", R"({"original":"a","originalRef":"HEAD","modified":"b"})");
	Capture<RemoteGitComparison> cancelled, missing;
	const auto id = git.GitCompare(head, work, {}, cancelled);
	ASSERT_NE(0u, id);
	EXPECT_TRUE(git.Cancel(id));
	EXPECT_EQ(L"cancelled", cancelled.Get().errorCode);
	script->Expect("gitCompare", "{}", "HEAD", "not_found");
	ASSERT_NE(0u, git.GitCompare(head, work, {}, missing));
	ASSERT_TRUE(Complete(missing));
	EXPECT_EQ(L"not_found", missing.Get().errorCode);
	EXPECT_TRUE(missing.Get().original.uri.empty() && missing.Get().modified.uri.empty());
	EXPECT_EQ(1u, cancelled.calls->size());
	EXPECT_FALSE(git.GitBusy());
}

TEST_F(RemoteGitTest, RevisionIsBoundToLiteralLinuxPathRefAndAuthorizedSession)
{
	ASSERT_TRUE(Connect());
	const auto options = session.Snapshot().options;
	const std::wstring path = L"src/Test #?%[\u65e5].cpp";
	const auto head = RemoteGitRevisionUri(options, path, L"HEAD");
	ASSERT_FALSE(head.empty());
	EXPECT_FALSE(session.Send(L"gitRevision", {}, [](RemoteReply) {}));
	Capture<RemoteGitRevision> denied;
	EXPECT_EQ(0u, git.GitRevision(head, denied));
	EXPECT_EQ(L"trust_required", denied.Get().errorCode);
	ASSERT_TRUE(Authorize());
	script->Expect("gitRevision", R"({"text":"head\n","ref":"HEAD"})", R"("ref":"HEAD")");
	Capture<RemoteGitRevision> a;
	ASSERT_NE(0u, git.GitRevision(head, a));
	EXPECT_TRUE(git.GitBusy());
	Capture<RemoteGitRevision> busy;
	EXPECT_EQ(0u, git.GitRevision(head, busy));
	EXPECT_EQ(L"busy", busy.Get().errorCode);
	ASSERT_TRUE(Complete(a));
	ASSERT_TRUE(a.Get().Succeeded());
	EXPECT_EQ(head, a.Get().resourceUri);
	EXPECT_EQ(L"Test #?%[\u65e5].cpp (HEAD)", a.Get().title);
	EXPECT_EQ(L"head\n", a.Get().text);
	script->Expect("gitRevision", R"({"text":"","ref":""})", R"("ref":"~")");
	Capture<RemoteGitRevision> b;
	ASSERT_NE(0u, git.GitRevision(RemoteGitRevisionUri(options, path, L"~"), b));
	ASSERT_TRUE(Complete(b));
	ASSERT_TRUE(b.Get().Succeeded());
	EXPECT_NE(head, b.Get().resourceUri);
	EXPECT_EQ(RemoteGitRevisionUri(options, path, L""), b.Get().resourceUri);
	EXPECT_TRUE(b.Get().text.empty());
	EXPECT_FALSE(git.GitBusy());
}

TEST_F(RemoteGitTest, InvalidRevisionOrReplyNeverBecomesAnEditorInput)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	const auto options = session.Snapshot().options;
	const auto head = RemoteGitRevisionUri(options, L"src/File", L"HEAD");
	const auto reject = [&](std::wstring uri) {
		Capture<RemoteGitRevision> result;
		EXPECT_EQ(0u, git.GitRevision(uri, result));
		ASSERT_EQ(1u, result.calls->size());
		EXPECT_EQ(L"invalid_params", result.Get().errorCode);
		EXPECT_TRUE(result.Get().resourceUri.empty());
	};
	reject(L"file:///C:/work/src/File");
	reject(L"git:/work/src/File");
	reject(head + L"#fragment");
	reject(RemoteGitRevisionUri({ RemoteKind::Ssh, options.target, options.workspace }, L"src/File", L"HEAD"));
	reject(RemoteGitRevisionUri({ options.kind, options.target, L"/work2" }, L"src/File", L"HEAD"));
	for (const auto& replacement : { L"src/file", L"src%2FFile", L"src/../File" }) {
		auto different = head;
		const auto pos = different.find(L"src/File");
		ASSERT_NE(pos, different.npos);
		reject(different.replace(pos, 8, replacement));
	}
	for (const auto& ref : { L"-p", L"..", L"HEAD:x", L"~4", L":x" }) {
		EXPECT_TRUE(RemoteGitRevisionUri(options, L"a", ref).empty());
		auto different = head;
		const auto pos = different.find(L"HEAD");
		ASSERT_NE(pos, different.npos);
		reject(different.replace(pos, 4, ref));
	}
	for (const auto& response : { R"({"text":"b","ref":""})", R"({"text":"x\u0000y","ref":"HEAD"})",
		R"({"ref":"HEAD"})", R"({"text":"orphan"})" }) {
		script->Expect("gitRevision", response);
		Capture<RemoteGitRevision> invalid;
		ASSERT_NE(0u, git.GitRevision(head, invalid));
		ASSERT_TRUE(Complete(invalid));
		EXPECT_EQ(L"invalid_response", invalid.Get().errorCode);
		EXPECT_TRUE(invalid.Get().text.empty() && invalid.Get().resourceUri.empty());
	}
	script->Expect("gitRevision", R"({"text":"stale","ref":"HEAD"})");
	Capture<RemoteGitRevision> cancelled;
	const auto id = git.GitRevision(head, cancelled);
	ASSERT_NE(0u, id);
	EXPECT_TRUE(git.Cancel(id));
	EXPECT_EQ(L"cancelled", cancelled.Get().errorCode);
	EXPECT_FALSE(git.GitBusy());
	EXPECT_TRUE(git.GitAuthorized());
	script->Expect("gitRevision", "{}", "HEAD", "not_found");
	Capture<RemoteGitRevision> missing;
	ASSERT_NE(0u, git.GitRevision(head, missing));
	ASSERT_TRUE(Complete(missing));
	EXPECT_EQ(L"not_found", missing.Get().errorCode);
	EXPECT_TRUE(missing.Get().resourceUri.empty());
	EXPECT_EQ(1u, cancelled.calls->size());
}

TEST_F(RemoteGitTest, ConsentIsBoundToCapturedUserSessionEpochAndRoot)
{
	ASSERT_TRUE(Connect());
	const auto stale = [&](const RemoteSessionSnapshot& snapshot) {
		Capture<RemoteGitResult> result;
		EXPECT_EQ(0u, git.GitAuthorize(snapshot, true, result));
		ASSERT_EQ(1u, result.calls->size());
		EXPECT_EQ(L"stale_session", result.Get().errorCode);
		EXPECT_FALSE(git.GitAuthorized());
	};
	auto captured = session.Snapshot();
	++captured.epoch;
	stale(captured);
	captured = session.Snapshot();
	captured.sessionId = L"different";
	stale(captured);
	captured = session.Snapshot();
	captured.hello.at(L"uid") = Json(std::int64_t{1001});
	stale(captured);
	captured = session.Snapshot();
	captured.folder.at(L"inode") = Json(std::int64_t{4});
	stale(captured);
	ASSERT_TRUE(Authorize());
	script->Expect("gitStatus", kStatus, R"("native":true)");
	script->Expect("gitDiff", R"({"patch":"-old\n+new\n"})", R"("native":true)");
	Capture<RemoteGitStatus> status;
	Capture<RemoteGitDiff> diff;
	ASSERT_NE(0u, git.GitStatus(status));
	ASSERT_NE(0u, git.GitDiff(L"src/Test.cpp", true, diff));
	ASSERT_TRUE(Complete(status));
	ASSERT_TRUE(Complete(diff));
	EXPECT_TRUE(status.Get().native);
	EXPECT_TRUE(status.Get().Succeeded());
	EXPECT_TRUE(diff.Get().native);
	EXPECT_TRUE(diff.Get().staged);
	EXPECT_EQ(L"-old\n+new\n", diff.Get().patch);
}

TEST_F(RemoteGitTest, MalformedOrCancelledAuthorizationLeavesFutureStatusPassive)
{
	ASSERT_TRUE(Connect());
	script->Expect("gitAuthorize", R"({"authorized":true,"extra":true})");
	Capture<RemoteGitResult> invalid;
	ASSERT_NE(0u, git.GitAuthorize(session.Snapshot(), true, invalid));
	ASSERT_TRUE(Complete(invalid));
	EXPECT_EQ(L"invalid_response", invalid.Get().errorCode);
	EXPECT_FALSE(git.GitAuthorized());
	script->Expect("gitAuthorize", R"({"authorized":true})");
	script->Expect("gitStatus", kStatus, R"("params":{})");
	Capture<RemoteGitResult> cancelled;
	const auto id = git.GitAuthorize(session.Snapshot(), true, cancelled);
	ASSERT_NE(0u, id);
	EXPECT_TRUE(git.Cancel(id));
	EXPECT_EQ(L"cancelled", cancelled.Get().errorCode);
	Capture<RemoteGitStatus> status;
	ASSERT_NE(0u, git.GitStatus(status));
	ASSERT_TRUE(Complete(status));
	EXPECT_TRUE(status.Get().Succeeded());
	EXPECT_FALSE(status.Get().native);
	EXPECT_FALSE(git.GitAuthorized());
	EXPECT_EQ(1u, cancelled.calls->size());
}

TEST_F(RemoteGitTest, TypedActionsAreOneShotAndDoNotAcceptShellArguments)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	Mutate(Request(Action::Stage, L"src/Test.cpp"), "gitStage", R"("path":"src/Test.cpp")");
	Mutate(Request(Action::Unstage, L"-odd name"), "gitUnstage", R"("path":"-odd name")");
	auto patch = Request(Action::ApplyPatch, L"src/Test.cpp", kPatch);
	patch.reverse = true;
	Mutate(patch, "gitApplyPatch", R"("reverse":true)");
	Mutate(Request(Action::Commit, {}, L"first\nsecond"), "gitCommit", R"("message":"first\u000asecond")");
	Mutate(Request(Action::Fetch), "gitFetch");
	Mutate(Request(Action::Pull), "gitPull");
	Mutate(Request(Action::Push), "gitPush");
	Mutate(Request(Action::Checkout, {}, L"main"), "gitBranch", R"("create":false)");
	Mutate(Request(Action::CreateBranch, {}, L"topic/new"), "gitBranch", R"("create":true)");
	Mutate(Request(Action::StashPush, {}, L"pending"), "gitStash", R"("action":"push")");
	auto stash = Request(Action::StashApply);
	stash.index = 24;
	Mutate(stash, "gitStash", R"("index":24)");
	Mutate(Request(Action::StashPop), "gitStash", R"("action":"pop")");
}

TEST_F(RemoteGitTest, PullAndSyncBindTheBranchUpstreamRebaseAndAutoStash)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	EXPECT_FALSE(session.Send(L"gitSync", {}, [](RemoteReply) {}));
	for (const auto action : {Action::Pull, Action::PullRebase, Action::Sync, Action::SyncRebase}) {
		const bool sync = action == Action::Sync || action == Action::SyncRebase;
		const bool rebase = action == Action::PullRebase || action == Action::SyncRebase;
		const auto request = TrackingRequest(action, L"origin/dev", sync);
		const auto fields = std::string(R"("autoStash":)") + (sync ? "true" : "false") +
			R"(,"branch":"main","rebase":)" + (rebase ? "true" : "false") + R"(,"upstream":"origin/dev")";
		ASSERT_NO_FATAL_FAILURE(Mutate(request, sync ? "gitSync" : "gitPull", fields));
	}

	Capture<RemoteGitResult> result;
	const auto request = TrackingRequest(Action::SyncRebase, L"origin/dev", true);
	script->Expect("gitSync", "{}", {}, "outcome_unknown");
	ASSERT_NE(0u, git.GitCommand(request, result));
	ASSERT_TRUE(Complete(result));
	EXPECT_TRUE(result.Get().OutcomeUnknown());
	EXPECT_FALSE(git.GitAuthorized());
	Capture<RemoteGitResult> again;
	EXPECT_EQ(0u, git.GitCommand(request, again));
	EXPECT_EQ(L"trust_required", again.Get().errorCode);
}

TEST_F(RemoteGitTest, HistoryAndListsReturnOnlyValidatedDisplayText)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	const std::pair<Action, const char*> operations[] = {
		{ Action::History, "gitHistory" }, { Action::Branches, "gitBranches" },
		{ Action::StashList, "gitStashList" }, { Action::Submodules, "gitSubmodules" },
		{ Action::Worktrees, "gitWorktrees" },
	};
	for (const auto& [action, method] : operations) {
		script->Expect(method, R"({"text":"first\nsecond"})");
		Capture<RemoteGitResult> result;
		ASSERT_NE(0u, git.GitCommand(Request(action), result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(L"first\nsecond", result.Get().text);
		EXPECT_EQ(action, result.Get().action);
	}
	script->Expect("gitHistory", R"({"text":"a\u0000b"})");
	Capture<RemoteGitResult> invalid;
	ASSERT_NE(0u, git.GitCommand(Request(Action::History), invalid));
	ASSERT_TRUE(Complete(invalid));
	EXPECT_EQ(L"invalid_response", invalid.Get().errorCode);
	EXPECT_TRUE(invalid.Get().text.empty());
}

TEST_F(RemoteGitTest, InvalidPathsOptionsPayloadsAndEpochNeverEnterTheQueue)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	const auto reject = [&](RemoteGitRequest request, const wchar_t* code = L"invalid_params") {
		Capture<RemoteGitResult> result;
		EXPECT_EQ(0u, git.GitCommand(std::move(request), result));
		ASSERT_EQ(1u, result.calls->size());
		EXPECT_EQ(code, result.Get().errorCode);
	};
	for (const auto* path : { L"../outside", L".git/config", L"C:\\outside", L"\\\\host\\share", L"/absolute" }) {
		reject(Request(Action::Stage, path));
	}
	reject(Request(Action::Authorize));
	reject(Request(Action::Fetch, L"origin"));
	reject(Request(Action::Push, {}, L"--force"));
	reject(Request(Action::Commit, {}, L" \n"));
	reject(Request(Action::Commit, {}, std::wstring(3000, L'\u3042')));
	reject(Request(Action::CreateBranch, {}, L"-option"));
	reject(Request(Action::Checkout, {}, L"refs/../x"));
	reject(Request(Action::ApplyPatch, L"src/Test.cpp", L"unknown"));
	reject(Request(Action::Sync));
	reject(Request(Action::PullRebase));
	reject(TrackingRequest(Action::Sync, L"-force", true));
	reject(TrackingRequest(Action::Push, L"origin/main", true));
	auto request = Request(Action::StashPop);
	request.index = 10000;
	reject(request);
	++request.epoch;
	reject(request, L"stale_session");
}

TEST_F(RemoteGitTest, MutationBlocksOverlappingCommandsAndCallerSeesHookFailure)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	script->Expect("gitCommit", {}, {}, "git_hook");
	Capture<RemoteGitResult> commit, blocked;
	const auto id = git.GitCommand(Request(Action::Commit, {}, L"pending"), commit);
	ASSERT_NE(0u, id);
	EXPECT_FALSE(git.Cancel(id));
	EXPECT_EQ(0u, git.GitCommand(Request(Action::Push), blocked));
	EXPECT_EQ(L"busy", blocked.Get().errorCode);
	ASSERT_TRUE(Complete(commit));
	EXPECT_EQ(L"git_hook", commit.Get().errorCode);
	EXPECT_FALSE(commit.Get().OutcomeUnknown());
	EXPECT_FALSE(git.GitBusy());
}

TEST_F(RemoteGitTest, MalformedMutationAckRevokesNativeAccess)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	script->Expect("gitStage", R"({"unexpected":1})");
	Capture<RemoteGitResult> uncertain;
	ASSERT_NE(0u, git.GitCommand(Request(Action::Stage, L"src/Test.cpp"), uncertain));
	ASSERT_TRUE(Complete(uncertain));
	EXPECT_TRUE(uncertain.Get().OutcomeUnknown());
	EXPECT_FALSE(git.GitAuthorized());
	Capture<RemoteGitResult> denied;
	EXPECT_EQ(0u, git.GitCommand(Request(Action::Stage, L"src/Test.cpp"), denied));
	EXPECT_EQ(L"trust_required", denied.Get().errorCode);
}

TEST_F(RemoteGitTest, ChangedLinuxRepositoryRequiresANewDecision)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	script->Expect("gitStatus", {}, R"("native":true)", "stale_session");
	Capture<RemoteGitStatus> changed;
	ASSERT_NE(0u, git.GitStatus(changed));
	ASSERT_TRUE(Complete(changed));
	EXPECT_EQ(L"stale_session", changed.Get().errorCode);
	EXPECT_FALSE(git.GitAuthorized());
	script->Expect("gitStatus", kStatus, R"("params":{})");
	Capture<RemoteGitStatus> passive;
	ASSERT_NE(0u, git.GitStatus(passive));
	ASSERT_TRUE(Complete(passive));
	EXPECT_TRUE(passive.Get().Succeeded());
	EXPECT_FALSE(passive.Get().native);
}

TEST_F(RemoteGitTest, DisconnectBeforeTransmissionDoesNotClaimAnUnknownPublication)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	script->Expect("gitStatus", kStatus, R"("native":true)");
	Capture<RemoteGitStatus> status;
	Capture<RemoteGitResult> queued;
	ASSERT_NE(0u, git.GitStatus(status));
	ASSERT_NE(0u, git.GitCommand(Request(Action::Fetch), queued));
	// The first reply is the worker's dispatch barrier. Do not Poll until
	// Disconnect has discarded the queued, never-transmitted second request.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	bool read = false;
	while (!read && std::chrono::steady_clock::now() < deadline) {
		{
			std::lock_guard lock(script->mutex);
			read = script->steps.empty();
		}
		if (!read) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(read);
	session.Disconnect();
	ASSERT_EQ(1u, queued.calls->size());
	EXPECT_EQ(L"disconnected", queued.Get().errorCode);
	EXPECT_FALSE(queued.Get().OutcomeUnknown());
	EXPECT_FALSE(git.GitAuthorized());
}

TEST_F(RemoteGitTest, LostPushAckReportsOriginalScopeAndReconnectCannotReplay)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	const auto old = Request(Action::Push);
	script->Expect("gitPush", {}, {}, "lost_ack");
	Capture<RemoteGitResult> lost;
	ASSERT_NE(0u, git.GitCommand(old, lost));
	ASSERT_TRUE(Complete(lost));
	ASSERT_TRUE(lost.Get().OutcomeUnknown());
	EXPECT_EQ(old.epoch, lost.Get().epoch);
	EXPECT_EQ(L"Test-Distro", lost.Get().scope.target);
	EXPECT_EQ(L"/work", lost.Get().scope.workspace);
	EXPECT_FALSE(git.GitAuthorized());
	ASSERT_TRUE(Connect());
	Capture<RemoteGitResult> stale, untrusted;
	EXPECT_EQ(0u, git.GitCommand(old, stale));
	EXPECT_EQ(L"stale_session", stale.Get().errorCode);
	EXPECT_EQ(0u, git.GitCommand(Request(Action::Push), untrusted));
	EXPECT_EQ(L"trust_required", untrusted.Get().errorCode);
	EXPECT_EQ(1u, lost.calls->size());
}

TEST_F(RemoteGitTest, ShutdownDeliversUnconfirmedOutcomeOnceAndIgnoresLateAck)
{
	ASSERT_TRUE(Connect());
	ASSERT_TRUE(Authorize());
	script->Expect("gitPull", "{}");
	script->Expect("stat", Entry("done"));
	Capture<RemoteGitResult> result;
	ASSERT_NE(0u, git.GitCommand(Request(Action::Pull), result));
	git.Shutdown();
	ASSERT_EQ(1u, result.calls->size());
	EXPECT_TRUE(result.Get().OutcomeUnknown());
	EXPECT_FALSE(git.GitAuthorized());
	Capture<RemoteMetadata> done;
	ASSERT_NE(0u, files.Stat(L"done", done));
	ASSERT_TRUE(Complete(done));
	EXPECT_EQ(1u, result.calls->size());
}

// Separate one-shot opt-in. The fixture builder creates only private
// file-protocol origins on the Linux machine for these three clients.
void LiveSync(RemoteKind kind)
{
	using namespace std::chrono_literals;
	const auto base = FixtureVariable(L"SAKURA_REMOTE_TEST_SYNC_FOLDER");
	const bool ssh = kind == RemoteKind::Ssh;
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring{};
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (FixtureVariable(L"SAKURA_REMOTE_TEST_SYNC") != L"1" || !base.ends_with(L"/senext-sync-fixture") ||
		target.empty() || (ssh && config.empty())) GTEST_SKIP() << "Use disposable, local-only Linux Git origins";
	for (const std::wstring scenario : {L"pull", L"rebase", L"conflict"}) {
		SCOPED_TRACE(scenario);
		const bool pull = scenario == L"pull";
		const bool conflict = scenario == L"conflict";
		const auto folder = base + (ssh ? L"/ssh/" : L"/wsl/") + scenario;
		RemoteSession session([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); });
		ASSERT_TRUE(session.Connect({kind, target, folder}));
		ASSERT_TRUE(Until(session, [&] {
			return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
		}, 35s));
		ASSERT_TRUE(session.IsConnected());
		const auto captured = session.Snapshot();
		ASSERT_EQ(folder, captured.canonicalPath);
		const auto received = [&](const auto& response) {
			return Until(session, [&] { return !response.calls->empty(); }, 35s) && response.calls->size() == 1;
		};
		RemoteDevelopment git(session);
		Capture<RemoteGitStatus> passive;
		ASSERT_NE(0u, git.GitStatus(passive));
		ASSERT_TRUE(received(passive));
		ASSERT_TRUE(passive.Get().Succeeded()) << passive.Get().errorCode;
		ASSERT_FALSE(passive.Get().native || passive.Get().truncated);
		ASSERT_EQ(pull ? L"ed085699baf5dc2e0f6c1fbda671e1765c883afe" : L"12dd8842c9c62860c4013488884f6debf9c4c974",
			passive.Get().state.commit);
		ASSERT_EQ(1u, passive.Get().state.changes.size());
		ASSERT_EQ(L"Hello.txt", passive.Get().state.changes.front().path);

		config::CConfigurationService profiles(config::BuiltinConfigurationDescriptors());
		RemoteFiles files(session);
		RemoteSettings settings(session, files, profiles);
		ASSERT_TRUE(settings.Bind(L"fixture", [] {}));
		ASSERT_TRUE(Until(session, [&] { return settings.Target() || !settings.Diagnostic().empty(); }, 10s));
		ASSERT_EQ(true, settings.GitAutoStash());
		Capture<RemoteGitResult> consent;
		ASSERT_NE(0u, git.GitAuthorize(captured, true, consent));
		ASSERT_TRUE(received(consent) && consent.Get().Succeeded());
		Capture<RemoteGitStatus> before;
		ASSERT_NE(0u, git.GitStatus(before));
		ASSERT_TRUE(received(before) && before.Get().Succeeded() && before.Get().native);
		const auto& initial = before.Get().state;
		ASSERT_EQ(L"main", initial.branch);
		ASSERT_EQ(L"origin/main", initial.upstream);
		ASSERT_EQ(passive.Get().state.commit, initial.commit);
		ASSERT_EQ(pull ? 0 : 1, initial.ahead);
		ASSERT_EQ(1, initial.behind);

		const RemoteGitRequest request{
			.action = pull ? Action::Pull : Action::SyncRebase, .epoch = captured.epoch,
			.pull = RemoteGitPull{ initial.branch, initial.upstream, settings.GitAutoStash().value() },
		};
		Capture<RemoteGitResult> outcome;
		ASSERT_NE(0u, git.GitCommand(request, outcome));
		ASSERT_TRUE(received(outcome));
		if (conflict) EXPECT_EQ(L"git_autostash_conflict", outcome.Get().errorCode);
		else ASSERT_TRUE(outcome.Get().Succeeded()) << outcome.Get().errorCode;
		Capture<RemoteGitStatus> refreshed;
		ASSERT_NE(0u, git.GitStatus(refreshed));
		ASSERT_TRUE(received(refreshed) && refreshed.Get().Succeeded() && refreshed.Get().native);
		const auto& after = refreshed.Get().state;
		EXPECT_EQ(conflict ? 1 : 0, after.ahead);
		EXPECT_EQ(0, after.behind);
		ASSERT_EQ(1u, after.changes.size());
		EXPECT_EQ(conflict, after.changes.front().conflicted);
		Capture<RemoteContent> contents;
		ASSERT_NE(0u, files.Read(L"Hello.txt", std::nullopt, 4096, contents));
		ASSERT_TRUE(received(contents) && contents.Get().Succeeded());
		const std::string text(contents.Get().bytes.begin(), contents.Get().bytes.end());
		if (conflict) {
			EXPECT_NE(text.npos, text.find("<<<<<<<"));
			EXPECT_NE(text.npos, text.find("incoming"));
			EXPECT_NE(text.npos, text.find("mine"));
		} else EXPECT_EQ("incoming\n1\n2\n3\n4\n5\n6\nmine\n", text);
		Capture<RemoteGitResult> stash;
		ASSERT_NE(0u, git.GitCommand({Action::StashList, captured.epoch}, stash));
		ASSERT_TRUE(received(stash) && stash.Get().Succeeded());
		EXPECT_NE(stash.Get().text.npos, stash.Get().text.find(L"existing fixture stash"));
		if (conflict) EXPECT_NE(stash.Get().text.npos, stash.Get().text.find(L"autostash"));
		settings.Reset();
		files.Shutdown();
		git.Shutdown();
		session.Disconnect();
		ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	}
}

TEST(RemoteGitSyncLiveTest, Wsl) { LiveSync(RemoteKind::Wsl); }
TEST(RemoteGitSyncLiveTest, Ssh) { LiveSync(RemoteKind::Ssh); }

} // namespace
