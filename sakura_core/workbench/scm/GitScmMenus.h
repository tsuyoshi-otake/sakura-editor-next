/*! @file
 * @brief The Source Control view's context menus, as VS Code contributes them.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/scm/GitScmPublisher.h"
#include "workbench/scm/GitInitCloneCommands.h"
#include "workbench/scm/GitStageCommands.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::scm {

//!
//! @brief One entry of a Source Control context menu.
//!
//! `title` is upstream's **bare** `package.nls.json` string — `Stage Changes`,
//! not `Git: Stage Changes`. The category prefix belongs to the Command
//! Palette, and `WorkbenchCommandDescriptor::title` carries the prefixed form
//! for exactly that surface, so a menu must not reuse it.
//!
class GitMenuItem final {
public:
	GitMenuItem(std::string command, std::wstring title, bool separator = false, std::string arguments = "[]")
		: m_command(std::move(command)), m_title(std::move(title)), m_separator(separator),
		m_arguments(std::move(arguments)) {}

	//! Upstream command id and bare title are empty only for separators.
	[[nodiscard]] const std::string& CommandId() const noexcept { return m_command; }
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] bool Separator() const noexcept { return m_separator; }
	//! Context menus use [] while commit actions carry a post-commit command.
	[[nodiscard]] const std::string& ArgumentsJson() const noexcept { return m_arguments; }
	[[nodiscard]] bool SameInvocation(const GitMenuItem& other) const noexcept
	{
		return m_command == other.m_command && m_arguments == other.m_arguments;
	}
	[[nodiscard]] bool operator==(const GitMenuItem& other) const noexcept
	{
		return SameInvocation(other) && m_title == other.m_title && m_separator == other.m_separator;
	}

private:
	std::string m_command;
	std::wstring m_title;
	bool m_separator;
	std::string m_arguments;
};

//!
//! @brief `scm/resourceState/context` for one resource row.
//!
//! Reproduces upstream's contribution for that row's group, ordered the way
//! upstream's `MenuInfo._compareMenuItems` orders it: `navigation` first, then
//! the remaining groups alphabetically, and within a group by `order` and then
//! by title. `Discard Changes` therefore precedes `Stage Changes`, because both
//! sit in `1_modification` at the default order and upstream sorts them by
//! title.
//!
//! Every upstream entry whose command has no route here is **absent**, not
//! rendered disabled and not approximated by a different command. The omitted
//! set and its reason are recorded in this directory's CLAUDE.md.
//!
[[nodiscard]] std::vector<GitMenuItem> BuildGitResourceContextMenu(EGitResourceGroup group);

//!
//! @brief `scm/resourceGroup/context` for one group header row.
//!
//! `untrackedChanges` is upstream's `git.untrackedChanges`, whose default
//! `mixed` is what this product publishes. It selects between upstream's
//! `stageAll`/`cleanAll` pair and its `*Tracked`/`*Untracked` variants exactly
//! as the contribution's `when` clauses do.
//!
//! Returns an empty menu for a group whose entire upstream contribution is
//! unroutable here. A caller must then show no menu at all rather than an empty
//! popup, because an empty menu claims the row has actions that are merely
//! unavailable.
//!
[[nodiscard]] std::vector<GitMenuItem> BuildGitResourceGroupContextMenu(
	EGitResourceGroup group, EUntrackedChangesPolicy untrackedChanges);

//!
//! @brief `ISCMProvider.actionButton`, as the built-in Git extension builds it.
//!
//! Upstream's `ActionButtonCommand` publishes one primary command plus grouped
//! secondary commands, which `SCMViewPane` renders as a split button under the
//! commit box. `hasChanges` is upstream's gate for the commit button: with no
//! resource in any group there is nothing to commit and the button is absent.
//!
//! `enabled` follows the input box, because upstream disables the whole button
//! while a repository operation is running and that is the same condition that
//! disables the box.
//!
class GitActionButton final {
public:
	GitActionButton(std::wstring title, std::string command, bool enabled,
		std::vector<GitMenuItem> secondary = {})
		: m_title(std::move(title)), m_command(std::move(command)), m_enabled(enabled), m_secondary(std::move(secondary)) {}

	//! Icon syntax survives localization so the native renderer can draw it.
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] const std::string& CommandId() const noexcept { return m_command; }
	[[nodiscard]] bool Enabled() const noexcept { return m_enabled; }
	//! The model flattens the secondary groups and inserts their separators.
	[[nodiscard]] const std::vector<GitMenuItem>& SecondaryCommands() const noexcept { return m_secondary; }
	[[nodiscard]] bool operator==(const GitActionButton& other) const
	{
		return m_enabled == other.m_enabled && m_command == other.m_command
			&& m_title == other.m_title && m_secondary == other.m_secondary;
	}

private:
	std::wstring m_title;
	std::string m_command;
	bool m_enabled;
	std::vector<GitMenuItem> m_secondary;
};

//!
//! @brief One primary (always-visible) action of the repository row's toolbar.
//!
//! Upstream's `RepositoryRenderer` builds that toolbar from the provider's
//! `statusBarCommands` followed by `scm/title`'s `navigation` group, and every
//! `navigation` entry renders icon-only with its title as the hover text. The
//! icon is kept in `renderLabelWithIcons` syntax, exactly as the action button's
//! title is, so the same native renderer draws the same Codicon.
//!
struct GitToolbarAction final {
	//! `$(check)`, `$(refresh)`, ... Never empty: a toolbar action upstream draws
	//! as an icon must not fall back to a text button here.
	const std::wstring icon;
	//! Upstream's bare title, which is the tooltip on an icon-only action.
	const std::wstring tooltip;
	const std::string commandId;

	[[nodiscard]] bool operator==(const GitToolbarAction& other) const
	{
		return icon == other.icon && tooltip == other.tooltip
			&& commandId == other.commandId;
	}
};

//!
//! @brief `scm/title`'s `navigation` group: the repository row's primary actions.
//!
//! Ordered as upstream contributes it - `git.commit`, then `git.refresh` - since
//! neither entry carries an explicit order and `MenuInfo._compareMenuItems`
//! keeps contribution order within one group at the same order value.
//!
//! These follow, never replace, the provider's `statusBarCommands`, which the
//! row already renders.
//!
[[nodiscard]] std::vector<GitToolbarAction> BuildGitScmTitleToolbarActions(const ScmTextResolver& text = {});

//!
//! @brief `scm/title`'s remaining groups: what the row's `...` overflow shows.
//!
//! Upstream's secondary actions in group order: `1_header` (Pull, Push, Clone,
//! Checkout to..., Fetch) by explicit order, then `2_main`'s submenus, then
//! `3_footer` (Show Git Output). The `2_main` submenus have no route here and
//! are absent rather than rendered as dead rows; the omission is recorded in
//! this directory's CLAUDE.md.
//!
[[nodiscard]] std::vector<GitMenuItem> BuildGitScmTitleOverflowMenu(const ScmTextResolver& text = {});
//!
//! @brief `scm/resourceGroup/context`'s `inline` group for one group header row.
//!
//! Upstream renders this group as an always-visible action bar on the group's
//! own row, which is why the `Changes` row carries a discard and a stage button
//! rather than only a context menu. The order is upstream's: `inline@1` first,
//! then `inline@2` in contribution order.
//!
//! `git.viewChanges` / `git.viewStagedChanges` / `git.viewUntrackedChanges`
//! (`inline@1`) are **absent**: they open a multi-file diff editor that has no
//! route here. `git.stageAllMerge` is absent for the same reason, which leaves
//! the merge group with no inline action at all. The omissions are recorded in
//! this directory's CLAUDE.md; nothing is approximated with a different command.
//!
[[nodiscard]] std::vector<GitToolbarAction> BuildGitResourceGroupInlineActions(
	EGitResourceGroup group, EUntrackedChangesPolicy untrackedChanges);

//!
//! @brief `MenuId.SCMHistoryTitle`'s `navigation` group: the Graph header's toolbar.
//!
//! Upstream's own order, by the contributed `order` values: the repository and
//! history-item-reference pickers (0, 1), `Go to Current History Item` (2),
//! `git.fetchAll` (900), `git.pullRef` (901), `git.pushRef` / `git.publish`
//! (902 / 903), and the view's own `Refresh` (1000).
//!
//! What ships here is `git.fetchAll`, pull, push, and refresh. The two pickers,
//! `Go to Current History Item`, the `pushRef`/`publish` switch, and the `...`
//! overflow's `View as List` / `View as Tree` are absent rather than drawn
//! inert, because each needs view state this Graph does not keep. The reasons
//! are recorded in this directory's CLAUDE.md.
//!
[[nodiscard]] std::vector<GitToolbarAction> BuildGitScmHistoryTitleToolbarActions(
	const ScmTextResolver& text = {});


//!
//! @brief `scm/historyItem/context` for one commit in the Graph view.
//!
//! Upstream's groups in order: `1_checkout` (Checkout, Checkout (Detached)),
//! `2_branch` (Create Branch..., Delete Branch), `3_tag` (Create Tag...,
//! Delete Tag), `4_modify` (Cherry Pick), `5_compare` (Compare with Remote,
//! Compare with Merge Base, Compare with...), and `9_copy` (Copy Commit Hash,
//! Copy Commit Message).
//!
//! Only `9_copy` has a route here. Every `git.graph.*` command operates on the
//! clicked commit, and this product registers no command that does - its
//! `git.checkout` is the Quick Pick "Checkout to...", which would check out
//! something other than the row the user right-clicked. Offering it here would
//! be a different command wearing upstream's label, so those entries are absent
//! rather than approximated, and the omission is recorded in this directory's
//! CLAUDE.md.
//!
[[nodiscard]] std::vector<GitMenuItem> BuildGitHistoryItemContextMenu(const ScmTextResolver& text = {});

//! Nothing when upstream contributes no button for this state.
[[nodiscard]] std::optional<GitActionButton> BuildGitCommitActionButton(
	bool hasChanges, bool enabled, const ScmTextResolver& text = {});

//! Map a published group id (`merge`, `index`, `workingTree`, `untracked`) back
//! to its group. Nothing for an id no built-in Git group publishes.
[[nodiscard]] std::optional<EGitResourceGroup> ParseGitResourceGroupId(std::string_view groupId) noexcept;

} // namespace workbench::scm
