/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitCommitCommands.h"

#include "workbench/commands/CommandArgumentsJson.h"
#include "workbench/scm/GitFailureText.h"
#include "workbench/scm/GitRefModel.h"

#include <algorithm>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace workbench::scm {

std::optional<EGitPostCommitCommand> ParseGitCommitPostCommandArguments(
	std::string_view argumentsJson)
{
	using namespace workbench::commands::json;
	if (argumentsJson.empty()) return EGitPostCommitCommand::None;

	std::size_t index = 0;
	if (!Expect(argumentsJson, index, '[')) return std::nullopt;
	SkipWhitespace(argumentsJson, index);
	if (index < argumentsJson.size() && argumentsJson[index] == ']') {
		++index;
		return AtEnd(argumentsJson, index) ? std::optional{ EGitPostCommitCommand::None }
			: std::nullopt;
	}

	std::string command;
	if (!ReadString(argumentsJson, index, command) || !Expect(argumentsJson, index, ']')
		|| !AtEnd(argumentsJson, index)) {
		return std::nullopt;
	}
	if (command == "git.push") return EGitPostCommitCommand::Push;
	if (command == "git.sync") return EGitPostCommitCommand::Sync;
	return std::nullopt;
}

namespace {

[[nodiscard]] std::wstring ResolveText(const GitRefTextResolver& text, std::string_view key,
	std::wstring_view fallback, std::wstring_view argument0 = {}, std::wstring_view argument1 = {})
{
	std::wstring result = text ? text(key, argument0) : std::wstring{};
	if (result.empty()) result = fallback;
	const auto replace = [&result](std::wstring_view marker, std::wstring_view value) {
		std::size_t position = 0;
		while (!value.empty() && (position = result.find(marker, position)) != std::wstring::npos) {
			result.replace(position, marker.size(), value);
			position += value.size();
		}
	};
	replace(L"{0}", argument0);
	replace(L"{1}", argument1);
	return result;
}

[[nodiscard]] std::wstring ResolveText(const GitCommitCommandContext& context, std::string_view key,
	std::wstring_view fallback, std::wstring_view argument0 = {}, std::wstring_view argument1 = {})
{
	return ResolveText(context.interaction.text, key, fallback, argument0, argument1);
}

[[nodiscard]] GitCommitCommandResult Succeeded(std::optional<std::wstring> inputBoxValue = std::nullopt)
{
	return { EGitCommitCommandStatus::Succeeded, {}, std::move(inputBoxValue) };
}

[[nodiscard]] GitCommitCommandResult NotApplicable()
{
	return { EGitCommitCommandStatus::NotApplicable, {}, std::nullopt };
}

[[nodiscard]] GitCommitCommandResult Cancelled()
{
	return { EGitCommitCommandStatus::Cancelled, {}, std::nullopt };
}

[[nodiscard]] GitCommitCommandResult Failed(std::wstring message)
{
	return { EGitCommitCommandStatus::Failed, std::move(message), std::nullopt };
}

void Notify(const GitCommitCommandContext& context, std::wstring_view message)
{
	if (context.interaction.message) {
		context.interaction.message(message);
	}
}

//! `path.basename`, matching the stage commands: a confirmation names the file.
[[nodiscard]] std::wstring BaseName(std::wstring_view path)
{
	const auto separator = path.find_last_of(L"/\\");
	return std::wstring(separator == std::wstring_view::npos ? path : path.substr(separator + 1));
}

//! Keep upstream's ASCII-only Windows path comparison even for a multi-file
//! host: slash direction and letter case do not change staged membership.
[[nodiscard]] wchar_t PathChar(wchar_t ch) noexcept
{
	if (ch == L'/') return L'\\';
	return ch >= L'A' && ch <= L'Z' ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
}

void RetainStagedDocuments(const GitCommitRepositoryState& state, std::vector<std::wstring>& documents)
{
	if (documents.empty()) return;
	if (documents.size() == 1) {
		// The native editor hosts one document. Do not index every path for it.
		const auto& path = documents.front();
		if (std::ranges::any_of(state.stagedPaths, [&](const auto& staged) {
			return std::ranges::equal(staged, path, [](wchar_t a, wchar_t b) { return PathChar(a) == PathChar(b); });
		})) return;
		documents.clear();
		return;
	}

	const auto key = [](std::wstring path) {
		std::transform(path.begin(), path.end(), path.begin(), PathChar);
		return path;
	};
	std::unordered_set<std::wstring> staged;
	staged.reserve(state.StagedCount());
	std::ranges::transform(state.stagedPaths, std::inserter(staged, staged.end()), key);
	std::erase_if(documents, [&](const auto& document) { return !staged.contains(key(document)); });
}

[[nodiscard]] bool PathExists(const std::wstring& path)
{
	return !path.empty() && ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

//!
//! @brief The metadata directory, asked of git rather than assembled by hand.
//!
//! Upstream joins `<root>/.git/<name>` literally, which names the wrong
//! directory in a linked worktree, where `.git` is a file pointing elsewhere and
//! the in-progress state is per-worktree. One `--absolute-git-dir` answers that
//! correctly and costs one invocation instead of one per probed name.
//!
[[nodiscard]] std::wstring AbsoluteGitDirectory(const GitCommitCommandContext& context)
{
	const auto result = context.run({ L"rev-parse", L"--absolute-git-dir" }, {});
	if (!result.ExitedWithZero()) return {};
	auto directory = DecodeGitOutput(result.OutputBytes());
	while (!directory.empty() && (directory.back() == L'\n' || directory.back() == L'\r')) {
		directory.pop_back();
	}
	if (!directory.empty() && directory.back() != L'/' && directory.back() != L'\\') {
		directory += L'/';
	}
	return directory;
}

//! The two in-progress states upstream reads off the filesystem.
struct GitInProgressState final {
	bool merge{};
	bool rebase{};
};

[[nodiscard]] GitInProgressState ReadInProgressState(const GitCommitCommandContext& context)
{
	GitInProgressState state;
	const auto directory = AbsoluteGitDirectory(context);
	if (directory.empty()) return state;
	// `isMergeInProgress`.
	state.merge = PathExists(directory + L"MERGE_HEAD");
	// `getRebaseCommit` requires one of the rebase state directories before it
	// trusts `REBASE_HEAD`, because that file can outlive the rebase that wrote
	// it and a stale one would refuse a perfectly ordinary commit.
	state.rebase = (PathExists(directory + L"rebase-apply") || PathExists(directory + L"rebase-merge"))
		&& PathExists(directory + L"REBASE_HEAD");
	return state;
}

//! Run one chunked pathspec invocation set, stopping at the first failure.
[[nodiscard]] GitCommitCommandResult RunPaths(const GitCommitCommandContext& context,
	const std::vector<std::wstring>& prefix, const std::vector<std::wstring>& paths)
{
	const auto limits = GitPathChunkLimits::ForRepository(context.repositoryRoot);
	for (const auto& arguments : BuildGitPathChunks(prefix, paths, limits)) {
		const auto result = context.run(arguments, {});
		if (!result.ExitedWithZero()) {
			auto message = DescribeGitFailure(result, context.interaction.text);
			Notify(context, message);
			return Failed(std::move(message));
		}
	}
	return Succeeded();
}

//!
//! @brief `handleCommitError`, reproduced including its two configuration probes.
//!
//! Upstream matches git's own stderr first and only then asks git whether an
//! identity is configured, so a failure that merely mentions a name cannot be
//! reported as a missing identity. The probes run afterwards precisely because
//! they cost two extra invocations that most failures do not need.
//!
[[nodiscard]] std::wstring DescribeCommitFailure(
	const GitCommitCommandContext& context, const GitExecutionResult& result)
{
	const auto& stderrText = result.StandardError();
	const auto contains = [&stderrText](std::string_view needle) {
		return stderrText.find(needle) != std::string::npos;
	};
	if (contains("not possible because you have unmerged files")) {
		// Upstream maps this to `UnmergedChanges`, whose user-facing handler is the
		// generic error display; the resolution path it would point at does not
		// exist here, so git's own sentence is what the user gets.
		return DescribeGitFailure(result, context.interaction.text);
	}
	if (contains("Aborting commit due to empty commit message")) {
		return L"Commit operation was cancelled due to empty commit message.";
	}
	const auto configured = [&context](std::wstring_view key) {
		const auto probe = context.run({ L"config", L"--get-all", std::wstring(key) }, {});
		return probe.ExitedWithZero() && !probe.StandardOutput().empty();
	};
	if (!configured(L"user.name") || !configured(L"user.email")) {
		// Upstream's `NoUserNameConfigured` / `NoUserEmailConfigured` sentence,
		// minus its `Learn More` button: there is no browser route from here, and
		// a button that does nothing is worse than no button.
		return L"Make sure you configure your \"user.name\" and \"user.email\" in git.";
	}
	return DescribeGitFailure(result, context.interaction.text);
}

//! `git rev-list --parents -n 1 HEAD` yields `<commit> <parent>...`.
[[nodiscard]] std::optional<std::size_t> HeadParentCount(const GitCommitCommandContext& context)
{
	const auto result = context.run({ L"rev-list", L"--parents", L"-n", L"1", L"HEAD" }, {});
	if (!result.ExitedWithZero()) return std::nullopt;
	std::size_t tokens = 0;
	bool inToken = false;
	for (const auto byte : result.StandardOutput()) {
		const bool space = byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
		if (space) {
			inToken = false;
		} else if (!inToken) {
			inToken = true;
			++tokens;
		}
	}
	if (tokens == 0) return std::nullopt;
	return tokens - 1;
}

[[nodiscard]] std::string ToUtf8(std::wstring_view text)
{
	if (text.empty()) {
		return {};
	}
	const int required = ::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (required <= 0) {
		return {};
	}
	std::string result(static_cast<std::size_t>(required), '\0');
	::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), required, nullptr, nullptr);
	return result;
}

//! `git log -1 --format=%B`, which is the undone commit's full message. Decoded
//! through the shared `DecodeGitOutput`, so a message read here and a ref name
//! read elsewhere cannot disagree by a character.
[[nodiscard]] std::optional<std::wstring> HeadCommitMessage(const GitCommitCommandContext& context)
{
	const auto result = context.run({ L"log", L"-1", L"--format=%B" }, {});
	if (!result.ExitedWithZero()) return std::nullopt;
	auto text = DecodeGitOutput(result.OutputBytes());
	// `%B` emits a trailing newline that is not part of the message.
	while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) {
		text.pop_back();
	}
	return text;
}

} // namespace

GitCommitInvocation BuildGitCommitInvocation(std::wstring_view message, const GitCommitOptions& options)
{
	std::vector<std::wstring> args{ L"commit", L"--quiet" };
	std::optional<std::string> standardInput;

	if (!message.empty()) {
		standardInput = ToUtf8(message);
		args.push_back(L"--allow-empty-message");
		args.push_back(L"--file");
		args.push_back(L"-");
	}
	if (options.verbose) args.push_back(L"--verbose");
	// `--all` is deliberately absent even when `options.all` is set: upstream's
	// `Repository.commit` runs `git add` for it and deletes the field before
	// `Git.commit` ever sees it, so that branch is unreachable on this path.
	if (options.amend) args.push_back(L"--amend");
	if (!options.useEditor) {
		if (message.empty()) {
			if (options.amend) {
				args.push_back(L"--no-edit");
			} else {
				standardInput.emplace();
				args.push_back(L"--file");
				args.push_back(L"-");
			}
		}
		// Upstream appends this a second time when a message was given. Emitting
		// it once would be tidier and would also be a different command line.
		args.push_back(L"--allow-empty-message");
	}
	if (options.signoff) args.push_back(L"--signoff");
	if (options.signCommit.has_value()) args.push_back(*options.signCommit ? L"-S" : L"--no-gpg-sign");
	if (options.empty) args.push_back(L"--allow-empty");
	if (options.noVerify) args.push_back(L"--no-verify");
	if (options.requireUserConfig) {
		args.insert(args.begin(), { L"-c", L"user.useConfigOnly=true" });
	}
	return { std::move(args), std::move(standardInput) };
}

GitCommitRepositoryState BuildGitCommitRepositoryState(std::wstring_view repositoryRoot,
	const std::vector<GitStageResource>& resources, std::wstring_view headShortName, bool headHasCommit)
{
	std::size_t workingTreeCount = 0;
	std::vector<std::wstring> stagedPaths;
	bool anyTracked = false;
	for (const auto& resource : resources) {
		switch (resource.Group()) {
		case EGitResourceGroup::Index:
			stagedPaths.push_back(JoinRepositoryPath(repositoryRoot, resource.Path()));
			break;
		case EGitResourceGroup::WorkingTree:
			++workingTreeCount;
			if (!resource.IsUntracked()) anyTracked = true;
			break;
		case EGitResourceGroup::Merge:
		case EGitResourceGroup::Untracked:
			break;
		}
	}
	return {
		.workingTreeCount = workingTreeCount,
		.workingTreeAllUntracked = workingTreeCount > 0 && !anyTracked,
		.headHasCommit = headHasCommit,
		.headShortName = std::wstring(headShortName),
		.stagedPaths = std::move(stagedPaths),
	};
}

GitCommitPrompt BuildUnsavedDocumentsPrompt(const std::vector<std::wstring>& documents,
	const GitRefTextResolver& text)
{
	std::wstring message = documents.size() == 1
		? ResolveText(text, "GitUnsavedOne", L"The following file has unsaved changes which won't be included in the commit if you proceed: {0}.\n\nWould you like to save it before committing?", BaseName(documents.front()))
		: ResolveText(text, "GitUnsavedMany", L"There are {0} unsaved files.\n\nWould you like to save them before committing?", std::to_wstring(documents.size()));
	return { std::move(message), {}, {
		ResolveText(text, "GitSaveAllCommitChanges", L"Save All & Commit Changes"),
		ResolveText(text, "GitCommitChanges", L"Commit Changes") }, true, true };
}

GitCommitPrompt BuildNoStagedChangesPrompt(const GitRefTextResolver& text)
{
	std::wstring message = ResolveText(text, "GitNoStagedChanges", L"There are no staged changes to commit.\n\nWould you like to stage all your changes and commit them directly?");
	return { std::move(message), {}, { ResolveText(text, "GitYes", L"Yes") }, true, true };
}

GitCommitPrompt BuildNoChangesPrompt(const GitRefTextResolver& text)
{
	std::wstring message = ResolveText(text, "GitNoChanges", L"There are no changes to commit.");
	return { std::move(message), {}, { ResolveText(text, "GitCreateEmptyCommit", L"Create Empty Commit") }, false, false };
}

GitCommitPrompt BuildNoVerifyCommitPrompt(const GitRefTextResolver& text)
{
	std::wstring message = ResolveText(text, "GitNoVerifyWarning", L"You are about to commit your changes without verification, this skips pre-commit hooks and can be undesirable.\n\nAre you sure to continue?");
	return { std::move(message), {}, { ResolveText(text, "GitOk", L"OK") }, true, true };
}

GitCommitPrompt BuildUndoMergeCommitPrompt(const GitRefTextResolver& text)
{
	std::wstring message = ResolveText(text, "GitUndoMergeWarning", L"The last commit was a merge commit. Are you sure you want to undo it?");
	return { std::move(message), {}, { ResolveText(text, "GitUndoMergeCommit", L"Undo merge commit") }, true, true };
}

GitCommitCommandResult RunGitCommit(const GitCommitCommandContext& context,
	const GitCommitRepositoryState& state, std::wstring_view inputBoxValue, const GitCommitOptions& options)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitCommitNoInvoker", L"The commit command has no git invoker."));
	}
	const auto& config = context.configuration;
	auto all = options.all;
	bool empty = options.empty;

	// Upstream's `Repository.commit` never reaches `git commit` during a rebase;
	// it continues the rebase instead. Read once, before any prompt, so the user
	// is not walked through a confirmation for something that cannot happen.
	const auto inProgress = ReadInProgressState(context);
	if (inProgress.rebase) {
		auto message = ResolveText(context, "GitRebaseUnsupported",
			L"A rebase is in progress. Continuing a rebase is not supported here; use git on the command line to finish or abort it.");
		Notify(context, message);
		return { EGitCommitCommandStatus::UnsupportedRebaseInProgress, std::move(message), std::nullopt };
	}

	const bool noStagedChanges = state.StagedCount() == 0;
	const bool noUnstagedChanges = state.workingTreeCount == 0;

	if (!empty) {
		bool enableSmartCommit = config.enableSmartCommit;
		if (config.promptToSaveFilesBeforeCommit) {
			auto documents = context.interaction.dirtyDocuments ? context.interaction.dirtyDocuments() : std::vector<std::wstring>{};
			if (config.promptToSaveStagedFilesOnly || state.StagedCount() > 0) {
				RetainStagedDocuments(state, documents);
			}
			if (!documents.empty()) {
				if (!context.interaction.confirm) {
					return Failed(ResolveText(context, "GitCommitNoConfirmation", L"The commit command has no confirmation presenter."));
				}
				const auto pick = context.interaction.confirm(BuildUnsavedDocumentsPrompt(documents, context.interaction.text));
				if (!pick) return Cancelled();
				if (*pick == 0) {
					if (!context.interaction.saveDocuments || !context.interaction.saveDocuments()) {
						auto message = ResolveText(context, "GitUnsavedSaveFailed", L"The unsaved files could not be saved before committing.");
						Notify(context, message);
						return Failed(std::move(message));
					}
					// Upstream re-adds the saved documents that belong to the index
					// group, because saving them made the worktree differ from what
					// was staged and the newly written bytes must be what is
					// committed. It then recomputes both counts; that recomputation
					// cannot change any gate below, because reaching this point
					// required a non-empty index group, and every remaining gate is
					// guarded by `noStagedChanges`. Re-running `git status` here to
					// reproduce a recomputation with no observable effect would cost
					// an invocation and prove nothing.
					// A nonempty index already filtered the exact set approved above.
					if (!noStagedChanges) {
						auto staged = RunPaths(context, BuildStagePrefix(false), documents);
						if (!staged.Succeeded()) return staged;
					}
				} else if (*pick != 1) {
					return Cancelled();
				}
			}
		}

		if (!noUnstagedChanges && noStagedChanges && !enableSmartCommit
			&& all == EGitCommitAll::None && !options.amend) {
			if (!config.suggestSmartCommit) return NotApplicable();
			if (!context.interaction.confirm) {
				return Failed(ResolveText(context, "GitCommitNoConfirmation", L"The commit command has no confirmation presenter."));
			}
			const auto pick = context.interaction.confirm(BuildNoStagedChangesPrompt(context.interaction.text));
			if (!pick) return Cancelled();
			enableSmartCommit = true;
		}

		if (enableSmartCommit && all == EGitCommitAll::None) {
			all = noStagedChanges ? EGitCommitAll::All : EGitCommitAll::None;
		}
	}

	const bool useEditor = options.useEditor || config.useEditorAsCommitInput;

	if (((noStagedChanges && noUnstagedChanges)
			|| (all == EGitCommitAll::None && noStagedChanges)
			|| (noStagedChanges && config.smartCommitChangesTrackedOnly && state.workingTreeAllUntracked))
		&& !options.amend && !empty && !inProgress.merge) {
		if (!context.interaction.confirm) {
			return Failed(ResolveText(context, "GitCommitNoConfirmation", L"The commit command has no confirmation presenter."));
		}
		const auto pick = context.interaction.confirm(BuildNoChangesPrompt(context.interaction.text));
		if (!pick) return NotApplicable();
		empty = true;
	}

	if (options.noVerify) {
		if (!config.allowNoVerifyCommit) {
			auto message = ResolveText(context, "GitNoVerifyDisabled",
			L"Commits without verification are not allowed, please enable them with the \"git.allowNoVerifyCommit\" setting.");
			Notify(context, message);
			return Failed(std::move(message));
		}
		if (config.confirmNoVerifyCommit) {
			if (!context.interaction.confirm) {
				return Failed(ResolveText(context, "GitCommitNoConfirmation", L"The commit command has no confirmation presenter."));
			}
			const auto pick = context.interaction.confirm(BuildNoVerifyCommitPrompt(context.interaction.text));
			if (!pick) return Cancelled();
		}
	}

	// `getCommitMessage`. The box wins; an empty box goes to the prompt, except
	// for an amend over an existing commit, where upstream deliberately yields no
	// message so `--amend --no-edit` keeps the previous one.
	std::wstring message(inputBoxValue);
	if (message.empty() && !config.useEditorAsCommitInput && !(options.amend && state.headHasCommit)) {
		if (!context.interaction.promptForMessage) {
			return Failed(ResolveText(context, "GitCommitNoMessagePrompt", L"The commit command has no commit-message prompt."));
		}
		const auto placeholder = state.headShortName.empty()
			? ResolveText(context, "GitCommitMessage", L"Commit message")
			: ResolveText(context, "GitCommitMessageOnBranch", L"Message (commit on \"{0}\")", state.headShortName);
		const auto typed = context.interaction.promptForMessage(placeholder,
			ResolveText(context, "GitCommitMessagePrompt", L"Please provide a commit message"));
		if (!typed) return Cancelled();
		message = *typed;
	}
	if (message.empty() && !options.amend && !useEditor) {
		return NotApplicable();
	}

	if (all != EGitCommitAll::None
		&& (config.smartCommitChangesTrackedOnly || config.untrackedChangesSeparated)) {
		all = EGitCommitAll::Tracked;
	}

	// `Repository.commit`'s staging step. `add([], …)` is `add -A -- .` upstream,
	// so the whole worktree is staged rather than a listing of known rows; a file
	// changed since the last refresh is therefore included, exactly as upstream.
	if (all != EGitCommitAll::None) {
		auto staged = RunPaths(context, BuildStagePrefix(all == EGitCommitAll::Tracked), { L"." });
		if (!staged.Succeeded()) return staged;
	}

	const auto invocation = BuildGitCommitInvocation(message, {
		.all = all, .amend = options.amend, .signoff = options.signoff || config.alwaysSignOff,
		.empty = empty, .noVerify = options.noVerify,
		.verbose = options.verbose || (config.useEditorAsCommitInput && config.verboseCommit),
		.useEditor = useEditor,
		.signCommit = config.enableCommitSigning ? std::optional<bool>(true) : std::nullopt,
		.requireUserConfig = config.requireUserConfig,
	});
	const auto result = context.run(invocation.arguments, invocation.InputBytes());
	if (!result.ExitedWithZero()) {
		auto failure = DescribeCommitFailure(context, result);
		Notify(context, failure);
		return Failed(std::move(failure));
	}
	// `commitOperationCleanup` resets the box to `getInputTemplate()`. Reading
	// `commit.template` is not implemented, so the reset is to empty; the
	// divergence is recorded in this subsystem's `CLAUDE.md`.
	return Succeeded(std::wstring{});
}

GitCommitCommandResult RunGitUndoCommit(
	const GitCommitCommandContext& context, const GitCommitRepositoryState& state)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitUndoNoInvoker", L"The undo command has no git invoker."));
	}
	if (!state.headHasCommit) {
		auto message = std::wstring(L"Can't undo because HEAD doesn't point to any commit.");
		Notify(context, message);
		return NotApplicable();
	}

	const auto parents = HeadParentCount(context);
	if (!parents) {
		auto message = std::wstring(L"The commit to undo could not be read.");
		Notify(context, message);
		return Failed(std::move(message));
	}
	// Read the message before the reset, because afterwards HEAD names a
	// different commit and the text the box must be restored to is gone.
	const auto restored = HeadCommitMessage(context);

	if (*parents > 1) {
		if (!context.interaction.confirm) {
			return Failed(L"The undo command has no confirmation presenter.");
		}
		const auto pick = context.interaction.confirm(BuildUndoMergeCommitPrompt(context.interaction.text));
		if (!pick) return Cancelled();
	}

	// A soft reset leaves the content staged. The first commit has no parent,
	// so it instead removes HEAD. In either case a failed ref change is terminal:
	// it must never fall through to the unborn-branch unstage operation.
	const bool firstCommit = *parents == 0;
	const auto headChange = firstCommit
		? context.run({ L"update-ref", L"-d", L"HEAD" }, {})
		: context.run({ L"reset", L"--soft", L"HEAD~" }, {});
	if (!headChange.ExitedWithZero()) {
		auto failure = DescribeGitFailure(headChange, context.interaction.text);
		Notify(context, failure);
		return Failed(std::move(failure));
	}
	if (firstCommit) {
		auto unstaged = RunPaths(context, BuildUnstagePrefix(false), { L"." });
		if (!unstaged.Succeeded()) return unstaged;
	}

	return Succeeded(restored.value_or(std::wstring{}));
}

} // namespace workbench::scm
