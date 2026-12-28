/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitStageCommands.h"

#include "workbench/commands/CommandArgumentsJson.h"
#include "workbench/scm/GitFailureText.h"

#include <algorithm>
#include <iterator>
#include <numeric>
#include <unordered_set>
#include <utility>

namespace workbench::scm {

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

[[nodiscard]] std::wstring ResolveText(const GitStageCommandContext& context, std::string_view key,
	std::wstring_view fallback, std::wstring_view argument0 = {}, std::wstring_view argument1 = {})
{
	return ResolveText(context.text, key, fallback, argument0, argument1);
}

//! A quoted `git.exe` path becomes argv[0] ahead of everything this file builds.
constexpr std::size_t kProgramNameAllowance = 512;

[[nodiscard]] GitStageCommandResult Succeeded()
{
	return { EGitStageCommandStatus::Succeeded, {} };
}

[[nodiscard]] GitStageCommandResult NotApplicable()
{
	return { EGitStageCommandStatus::NotApplicable, {} };
}

[[nodiscard]] GitStageCommandResult Cancelled()
{
	return { EGitStageCommandStatus::Cancelled, {} };
}

[[nodiscard]] GitStageCommandResult Failed(std::wstring message)
{
	return { EGitStageCommandStatus::Failed, std::move(message) };
}

void Notify(const GitStageCommandContext& context, std::wstring_view message)
{
	if (context.message) {
		context.message(message);
	}
}

//! `path.basename`. Upstream's confirmations name the file, not its path, so a
//! deeply nested path cannot push the verb off the end of the dialog.
[[nodiscard]] std::wstring BaseName(std::wstring_view path)
{
	const auto separator = path.find_last_of(L"/\\");
	return std::wstring(separator == std::wstring_view::npos ? path : path.substr(separator + 1));
}

[[nodiscard]] std::wstring Count(std::size_t value)
{
	return std::to_wstring(value);
}

[[nodiscard]] std::vector<std::wstring> PathsOf(const std::vector<GitStageResource>& resources)
{
	std::vector<std::wstring> paths;
	paths.reserve(resources.size());
	std::ranges::transform(resources, std::back_inserter(paths), &GitStageResource::Path);
	return paths;
}

//! Both the confirmation and the actual discard use the same status split.
//! A mixed-in untracked row has no index entry, regardless of its group.
[[nodiscard]] auto SplitDiscardTargets(const std::vector<GitStageResource>& resources)
{
	std::vector<GitStageResource> tracked;
	std::vector<GitStageResource> untracked;
	for (const auto& resource : resources) {
		(resource.IsUntracked() ? untracked : tracked).push_back(resource);
	}
	return std::pair{ std::move(tracked), std::move(untracked) };
}

//! The quoted width one argument adds, including its separating space.
[[nodiscard]] std::size_t QuotedWidth(std::wstring_view value)
{
	return QuoteGitArgument(value).size() + 1;
}

//! Upstream's `getDiscardUntrackedChangesDialogDetails`, returned as its triple.
struct UntrackedDialogDetails final {
	const std::wstring message;
	const std::wstring detail;
	const std::wstring primaryAction;
};

[[nodiscard]] UntrackedDialogDetails BuildUntrackedDialogDetails(
	const std::vector<GitStageResource>& resources, bool toTrash, const GitRefTextResolver& text)
{
	const auto count = resources.size();
	// Only the permanent path carries the warning; the Recycle Bin path is
	// recoverable, and saying otherwise would train the user to ignore it.
	std::wstring warning;
	if (!toTrash) {
		warning = count == 1
			? ResolveText(text, "GitIrreversibleOne", L"\n\nThis is IRREVERSIBLE!\nThis file will be FOREVER LOST if you proceed.")
			: ResolveText(text, "GitIrreversibleMany", L"\n\nThis is IRREVERSIBLE!\nThese files will be FOREVER LOST if you proceed.");
	}

	auto message = count == 1
		? ResolveText(text, "GitDeleteUntrackedOne", L"Are you sure you want to DELETE the following untracked file: '{0}'?", BaseName(resources.front().Path())) + warning
		: ResolveText(text, "GitDeleteUntrackedMany", L"Are you sure you want to DELETE the {0} untracked files?", Count(count)) + warning;
	if (toTrash) {
		// This build is Windows-only, so upstream's `isWindows` branch is the
		// only reachable one and the Trash wording never applies.
		auto detail = count == 1
			? ResolveText(text, "GitRestoreOneRecycleBin", L"You can restore this file from the Recycle Bin.")
			: ResolveText(text, "GitRestoreManyRecycleBin", L"You can restore these files from the Recycle Bin.");
		return { std::move(message), std::move(detail),
			ResolveText(text, "GitMoveToRecycleBin", L"Move to Recycle Bin") };
	}
	return { std::move(message), {}, count == 1
		? ResolveText(text, "GitDeleteFile", L"Delete File")
		: ResolveText(text, "GitDeleteAllFiles", L"Delete All {0} Files", Count(count)) };
}

//! Whether HEAD names a commit, decided the way `Git.revert` decides it.
[[nodiscard]] bool RepositoryHasCommits(const GitStageCommandContext& context)
{
	const auto result = context.run({ L"branch" });
	if (!result.ExitedWithZero()) {
		// The probe itself failed, so nothing is known about HEAD. The reset
		// form is the one that applies to every repository that has ever
		// committed; guessing the unborn form instead would unstage by removing
		// paths from the index of a repository that has a HEAD to reset to.
		return true;
	}
	return std::any_of(result.StandardOutput().begin(), result.StandardOutput().end(), [](std::uint8_t byte) {
		return byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n';
	});
}

//!
//! @brief Run every chunk, stopping at the first failure.
//!
//! A later chunk failing leaves the earlier ones applied. Upstream has exactly
//! the same property — it awaits its chunks in sequence — and the alternative,
//! rolling back a partially applied index, is not something git offers. The
//! reported failure is therefore "some of this did not happen", which is why the
//! caller surfaces git's own reason rather than a generic sentence.
//!
[[nodiscard]] GitStageCommandResult RunChunks(const GitStageCommandContext& context,
	const std::vector<std::wstring>& prefix, const std::vector<std::wstring>& paths)
{
	const auto limits = GitPathChunkLimits::ForRepository(context.repositoryRoot);
	for (const auto& arguments : BuildGitPathChunks(prefix, paths, limits)) {
		const auto result = context.run(arguments);
		if (!result.ExitedWithZero()) {
			auto message = DescribeGitFailure(result, context.text);
			Notify(context, message);
			return Failed(std::move(message));
		}
	}
	return Succeeded();
}

//! Reproduces `Repository._clean`: the Recycle Bin first, and a permanent delete
//! only after the user confirms it for the exact paths the bin refused.
[[nodiscard]] GitStageCommandResult DiscardUntracked(
	const GitStageCommandContext& context, const std::vector<GitStageResource>& resources, bool toTrash)
{
	if (!toTrash) {
		return RunChunks(context, BuildCleanPrefix(), PathsOf(resources));
	}

	std::vector<std::wstring> absolute;
	absolute.reserve(resources.size());
	std::ranges::transform(resources, std::back_inserter(absolute), [&](const auto& resource) {
		return JoinRepositoryPath(context.repositoryRoot, resource.Path());
	});
	const auto refused = context.trash(absolute);
	if (refused.empty()) {
		return Succeeded();
	}

	// Match only the refused inputs, preserving the selection order and
	// multiplicity. A shell can decline every item in a large selection.
	const std::unordered_set<std::wstring_view> failed(refused.begin(), refused.end());
	std::vector<GitStageResource> remaining;
	for (std::size_t index = 0; index < resources.size(); ++index) {
		if (failed.contains(absolute[index])) {
			remaining.push_back(resources[index]);
		}
	}
	if (remaining.empty()) {
		// The deleter named paths it was never given. Treating that as "nothing
		// left to do" is the safe reading: it cannot justify deleting anything.
		return Succeeded();
	}

	const auto prompt = BuildTrashFallbackPrompt(remaining, context.text);
	const auto chosen = context.confirm(prompt);
	if (!chosen.has_value() || *chosen >= prompt.choices.size()) {
		return Cancelled();
	}
	return RunChunks(context, BuildCleanPrefix(), PathsOf(prompt.choices[*chosen].Resources()));
}

} // namespace

GitPathChunkLimits GitPathChunkLimits::ForRepository(std::wstring_view repositoryRoot)
{
	// `BuildEffectiveGitArguments` prepends `-C <root>` after a chunk is built,
	// and the runner checks its limits against that composed vector.
	const std::size_t reserved =
		QuotedWidth(L"-C") + QuotedWidth(repositoryRoot) + kProgramNameAllowance;
	return {
		kMaximumGitArguments > 2 ? kMaximumGitArguments - 2 : 1,
		kMaximumGitCommandLineLength > reserved ? kMaximumGitCommandLineLength - reserved : 1,
	};
}

std::vector<std::vector<std::wstring>> BuildGitPathChunks(const std::vector<std::wstring>& prefix,
	const std::vector<std::wstring>& paths, const GitPathChunkLimits& limits)
{
	std::vector<std::vector<std::wstring>> chunks;
	const auto prefixWidth = std::accumulate(prefix.begin(), prefix.end(), std::size_t{},
		[](std::size_t width, const auto& argument) { return width + QuotedWidth(argument); });
	if (paths.empty()) {
		chunks.push_back(prefix);
		return chunks;
	}

	std::vector<std::wstring> current = prefix;
	std::size_t width = prefixWidth;
	for (const auto& path : paths) {
		const auto pathWidth = QuotedWidth(path);
		const bool holdsPath = current.size() > prefix.size();
		const bool overflows = current.size() + 1 > limits.maximumArguments
			|| width + pathWidth > limits.maximumCommandLineLength;
		if (holdsPath && overflows) {
			chunks.push_back(std::move(current));
			current = prefix;
			width = prefixWidth;
		}
		current.push_back(path);
		width += pathWidth;
	}
	chunks.push_back(std::move(current));
	return chunks;
}

std::vector<std::wstring> BuildStagePrefix(bool updateOnly)
{
	return { L"add", updateOnly ? L"-u" : L"-A", L"--" };
}

std::vector<std::wstring> BuildUnstagePrefix(bool hasCommits)
{
	if (hasCommits) {
		return { L"reset", L"-q", L"HEAD", L"--" };
	}
	return { L"rm", L"--cached", L"-r", L"--" };
}

std::vector<std::wstring> BuildDiscardCheckoutPrefix()
{
	return { L"checkout", L"-q", L"--" };
}

std::vector<std::wstring> BuildCleanPrefix()
{
	return { L"clean", L"-f", L"-q", L"--" };
}

std::vector<GitStageResource> SelectStageableResources(const std::vector<GitStageResource>& resources)
{
	std::vector<GitStageResource> selected;
	std::ranges::copy_if(resources, std::back_inserter(selected), [](const auto& resource) {
		return resource.Group() == EGitResourceGroup::WorkingTree || resource.Group() == EGitResourceGroup::Untracked;
	});
	return selected;
}

std::vector<GitStageResource> SelectUnstageableResources(const std::vector<GitStageResource>& resources)
{
	std::vector<GitStageResource> selected;
	std::ranges::copy_if(resources, std::back_inserter(selected), [](const auto& resource) {
		return resource.Group() == EGitResourceGroup::Index;
	});
	return selected;
}

std::vector<GitStageResource> SelectDiscardableResources(const std::vector<GitStageResource>& resources)
{
	return SelectStageableResources(resources);
}

bool HasMergeResource(const std::vector<GitStageResource>& resources) noexcept
{
	return std::any_of(resources.begin(), resources.end(),
		[](const GitStageResource& resource) { return resource.Group() == EGitResourceGroup::Merge; });
}

GitDiscardPrompt BuildDiscardPrompt(const std::vector<GitStageResource>& resources, bool untrackedToTrash,
	const GitRefTextResolver& text)
{
	auto [tracked, untracked] = SplitDiscardTargets(resources);

	std::wstring message;
	std::vector<GitDiscardChoice> choices;
	const auto count = resources.size();

	if (untracked.empty()) {
		// `_cleanTrackedChanges`. Restoring a deleted file and discarding an edit
		// are opposite outcomes, so upstream words them differently and so does
		// this: a dialog that says "discard" while it is about to bring a file
		// back is worse than no dialog.
		const bool allDeleted = !resources.empty()
			&& std::all_of(resources.begin(), resources.end(),
				[](const GitStageResource& resource) { return resource.IsDeletion(); });
		if (allDeleted) {
			message = count == 1
				? ResolveText(text, "GitRestoreOne", L"Are you sure you want to restore '{0}'?", BaseName(resources.front().Path()))
				: ResolveText(text, "GitRestoreMany", L"Are you sure you want to restore ALL {0} files?", Count(count));
			choices.emplace_back(count == 1
					? ResolveText(text, "GitRestoreFile", L"Restore File")
					: ResolveText(text, "GitRestoreAllFiles", L"Restore All {0} Files", Count(count)),
				std::move(tracked));
		}
		else {
			message = count == 1
				? ResolveText(text, "GitDiscardOne", L"Are you sure you want to discard changes in '{0}'?", BaseName(resources.front().Path()))
				: ResolveText(text, "GitDiscardMany", L"Are you sure you want to discard ALL changes in {0} files?\n\nThis is IRREVERSIBLE!\nYour current working set will be FOREVER LOST if you proceed.", Count(count));
			choices.emplace_back(count == 1
					? ResolveText(text, "GitDiscardFile", L"Discard File")
					: ResolveText(text, "GitDiscardAllFiles", L"Discard All {0} Files", Count(count)),
				std::move(tracked));
		}
		return { std::move(message), {}, std::move(choices) };
	}

	const auto details = BuildUntrackedDialogDetails(untracked, untrackedToTrash, text);
	if (tracked.empty()) {
		// `_cleanUntrackedChanges`, which is the one case that passes a detail.
		choices.emplace_back(details.primaryAction, std::move(untracked));
		return { details.message, details.detail, std::move(choices) };
	}

	// `_cleanAll`'s mixed branch. Its two buttons discard different sets, and
	// that difference is the whole point: the tracked files are recoverable from
	// the index while the untracked ones are not, so collapsing them into one
	// "yes" would hide the only irreversible half of the operation.
	const auto trackedMessage = tracked.size() == 1
		? ResolveText(text, "GitDiscardTrackedOne", L"\n\nAre you sure you want to discard changes in '{0}'?", BaseName(tracked.front().Path()))
		: ResolveText(text, "GitDiscardTrackedMany", L"\n\nAre you sure you want to discard ALL changes in {0} files?", Count(tracked.size()));
	message = details.message + L" " + details.detail + trackedMessage
		+ L"\n\nThis is IRREVERSIBLE!\nYour current working set will be FOREVER LOST if you proceed.";
	choices.emplace_back(tracked.size() == 1
			? ResolveText(text, "GitDiscardTrackedFile", L"Discard 1 Tracked File")
			: ResolveText(text, "GitDiscardAllTrackedFiles", L"Discard All {0} Tracked Files", Count(tracked.size())),
		std::move(tracked));
	choices.emplace_back(ResolveText(text, "GitDiscardAllFiles", L"Discard All {0} Files", Count(count)), resources);
	return { std::move(message), {}, std::move(choices) };
}

GitDiscardPrompt BuildTrashFallbackPrompt(const std::vector<GitStageResource>& resources,
	const GitRefTextResolver& text)
{
	std::vector<GitDiscardChoice> choices;
	auto message = ResolveText(text, "GitRecycleBinFailed", L"Failed to delete using the Recycle Bin. Do you want to permanently delete instead?");
	choices.emplace_back(resources.size() == 1
			? ResolveText(text, "GitDeleteFile", L"Delete File")
			: ResolveText(text, "GitDeleteAllFiles", L"Delete All {0} Files", Count(resources.size())),
		resources);
	return { std::move(message), {}, std::move(choices) };
}

std::wstring JoinRepositoryPath(std::wstring_view repositoryRoot, std::wstring_view relativePath)
{
	std::wstring joined(repositoryRoot);
	while (!joined.empty() && (joined.back() == L'\\' || joined.back() == L'/')) {
		joined.pop_back();
	}
	std::wstring_view tail = relativePath;
	while (!tail.empty() && (tail.front() == L'\\' || tail.front() == L'/')) {
		tail.remove_prefix(1);
	}
	if (joined.empty()) {
		joined.assign(tail);
	}
	else if (!tail.empty()) {
		joined.push_back(L'\\');
		joined.append(tail);
	}
	// Porcelain reports `/` separators. A git pathspec accepts them, but a shell
	// delete wants the native form, and this path only exists for that delete.
	std::replace(joined.begin(), joined.end(), L'/', L'\\');
	return joined;
}

GitStageCommandResult RunGitStage(
	const GitStageCommandContext& context, const std::vector<GitStageResource>& resources, bool updateOnly)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitStageNoInvoker", L"The stage command has no git invoker."));
	}
	if (HasMergeResource(resources)) {
		// Upstream categorizes a merge row into resolved, unresolved, and
		// deletion-conflict sets, scanning the file for conflict markers and
		// opening a picker for the deletion case. None of that exists yet, so
		// this fails closed rather than staging a file that may still hold
		// `<<<<<<<` markers.
		std::wstring message =
			ResolveText(context, "GitStageMergeUnsupported", L"Staging a file with merge conflicts is not available yet. Resolve the conflict first.");
		Notify(context, message);
		return { EGitStageCommandStatus::UnsupportedMergeConflict, std::move(message) };
	}
	const auto selected = SelectStageableResources(resources);
	if (selected.empty()) {
		return NotApplicable();
	}
	return RunChunks(context, BuildStagePrefix(updateOnly), PathsOf(selected));
}

GitStageCommandResult RunGitUnstage(
	const GitStageCommandContext& context, const std::vector<GitStageResource>& resources)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitUnstageNoInvoker", L"The unstage command has no git invoker."));
	}
	const auto selected = SelectUnstageableResources(resources);
	if (selected.empty()) {
		return NotApplicable();
	}
	return RunChunks(context, BuildUnstagePrefix(RepositoryHasCommits(context)), PathsOf(selected));
}

GitStageCommandResult RunGitUnstageAll(const GitStageCommandContext& context)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitUnstageNoInvoker", L"The unstage command has no git invoker."));
	}
	// Upstream's `revert([])`: one whole-index reset, not a listing of every
	// staged path. The distinction matters for an index holding more paths than
	// one command line can carry.
	return RunChunks(context, BuildUnstagePrefix(RepositoryHasCommits(context)), { L"." });
}

GitStageCommandResult RunGitDiscard(
	const GitStageCommandContext& context, const std::vector<GitStageResource>& resources)
{
	if (!context.run) {
		return Failed(ResolveText(context, "GitDiscardNoInvoker", L"The discard command has no git invoker."));
	}
	if (!context.confirm) {
		// Never silently discard. A missing confirmation presenter is a
		// composition defect, and the safe reading of it is "do nothing".
		return Failed(ResolveText(context, "GitDiscardNoConfirmation", L"The discard command has no confirmation presenter."));
	}
	const auto selected = SelectDiscardableResources(resources);
	if (selected.empty()) {
		return NotApplicable();
	}

	const bool toTrash = static_cast<bool>(context.trash);
	const auto prompt = BuildDiscardPrompt(selected, toTrash, context.text);
	const auto chosen = context.confirm(prompt);
	if (!chosen.has_value() || *chosen >= prompt.choices.size()) {
		return Cancelled();
	}
	const auto& confirmed = prompt.choices[*chosen].Resources();
	if (confirmed.empty()) {
		return NotApplicable();
	}

	const auto [toCheckout, toClean] = SplitDiscardTargets(confirmed);

	// Upstream's order: the untracked deletion first, then the tracked restore.
	// A cancelled Recycle Bin fallback does not abort the restore — upstream's
	// `_clean` simply returns — but the overall result stays `Cancelled`, so the
	// caller never reports that everything the user asked for happened.
	bool cancelled = false;
	if (!toClean.empty()) {
		const auto result = DiscardUntracked(context, toClean, toTrash);
		switch (result.status) {
		case EGitStageCommandStatus::Succeeded:
			break;
		case EGitStageCommandStatus::Cancelled:
			cancelled = true;
			break;
		default:
			return result;
		}
	}
	if (!toCheckout.empty()) {
		auto result = RunChunks(context, BuildDiscardCheckoutPrefix(), PathsOf(toCheckout));
		if (!result.Succeeded()) {
			return result;
		}
	}
	return cancelled ? Cancelled() : Succeeded();
}

namespace {

using commands::json::AppendEscaped;
using commands::json::Expect;
using commands::json::ReadBoolean;
using commands::json::ReadString;
using commands::json::SkipWhitespace;
using commands::json::ToUtf8;
using commands::json::ToWideStrict;

[[nodiscard]] std::string_view GroupToken(EGitResourceGroup group) noexcept
{
	switch (group) {
	case EGitResourceGroup::Merge:
		return kGitStageGroupTokenMerge;
	case EGitResourceGroup::Index:
		return kGitStageGroupTokenIndex;
	case EGitResourceGroup::Untracked:
		return kGitStageGroupTokenUntracked;
	case EGitResourceGroup::WorkingTree:
	default:
		return kGitStageGroupTokenWorkingTree;
	}
}

[[nodiscard]] std::optional<EGitResourceGroup> GroupFromToken(std::string_view token) noexcept
{
	if (token == kGitStageGroupTokenMerge) return EGitResourceGroup::Merge;
	if (token == kGitStageGroupTokenIndex) return EGitResourceGroup::Index;
	if (token == kGitStageGroupTokenWorkingTree) return EGitResourceGroup::WorkingTree;
	if (token == kGitStageGroupTokenUntracked) return EGitResourceGroup::Untracked;
	return std::nullopt;
}


} // namespace

std::string BuildGitStageArguments(const std::vector<GitStageResource>& resources)
{
	std::string json;
	json += '[';
	bool first = true;
	for (const auto& resource : resources) {
		if (!first) {
			json += ',';
		}
		first = false;
		json += "{\"group\":\"";
		json += GroupToken(resource.Group());
		json += "\",\"path\":\"";
		AppendEscaped(json, ToUtf8(resource.Path()));
		json += "\",\"untracked\":";
		json += resource.IsUntracked() ? "true" : "false";
		json += ",\"deleted\":";
		json += resource.IsDeletion() ? "true" : "false";
		json += '}';
	}
	json += ']';
	return json;
}

std::optional<std::vector<GitStageResource>> ParseGitStageArguments(std::string_view argumentsJson)
{
	std::size_t index = 0;
	SkipWhitespace(argumentsJson, index);
	if (index >= argumentsJson.size()) {
		// The argument-less invocation, not a malformed payload.
		return std::vector<GitStageResource>{};
	}
	if (!Expect(argumentsJson, index, '[')) {
		return std::nullopt;
	}

	std::vector<GitStageResource> resources;
	SkipWhitespace(argumentsJson, index);
	if (index < argumentsJson.size() && argumentsJson[index] == ']') {
		++index;
		SkipWhitespace(argumentsJson, index);
		return index == argumentsJson.size() ? std::optional{ std::move(resources) } : std::nullopt;
	}

	while (true) {
		if (resources.size() >= kMaximumGitStageArgumentResources) {
			return std::nullopt;
		}
		if (!Expect(argumentsJson, index, '{')) {
			return std::nullopt;
		}
		std::optional<std::wstring> path;
		std::optional<EGitResourceGroup> group;
		bool untracked = false;
		bool isDeletion = false;
		SkipWhitespace(argumentsJson, index);
		if (index < argumentsJson.size() && argumentsJson[index] == '}') {
			// Neither required member is present.
			return std::nullopt;
		}
		while (true) {
			SkipWhitespace(argumentsJson, index);
			std::string key;
			if (!ReadString(argumentsJson, index, key)) {
				return std::nullopt;
			}
			if (!Expect(argumentsJson, index, ':')) {
				return std::nullopt;
			}
			SkipWhitespace(argumentsJson, index);
			if (key == "path") {
				std::string raw;
				if (!ReadString(argumentsJson, index, raw)) {
					return std::nullopt;
				}
				if (raw.empty() || raw.size() > kMaximumGitArgumentLength) {
					return std::nullopt;
				}
				auto wide = ToWideStrict(raw);
				if (!wide.has_value() || wide->empty()) {
					return std::nullopt;
				}
				path = std::move(wide);
			} else if (key == "group") {
				std::string raw;
				if (!ReadString(argumentsJson, index, raw)) {
					return std::nullopt;
				}
				group = GroupFromToken(raw);
				if (!group.has_value()) {
					return std::nullopt;
				}
			} else if (key == "untracked") {
				if (!ReadBoolean(argumentsJson, index, untracked)) {
					return std::nullopt;
				}
			} else if (key == "deleted") {
				if (!ReadBoolean(argumentsJson, index, isDeletion)) {
					return std::nullopt;
				}
			} else {
				// An unknown key means the producer and this parser disagree about
				// what the operand is. Skipping it would act on a selection nobody
				// described.
				return std::nullopt;
			}
			SkipWhitespace(argumentsJson, index);
			if (index < argumentsJson.size() && argumentsJson[index] == ',') {
				++index;
				continue;
			}
			break;
		}
		if (!Expect(argumentsJson, index, '}')) {
			return std::nullopt;
		}
		if (!path || !group) {
			return std::nullopt;
		}
		resources.emplace_back(std::move(*path), *group, untracked, isDeletion);

		SkipWhitespace(argumentsJson, index);
		if (index < argumentsJson.size() && argumentsJson[index] == ',') {
			++index;
			continue;
		}
		break;
	}

	if (!Expect(argumentsJson, index, ']')) {
		return std::nullopt;
	}
	SkipWhitespace(argumentsJson, index);
	if (index != argumentsJson.size()) {
		return std::nullopt;
	}
	return resources;
}

} // namespace workbench::scm
