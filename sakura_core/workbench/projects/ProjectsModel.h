/*! @file
 * @brief Pure hierarchical Projects sidebar projection.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "config/WorkspaceContextTypes.h"
#include "workbench/agent/AgentWorkspacesModel.h"
#include "workbench/projects/AgentSessionHistory.h"
#include "workbench/projects/AgentSessionManagement.h"
#include "workbench/projects/ProjectCatalogService.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::projects {

//! Presentation text for the pure Projects projection. Product composition may
//! supply localized values; branch names and other user data stay untouched.
struct ProjectsTexts final {
	std::wstring currentFolder{ L"Current Folder" };
	std::wstring currentWorkspace{ L"Current Workspace" };
	std::wstring folder{ L"Folder" };
	std::wstring workspace{ L"Workspace" };
	std::wstring detached{ L"Detached" };
	std::wstring bare{ L"Bare" };
	std::wstring locked{ L"Locked" };
	std::wstring prunable{ L"Prunable" };
	std::wstring linkedWorktreesFormat{ L"{0} linked worktrees" };
	std::wstring primary{ L"Primary" };
	std::wstring thisWindow{ L"This Window" };
	std::wstring unavailable{ L"Unavailable" };
	std::wstring loadingGit{ L"Loading Git..." };
	std::wstring noGit{ L"No Git" };
	std::wstring gitUnavailable{ L"Git unavailable" };
	std::wstring disconnected{ L"Disconnected" };
	std::wstring repositoriesFormat{ L"{0}+ repositories" };
	std::wstring branchesFormat{ L"{0} branches" };
	std::wstring hideLinkedWorktrees{ L"Hide linked worktrees" };
	std::wstring showLinkedWorktrees{ L"Show linked worktrees" };
	//! #411: the two pane headers of the Projects ViewContainer. #417: the first
	//! is Catalog, never the container's own "Projects" title, so the stack does
	//! not repeat the title it sits under (VS Code's Source Control / Changes).
	std::wstring catalog{ L"Catalog" };
	std::wstring sessions{ L"Sessions" };
	std::wstring loadingSessions{ L"Loading..." };
	std::wstring noSessions{ L"No sessions" };
	std::wstring untitledSession{ L"Untitled session" };
	std::wstring resumeSessionHint{ L"Double-click to resume in a new terminal" };
	//! #408: a pinned row's accessible suffix and the Archived group's label.
	std::wstring pinnedSession{ L"Pinned" };
	std::wstring archivedSessionsFormat{ L"Archived ({0})" };
	AgentSessionAgeTexts sessionAge{};
};

enum class EProjectsRowKind : std::uint8_t {
	Project,
	CurrentWorktree,
	WorktreesToggle,
	Worktree,
	Agent,
};

enum class EProjectBranchSummaryStatus : std::uint8_t {
	Loading,
	Ready,
	Mixed,
	NoRepository,
	Unavailable,
	Bounded,
};

//! Each repository has one transition from pending to an observed label
//! (possibly empty), or to unavailable. Empty labels are not failed probes.
class ProjectRepositoryBranchObservation final {
public:
	ProjectRepositoryBranchObservation() noexcept = default;
	explicit ProjectRepositoryBranchObservation(std::wstring label)
		: m_state(State::Observed), m_label(std::move(label)) {}
	[[nodiscard]] static ProjectRepositoryBranchObservation Unavailable() noexcept
	{
		ProjectRepositoryBranchObservation result;
		result.m_state = State::Unavailable;
		return result;
	}

	[[nodiscard]] bool IsPending() const noexcept { return m_state == State::Pending; }
	[[nodiscard]] bool IsUnavailable() const noexcept { return m_state == State::Unavailable; }
	[[nodiscard]] const std::wstring& Label() const noexcept { return m_label; }
	friend bool operator==(const ProjectRepositoryBranchObservation&, const ProjectRepositoryBranchObservation&) noexcept = default;

private:
	enum class State : std::uint8_t { Pending, Observed, Unavailable };
	State m_state = State::Pending;
	std::wstring m_label;
};

class ProjectBranchSummary final {
public:
	ProjectBranchSummary(EProjectBranchSummaryStatus status, std::wstring label, std::size_t repositories) noexcept
		: m_status(status), m_label(std::move(label)), m_repositoryCount(repositories) {}

	[[nodiscard]] EProjectBranchSummaryStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::wstring& Label() const noexcept { return m_label; }
	[[nodiscard]] std::size_t RepositoryCount() const noexcept { return m_repositoryCount; }
	friend bool operator==(const ProjectBranchSummary&, const ProjectBranchSummary&) noexcept = default;

private:
	EProjectBranchSummaryStatus m_status;
	std::wstring m_label;
	std::size_t m_repositoryCount;
};

struct ProjectBranchDiscoveryTarget final {
	const std::wstring identity;
	const std::vector<std::wstring> repositoryRoots;
	const bool currentProject = false;
};

//! ProjectIndex is the catalog position at planning time. Identity remains
//! the owner of a pending request across an intervening catalog reorder.
class ProjectBranchDiscoveryRequest final {
public:
	ProjectBranchDiscoveryRequest(std::size_t project, std::size_t repository,
		std::wstring identity, std::wstring root) noexcept
		: m_projectIndex(project), m_repositoryIndex(repository),
		  m_identity(std::move(identity)), m_repositoryRoot(std::move(root)) {}

	[[nodiscard]] std::size_t ProjectIndex() const noexcept { return m_projectIndex; }
	[[nodiscard]] std::size_t RepositoryIndex() const noexcept { return m_repositoryIndex; }
	[[nodiscard]] const std::wstring& Identity() const noexcept { return m_identity; }
	[[nodiscard]] const std::wstring& RepositoryRoot() const noexcept { return m_repositoryRoot; }
	friend bool operator==(const ProjectBranchDiscoveryRequest&, const ProjectBranchDiscoveryRequest&) noexcept = default;

private:
	std::size_t m_projectIndex;
	std::size_t m_repositoryIndex;
	std::wstring m_identity;
	std::wstring m_repositoryRoot;
};

struct ProjectBranchDiscoveryPlan final {
	const std::vector<ProjectBranchDiscoveryRequest> requests;
	const std::vector<bool> truncatedProjects;
};

//! A terminal-hosted agent session the composition root projects under the
//! current Project. Phase A carries presence only; never a PID, HWND, or a
//! mutable title as identity.
struct ProjectAgentEntry final {
	std::wstring identity{};	//! stable row identity such as L"terminal-instance:12"; never a PID or title
	std::uint64_t terminalId{};	//! window-local terminal id handed back to activateAgent
	std::wstring name{};	//! product name, e.g. L"Claude Code", not localized
	std::wstring sessionTitle{};	//! the agent's own session name; hover text only, may be empty

	[[nodiscard]]
	friend bool operator==(const ProjectAgentEntry&, const ProjectAgentEntry&) noexcept = default;
};

struct ProjectsRow final {
	const EProjectsRowKind kind{ EProjectsRowKind::Project };
	const std::size_t projectIndex{};
	const std::optional<std::size_t> worktreeIndex;
	const std::optional<std::size_t> agentIndex{};
	const std::wstring label;
	const std::wstring description;
	const std::wstring trailing;
	const std::wstring tooltip{};	//! hover text; empty means the row shows no tooltip
	const std::size_t hiddenWorktreeCount{};
	const bool currentProject = false;
	const bool primaryWorktree = false;
	const bool expanded = false;
	const bool enabled = true;

	friend bool operator==(const ProjectsRow&, const ProjectsRow&) noexcept = default;
};

//! #406 session history of the current folder. Loading keeps the sessions
//! last accepted for that folder; Unavailable shows none.
enum class EProjectSessionsState : std::uint8_t {
	Unavailable,
	Loading,
	Ready,
};

struct ProjectSessionsInput final {
	EProjectSessionsState state{ EProjectSessionsState::Unavailable };
	std::span<const AgentSessionRecord> sessions{};
	std::int64_t nowUnixSeconds{};	//! for the relative age column
	//! AgentSessionIdentity of the row to select, or
	//! kArchivedAgentSessionsRowIdentity for the Archived group row.
	std::wstring_view preferredIdentity{};
	//! #408: pins, archive marks, and the display count. Null = no marks and
	//! the default count.
	const AgentSessionViewState* view{};
	bool archivedExpanded{};
};

inline constexpr std::wstring_view kArchivedAgentSessionsRowIdentity = L"#archived";

enum class EAgentSessionsRowKind : std::uint8_t {
	Session,
	ArchivedToggle,	//! the collapsible "Archived (n)" group row
};

//! #411: one row of the Sessions View, a sibling of the Projects View in the
//! Projects ViewContainer rather than a group inside the Projects tree.
struct AgentSessionsRow final {
	EAgentSessionsRowKind kind{ EAgentSessionsRowKind::Session };
	std::size_t sessionIndex{};	//! Session rows only
	std::wstring label{};	//! the session title, or texts.untitledSession
	std::wstring description{};	//! the provider's display name
	std::wstring trailing{};	//! the relative age
	std::wstring tooltip{};
	bool pinned{};
	bool archived{};	//! a session row inside the Archived group
	bool expanded{};	//! ArchivedToggle only

	[[nodiscard]]
	friend bool operator==(const AgentSessionsRow&, const AgentSessionsRow&) noexcept = default;
};

struct AgentSessionsProjection final {
	std::vector<AgentSessionsRow> rows{};
	//! The row whose identity is preferredIdentity; nothing is selected otherwise.
	std::optional<std::size_t> selectedRowIndex{};
	//! What the list says while it has no rows; empty when rows exist.
	std::wstring emptyMessage{};
};

class ProjectsProjection final {
public:
	ProjectsProjection(std::vector<ProjectsRow> rows, std::optional<std::size_t> current,
		std::optional<std::size_t> selected) noexcept
		: currentProjectIndex(current), selectedRowIndex(selected), m_rows(std::move(rows)) {}

	const std::optional<std::size_t> currentProjectIndex;
	const std::optional<std::size_t> selectedRowIndex;
	[[nodiscard]] const std::vector<ProjectsRow>& Rows() const & noexcept { return m_rows; }
	[[nodiscard]] std::vector<ProjectsRow> TakeRows() && noexcept { return std::move(m_rows); }

private:
	std::vector<ProjectsRow> m_rows;
};

//! A URI alone never identifies the active remote account or root.
[[nodiscard]] std::optional<std::size_t> CurrentProjectIndex(std::span<const ProjectEntry> projects,
	const config::WorkspaceContextSnapshot& workspace,
	const std::optional<remote::RemoteProjectIdentity>& connectedRemote);

//! Local Projects can expose a passive Git summary. Only the active local
//! Project receives children from the Windows worktree and agent providers.
//! A preferred Project row is the one of preferredProjectIndex when given
//! (#416: a moved Project stays selected), otherwise the first Project row.
[[nodiscard]] ProjectsProjection ProjectProjects(
	std::span<const ProjectEntry> projects,
	const config::WorkspaceContextSnapshot& workspace,
	const agent::AgentWorkspacesProjectionResult* worktrees,
	bool worktreesExpanded,
	std::span<const ProjectBranchSummary> branchSummaries = {},
	std::optional<EProjectsRowKind> preferredKind = std::nullopt,
	std::wstring_view preferredWorktreeIdentity = {},
	const ProjectsTexts& texts = {},
	std::span<const ProjectAgentEntry> agents = {},
	std::wstring_view preferredAgentIdentity = {},
	std::optional<std::size_t> preferredProjectIndex = std::nullopt,
	const std::optional<remote::RemoteProjectIdentity>& connectedRemote = std::nullopt);

//! #411: the Sessions View's rows. Loading with no sessions yet says
//! loadingSessions, Ready with none says noSessions, and Unavailable says
//! unavailable and lists nothing, even sessions accepted earlier.
//! #408 order, each part in the order discovery returned it (newest first):
//! every pinned session, then at most view.displayCount sessions that are
//! neither pinned nor archived, then, when any session is archived, the
//! Archived group row followed by the archived sessions while it is expanded.
[[nodiscard]] AgentSessionsProjection ProjectAgentSessions(
	const ProjectSessionsInput& sessions,
	const ProjectsTexts& texts = {});

//! Aggregates completed repository observations without inventing a branch for
//! failed or truncated inputs.  A mixed result counts distinct branch labels.
[[nodiscard]] ProjectBranchSummary SummarizeProjectBranches(
	std::span<const ProjectRepositoryBranchObservation> observations,
	bool complete,
	bool truncated = false,
	const ProjectsTexts& texts = {});

//! Builds one deterministic, bounded queue.  The current Project is scheduled
//! first, duplicate roots within a Project are removed case-insensitively, and
//! every Project can contribute at least its first root before optional extra
//! roots consume the remaining global budget.
[[nodiscard]] ProjectBranchDiscoveryPlan PlanProjectBranchDiscovery(
	std::span<const ProjectBranchDiscoveryTarget> targets,
	std::size_t maximumRepositoriesPerProject,
	std::size_t maximumRequests);

[[nodiscard]] std::wstring ProjectDisplayName(const ProjectEntry& project);
[[nodiscard]] std::wstring ProjectWorktreeBranchLabel(
	const agent::AgentWorktreeRow& worktree,
	const ProjectsTexts& texts = {});
//! Owner-drawn LISTBOX rows retain a complete text value for screen readers.
[[nodiscard]] std::wstring ProjectsAccessibleLabel(
	const ProjectsRow& row,
	const ProjectsTexts& texts = {});
[[nodiscard]] std::wstring AgentSessionsAccessibleLabel(
	const AgentSessionsRow& row, const ProjectsTexts& texts = {});

//! #416: where a dragged Project would land. The line is drawn on the top edge
//! of `insertionRow`; `insertionRow == rows.size()` means after the last row.
//! `beforeProjectIndex` is the catalog index the Project moves in front of, or
//! empty for the end of the catalog.
struct ProjectDropGap final {
	std::size_t insertionRow{};
	std::optional<std::size_t> beforeProjectIndex{};

	[[nodiscard]]
	friend bool operator==(const ProjectDropGap&, const ProjectDropGap&) noexcept = default;
};

//! #416: the gap a pointer means while a Project is dragged. A block is a
//! Project row plus the child rows that follow it, and the gaps lie between
//! blocks, so a drop never splits a Project from its worktrees or agents. The
//! gap nearest to `pointY` wins; on a one-row block that is upstream's rule,
//! the top half meaning before the row and the bottom half after it (an exact
//! midpoint counts as the bottom half). The rows are the owner-drawn list's
//! fixed-height rows: row i spans [firstRowTop + i*rowHeight, +rowHeight).
//! A point above the first row or below the last row is no gap.
[[nodiscard]] std::optional<ProjectDropGap> HitTestProjectDropGap(
	std::span<const ProjectsRow> rows, int firstRowTop, int rowHeight, int pointY) noexcept;

//! #410: an agent row the page saw appear, and when it first saw it.
struct ProjectAgentSighting final {
	std::wstring_view name{};	//! ProjectAgentEntry::name, the product name
	std::int64_t firstSeenUnixSeconds{};
};

//! How many sighted agents still lack a session of their own provider with
//! activity at or after the moment the agent appeared. An agent CLI writes its
//! session file only after the first message, so the row appears before the
//! session exists. Each session covers at most one agent, and an agent whose
//! product name is not a session provider's display name is never waiting.
[[nodiscard]] std::size_t CountAgentsAwaitingSessionHistory(
	std::span<const ProjectAgentSighting> agents,
	std::span<const AgentSessionRecord> sessions);

} // namespace workbench::projects
