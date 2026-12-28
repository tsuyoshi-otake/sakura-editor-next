/*! @file
 * @brief `git.commit`, `git.commitAmend`, and `git.undoCommit`.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/scm/GitCommandRunner.h"
#include "workbench/scm/GitPrompt.h"
#include "workbench/scm/GitRefModel.h"
#include "workbench/scm/GitStageCommands.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace workbench::scm {

//!
//! @brief The `git.*` settings the commit path reads, with upstream's defaults.
//!
//! Upstream reads each of these from `workspace.getConfiguration('git')` at the
//! moment of the command. There is no configuration reader on this path yet, so
//! the defaults are stated here as data rather than as scattered literals: the
//! value that will later come from Settings has exactly one place to arrive.
//!
struct GitCommitConfiguration final {
	//! `git.enableSmartCommit`. False upstream: with nothing staged, committing
	//! asks first instead of silently staging everything.
	const bool enableSmartCommit{ false };
	//! `git.suggestSmartCommit`. True upstream, and what makes that question appear.
	const bool suggestSmartCommit{ true };
	//! `git.smartCommitChanges`. `all` upstream; `tracked` excludes untracked files.
	const bool smartCommitChangesTrackedOnly{ false };
	//! `git.untrackedChanges` being other than `mixed`, which forces `add -u`.
	const bool untrackedChangesSeparated{ false };
	//! `git.enableCommitSigning`. False leaves the signing option unspecified.
	const bool enableCommitSigning{ false };
	//! `git.alwaysSignOff`. False upstream.
	const bool alwaysSignOff{ false };
	//! `git.verboseCommit`. False upstream, and only meaningful with an editor.
	const bool verboseCommit{ false };
	//! `git.requireGitUserConfig`. True upstream, which splices
	//! `-c user.useConfigOnly=true` so an unconfigured identity fails loudly
	//! instead of recording a guessed `user@hostname` author.
	const bool requireUserConfig{ true };
	//!
	//! @brief `git.useEditorAsCommitInput`.
	//!
	//! Upstream's default is **true**, and this is the one deliberate divergence:
	//! that path hands `GIT_EDITOR` to git and hosts the resulting `COMMIT_EDITMSG`
	//! buffer as an editor tab whose save/close completes the commit. That editor
	//! hosting is not implemented here, so enabling it would leave a `git commit`
	//! waiting on an editor that never opens. Setting it false selects upstream's
	//! own `!useEditorAsCommitInput` branch — a real upstream code path, not an
	//! invented one — where the message comes from the input box or a prompt.
	//!
	const bool useEditorAsCommitInput{ false };
	//! `git.allowNoVerifyCommit`. False upstream, which refuses `--no-verify`
	//! outright rather than quietly skipping the repository's pre-commit hooks.
	const bool allowNoVerifyCommit{ false };
	//! `git.confirmNoVerifyCommit`. True upstream, and only reachable once the
	//! setting above has been turned on.
	const bool confirmNoVerifyCommit{ true };
	//! `git.promptToSaveFilesBeforeCommit`. `always` upstream; `staged` narrows the
	//! prompt to documents that are actually staged, `never` suppresses it.
	const bool promptToSaveFilesBeforeCommit{ true };
	//! `git.promptToSaveFilesBeforeCommit === 'staged'`.
	const bool promptToSaveStagedFilesOnly{ false };

	[[nodiscard]] bool operator==(const GitCommitConfiguration& other) const
	{
		return enableSmartCommit == other.enableSmartCommit && suggestSmartCommit == other.suggestSmartCommit
			&& smartCommitChangesTrackedOnly == other.smartCommitChangesTrackedOnly && untrackedChangesSeparated == other.untrackedChangesSeparated
			&& enableCommitSigning == other.enableCommitSigning && alwaysSignOff == other.alwaysSignOff
			&& verboseCommit == other.verboseCommit && requireUserConfig == other.requireUserConfig
			&& useEditorAsCommitInput == other.useEditorAsCommitInput && allowNoVerifyCommit == other.allowNoVerifyCommit
			&& confirmNoVerifyCommit == other.confirmNoVerifyCommit && promptToSaveFilesBeforeCommit == other.promptToSaveFilesBeforeCommit
			&& promptToSaveStagedFilesOnly == other.promptToSaveStagedFilesOnly;
	}
};

//! Upstream's `CommitOptions.all`, which is `boolean | 'tracked'`.
enum class EGitCommitAll : std::uint8_t {
	None,
	All,
	Tracked,
};

//! The post-commit operation carried by the action button's `git.commit` call.
enum class EGitPostCommitCommand : std::uint8_t {
	None,
	Push,
	Sync,
};

//!
//! @brief Decodes the compact post-commit payload published by the native
//! action button.
//!
//! The local composition boundary already owns the repository, so it projects
//! upstream's `[sourceControl, command]` arguments to `[]`, `["git.push"]`, or
//! `["git.sync"]`. Empty arguments are the ordinary Command Palette/primary
//! button invocation and mean no post-commit operation.
//!
[[nodiscard]] std::optional<EGitPostCommitCommand> ParseGitCommitPostCommandArguments(
	std::string_view argumentsJson);

//!
//! @brief Upstream's `CommitOptions`.
//!
//! `all` never reaches the git argument builder: `Repository.commit` runs
//! `git add` for it and then deletes the field before calling `Git.commit`. It
//! is carried here for the same reason upstream carries it — the staging step
//! and the smart-commit gates both read it.
//!
struct GitCommitOptions final {
	const EGitCommitAll all{ EGitCommitAll::None };
	const bool amend{};
	const bool signoff{};
	const bool empty{};
	const bool noVerify{};
	const bool verbose{};
	const bool useEditor{};
	//! `undefined` upstream means "say nothing about signing"; `false` emits
	//! `--no-gpg-sign`, which is not the same thing as saying nothing.
	const std::optional<bool> signCommit;
	const bool requireUserConfig{ true };

	[[nodiscard]] bool operator==(const GitCommitOptions& other) const
	{
		return all == other.all && amend == other.amend
			&& signoff == other.signoff && empty == other.empty
			&& noVerify == other.noVerify && verbose == other.verbose
			&& useEditor == other.useEditor && signCommit == other.signCommit
			&& requireUserConfig == other.requireUserConfig;
	}
};

//! One `git commit` invocation: its arguments and the bytes fed to its stdin.
struct GitCommitInvocation final {
	const std::vector<std::wstring> arguments;
	//! The commit message, which upstream always passes through `--file -` rather
	//! than through an argument, so no message content can be reread as an option
	//! and no command-line length limit can truncate it.
	//! An empty file and no `--file -` are distinct, including during amend.
	const std::optional<std::string> standardInput;

	[[nodiscard]] std::string_view InputBytes() const noexcept
	{
		return standardInput ? std::string_view(*standardInput) : std::string_view{};
	}

	[[nodiscard]] bool operator==(const GitCommitInvocation& other) const
	{
		return arguments == other.arguments && standardInput == other.standardInput;
	}
};

//!
//! @brief `Git.commit`'s argument construction, reproduced exactly.
//!
//! Including its oddities: with a message, `--allow-empty-message` is appended
//! once for the message and a second time on the `!useEditor` path, and upstream
//! emits both. `requireUserConfig` splices `-c user.useConfigOnly=true` ahead of
//! `commit`, which this runner then prefixes with `-C <root>`.
//!
[[nodiscard]] GitCommitInvocation BuildGitCommitInvocation(
	std::wstring_view message, const GitCommitOptions& options);

//!
//! @brief What the commit gates need to know about the repository.
//!
//! Upstream reads these off the live `Repository` object. They are a value here
//! so the orchestration below can be exercised without one.
//!
struct GitCommitRepositoryState final {
	//! `repository.indexGroup.resourceStates.length`.
	[[nodiscard]] std::size_t StagedCount() const noexcept { return stagedPaths.size(); }
	//! `repository.workingTreeGroup.resourceStates.length`.
	const std::size_t workingTreeCount{};
	//! Every working-tree row is untracked, which is upstream's
	//! `smartCommitChanges === 'tracked'` no-op condition.
	const bool workingTreeAllUntracked{};
	//! `repository.HEAD?.commit !== undefined`.
	const bool headHasCommit{};
	//! `repository.headShortName`, which names the branch in the message prompt.
	const std::wstring headShortName;
	//! Absolute paths of the Staged Changes rows. Upstream compares its dirty
	//! documents against `indexGroup.resourceStates` by path, so the identity of
	//! the staged set — not merely its size — is part of this value.
	const std::vector<std::wstring> stagedPaths;

	[[nodiscard]] bool operator==(const GitCommitRepositoryState& other) const
	{
		return workingTreeCount == other.workingTreeCount && workingTreeAllUntracked == other.workingTreeAllUntracked
			&& headHasCommit == other.headHasCommit && headShortName == other.headShortName
			&& stagedPaths == other.stagedPaths;
	}
};

//! Derive the facts above from the rows the SCM view published.
[[nodiscard]] GitCommitRepositoryState BuildGitCommitRepositoryState(
	std::wstring_view repositoryRoot,
	const std::vector<GitStageResource>& resources,
	std::wstring_view headShortName,
	bool headHasCommit);

//! The confirmation shape is not commit-specific, so it lives in `GitPrompt.h`
//! and the sync path uses the same one. The names here are kept because they say
//! which family a value belongs to at a call site.
using GitCommitPrompt = GitPrompt;
using GitCommitConfirmationPresenter = GitPromptPresenter;

//!
//! @brief `window.showInputBox`, for the case where the SCM box was left empty.
//!
//! Returns nothing when the user dismissed the box. An empty string is a
//! different answer from a dismissal and upstream treats it as one: it becomes
//! an empty commit message, which `--allow-empty-message` permits.
//!
using GitCommitMessagePrompt = std::function<std::optional<std::wstring>(
	std::wstring_view placeholder, std::wstring_view prompt)>;

//! Runs one git command, writing `standardInput` to the child and closing it.
using GitCommitInvoker = std::function<GitExecutionResult(
	const std::vector<std::wstring>& arguments, std::string_view standardInput)>;

//!
//! @brief Unsaved documents this process holds under the repository root.
//!
//! Upstream enumerates `workspace.textDocuments` and filters to dirty documents
//! inside the repository, optionally narrowing to the staged set. One editor
//! process owns one document here, so this can only ever report that document —
//! a divergence recorded in this subsystem's `CLAUDE.md` rather than papered
//! over by pretending the enumeration is complete.
//!
using GitCommitDirtyDocumentEnumerator = std::function<std::vector<std::wstring>()>;

//! Saves every document the enumerator above would report. False when any failed.
using GitCommitDocumentSaver = std::function<bool()>;

//! These callbacks describe a single editing session. Confirmation, document
//! enumeration and saving must continue to refer to that same session.
struct GitCommitInteraction final {
	const GitCommitConfirmationPresenter confirm;
	const GitStageMessagePresenter message;
	const GitCommitMessagePrompt promptForMessage;
	const GitCommitDirtyDocumentEnumerator dirtyDocuments;
	const GitCommitDocumentSaver saveDocuments;
	//! Optional localization callback for commit prompts and status messages.
	const GitRefTextResolver text;
};

/*!
	@brief Everything the commit commands need, injected. HWND-free by design.
*/
struct GitCommitCommandContext final {
	//! Absolute repository root.
	const std::wstring repositoryRoot;
	const GitCommitInvoker run;
	const GitCommitInteraction interaction;
	const GitCommitConfiguration configuration;
};

enum class EGitCommitCommandStatus : std::uint8_t {
	Succeeded,
	//! A gate upstream returns early from without saying anything: nothing to
	//! commit and the empty commit declined, or a suggestion the user turned down.
	NotApplicable,
	//! The user dismissed a confirmation or the message prompt. Not a failure.
	Cancelled,
	//! A rebase is in progress. Upstream's `Repository.commit` does not commit at
	//! all in that state — it runs `git rebase --continue`, whose conflict
	//! handling and stopped-commit model do not exist here. Committing anyway
	//! would write a commit onto a detached rebase HEAD, so this fails closed.
	UnsupportedRebaseInProgress,
	//! A git invocation did not succeed, or a required presenter was missing.
	Failed,
};

struct GitCommitCommandResult final {
	const EGitCommitCommandStatus status{ EGitCommitCommandStatus::Failed };
	//! Empty unless `status` is `Failed` or `UnsupportedRebaseInProgress`.
	const std::wstring message;
	//!
	//! @brief What the SCM input box must contain after this command.
	//!
	//! Present only when the command actually changes it: a successful commit
	//! clears it, and `git.undoCommit` restores the undone commit's message so the
	//! text is not lost. Absent means "leave the box alone", which is what keeps a
	//! failed commit from discarding the message that failed.
	//!
	const std::optional<std::wstring> inputBoxValue;

	[[nodiscard]] bool Succeeded() const noexcept { return status == EGitCommitCommandStatus::Succeeded; }
	[[nodiscard]] bool operator==(const GitCommitCommandResult& other) const
	{
		return status == other.status && message == other.message
			&& inputBoxValue == other.inputBoxValue;
	}
};

//! `'The following file has unsaved changes ...'` / `'There are {0} unsaved files.'`
[[nodiscard]] GitCommitPrompt BuildUnsavedDocumentsPrompt(const std::vector<std::wstring>& documents,
	const GitRefTextResolver& text = {});

//!
//! @brief `'There are no staged changes to commit.'`
//!
//! Upstream offers `Yes` / `Always` / `Never`, where the latter two write
//! `git.enableSmartCommit` / `git.suggestSmartCommit` to the user's Settings.
//! There is no configuration writer on this path, so those two buttons are
//! absent rather than present and inert — the same policy the SCM menus use for
//! an unroutable entry.
//!
[[nodiscard]] GitCommitPrompt BuildNoStagedChangesPrompt(const GitRefTextResolver& text = {});

//! `'There are no changes to commit.'` with `Create Empty Commit`. Informational
//! and non-modal upstream, which is why both flags are carried on the prompt.
[[nodiscard]] GitCommitPrompt BuildNoChangesPrompt(const GitRefTextResolver& text = {});

//!
//! @brief `'You are about to commit your changes without verification...'`
//!
//! Upstream offers `OK` and `OK, Don't Ask Again`; the second writes
//! `git.confirmNoVerifyCommit` to Settings, so it is absent here for the same
//! reason `Always` / `Never` are absent above.
//!
[[nodiscard]] GitCommitPrompt BuildNoVerifyCommitPrompt(const GitRefTextResolver& text = {});

//! `'The last commit was a merge commit. ...'`, shown by `git.undoCommit`.
[[nodiscard]] GitCommitPrompt BuildUndoMergeCommitPrompt(const GitRefTextResolver& text = {});

//!
//! @brief `git.commit` and `git.commitAmend`.
//!
//! Reproduces `smartCommit`'s gate order: save unsaved documents, offer to stage
//! everything when nothing is staged, resolve the message, refuse or offer an
//! empty commit, then stage and commit. `inputBoxValue` is what the SCM box
//! currently holds; an empty one sends the command to upstream's prompt path.
//!
[[nodiscard]] GitCommitCommandResult RunGitCommit(
	const GitCommitCommandContext& context,
	const GitCommitRepositoryState& state,
	std::wstring_view inputBoxValue,
	const GitCommitOptions& options);

//! `git.undoCommit`: `reset HEAD~`, or a `HEAD` deletion plus a full unstage when
//! the undone commit was the first one and has no parent to reset onto.
[[nodiscard]] GitCommitCommandResult RunGitUndoCommit(
	const GitCommitCommandContext& context, const GitCommitRepositoryState& state);

} // namespace workbench::scm
