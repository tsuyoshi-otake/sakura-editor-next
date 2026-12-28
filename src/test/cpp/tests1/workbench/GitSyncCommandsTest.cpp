/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "../FixtureTree.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "workbench/scm/GitFailureText.h"
#include "workbench/scm/GitScmModel.h"
#include "workbench/scm/GitSyncCommands.h"

using namespace workbench::scm;

namespace {

using Arguments = std::vector<std::wstring>;

[[nodiscard]] GitExecutionResult Ok(std::string_view standardOutput = {})
{
	return { EGitExecutionStatus::Succeeded, 0, { standardOutput.begin(), standardOutput.end() } };
}

[[nodiscard]] GitExecutionResult Failure(std::string_view standardError, std::string_view standardOutput = {})
{
	// Exercise a runner reporting process completion with a non-zero exit:
	// the command still failed and must retain its own error message.
	return { EGitExecutionStatus::Succeeded, 1,
		{ standardOutput.begin(), standardOutput.end() }, std::string(standardError) };
}

//! Records every invocation and answers from a scripted queue.
class FakeGit final
{
public:
	std::vector<Arguments> invocations;
	std::vector<GitExecutionResult> responses;
	std::vector<std::wstring> messages;
	std::vector<GitPrompt> prompts;
	std::vector<std::wstring> placeholders;
	//! What `confirm` returns, consumed in order. Nothing means dismissal.
	std::vector<std::optional<std::size_t>> confirmations;
	std::vector<std::optional<std::size_t>> picks;

	[[nodiscard]] GitSyncCommandContext Context(GitSyncConfiguration configuration = {})
	{
		auto run = [this](const Arguments& arguments) {
			invocations.push_back(arguments);
			if (invocations.size() <= responses.size()) {
				return responses[invocations.size() - 1];
			}
			return Ok();
		};
		auto notify = [this](std::wstring_view message) { messages.emplace_back(message); };
		auto confirm = [this](const GitPrompt& prompt) -> std::optional<std::size_t> {
			prompts.push_back(prompt);
			if (prompts.size() <= confirmations.size()) {
				return confirmations[prompts.size() - 1];
			}
			return std::size_t{ 0 };
		};
		auto pickRemote = [this](const std::vector<GitRemotePickItem>& items, std::wstring_view placeholder)
			-> std::optional<std::size_t> {
			placeholders.emplace_back(placeholder);
			(void)items;
			if (placeholders.size() <= picks.size()) {
				return picks[placeholders.size() - 1];
			}
			return std::size_t{ 0 };
		};
		return { .run = std::move(run), .pickRemote = std::move(pickRemote), .confirm = std::move(confirm),
			.message = std::move(notify), .configuration = configuration };
	}
};

[[nodiscard]] GitRemote Remote(std::wstring name, std::wstring fetchUrl, std::wstring pushUrl)
{
	return { std::move(name), std::move(fetchUrl), std::move(pushUrl) };
}

[[nodiscard]] GitSyncRepositoryState TrackedState(std::wstring branch = L"main", int ahead = 1,
	std::vector<GitRemote> remotes = { Remote(L"origin", L"https://example.invalid/r.git", L"https://example.invalid/r.git") })
{
	return { L"main", L"origin", std::move(branch), ahead, 0, std::move(remotes) };
}

} // namespace

// ----------------------------------------------------------------------------
// `getRemotesGit`.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, BuildGitRemoteArgumentsAsksForTheVerboseListing)
{
	EXPECT_EQ(Arguments({ L"remote", L"--verbose" }), BuildGitRemoteArguments());
}

TEST(GitSyncCommands, ParseGitRemotesCollapsesTheFetchAndPushRowsIntoOneRemote)
{
	const auto remotes = ParseGitRemotes(
		"origin\thttps://example.invalid/fetch.git (fetch)\n"
		"origin\thttps://example.invalid/push.git (push)\n");

	ASSERT_EQ(1U, remotes.size());
	EXPECT_EQ(L"origin", remotes[0].Name());
	EXPECT_EQ(L"https://example.invalid/fetch.git", remotes[0].FetchUrl());
	EXPECT_EQ(L"https://example.invalid/push.git", remotes[0].PushUrl());
	EXPECT_FALSE(remotes[0].IsReadOnly());
}

TEST(GitSyncCommands, ParseGitRemotesKeepsRemoteOrderAndSeparatesNames)
{
	const auto remotes = ParseGitRemotes(
		"origin\thttps://example.invalid/o.git (fetch)\n"
		"origin\thttps://example.invalid/o.git (push)\n"
		"upstream\thttps://example.invalid/u.git (fetch)\n"
		"upstream\thttps://example.invalid/u.git (push)\n");

	ASSERT_EQ(2U, remotes.size());
	EXPECT_EQ(L"origin", remotes[0].Name());
	EXPECT_EQ(L"upstream", remotes[1].Name());

	// Non-adjacent rows update just their own direction, preserving the
	// position of a remote even when the final push URL disables pushing.
	const auto updated = ParseGitRemotes(
		"origin\tfirst (push)\nupstream\tother (fetch)\norigin\tsecond (fetch)\norigin\tno_push (push)\n");
	ASSERT_EQ(2U, updated.size());
	EXPECT_EQ(L"origin", updated[0].Name());
	EXPECT_EQ(L"second", updated[0].FetchUrl());
	EXPECT_TRUE(updated[0].IsReadOnly());
	EXPECT_EQ(L"upstream", updated[1].Name());
}

TEST(GitSyncCommands, ParseGitRemotesTreatsAMissingPushUrlAsReadOnly)
{
	// Only the fetch row exists, so nothing may be pushed to this remote.
	const auto remotes = ParseGitRemotes("mirror\thttps://example.invalid/m.git (fetch)\n");

	ASSERT_EQ(1U, remotes.size());
	EXPECT_TRUE(remotes[0].IsReadOnly());
	EXPECT_TRUE(remotes[0].PushUrl().empty());
}

TEST(GitSyncCommands, ParseGitRemotesTreatsTheNoPushSentinelAsReadOnly)
{
	const auto remotes = ParseGitRemotes(
		"blocked\thttps://example.invalid/b.git (fetch)\n"
		"blocked\tno_push (push)\n");

	ASSERT_EQ(1U, remotes.size());
	EXPECT_TRUE(remotes[0].IsReadOnly());
}

TEST(GitSyncCommands, ParseGitRemotesGivesAnUntypedRowBothUrls)
{
	const auto remotes = ParseGitRemotes("plain\thttps://example.invalid/p.git\n");

	ASSERT_EQ(1U, remotes.size());
	EXPECT_EQ(L"https://example.invalid/p.git", remotes[0].FetchUrl());
	EXPECT_EQ(L"https://example.invalid/p.git", remotes[0].PushUrl());
	EXPECT_FALSE(remotes[0].IsReadOnly());
}

TEST(GitSyncCommands, FindGitRemoteAnswersNullForAnAbsentOrEmptyName)
{
	const std::vector<GitRemote> remotes{ Remote(L"origin", L"f", L"p") };

	ASSERT_NE(nullptr, FindGitRemote(remotes, L"origin"));
	EXPECT_EQ(L"origin", FindGitRemote(remotes, L"origin")->Name());
	EXPECT_EQ(nullptr, FindGitRemote(remotes, L"upstream"));
	EXPECT_EQ(nullptr, FindGitRemote(remotes, L""));
}

// ----------------------------------------------------------------------------
// Argument construction, in upstream's exact order.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, BuildGitFetchArgumentsPrefersANamedRemoteOverAll)
{
	const GitFetchOptions options{ .remote = L"origin", .ref = L"main", .all = true };

	// `--all` is in an `else if`, so naming a remote suppresses it.
	EXPECT_EQ(Arguments({ L"fetch", L"origin", L"main" }), BuildGitFetchArguments(options));
}

TEST(GitSyncCommands, BuildGitFetchArgumentsEmitsAllAndPrune)
{
	const GitFetchOptions options{ .all = true, .prune = true };

	EXPECT_EQ(Arguments({ L"fetch", L"--all", L"--prune" }), BuildGitFetchArguments(options));
}

TEST(GitSyncCommands, BuildGitFetchArgumentsIgnoresARefWithNoRemote)
{
	const GitFetchOptions options{ .ref = L"main" };

	EXPECT_EQ(Arguments({ L"fetch" }), BuildGitFetchArguments(options));
}

TEST(GitSyncCommands, BuildGitPullArgumentsKeepsUpstreamsFlagOrder)
{
	const GitPullOptions options{ .tags = true, .unshallow = true, .autoStash = true };

	EXPECT_EQ(
		Arguments({ L"pull", L"--tags", L"--unshallow", L"--autostash", L"-r", L"origin", L"main" }),
		BuildGitPullArguments(true, L"origin", L"main", options));
}

TEST(GitSyncCommands, BuildGitPullArgumentsOmitsAHalfNamedRefspec)
{
	// A remote with no branch would make git guess, which is the ambiguity the
	// pair exists to remove.
	EXPECT_EQ(Arguments({ L"pull" }), BuildGitPullArguments(false, L"origin", L"", {}));
	EXPECT_EQ(Arguments({ L"pull" }), BuildGitPullArguments(false, L"", L"main", {}));
}

TEST(GitSyncCommands, BuildGitPushArgumentsKeepsUpstreamsFlagOrder)
{
	const GitPushOptions options{ .remote = L"origin", .name = L"main:main", .setUpstream = true, .followTags = true };

	EXPECT_EQ(
		Arguments({ L"push", L"-u", L"--follow-tags", L"origin", L"main:main" }),
		BuildGitPushArguments(options));
}

TEST(GitSyncCommands, BuildGitPushArgumentsPairsForceIfIncludesWithForceWithLease)
{

	EXPECT_EQ(Arguments({ L"push", L"--force-with-lease", L"--force-if-includes" }), BuildGitPushArguments({ .forcePushMode = EGitForcePushMode::ForceWithLeaseIfIncludes }));

	EXPECT_EQ(Arguments({ L"push", L"--force-with-lease" }), BuildGitPushArguments({ .forcePushMode = EGitForcePushMode::ForceWithLease }));

	EXPECT_EQ(Arguments({ L"push", L"--force" }), BuildGitPushArguments({ .forcePushMode = EGitForcePushMode::Force }));
}

TEST(GitSyncCommands, BuildGitPushArgumentsOmitsEmptyOperands)
{
	// This is what makes an untracked branch reach git as a bare `git push`, so
	// git itself — not a guess here — reports that there is no upstream.
	EXPECT_EQ(Arguments({ L"push" }), BuildGitPushArguments({}));
}

TEST(GitSyncCommands, BuildMaybeRebasedArgumentsAsksForTheCherryRange)
{
	EXPECT_EQ(
		Arguments({ L"log", L"--oneline", L"--cherry", L"main...main@{upstream}", L"--" }),
		BuildMaybeRebasedArguments(L"main"));
}

TEST(GitSyncCommands, ParseMaybeRebasedReadsOnlyTheLeadingEqualsSign)
{
	EXPECT_TRUE(ParseMaybeRebased(Ok("= 1234567 a commit\n")));
	EXPECT_FALSE(ParseMaybeRebased(Ok("+ 1234567 a commit\n")));
	EXPECT_FALSE(ParseMaybeRebased(Ok()));
	// A probe that could not run is not evidence of a rebase.
	EXPECT_FALSE(ParseMaybeRebased(Failure("fatal: no upstream configured")));
}

// ----------------------------------------------------------------------------
// Classification: each operation's own `catch`, then the generic ladder.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, ClassifyGitFetchFailureRecognizesItsOwnThreeCauses)
{
	EXPECT_EQ(
		EGitSyncFailureReason::NoRemoteRepositorySpecified,
		ClassifyGitFetchFailure(Failure("fatal: No remote repository specified.")));
	EXPECT_EQ(
		EGitSyncFailureReason::RemoteConnectionError,
		ClassifyGitFetchFailure(Failure("fatal: Could not read from remote repository.")));
	EXPECT_EQ(
		EGitSyncFailureReason::BranchFastForwardRejected,
		ClassifyGitFetchFailure(Failure(" ! [rejected]        main -> main  (non-fast-forward)\n")));
}

TEST(GitSyncCommands, ClassifyGitPullFailureReadsTheConflictReportFromStandardOutput)
{
	// git writes `CONFLICT (...)` to stdout, so a classifier that only read
	// stderr would report a merge conflict as an unrecognized failure.
	EXPECT_EQ(
		EGitSyncFailureReason::Conflict,
		ClassifyGitPullFailure(Failure("", "Auto-merging a.txt\nCONFLICT (content): Merge conflict in a.txt\n")));
}

TEST(GitSyncCommands, ClassifyGitPullFailureRecognizesItsOwnCauses)
{
	EXPECT_EQ(
		EGitSyncFailureReason::NoUserNameConfigured,
		ClassifyGitPullFailure(Failure("*** Please tell me who you are.")));
	EXPECT_EQ(
		EGitSyncFailureReason::DirtyWorkTree,
		ClassifyGitPullFailure(Failure("error: Cannot pull with rebase: You have unstaged changes.")));
	EXPECT_EQ(
		EGitSyncFailureReason::CantLockRef, ClassifyGitPullFailure(Failure("error: cannot lock ref 'refs/heads/main'")));
	EXPECT_EQ(
		EGitSyncFailureReason::CantRebaseMultipleBranches,
		ClassifyGitPullFailure(Failure("fatal: Cannot rebase onto multiple branches.")));
	EXPECT_EQ(
		EGitSyncFailureReason::TagConflict,
		ClassifyGitPullFailure(Failure(" ! [rejected]  v1 -> v1  (would clobber existing tag)\n")));
}

TEST(GitSyncCommands, ClassifyGitPushFailureSeparatesRejectionFromLeaseStaleness)
{
	const auto rejected = Failure(
		"To https://example.invalid/r.git\n"
		" ! [rejected]        main -> main (stale info)\n"
		"error: failed to push some refs to 'https://example.invalid/r.git'\n");

	// The same stderr means different things depending on how it was pushed.
	EXPECT_EQ(EGitSyncFailureReason::PushRejected, ClassifyGitPushFailure(rejected, EGitForcePushMode::None));
	EXPECT_EQ(
		EGitSyncFailureReason::ForcePushWithLeaseRejected,
		ClassifyGitPushFailure(rejected, EGitForcePushMode::ForceWithLease));
}

TEST(GitSyncCommands, ClassifyGitPushFailureRecognizesPermissionAndNoUpstream)
{
	EXPECT_EQ(
		EGitSyncFailureReason::PermissionDenied,
		ClassifyGitPushFailure(Failure("Permission to r.git denied to nobody."), EGitForcePushMode::None));
	EXPECT_EQ(
		EGitSyncFailureReason::NoUpstreamBranch,
		ClassifyGitPushFailure(
			Failure("fatal: The current branch topic has no upstream branch.\n"), EGitForcePushMode::None));
}

TEST(GitSyncCommands, ClassifyGitPushFailureIgnoresANoUpstreamSentenceBelowTheFirstLine)
{
	// Upstream's pattern carries no `m` flag, so only the first line can match.
	EXPECT_NE(
		EGitSyncFailureReason::NoUpstreamBranch,
		ClassifyGitPushFailure(
			Failure("warning: something else\nfatal: The current branch topic has no upstream branch.\n"),
			EGitForcePushMode::None));
}

TEST(GitSyncCommands, ClassifyGitFetchFailureFallsBackToTheGenericLadder)
{
	EXPECT_EQ(
		EGitSyncFailureReason::AuthenticationFailed,
		ClassifyGitFetchFailure(Failure("fatal: Authentication failed for 'https://example.invalid/r.git/'")));
	EXPECT_EQ(
		EGitSyncFailureReason::RepositoryIsLocked,
		ClassifyGitFetchFailure(Failure("fatal: Another git process seems to be running in this repository")));
	EXPECT_EQ(
		EGitSyncFailureReason::RepositoryNotFound, ClassifyGitFetchFailure(Failure("remote: Repository not found.")));
	EXPECT_EQ(
		EGitSyncFailureReason::NotASafeGitRepository,
		ClassifyGitFetchFailure(Failure("fatal: detected dubious ownership in repository at 'C:/r'")));
	EXPECT_EQ(EGitSyncFailureReason::Other, ClassifyGitFetchFailure(Failure("fatal: something new")));
}

// ----------------------------------------------------------------------------
// Recovery and message rendering.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, RecoveryForGitSyncFailureRoutesEachCauseToItsAction)
{
	EXPECT_EQ(EGitSyncRecovery::Authenticate, RecoveryForGitSyncFailure(EGitSyncFailureReason::AuthenticationFailed));
	EXPECT_EQ(EGitSyncRecovery::Authenticate, RecoveryForGitSyncFailure(EGitSyncFailureReason::PermissionDenied));
	EXPECT_EQ(EGitSyncRecovery::PullThenRetry, RecoveryForGitSyncFailure(EGitSyncFailureReason::PushRejected));
	EXPECT_EQ(EGitSyncRecovery::ResolveConflicts, RecoveryForGitSyncFailure(EGitSyncFailureReason::Conflict));
	EXPECT_EQ(EGitSyncRecovery::CleanWorkingTree, RecoveryForGitSyncFailure(EGitSyncFailureReason::DirtyWorkTree));
	EXPECT_EQ(
		EGitSyncRecovery::ConfigureIdentity, RecoveryForGitSyncFailure(EGitSyncFailureReason::NoUserNameConfigured));
	EXPECT_EQ(EGitSyncRecovery::PublishBranch, RecoveryForGitSyncFailure(EGitSyncFailureReason::NoUpstreamBranch));
	EXPECT_EQ(EGitSyncRecovery::RetryLater, RecoveryForGitSyncFailure(EGitSyncFailureReason::RepositoryIsLocked));
	EXPECT_EQ(EGitSyncRecovery::None, RecoveryForGitSyncFailure(EGitSyncFailureReason::None));
	EXPECT_EQ(EGitSyncRecovery::None, RecoveryForGitSyncFailure(EGitSyncFailureReason::Other));
}

TEST(GitSyncCommands, DescribeGitSyncFailureQuotesTheRemoteAuthenticationFailedFor)
{
	const auto failure = DescribeGitSyncFailure(
		EGitSyncFailureReason::AuthenticationFailed,
		Failure("fatal: Authentication failed for 'https://example.invalid/r.git/'"));

	EXPECT_EQ(EGitSyncRecovery::Authenticate, failure.recovery);
	EXPECT_EQ(L"Failed to authenticate to git remote:\n\nhttps://example.invalid/r.git/", failure.message);
}

TEST(GitSyncCommands, DescribeGitSyncFailureUsesUpstreamsOwnSentences)
{
	EXPECT_EQ(
		L"Can't push refs to remote. Try running \"Pull\" first to integrate your changes.",
		DescribeGitSyncFailure(EGitSyncFailureReason::PushRejected, Failure("error: failed to push some refs to x"))
			.message);
	EXPECT_EQ(
		L"There are merge conflicts. Please resolve them before committing your changes.",
		DescribeGitSyncFailure(EGitSyncFailureReason::Conflict, Failure("", "CONFLICT (content): x")).message);
	EXPECT_EQ(
		L"Make sure you configure your \"user.name\" and \"user.email\" in git.",
		DescribeGitSyncFailure(EGitSyncFailureReason::NoUserNameConfigured, Failure("Please tell me who you are."))
			.message);
}

TEST(GitSyncCommands, SuppliedTextResolverLocalizesFailureMessages)
{
	const GitRefTextResolver text = [](std::string_view key, std::wstring_view) -> std::wstring {
		if (key == "GitPushRejected") return L"Localized push rejection";
		return std::wstring{};
	};

	const auto failure = DescribeGitSyncFailure(
		EGitSyncFailureReason::PushRejected, Failure("error: failed to push some refs to x"), text);
	EXPECT_EQ(L"Localized push rejection", failure.message);
}

TEST(GitSyncCommands, DescribeGitSyncFailureFallsBackToTheFirstStderrHintLine)
{
	const auto failure = DescribeGitSyncFailure(
		EGitSyncFailureReason::Other, Failure("error: the real reason\nhint: an unrelated suggestion\n"));

	EXPECT_EQ(L"Git: the real reason", failure.message);
}

TEST(GitSyncCommands, DescribeGitSyncFailurePrefersTheLastLineWhenGitAlsoWroteStandardOutput)
{
	// A hook echoes first and states its verdict last, so with stdout present
	// upstream reads the end of the report rather than its beginning.
	const auto failure
		= DescribeGitSyncFailure(EGitSyncFailureReason::Other, Failure("first line\nthe verdict\n", "hook output\n"));

	EXPECT_EQ(L"Git: the verdict", failure.message);
}

TEST(GitSyncCommands, DescribeGitSyncFailureDefersToTheSharedRendererWhenGitNeverRan)
{
	const GitExecutionResult result{ EGitExecutionStatus::GitUnavailable };

	const auto failure = DescribeGitSyncFailure(EGitSyncFailureReason::Other, result);

	// The shared renderer owns "git is not installed"; this path must not
	// invent a sentence for a process that produced no output at all.
	EXPECT_EQ(DescribeGitFailure(result), failure.message);
	EXPECT_EQ(L"Git was not found. Install Git for Windows, add git.exe to PATH, then restart Sakura Editor NEXT.", failure.message);

	int resolverCalls = 0;
	const GitRefTextResolver localized = [&resolverCalls](std::string_view key, std::wstring_view) {
		++resolverCalls;
		return key == "GitUnavailable" ? L"Git missing: install it and restart." : L"";
	};
	EXPECT_EQ(L"Git missing: install it and restart.", DescribeGitFailure(result, localized));
	EXPECT_EQ(1, resolverCalls);

	const GitExecutionResult failedLaunch{ EGitExecutionStatus::LaunchFailed };
	resolverCalls = 0;
	EXPECT_EQ(L"Git could not be started.", DescribeGitFailure(failedLaunch, localized));
	EXPECT_EQ(0, resolverCalls);
}

// ----------------------------------------------------------------------------
// Repository state.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, SplitGitUpstreamSplitsAtTheFirstSlash)
{
	std::wstring remote;
	std::wstring name;

	ASSERT_TRUE(SplitGitUpstream(L"origin/feature/a", remote, name));
	EXPECT_EQ(L"origin", remote);
	EXPECT_EQ(L"feature/a", name);

	std::wstring untouchedRemote = L"kept";
	std::wstring untouchedName = L"kept";
	EXPECT_FALSE(SplitGitUpstream(L"origin", untouchedRemote, untouchedName));
	EXPECT_EQ(L"kept", untouchedRemote);
	EXPECT_EQ(L"kept", untouchedName);
}

TEST(GitSyncCommands, BuildGitSyncRepositoryStateCarriesTheDivergenceAndUpstream)
{
	const GitScmState scm{ true, L"main", {}, L"origin/main", 2, 3, {} };

	const auto state = BuildGitSyncRepositoryState(scm, { Remote(L"origin", L"f", L"p") });

	EXPECT_EQ(L"main", state.headName);
	EXPECT_EQ(L"origin", state.upstreamRemote);
	EXPECT_EQ(L"main", state.upstreamName);
	EXPECT_EQ(2, state.ahead);
	EXPECT_EQ(3, state.behind);
	EXPECT_TRUE(state.HasUpstream());
	EXPECT_EQ(2, BuildGitSyncRepositoryState(scm, {}, true).ahead);
	const GitScmState tracked{ true, L"main", {}, L"origin/main", 0, 3, {} };
	EXPECT_EQ(1, BuildGitSyncRepositoryState(tracked, {}, true).ahead);
	EXPECT_EQ(0, BuildGitSyncRepositoryState(tracked, {}).ahead);
	const GitScmState untracked{ true, L"main", {}, {}, 0, 3, {} };
	EXPECT_EQ(0, BuildGitSyncRepositoryState(untracked, {}, true).ahead);
}

TEST(GitSyncCommands, BuildGitSyncRepositoryStateLeavesANonRepositoryEmpty)
{
	const GitScmState scm{ false, L"main", {}, L"origin/main", 0, 0, {} };

	const auto state = BuildGitSyncRepositoryState(scm, { Remote(L"origin", L"f", L"p") });

	EXPECT_TRUE(state.headName.empty());
	EXPECT_FALSE(state.HasUpstream());
}

TEST(GitSyncCommands, BuildGitSyncRepositoryStateTreatsADetachedHeadAsUntracked)
{
	const GitScmState scm{ true, {}, L"1234567", {}, 0, 0, {} };

	const auto state = BuildGitSyncRepositoryState(scm, {});

	EXPECT_TRUE(state.headName.empty());
	EXPECT_FALSE(state.HasUpstream());
}

// ----------------------------------------------------------------------------
// Picks and prompts.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, BuildFetchRemotePickItemsMovesTheUpstreamRemoteToTheFront)
{
	const GitSyncRepositoryState state{
		.headName = L"main",
		.upstreamRemote = L"upstream",
		.upstreamName = L"main",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push"), Remote(L"upstream", L"u-fetch", L"u-push") },
	};

	const auto items = BuildFetchRemotePickItems(state);

	ASSERT_EQ(3U, items.size());
	EXPECT_EQ(L"$(cloud) upstream", items[0].label);
	EXPECT_EQ(L"u-fetch", items[0].description);
	EXPECT_EQ(L"$(cloud) origin", items[1].label);
	EXPECT_EQ(EGitRemotePickKind::AllRemotes, items[2].kind);
	EXPECT_EQ(L"$(cloud-download) Fetch all remotes", items[2].label);
}

TEST(GitSyncCommands, SuppliedTextResolverLocalizesFetchAllRemoteLabel)
{
	const GitSyncRepositoryState state{
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};
	const GitRefTextResolver text = [](std::string_view key, std::wstring_view) -> std::wstring {
		if (key == "GitFetchAllRemotes") return L"Localized fetch all";
		return std::wstring{};
	};

	const auto items = BuildFetchRemotePickItems(state, text);
	ASSERT_EQ(2U, items.size());
	EXPECT_EQ(L"$(cloud-download) Localized fetch all", items.back().label);
}

TEST(GitSyncCommands, BuildPublishRemotePickItemsOffersEveryRemoteIncludingAReadOnlyOne)
{
	// Upstream's publish pick does not filter by push URL, so the row stays and
	// git reports the refusal instead of the remote silently disappearing.
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push"), Remote(L"mirror", L"m-fetch", L"") },
	};

	const auto items = BuildPublishRemotePickItems(state);

	ASSERT_EQ(2U, items.size());
	EXPECT_EQ(L"origin", items[0].label);
	EXPECT_EQ(L"o-push", items[0].description);
	EXPECT_EQ(L"mirror", items[1].label);
}

TEST(GitSyncCommands, PromptsCarryUpstreamsWordingAndOmitTheSettingsWritingButtons)
{
	const auto sync = BuildSyncConfirmationPrompt(L"origin", L"main");
	EXPECT_EQ(L"This action will pull and push commits from and to \"origin/main\".", sync.message);
	ASSERT_EQ(1U, sync.choices.size());
	EXPECT_EQ(L"OK", sync.choices[0]);
	EXPECT_TRUE(sync.modal);

	const auto publish = BuildPublishBranchPrompt(L"topic");
	EXPECT_EQ(L"The branch \"topic\" has no remote branch. Would you like to publish this branch?", publish.message);
	ASSERT_EQ(1U, publish.choices.size());

	const auto rebased = BuildMaybeRebasedPrompt(L"main");
	EXPECT_EQ(
		L"It looks like the current branch \"main\" might have been rebased. Are you sure you still want to pull "
		L"into it?",
		rebased.message);
	ASSERT_EQ(2U, rebased.choices.size());
	EXPECT_EQ(L"Pull", rebased.choices[0]);
	EXPECT_EQ(L"Don't Pull", rebased.choices[1]);
	// `Always Pull` writes `git.ignoreRebaseWarning`; there is no writer here.
	EXPECT_FALSE(rebased.modal);
}

// ----------------------------------------------------------------------------
// Orchestration.
// ----------------------------------------------------------------------------

TEST(GitSyncCommands, RunGitFetchWarnsAndStopsWithNoRemotes)
{
	FakeGit git;
	const auto result = RunGitFetch(git.Context(), {}, EGitFetchScope::Default);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	EXPECT_TRUE(git.invocations.empty());
	ASSERT_EQ(1U, git.messages.size());
	EXPECT_EQ(L"This repository has no remotes configured to fetch from.", git.messages[0]);
}

TEST(GitSyncCommands, RunGitFetchDoesNotAskWhenThereIsOnlyOneRemote)
{
	FakeGit git;
	const auto result = RunGitFetch(git.Context(), TrackedState(), EGitFetchScope::Default);

	EXPECT_TRUE(result.Succeeded());
	EXPECT_TRUE(git.placeholders.empty());
	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"fetch" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitFetchAsksWhichRemoteWhenThereIsMoreThanOne)
{
	const auto state = TrackedState(L"main", 1, {
		Remote(L"origin", L"https://example.invalid/r.git", L"https://example.invalid/r.git"),
		Remote(L"upstream", L"u-fetch", L"u-push"),
	});

	FakeGit git;
	git.picks.push_back(std::size_t{ 1 });

	const auto result = RunGitFetch(git.Context(), state, EGitFetchScope::Default);

	EXPECT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, git.placeholders.size());
	EXPECT_EQ(L"Select a remote to fetch", git.placeholders[0]);
	// The upstream remote was moved to the front, so index 1 is the other one.
	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"fetch", L"upstream" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitFetchReachesTheAllScopeThroughTheFetchAllRow)
{
	const auto state = TrackedState(L"main", 1, {
		Remote(L"origin", L"https://example.invalid/r.git", L"https://example.invalid/r.git"),
		Remote(L"upstream", L"u-fetch", L"u-push"),
	});

	FakeGit git;
	git.picks.push_back(std::size_t{ 2 });

	EXPECT_TRUE(RunGitFetch(git.Context(), state, EGitFetchScope::Default).Succeeded());

	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"fetch", L"--all" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitFetchCancelsOnADismissedPick)
{
	const auto state = TrackedState(L"main", 1, {
		Remote(L"origin", L"https://example.invalid/r.git", L"https://example.invalid/r.git"),
		Remote(L"upstream", L"u-fetch", L"u-push"),
	});

	FakeGit git;
	git.picks.push_back(std::nullopt);

	EXPECT_EQ(EGitSyncCommandStatus::Cancelled, RunGitFetch(git.Context(), state, EGitFetchScope::Default).status);
	EXPECT_TRUE(git.invocations.empty());
}

TEST(GitSyncCommands, RunGitFetchAppliesPruneOnFetchWithoutDoublingAnExplicitPrune)
{
	FakeGit git;
	const auto context = git.Context({ .pruneOnFetch = true });

	EXPECT_TRUE(RunGitFetch(context, TrackedState(), EGitFetchScope::Prune).Succeeded());

	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"fetch", L"--prune" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitFetchReportsATypedFailure)
{
	FakeGit git;
	git.responses.push_back(Failure("fatal: Authentication failed for 'https://example.invalid/r.git/'"));

	const auto result = RunGitFetch(git.Context(), TrackedState(), EGitFetchScope::Default);

	EXPECT_EQ(EGitSyncCommandStatus::Failed, result.status);
	EXPECT_EQ(EGitSyncFailureReason::AuthenticationFailed, result.failure.reason);
	EXPECT_EQ(EGitSyncRecovery::Authenticate, result.failure.recovery);
	ASSERT_EQ(1U, git.messages.size());
	EXPECT_EQ(result.failure.message, git.messages[0]);
}

TEST(GitSyncCommands, RunGitPullNamesTheUpstreamAndCarriesPullTags)
{
	FakeGit git;
	const auto result = RunGitPull(git.Context(), TrackedState(), false);

	EXPECT_TRUE(result.Succeeded());
	ASSERT_EQ(2U, git.invocations.size());
	// The rebase probe runs first, and answering "not rebased" asks nothing.
	EXPECT_EQ(BuildMaybeRebasedArguments(L"main"), git.invocations[0]);
	EXPECT_EQ(Arguments({ L"pull", L"--tags", L"origin", L"main" }), git.invocations[1]);
	EXPECT_TRUE(git.prompts.empty());
}

TEST(GitSyncCommands, AutoStashAppliesToPullAndSyncOnlyDuringIntegration)
{
	for (const bool sync : { false, true }) {
		for (const bool rebase : { false, true }) {
			FakeGit git;
			git.responses = { Ok(), Ok("git version 2.27.0.windows.1\n"), Ok(), Ok() };
			const auto context = git.Context({ .autoStash = true });
			const auto result = sync ? RunGitSync(context, TrackedState(), rebase)
				: RunGitPull(context, TrackedState(), rebase);
			ASSERT_TRUE(result.Succeeded());
			ASSERT_EQ(sync ? 5U : 4U, git.invocations.size());
			EXPECT_EQ(Arguments({ L"--version" }), git.invocations[1]);
			Arguments expected{ L"pull", L"--tags", L"--autostash" };
			if (rebase) expected.emplace_back(L"-r");
			expected.insert(expected.end(), { L"origin", L"main" });
			EXPECT_EQ(expected, git.invocations[2]);
			EXPECT_EQ(Arguments({ L"ls-files", L"--unmerged", L"-z" }), git.invocations[3]);
			if (sync) EXPECT_EQ(Arguments({ L"push", L"origin", L"main:main" }), git.invocations[4]);
		}
	}
}

TEST(GitSyncCommands, AutoStashNeverPopsAnUnownedStashOnOldOrUnrecognizedGit)
{
	for (const auto* version : { "git version 2.26.3\n", "unknown\n" }) {
		FakeGit git;
		git.responses = { Ok(), Ok(version), Ok("M  staged.txt\n") };
		const auto context = git.Context({ .autoStash = true });
		const auto result = RunGitPull(context, TrackedState(), false);
		EXPECT_EQ(EGitSyncFailureReason::DirtyWorkTree, result.failure.reason);
		EXPECT_EQ(EGitSyncRecovery::CleanWorkingTree, result.failure.recovery);
		ASSERT_EQ(3U, git.invocations.size());
		EXPECT_EQ(Arguments({ L"status", L"--porcelain", L"--untracked-files=no" }), git.invocations.back());
		ASSERT_EQ(1U, git.messages.size());
		EXPECT_NE(std::wstring::npos, git.messages.front().find(L"2.27"));
	}
	FakeGit git;
	git.responses = { Ok(), Ok("git version 2.9.1\n"), Ok() };
	const auto context = git.Context({ .autoStash = true });
	ASSERT_TRUE(RunGitPull(context, TrackedState(), false).Succeeded());
	ASSERT_EQ(4U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"pull", L"--tags", L"origin", L"main" }), git.invocations.back());
}

TEST(GitSyncCommands, AutoStashUnresolvedOrUnreadableIndexPreventsSyncPush)
{
	for (const bool conflict : { false, true }) {
		FakeGit git;
		git.responses = { Ok(), Ok("git version 2.44.0\n"), Ok(),
			conflict ? Ok("100644 deadbeef 1\tconflict.txt") : Failure("could not read index") };
		const auto context = git.Context({ .autoStash = true });
		const auto result = RunGitSync(context, TrackedState(), true);
		EXPECT_EQ(EGitSyncCommandStatus::Failed, result.status);
		ASSERT_EQ(4U, git.invocations.size());
		EXPECT_EQ(Arguments({ L"ls-files", L"--unmerged", L"-z" }), git.invocations.back());
		ASSERT_EQ(1U, git.messages.size());
		if (conflict) {
			EXPECT_EQ(EGitSyncFailureReason::Conflict, result.failure.reason);
			EXPECT_EQ(EGitSyncRecovery::ResolveConflicts, result.failure.recovery);
			EXPECT_NE(std::wstring::npos, git.messages.front().find(L"git stash list"));
		}
	}
}

namespace {

class GitAutoStashIntegration : public ::testing::Test {
protected:
	void SetUp() override
	{
		if (ResolveGitExecutable().empty()) GTEST_SKIP() << "git.exe is not installed";
		for (const auto* variable : { L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_COMMON_DIR",
				L"GIT_OBJECT_DIRECTORY" }) {
			if (::GetEnvironmentVariableW(variable, nullptr, 0)) GTEST_SKIP() << "Inherited Git repository override";
		}
		const auto directory = std::filesystem::temp_directory_path() /
			(L"sakura-autostash-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
		ASSERT_TRUE(std::filesystem::create_directory(directory));
		m_root = directory;
		m_seed = m_root / L"seed";
		m_checkout = m_root / L"checkout";
		m_remote = m_root / L"origin.git";
		ASSERT_TRUE(Git(m_root, { L"init", L"--bare", m_remote.wstring() }).Succeeded());
		ASSERT_TRUE(Git(m_root, { L"init", m_seed.wstring() }).Succeeded());
		ASSERT_NO_FATAL_FAILURE(Write(m_seed, "start\n1\n2\n3\n4\n5\n6\n7\n8\nend\n"));
		ASSERT_TRUE(Git(m_seed, { L"add", L"-f", L"document.txt" }).Succeeded());
		ASSERT_NO_FATAL_FAILURE(Publish());
		ASSERT_TRUE(Git(m_root, { L"clone", L"--no-hardlinks", L"-b", L"main",
			m_remote.wstring(), m_checkout.wstring() }).Succeeded());
		ASSERT_NO_FATAL_FAILURE(Write(m_checkout, "prior stash\n"));
		ASSERT_TRUE(Git(m_checkout, { L"stash", L"push", L"-m", L"prior" }).Succeeded());
		m_prior = Output(m_checkout, { L"rev-parse", L"refs/stash" });
		ASSERT_FALSE(m_prior.empty());
		ASSERT_NO_FATAL_FAILURE(Write(m_seed, "upstream\n1\n2\n3\n4\n5\n6\n7\n8\nend\n"));
		ASSERT_NO_FATAL_FAILURE(Publish());
	}

	void TearDown() override
	{
		if (m_root.empty()) return;
		const auto error = fixture_tree::Remove(m_root);
		EXPECT_FALSE(error) << error.message();
	}

	GitExecutionResult Git(const std::filesystem::path& directory, const Arguments& args) const
	{
		Arguments arguments{
			L"-c", L"user.name=SakuraTest", L"-c", L"user.email=test.invalid",
			L"-c", L"core.hooksPath=" + (m_root / L"no-hooks").wstring(),
			L"-c", L"core.autocrlf=false", L"-c", L"commit.gpgSign=false",
			L"-c", L"pull.rebase=false", L"-c", L"pull.ff=true",
			L"-c", L"merge.autoStash=false", L"-c", L"rebase.autoStash=false",
			L"-c", L"protocol.allow=never", L"-c", L"protocol.file.allow=always",
		};
		arguments.insert(arguments.end(), args.begin(), args.end());
		return RunGit({ .workingDirectory = directory.wstring(), .arguments = std::move(arguments) }, nullptr);
	}

	std::string Output(const std::filesystem::path& directory, const Arguments& args) const
	{
		const auto result = Git(directory, args);
		EXPECT_TRUE(result.Succeeded()) << result.StandardError();
		return std::string(result.OutputBytes());
	}

	void Write(const std::filesystem::path& directory, const std::string& contents) const
	{
		std::ofstream stream(directory / L"document.txt", std::ios::binary);
		stream << contents;
		stream.close();
		ASSERT_TRUE(stream.good());
	}

	void Publish() const
	{
		ASSERT_TRUE(Git(m_seed, { L"commit", L"-am", L"upstream" }).Succeeded());
		ASSERT_TRUE(Git(m_seed, { L"push", m_remote.wstring(), L"HEAD:refs/heads/main" }).Succeeded());
	}

	GitSyncCommandContext Context(bool autoStash = false)
	{
		return {
			.run = [this](const Arguments& args) {
				if (args.front() == L"push") ++m_pushes;
				return Git(m_checkout, args);
			},
			.configuration = { .confirmSync = false, .ignoreRebaseWarning = true, .autoStash = autoStash },
		};
	}

	std::filesystem::path m_root;
	std::filesystem::path m_seed;
	std::filesystem::path m_remote;
	std::filesystem::path m_checkout;
	std::string m_prior;
	int m_pushes = 0;
};

TEST_F(GitAutoStashIntegration, PullUsesOnlyOptedInAutoStashAndPreservesPriorStashOnFailure)
{
	const auto defaults = Context();
	ASSERT_NO_FATAL_FAILURE(Write(m_checkout, "start\n1\n2\n3\n4\n5\n6\n7\n8\nlocal\n"));
	const auto before = Output(m_checkout, { L"diff" });
	ASSERT_FALSE(before.empty());
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPull(defaults, TrackedState(), false).status);
	const auto disabled = Context(false);
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPull(disabled, TrackedState(), true).status);
	EXPECT_EQ(before, Output(m_checkout, { L"diff" }));
	EXPECT_EQ(m_prior, Output(m_checkout, { L"rev-parse", L"refs/stash" }));

	const auto context = Context(true);
	const auto missing = TrackedState(L"missing");
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPull(context, missing, false).status);
	EXPECT_EQ(before, Output(m_checkout, { L"diff" }));
	const auto result = RunGitPull(context, TrackedState(), false);
	ASSERT_TRUE(result.Succeeded()) << result.message;
	EXPECT_TRUE(Output(m_checkout, { L"show", L"HEAD:document.txt" }).starts_with("upstream\n"));
	EXPECT_NE(std::string::npos, Output(m_checkout, { L"diff" }).find("+local"));
	EXPECT_EQ(m_prior, Output(m_checkout, { L"rev-parse", L"refs/stash" }));
}

TEST_F(GitAutoStashIntegration, RebaseSyncRestoresTrackedEditsBeforePushing)
{
	const auto context = Context(true);
	std::ofstream(m_checkout / L"extra.txt") << "local commit";
	ASSERT_TRUE(Git(m_checkout, { L"add", L"-f", L"extra.txt" }).Succeeded());
	ASSERT_TRUE(Git(m_checkout, { L"commit", L"-m", L"local" }).Succeeded());
	ASSERT_NO_FATAL_FAILURE(Write(m_checkout, "start\n1\n2\n3\n4\n5\n6\n7\n8\nlocal\n"));
	const auto result = RunGitSync(context, TrackedState(), true);
	ASSERT_TRUE(result.Succeeded()) << result.message;
	EXPECT_EQ(1, m_pushes);
	EXPECT_EQ("local commit", Output(m_remote, { L"show", L"main:extra.txt" }));
	EXPECT_TRUE(Output(m_checkout, { L"show", L"HEAD:document.txt" }).starts_with("upstream\n"));
	EXPECT_NE(std::string::npos, Output(m_checkout, { L"diff" }).find("+local"));
	EXPECT_EQ(m_prior, Output(m_checkout, { L"rev-parse", L"refs/stash" }));
}

TEST_F(GitAutoStashIntegration, RestoreConflictKeepsLocalAndEarlierStashesAndStopsSync)
{
	const auto context = Context(true);
	const std::string local = "local\n1\n2\n3\n4\n5\n6\n7\n8\nend\n";
	ASSERT_NO_FATAL_FAILURE(Write(m_checkout, local));
	const auto result = RunGitSync(context, TrackedState(), false);
	ASSERT_EQ(EGitSyncCommandStatus::Failed, result.status);
	EXPECT_EQ(EGitSyncFailureReason::Conflict, result.failure.reason);
	EXPECT_EQ(EGitSyncRecovery::ResolveConflicts, result.failure.recovery);
	EXPECT_EQ(0, m_pushes);
	EXPECT_FALSE(Output(m_checkout, { L"ls-files", L"--unmerged" }).empty());
	EXPECT_EQ(local, Output(m_checkout, { L"show", L"stash@{0}:document.txt" }));
	EXPECT_EQ(m_prior, Output(m_checkout, { L"rev-parse", L"stash@{1}" }));
}

} // namespace

TEST(GitSyncCommands, RunGitPullAsksBeforePullingIntoAPossiblyRebasedBranch)
{
	FakeGit git;
	git.responses.push_back(Ok("= 1234567 a commit\n"));
	git.confirmations.push_back(std::size_t{ 1 }); // `Don't Pull`

	const auto result = RunGitPull(git.Context(), TrackedState(), false);

	EXPECT_EQ(EGitSyncCommandStatus::Cancelled, result.status);
	ASSERT_EQ(1U, git.prompts.size());
	// Only the probe ran; the pull itself was never issued.
	EXPECT_EQ(1U, git.invocations.size());
}

TEST(GitSyncCommands, RunGitPullFetchesEveryRemoteFirstWhenFetchOnPullIsSet)
{
	FakeGit git;
	const auto context = git.Context({ .fetchOnPull = true });

	EXPECT_TRUE(RunGitPull(context, TrackedState(), true).Succeeded());

	ASSERT_EQ(3U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"fetch", L"--all" }), git.invocations[0]);
	EXPECT_EQ(Arguments({ L"pull", L"--tags", L"-r", L"origin", L"main" }), git.invocations[2]);
}

TEST(GitSyncCommands, RunGitPushSendsTheExplicitRefspecForATrackedBranch)
{
	FakeGit git;
	EXPECT_TRUE(RunGitPush(git.Context(), TrackedState()).Succeeded());

	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push", L"origin", L"main:main" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitPushOffersToPublishWhenGitReportsNoUpstream)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};

	FakeGit git;
	git.responses.push_back(Failure("fatal: The current branch topic has no upstream branch.\n"));
	git.confirmations.push_back(std::size_t{ 0 }); // `OK`

	const auto result = RunGitPush(git.Context(), state);

	EXPECT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, git.prompts.size());
	EXPECT_EQ(BuildPublishBranchPrompt(L"topic"), git.prompts[0]);
	ASSERT_EQ(2U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push" }), git.invocations[0]);
	EXPECT_EQ(Arguments({ L"push", L"-u", L"origin", L"topic" }), git.invocations[1]);
}

TEST(GitSyncCommands, RunGitPushDoesNotPublishWhenTheConfirmationIsDismissed)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};

	FakeGit git;
	git.responses.push_back(Failure("fatal: The current branch topic has no upstream branch.\n"));
	git.confirmations.push_back(std::nullopt);

	EXPECT_EQ(EGitSyncCommandStatus::Cancelled, RunGitPush(git.Context(), state).status);
	EXPECT_EQ(1U, git.invocations.size());
}

TEST(GitSyncCommands, RunGitPushDeclinesADetachedHead)
{
	const GitSyncRepositoryState state{
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};

	FakeGit git;
	const auto result = RunGitPush(git.Context(), state);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	EXPECT_TRUE(git.invocations.empty());
	ASSERT_EQ(1U, git.messages.size());
	EXPECT_EQ(L"Please check out a branch to push to a remote.", git.messages[0]);
}

TEST(GitSyncCommands, RunGitSyncConfirmsThenPullsAndPushes)
{
	FakeGit git;
	const auto result = RunGitSync(git.Context(), TrackedState(), false);

	EXPECT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, git.prompts.size());
	EXPECT_EQ(BuildSyncConfirmationPrompt(L"origin", L"main"), git.prompts[0]);
	ASSERT_EQ(3U, git.invocations.size());
	EXPECT_EQ(BuildMaybeRebasedArguments(L"main"), git.invocations[0]);
	EXPECT_EQ(Arguments({ L"pull", L"--tags", L"origin", L"main" }), git.invocations[1]);
	EXPECT_EQ(Arguments({ L"push", L"origin", L"main:main" }), git.invocations[2]);
}

TEST(GitSyncCommands, RunGitSyncCancelsWithoutTouchingGitWhenTheConfirmationIsDeclined)
{
	FakeGit git;
	git.confirmations.push_back(std::nullopt);

	EXPECT_EQ(EGitSyncCommandStatus::Cancelled, RunGitSync(git.Context(), TrackedState(), false).status);
	EXPECT_TRUE(git.invocations.empty());
}

TEST(GitSyncCommands, RunGitSyncSkipsThePushHalfForAReadOnlyRemote)
{
	const auto state = TrackedState(L"main", 1, { Remote(L"origin", L"o-fetch", L"") });

	FakeGit git;
	const auto result = RunGitSync(git.Context(), state, false);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	// A read-only remote also skips the confirmation, because there is nothing
	// to warn about: the push that the warning is for cannot happen.
	EXPECT_TRUE(git.prompts.empty());
	ASSERT_EQ(2U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"pull", L"--tags", L"origin", L"main" }), git.invocations[1]);
}

TEST(GitSyncCommands, RunGitSyncSkipsThePushHalfWhenTheBranchIsNotAhead)
{
	const auto state = TrackedState(L"main", 0);

	FakeGit git;
	const auto result = RunGitSync(git.Context(), state, false);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	ASSERT_EQ(2U, git.invocations.size());
}

TEST(GitSyncCommands, RunGitSyncDegradesToAPushWhenTheBranchHasNoUpstream)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};

	FakeGit git;
	EXPECT_TRUE(RunGitSync(git.Context(), state, false).Succeeded());

	// No sync confirmation: there is no `remote/branch` pair to name yet.
	EXPECT_TRUE(git.prompts.empty());
	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitSyncDeclinesADetachedHead)
{
	FakeGit git;
	const auto result = RunGitSync(git.Context(), {}, false);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	EXPECT_TRUE(git.invocations.empty());
}

TEST(GitSyncCommands, RunGitSyncCarriesFollowTagsWhenConfigured)
{
	FakeGit git;
	const auto context = git.Context({ .followTagsWhenSync = true });

	EXPECT_TRUE(RunGitSync(context, TrackedState(), true).Succeeded());

	ASSERT_EQ(3U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push", L"--follow-tags", L"origin", L"main:main" }), git.invocations[2]);
}

TEST(GitSyncCommands, RunGitSyncStopsAtAFailedPullWithoutPushing)
{
	FakeGit git;
	git.responses.push_back(Ok());
	git.responses.push_back(Failure("", "CONFLICT (content): Merge conflict in a.txt\n"));

	const auto result = RunGitSync(git.Context(), TrackedState(), false);

	EXPECT_EQ(EGitSyncCommandStatus::Failed, result.status);
	EXPECT_EQ(EGitSyncFailureReason::Conflict, result.failure.reason);
	EXPECT_EQ(EGitSyncRecovery::ResolveConflicts, result.failure.recovery);
	EXPECT_EQ(2U, git.invocations.size());
}

TEST(GitSyncCommands, RunGitPublishPushesWithUpstreamToTheOnlyRemote)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push") },
	};

	FakeGit git;
	EXPECT_TRUE(RunGitPublish(git.Context(), state).Succeeded());

	EXPECT_TRUE(git.placeholders.empty());
	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push", L"-u", L"origin", L"topic" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitPublishAsksWhichRemoteWhenThereIsMoreThanOne)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
		.remotes = { Remote(L"origin", L"o-fetch", L"o-push"), Remote(L"fork", L"f-fetch", L"f-push") },
	};

	FakeGit git;
	git.picks.push_back(std::size_t{ 1 });

	EXPECT_TRUE(RunGitPublish(git.Context(), state).Succeeded());

	ASSERT_EQ(1U, git.placeholders.size());
	EXPECT_EQ(L"Pick a remote to publish the branch \"topic\" to:", git.placeholders[0]);
	ASSERT_EQ(1U, git.invocations.size());
	EXPECT_EQ(Arguments({ L"push", L"-u", L"fork", L"topic" }), git.invocations[0]);
}

TEST(GitSyncCommands, RunGitPublishWarnsWhenThereIsNoRemoteAtAll)
{
	const GitSyncRepositoryState state{
		.headName = L"topic",
	};

	FakeGit git;
	const auto result = RunGitPublish(git.Context(), state);

	EXPECT_EQ(EGitSyncCommandStatus::NotApplicable, result.status);
	EXPECT_TRUE(git.invocations.empty());
	ASSERT_EQ(1U, git.messages.size());
	EXPECT_EQ(L"Your repository has no remotes configured to publish to.", git.messages[0]);
}

TEST(GitSyncCommands, EveryCommandFailsClosedWithoutAnInvoker)
{
	const GitSyncCommandContext context{};

	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitFetch(context, TrackedState(), EGitFetchScope::Default).status);
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPull(context, TrackedState(), false).status);
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPush(context, TrackedState()).status);
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitSync(context, TrackedState(), false).status);
	EXPECT_EQ(EGitSyncCommandStatus::Failed, RunGitPublish(context, TrackedState()).status);
}
