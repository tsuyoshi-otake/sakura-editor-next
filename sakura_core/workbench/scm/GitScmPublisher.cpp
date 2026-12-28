/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitScmPublisher.h"

#include "workbench/commands/ApiCommandArguments.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <utility>

namespace workbench::scm {
namespace {

std::string ToUtf8(std::wstring_view value)
{
	if (value.empty()) return {};
	const int required = ::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
		nullptr, 0, nullptr, nullptr);
	if (required <= 0) return {};
	std::string result(static_cast<std::size_t>(required), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
		result.data(), required, nullptr, nullptr);
	return result;
}

std::wstring ToWide(std::string_view value)
{
	if (value.empty()) return {};
	const int required = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (required <= 0) return {};
	std::wstring result(static_cast<std::size_t>(required), L'\0');
	::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
		result.data(), required);
	return result;
}

//! The last path component of the repository root. Upstream's
//! `MainThreadSCMProvider` derives the provider `name` the same way when no
//! workspace folder matches the root, and the repository row renders that name.
std::wstring RepositoryName(std::wstring_view root)
{
	while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.remove_suffix(1);
	const auto separator = root.find_last_of(L"\\/");
	return std::wstring(separator == std::wstring_view::npos ? root : root.substr(separator + 1));
}

std::string LocalizedLabel(const GitDiffTextResolver& text, std::string_view key,
	std::string_view fallback)
{
	if (!text) return std::string(fallback);
	const auto value = text(key, {});
	return value.empty() ? std::string(fallback) : ToUtf8(value);
}

std::string LocalizedLabel(const GitDiffTextResolver& text, std::string_view key,
	std::wstring_view argument, std::string_view fallback)
{
	if (!text) return std::string(fallback);
	const auto value = text(key, argument);
	return value.empty() ? std::string(fallback) : ToUtf8(value);
}

//!
//! @brief Upstream's `CommandResolver.resolveChangeCommand`.
//!
//! Its title is `localize('open', "Open")` on **both** branches, so the two
//! commands share one label; what differs is which command runs and what it is
//! handed. A row whose comparison has neither side publishes no command at all,
//! which is how the view renders "there is nothing here to open" rather than
//! offering an action that would do nothing.
//!
//! This is `git.openDiffOnClick`'s default half. The former `git.openFile`
//! publication was a stand-in for a diff editor that did not exist; it does now.
//!
std::optional<ScmCommand> MakeChangeCommand(const GitDiffRow& row, std::wstring_view repositoryRoot,
	const GitDiffTextResolver& text)
{
	const auto input = ResolveGitDiffInput(row, text);
	auto title = LocalizedLabel(text, "GitScmOpen", "Open");
	switch (input.Kind()) {
	case EGitDiffCommandKind::Diff: {
		const commands::ApiDiffArguments arguments{
			BuildGitDiffEndpointUri(*input.original, repositoryRoot),
			BuildGitDiffEndpointUri(*input.modified, repositoryRoot), input.title };
		// A side whose path will not join onto the root cannot be read either, so
		// publishing the command would only move the refusal to the click.
		if (arguments.originalUri.empty() || arguments.modifiedUri.empty()) return std::nullopt;
		return ScmCommand{ "vscode.diff", std::move(title), {}, commands::BuildApiDiffArguments(arguments) };
	}
	case EGitDiffCommandKind::Open: {
		// Only a both-modified conflict explicitly requests the default editor.
		const commands::ApiOpenArguments arguments{
			BuildGitDiffEndpointUri(*input.modified, repositoryRoot),
			row.Status() == EGitFileStatus::BothModified ? std::optional<bool>(false) : std::nullopt,
			input.title };
		if (arguments.resourceUri.empty()) return std::nullopt;
		return ScmCommand{ "vscode.open", std::move(title), {}, commands::BuildApiOpenArguments(arguments) };
	}
	case EGitDiffCommandKind::None:
	default:
		break;
	}
	return std::nullopt;
}

bool HasAnyGroup(const GitScmState& state, EUntrackedChangesPolicy policy,
	bool GitResourceGroupSet::* member) noexcept
{
	return std::any_of(state.Changes().begin(), state.Changes().end(),
		[policy, member](const GitChange& change) { return ClassifyChange(change, policy).*member; });
}

//!
//! @brief The rows one already classified change publishes, in group order.
//!
//! The single enumeration every per-row derivation walks, so the resource the
//! view renders, the operand a menu names, and the diff a command opens cannot
//! describe different rows. The order is the publication's own group order,
//! which is what lets a caller pair each derived value with the resource it
//! just published.
//!
template <typename Callback>
void ForEachPublishedRow(const GitChange& change, const GitResourceGroupSet& groups, Callback&& callback)
{
	const auto visit = [&](EGitResourceGroup group, bool member) {
		if (!member) return;
		// A group whose area publishes no row has no operand and no diff
		// either. Naming a row the view never rendered would let a menu act on
		// something the user cannot see.
		const auto status = GitGroupStatus(change, group);
		if (!status) return;
		callback(group, *status);
	};
	visit(EGitResourceGroup::Merge, groups.merge);
	visit(EGitResourceGroup::Index, groups.index);
	visit(EGitResourceGroup::WorkingTree, groups.workingTree);
	visit(EGitResourceGroup::Untracked, groups.untracked);
}

//! Append one already classified change's rows as command operands.
void AppendStageResources(const GitChange& change, const GitResourceGroupSet& groups,
	std::vector<GitStageResource>& resources)
{
	ForEachPublishedRow(change, groups, [&](EGitResourceGroup group, EGitFileStatus status) {
		// `deleted` is per row, not per file: a staged deletion and an unstaged
		// one are different rows, and the discard confirmation's "restore"
		// wording follows the row it is about. Asking the same predicate the
		// view's strike-through asks keeps them from diverging.
		const bool isDeletion = IsGitFileStatusStruckThrough(status);
		resources.emplace_back(change.Path(), group, change.Untracked(), isDeletion);
	});
}

//!
//! @brief Whether this change also publishes a Staged Changes row.
//!
//! Upstream's `sanitizeRef('~')` searches `repository.indexGroup` for the path,
//! not the group the clicked row belongs to, so this is one fact per change
//! rather than one per row.
//!
bool IsStagedInIndex(const GitChange& change, const GitResourceGroupSet& groups) noexcept
{
	return groups.index && GitGroupStatus(change, EGitResourceGroup::Index).has_value();
}

} // namespace

GitResourceGroupSet ClassifyChange(const GitChange& change, EUntrackedChangesPolicy policy) noexcept
{
	GitResourceGroupSet groups;
	if (change.Conflicted()) {
		groups.merge = true;
		return groups;
	}
	if (change.Untracked()) {
		switch (policy) {
		case EUntrackedChangesPolicy::Separate: groups.untracked = true; break;
		case EUntrackedChangesPolicy::Hidden: break;
		case EUntrackedChangesPolicy::Mixed:
		default: groups.workingTree = true; break;
		}
		return groups;
	}
	if (change.IndexStatus() != L'.' && change.IndexStatus() != L'\0') groups.index = true;
	if (change.WorktreeStatus() != L'.' && change.WorktreeStatus() != L'\0') groups.workingTree = true;
	// Porcelain v2 always fills XY for a tracked change, but a caller that built a
	// GitChange by hand must still land somewhere rather than vanish.
	if (!groups.Any()) groups.workingTree = true;
	return groups;
}

std::optional<EGitFileStatus> GitGroupStatus(const GitChange& change, EGitResourceGroup group) noexcept
{
	// Only Staged Changes reads the index column. Merge Changes and Untracked
	// Changes are decided before either switch runs, so the area they pass is
	// immaterial; passing the working-tree one keeps this a single expression
	// instead of three cases that would have to agree with each other.
	return ClassifyGitFileStatus(change,
		group == EGitResourceGroup::Index ? EGitChangeArea::Index : EGitChangeArea::WorkingTree);
}

std::optional<EGitFileStatus> GitDecorationStatus(const GitChange& change,
	const GitResourceGroupSet& groups) noexcept
{
	if (groups.merge) return GitGroupStatus(change, EGitResourceGroup::Merge);
	// Upstream's map is filled index, untracked, workingTree, merge and a later
	// group overwrites an earlier one, so the worktree row wins over the index
	// row for a path that has both. It falls back rather than giving up when the
	// worktree area publishes no row at all, because the index row is then the
	// only row this file has and it is the one carrying the badge.
	if (groups.workingTree) {
		if (const auto status = GitGroupStatus(change, EGitResourceGroup::WorkingTree)) return status;
	}
	if (groups.untracked) return GitGroupStatus(change, EGitResourceGroup::Untracked);
	if (groups.index) return GitGroupStatus(change, EGitResourceGroup::Index);
	return std::nullopt;
}

std::string_view GitCheckoutStatusIcon(const GitScmState& state, EUntrackedChangesPolicy policy) noexcept
{
	if (state.Branch().empty()) return "$(git-commit)";
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::merge)) return "$(git-branch-conflicts)";
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::index)) return "$(git-branch-staged-changes)";
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::workingTree)
		|| HasAnyGroup(state, policy, &GitResourceGroupSet::untracked)) {
		return "$(git-branch-changes)";
	}
	return "$(git-branch)";
}

std::string GitHeadShortName(const GitScmState& state)
{
	if (!state.Branch().empty()) return ToUtf8(state.Branch());
	// Upstream's `headShortName` writes `substr(0, 8)` literally. It does **not**
	// read `git.commitShortHashLength`, whose default is 7 and which only governs
	// the Quick Pick's object-name descriptions. Unifying the two would make this
	// item disagree with the real VS Code status bar by one character.
	const auto commit = ToUtf8(state.Commit());
	return commit.size() > 8 ? commit.substr(0, 8) : commit;
}

std::string GitHeadLabel(const GitScmState& state, EUntrackedChangesPolicy policy)
{
	auto label = GitHeadShortName(state);
	if (label.empty()) return label;
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::workingTree)
		|| HasAnyGroup(state, policy, &GitResourceGroupSet::untracked)) {
		label.push_back('*');
	}
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::index)) label.push_back('+');
	if (HasAnyGroup(state, policy, &GitResourceGroupSet::merge)) label.push_back('!');
	return label;
}

ScmCommand BuildCheckoutStatusBarCommand(const GitScmState& state, EUntrackedChangesPolicy policy)
{
	auto label = GitHeadLabel(state, policy);
	// Upstream's label is empty only when there is no HEAD at all, and its icon
	// is empty in exactly that case too. A blank status item would be
	// unclickable, so an unborn HEAD is named rather than left as a gap.
	if (label.empty()) label = "HEAD";
	return { "git.checkout", std::string(GitCheckoutStatusIcon(state, policy)) + " " + label,
		label + ", Checkout Branch/Tag..." };
}

ScmCommand BuildSyncStatusBarCommand(const GitScmState& state)
{
	if (state.Upstream().empty()) {
		// Upstream distinguishes `Publish to {0}` from `Publish to...` by the
		// number of registered remote-source publishers. There is no publisher
		// registry here, so it uses the general form rather than naming a
		// remote it has not resolved.
		return { "git.publish", "$(cloud-upload) Publish Branch", "Publish Branch" };
	}
	std::string title = "$(sync)";
	// `syncTooltip`. The upstream ref is already the full `remote/name` string,
	// which is what upstream interpolates into these two placeholders.
	const auto upstream = ToUtf8(state.Upstream());
	if (state.Ahead() == 0 && state.Behind() == 0) {
		return { "git.sync", std::move(title), "Synchronize Changes" };
	}
	std::string tooltip;
	title += " " + std::to_string(state.Behind()) + "\xe2\x86\x93 "
		+ std::to_string(state.Ahead()) + "\xe2\x86\x91";
	// Upstream's first branch also covers a remote it knows to be read-only.
	// Remote metadata is not read here, so only the "nothing to push" half of
	// that condition is evaluated; a read-only remote with local commits gets
	// the push wording instead of the pull wording.
	if (state.Ahead() == 0) {
		tooltip = "Pull " + std::to_string(state.Behind()) + " commits from " + upstream;
	} else if (state.Behind() == 0) {
		tooltip = "Push " + std::to_string(state.Ahead()) + " commits to " + upstream;
	} else {
		tooltip = "Pull " + std::to_string(state.Behind()) + " and push "
			+ std::to_string(state.Ahead()) + " commits between " + upstream;
	}
	return { "git.sync", std::move(title), std::move(tooltip) };
}

GitPublication BuildGitPublication(const ScmOwner& owner, std::wstring_view repositoryRoot,
	const GitScmState& state, EUntrackedChangesPolicy policy, const GitDiffTextResolver& text,
	const GitReadOnlyUriResolver& readOnly)
{
	std::vector<GitResourceDecoration> decorations;
	std::vector<GitResourceOperand> operands;
	std::vector<std::wstring> rejectedPaths;
	// `label` is the source-control system, `name` is this repository. Upstream
	// derives `name` from `basename(rootUri)` and falls back to `label`; the
	// repository row renders `name` and puts `label` in its title.
	auto name = readOnly ? ToUtf8(repositoryRoot.substr(repositoryRoot.rfind(L'/') + 1))
		: ToUtf8(RepositoryName(repositoryRoot));
	auto root = readOnly ? readOnly({}) : platform::uri::Uri::FromWindowsPath(repositoryRoot).ToOptional();
	if (readOnly && !root) rejectedPaths.emplace_back(repositoryRoot);
	ScmProviderState provider{ owner, std::string(kGitProviderId), std::string(kGitProviderId),
		std::string(kGitProviderLabel), std::move(name), std::move(root) };
	if (readOnly) {
		provider.ConfigureInput({ {}, {}, false, false }, std::nullopt, std::nullopt, {});
	}
	else {
		// `updateInputBoxPlaceholder` resolves the shortcut and branch through the
		// same composition boundary as the rest of the SCM strings. The fallback
		// keeps headless publishers and older callers useful without a resolver.
		const auto headShortName = GitHeadShortName(state);
		const auto headShortNameWide = ToWide(headShortName);
		const std::string fallback = headShortName.empty()
			? std::string("Message (Ctrl+Enter to commit)")
			: "Message (Ctrl+Enter to commit on \"" + headShortName + "\")";
		auto placeholder = headShortName.empty()
			? LocalizedLabel(text, "GitCommitMessage", {}, fallback)
			: LocalizedLabel(text, "GitCommitMessageOnBranch", headShortNameWide, fallback);
		provider.ConfigureInput({ {}, std::move(placeholder), true, true }, std::nullopt,
			ScmCommand{ "git.commit", "Commit", {} },
			{ BuildCheckoutStatusBarCommand(state, policy), BuildSyncStatusBarCommand(state) });
	}

	// Upstream declaration order; the SCM view renders groups in this order.
	auto mergeLabel = LocalizedLabel(text, "GitScmMergeChanges", kGitMergeGroupLabel);
	std::vector<ScmResourceState> merge;
	// Upstream drives this one from `git.alwaysShowStagedChangesResourceGroup`,
	// whose default is false, so Staged Changes hides itself while empty. The
	// setting is not readable here yet; hard-coding its default is what keeps the
	// empty state identical to a stock VS Code instead of inventing a third
	// behaviour.
	auto indexLabel = LocalizedLabel(text, "GitScmStagedChanges", kGitIndexGroupLabel);
	std::vector<ScmResourceState> index;
	auto workingTreeLabel = LocalizedLabel(text, "GitScmChanges", kGitWorkingTreeGroupLabel);
	std::vector<ScmResourceState> workingTree;
	auto untrackedLabel = LocalizedLabel(text, "GitScmUntrackedChanges", kGitUntrackedGroupLabel);
	std::vector<ScmResourceState> untracked;

	std::vector<GitStageResource> operandScratch;
	for (const auto& change : state.Changes()) {
		const auto groups = ClassifyChange(change, policy);
		if (!groups.Any()) continue;
		auto uri = readOnly ? readOnly(change.Path()) :
			platform::uri::Uri::FromWindowsPath(JoinRepositoryPath(repositoryRoot, change.Path())).ToOptional();
		if (!uri) {
			rejectedPaths.push_back(change.Path());
			continue;
		}
		// Upstream's `sanitizeRef('~')` searches the index group for the path, not
		// the group of the row being resolved, so this is one fact per change.
		const bool stagedInIndex = IsStagedInIndex(change, groups);
		// One resource per **group**, not one shared between them. Upstream builds
		// a separate `Resource` for every group a path belongs to, each carrying
		// its own area's status, and that is not cosmetic: the Staged Changes row
		// compares HEAD with the index while the Changes row compares the index
		// with the worktree, so one shared row would describe one of them wrongly.
		ForEachPublishedRow(change, groups, [&](EGitResourceGroup group, EGitFileStatus status) {
			std::vector<ScmResourceState>* target = nullptr;
			switch (group) {
			case EGitResourceGroup::Merge: target = &merge; break;
			case EGitResourceGroup::Index: target = &index; break;
			case EGitResourceGroup::WorkingTree: target = &workingTree; break;
			case EGitResourceGroup::Untracked: target = &untracked; break;
			}
			if (!target) return;
			std::optional<ScmCommand> command;
			if (!readOnly) {
				command = MakeChangeCommand(GitDiffRow(change, status, stagedInIndex), repositoryRoot, text);
			}
			target->emplace_back(*uri, std::move(command), std::string(GitFileStatusText(status)),
				IsGitFileStatusStruckThrough(status), false, std::nullopt, std::nullopt, std::string{});
		});

		// One badge per file even when the file occupies two rows, because
		// upstream's decoration map is keyed by URI. A change whose every group
		// published no row gets none, rather than a badge for a row that is not
		// on screen.
		if (const auto decoration = GitDecorationStatus(change, groups)) {
			decorations.push_back(
				{ uri->ToString(), GitFileStatusLetter(*decoration), *decoration });
		}
		if (readOnly) continue;
		// The rows this change contributes, in the same order they were pushed
		// into the groups above, so each operand names exactly one rendered row.
		operandScratch.clear();
		AppendStageResources(change, groups, operandScratch);
		std::ranges::transform(operandScratch, std::back_inserter(operands), [&](auto& operand) {
			return GitResourceOperand{ uri->ToString(), std::move(operand) };
		});
	}

	const auto total = merge.size() + index.size() + workingTree.size() + untracked.size();
	std::vector<ScmResourceGroupState> groups;
	groups.reserve(4);
	groups.emplace_back(owner, provider.Handle(), std::string(kGitMergeGroupId), std::move(mergeLabel),
		true, std::string{}, std::move(merge));
	groups.emplace_back(owner, provider.Handle(), std::string(kGitIndexGroupId), std::move(indexLabel),
		true, std::string{}, std::move(index));
	groups.emplace_back(owner, provider.Handle(), std::string(kGitWorkingTreeGroupId), std::move(workingTreeLabel),
		false, std::string{}, std::move(workingTree));
	groups.emplace_back(owner, provider.Handle(), std::string(kGitUntrackedGroupId), std::move(untrackedLabel),
		true, std::string{}, std::move(untracked));
	provider.ReplaceGroups(std::move(groups), static_cast<std::int32_t>(total));
	return { std::move(provider), std::move(decorations), std::move(operands), std::move(rejectedPaths) };
}

std::vector<GitStageResource> CollectGitStageResources(const GitScmState& state, EUntrackedChangesPolicy policy)
{
	std::vector<GitStageResource> resources;
	if (!state.IsRepository()) return resources;
	for (const auto& change : state.Changes()) {
		const auto groups = ClassifyChange(change, policy);
		if (!groups.Any()) continue;
		AppendStageResources(change, groups, resources);
	}
	return resources;
}

std::vector<GitDiffRowEntry> CollectGitDiffRows(const GitScmState& state, EUntrackedChangesPolicy policy)
{
	std::vector<GitDiffRowEntry> rows;
	if (!state.IsRepository()) return rows;
	for (const auto& change : state.Changes()) {
		const auto groups = ClassifyChange(change, policy);
		if (!groups.Any()) continue;
		const bool stagedInIndex = IsStagedInIndex(change, groups);
		ForEachPublishedRow(change, groups, [&](EGitResourceGroup group, EGitFileStatus status) {
			rows.push_back({ group, GitDiffRow(change, status, stagedInIndex) });
		});
	}
	return rows;
}

std::vector<decorations::FileDecorationEntry> BuildGitFileDecorationEntries(
	const std::vector<GitResourceDecoration>& decorations)
{
	std::vector<decorations::FileDecorationEntry> entries;
	entries.reserve(decorations.size());
	for (const auto& decoration : decorations) {
		const auto parsed = platform::uri::Uri::Parse(decoration.ResourceUri());
		if (!parsed) continue;
		auto path = parsed.Value()->ToWindowsPath();
		if (!path) continue;
		// `GitFileStatusText` is upstream's unlocalized status text, which is ASCII,
		// so widening it needs no encoding conversion.
		const std::string_view tooltip = GitFileStatusText(decoration.Status());
		entries.emplace_back(std::move(path).TakeValue(), decorations::FileDecoration{
			std::wstring(1, decoration.Letter()), std::wstring(tooltip.begin(), tooltip.end()),
			GitFileStatusDecorationColor(decoration.Status()), DoesGitFileStatusPropagate(decoration.Status()) });
	}
	return entries;
}

GitScmPublisher::GitScmPublisher(SourceControlService* service, ScmOwner owner)
	: m_service(service)
	, m_owner(std::move(owner))
	, m_handle(kGitProviderId)
{
}

GitScmPublisher::~GitScmPublisher()
{
	(void)Retract();
}

EScmOperationStatus GitScmPublisher::Publish(std::wstring_view repositoryRoot, const GitScmState& state,
	EUntrackedChangesPolicy policy, const GitDiffTextResolver& text, const GitReadOnlyUriResolver& readOnly)
{
	if (m_service == nullptr || !m_owner.IsValid()) return EScmOperationStatus::NotApplicable;
	if (repositoryRoot.empty() || !state.IsRepository()) return Retract();
	// A supplied resolver may have changed its language between calls while the
	// repository state stayed identical. Replaying the old provider in that case
	// would leave stale group labels and diff titles visible, so only the
	// resolver-free path uses the cheap state cache.
	if (!readOnly && !text && m_created && policy == m_lastPolicy && m_lastRoot == repositoryRoot && m_lastState == state) {
		return EScmOperationStatus::Replayed;
	}

	// One CreateProvider carries the provider and every group together, and the
	// service applies it as a single revision. Doing this instead of an update
	// followed by four ReplaceResources calls is what keeps a refresh from being
	// observable in a half-applied state, where the branch has already changed
	// but the file list still belongs to the previous one.
	auto publication = BuildGitPublication(m_owner, repositoryRoot, state, policy, text, readOnly);
	if (readOnly && !publication.RejectedPaths().empty()) return EScmOperationStatus::InvalidPayload;
	// The build is pure and always yields an empty box; the typed message belongs
	// to the publisher, not to the repository state, so a refresh triggered by an
	// unrelated file change cannot discard it.
	std::optional<std::string> draft;
	if (!readOnly) draft = m_inputBox.Value();
	const ScmCreateProviderRequest create{ publication.TakeProvider(std::move(draft)) };
	// Stage the replay cache before publishing. Once the service accepts the
	// revision its matching draft, row tables and cache transfer without allocating.
	auto nextInput = create.provider.InputBox();
	std::wstring nextRoot(repositoryRoot);
	auto nextState = state;
	const auto result = m_service->CreateProvider(create);
	if (!result.Succeeded()) return result.status;
	m_inputBox = std::move(nextInput);
	m_created = true;
	publication.TransferRows(m_decorations, m_operands);
	m_lastRoot = std::move(nextRoot);
	m_lastState = std::move(nextState);
	m_lastPolicy = policy;
	return EScmOperationStatus::Succeeded;
}

EScmOperationStatus GitScmPublisher::SetInputBoxValue(std::string value)
{
	if (m_created && !m_inputBox.Enabled()) return EScmOperationStatus::NotApplicable;
	if (m_inputBox.Value() == value) return EScmOperationStatus::Replayed;
	m_inputBox.ReplaceDraft(std::move(value));
	if (m_service == nullptr || !m_owner.IsValid() || !m_created) return EScmOperationStatus::NotApplicable;

	// Carry the whole last-published box rather than a freshly defaulted one, so
	// the placeholder naming the branch survives an operation that changes only
	// what the user typed.
	return m_service->UpdateInputBox({ m_owner, m_handle, m_inputBox }).status;
}

EScmOperationStatus GitScmPublisher::Retract()
{
	if (m_service == nullptr || !m_created) return EScmOperationStatus::NotApplicable;
	const auto result = m_service->DisposeProvider({ m_owner, m_handle });
	m_created = false;
	m_lastRoot.clear();
	m_lastState = {};
	// Upstream disposes the whole `Repository`, and its input box goes with it.
	// The typed message belongs to a repository that no longer exists, so keeping
	// it would offer to commit it to whichever repository appears next.
	m_inputBox = {};
	m_decorations.clear();
	m_operands.clear();
	return result.status;
}

} // namespace workbench::scm
