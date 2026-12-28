/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/projects/ProjectsModel.h"
#include "workbench/projects/RemoteProjectCatalogIdentity.h"

#include <algorithm>
#include <utility>
#include <cwctype>
#include <filesystem>

namespace workbench::projects {
namespace {

bool IsCurrentProject(const ProjectEntry& project,
	const config::WorkspaceContextSnapshot& workspace) noexcept
{
	if (project.Kind() == EProjectKind::Workspace) {
		return workspace.Kind() == config::EWorkspaceKind::Workspace
			&& workspace.WorkspaceConfigUri()
			&& platform::uri::UriIdentityService::IsEqual(
				project.Uri(), *workspace.WorkspaceConfigUri());
	}
	return workspace.Kind() == config::EWorkspaceKind::Folder
		&& workspace.Folders().size() == 1
		&& platform::uri::UriIdentityService::IsEqual(project.Uri(), workspace.Folders().front().uri);
}

std::wstring ProjectDescription(
	const ProjectEntry& project, const bool current, const ProjectsTexts& texts)
{
	if (current) return std::wstring(project.Kind() == EProjectKind::Folder
		? texts.currentFolder : texts.currentWorkspace);
	return std::wstring(project.Kind() == EProjectKind::Folder ? texts.folder : texts.workspace);
}

std::wstring FormatCount(const std::wstring_view format, const std::size_t count)
{
	std::wstring result(format);
	const auto marker = result.find(L"{0}");
	if (marker != std::wstring::npos) result.replace(marker, 3, std::to_wstring(count));
	return result;
}

void AppendDescription(std::wstring& target, const std::wstring_view value)
{
	if (value.empty()) return;
	if (!target.empty()) target += L" - ";
	target += value;
}

struct CaseInsensitiveEqual final {
	bool operator()(const std::wstring_view left, const std::wstring_view right) const noexcept
	{
		return left.size() == right.size()
			&& std::ranges::equal(left, right, [](const wchar_t a, const wchar_t b) {
				return std::towlower(a) == std::towlower(b);
			});
	}
};

std::wstring WorktreeLabel(const agent::AgentWorktreeRow& worktree)
{
	if (!worktree.detached && !worktree.bare && !worktree.branch.empty()) return worktree.branch;
	if (!worktree.name.empty()) return worktree.name;
	if (!worktree.branch.empty()) return worktree.branch;
	if (!worktree.head.empty()) return worktree.head;
	return worktree.path;
}

std::wstring WorktreeDescription(const agent::AgentWorktreeRow& worktree,
	const std::wstring_view projectName, const std::wstring_view label,
	const ProjectsTexts& texts)
{
	std::wstring result;
	if (!worktree.name.empty() && worktree.name != label && worktree.name != projectName) {
		AppendDescription(result, worktree.name);
	}
	if (worktree.detached) {
		std::wstring detached(texts.detached);
		if (!worktree.head.empty()) detached += L" @ " + worktree.head;
		AppendDescription(result, detached);
	} else if (worktree.bare) {
		AppendDescription(result, texts.bare);
	}
	if (worktree.locked) AppendDescription(result, texts.locked);
	else if (worktree.prunable) AppendDescription(result, texts.prunable);
	return result;
}

} // namespace

std::wstring ProjectDisplayName(const ProjectEntry& project)
{
	if (project.RemoteIdentity()) {
		const auto& path = project.Uri().Path();
		auto name = path == L"/" ? path : path.substr(path.rfind(L'/') + 1);
		constexpr std::wstring_view extension = L".code-workspace";
		if (project.Kind() == EProjectKind::Workspace && name.size() > extension.size()
			&& name.ends_with(extension)) name.resize(name.size() - extension.size());
		return project_catalog::RemoteLabel(project.Label().value_or(name), *project.RemoteIdentity());
	}
	if (project.Label()) return *project.Label();
	if (const auto path = project.Uri().ToWindowsPath(); path.Value()) {
		std::filesystem::path native(*path.Value());
		auto name = native.filename().wstring();
		if (project.Kind() == EProjectKind::Workspace
			&& _wcsicmp(native.extension().c_str(), L".code-workspace") == 0) {
			name = native.stem().wstring();
		}
		if (name.empty()) name = native.root_name().wstring();
		if (!name.empty()) return name;
	}
	return project.Uri().ToString();
}

std::wstring ProjectWorktreeBranchLabel(
	const agent::AgentWorktreeRow& worktree, const ProjectsTexts& texts)
{
	if (worktree.detached) {
		return worktree.head.empty() ? std::wstring(texts.detached)
			: std::wstring(texts.detached) + L" @ " + worktree.head;
	}
	if (worktree.bare) return std::wstring(texts.bare);
	return worktree.branch;
}

std::wstring ProjectsAccessibleLabel(const ProjectsRow& row, const ProjectsTexts& texts)
{
	std::wstring result = row.label;
	if (!row.description.empty()) result += L", " + row.description;
	if (!row.trailing.empty()) result += L", " + row.trailing;
	if (row.kind == EProjectsRowKind::WorktreesToggle) {
		result += L", " + FormatCount(texts.linkedWorktreesFormat, row.hiddenWorktreeCount);
	}
	if (row.primaryWorktree) result += L", " + std::wstring(texts.primary);
	if (row.kind == EProjectsRowKind::CurrentWorktree) result += L", " + std::wstring(texts.thisWindow);
	if (!row.enabled) result += L", " + std::wstring(texts.unavailable);
	return result;
}

std::wstring AgentSessionsAccessibleLabel(const AgentSessionsRow& row, const ProjectsTexts& texts)
{
	std::wstring result = row.label;
	if (!row.description.empty()) result += L", " + row.description;
	if (!row.trailing.empty()) result += L", " + row.trailing;
	if (row.pinned) result += L", " + texts.pinnedSession;
	return result;
}

ProjectBranchSummary SummarizeProjectBranches(
	const std::span<const ProjectRepositoryBranchObservation> observations,
	const bool complete,
	const bool truncated,
	const ProjectsTexts& texts)
{
	using Status = EProjectBranchSummaryStatus;
	const auto count = observations.size();
	if (!complete || std::ranges::any_of(observations, &ProjectRepositoryBranchObservation::IsPending)) {
		return { Status::Loading, texts.loadingGit, count };
	}
	if (truncated) return { Status::Bounded, FormatCount(texts.repositoriesFormat, count), count };
	if (std::ranges::any_of(observations, &ProjectRepositoryBranchObservation::IsUnavailable)) {
		return { Status::Unavailable, texts.gitUnavailable, count };
	}
	std::vector<std::wstring_view> labels;
	labels.reserve(observations.size());
	for (const auto& observation : observations) {
		if (observation.Label().empty()) continue;
		if (std::ranges::find_if(labels, [&observation](const auto existing) {
			return CaseInsensitiveEqual{}(existing, observation.Label());
		}) == labels.end()) {
			labels.push_back(observation.Label());
		}
	}
	if (labels.empty()) return { Status::NoRepository, texts.noGit, count };
	if (labels.size() == 1) return { Status::Ready, std::wstring(labels.front()), count };
	return { Status::Mixed, FormatCount(texts.branchesFormat, labels.size()), count };
}

ProjectBranchDiscoveryPlan PlanProjectBranchDiscovery(
	const std::span<const ProjectBranchDiscoveryTarget> targets,
	const std::size_t maximumRepositoriesPerProject,
	const std::size_t maximumRequests)
{
	std::vector<ProjectBranchDiscoveryRequest> requests;
	std::vector<bool> truncated(targets.size(), false);
	if (maximumRepositoriesPerProject == 0 || maximumRequests == 0) {
		for (std::size_t index = 0; index < targets.size(); ++index) {
			truncated[index] = !targets[index].repositoryRoots.empty();
		}
		return { {}, std::move(truncated) };
	}

	// A round visits only projects still holding a root. This bounds work by
	// the actual number of candidates even when the configured limit is large.
	std::vector<std::vector<std::wstring_view>> roots(targets.size());
	std::vector<std::size_t> order;
	order.reserve(targets.size());
	for (std::size_t index = 0; index < targets.size(); ++index) {
		for (const auto& root : targets[index].repositoryRoots) {
			if (root.empty() || std::ranges::any_of(roots[index], [&root](const auto existing) {
				return CaseInsensitiveEqual{}(existing, root);
			})) continue;
			if (roots[index].size() == maximumRepositoriesPerProject) {
				truncated[index] = true;
				break;
			}
			roots[index].push_back(root);
		}
		if (!roots[index].empty() && targets[index].currentProject) order.push_back(index);
	}
	for (std::size_t index = 0; index < targets.size(); ++index) {
		if (!roots[index].empty() && !targets[index].currentProject) order.push_back(index);
	}
	for (std::size_t repository = 0; !order.empty(); ++repository) {
		std::size_t remaining = 0;
		for (const auto project : order) {
			if (requests.size() == maximumRequests) {
				truncated[project] = true;
				continue;
			}
			requests.emplace_back(project, repository, targets[project].identity, std::wstring(roots[project][repository]));
			if (repository + 1 < roots[project].size()) order[remaining++] = project;
		}
		order.resize(remaining);
	}
	return { std::move(requests), std::move(truncated) };
}

std::optional<std::size_t> CurrentProjectIndex(const std::span<const ProjectEntry> projects,
	const config::WorkspaceContextSnapshot& workspace,
	const std::optional<remote::RemoteProjectIdentity>& connectedRemote)
{
	for (std::size_t index = 0; index < projects.size(); ++index) {
		const auto& project = projects[index];
		if (connectedRemote || project.RemoteIdentity()) {
			if (connectedRemote == project.RemoteIdentity()) return index;
		} else if (IsCurrentProject(project, workspace)) return index;
	}
	return std::nullopt;
}

ProjectsProjection ProjectProjects(
	const std::span<const ProjectEntry> projects,
	const config::WorkspaceContextSnapshot& workspace,
	const agent::AgentWorkspacesProjectionResult* worktrees,
	const bool worktreesExpanded,
	const std::span<const ProjectBranchSummary> branchSummaries,
	const std::optional<EProjectsRowKind> preferredKind,
	const std::wstring_view preferredWorktreeIdentity,
	const ProjectsTexts& texts,
	const std::span<const ProjectAgentEntry> agents,
	const std::wstring_view preferredAgentIdentity,
	const std::optional<std::size_t> preferredProjectIndex,
	const std::optional<remote::RemoteProjectIdentity>& connectedRemote)
{
	std::vector<ProjectsRow> rows;
	std::optional<std::size_t> selectedRowIndex;
	const auto currentProjectIndex = CurrentProjectIndex(projects, workspace, connectedRemote);
	rows.reserve(projects.size() + (worktrees ? worktrees->Rows().size() + 1U : 0U)
		+ (currentProjectIndex ? agents.size() : 0U));
	for (std::size_t projectIndex = 0; projectIndex < projects.size(); ++projectIndex) {
		const bool current = currentProjectIndex
			&& *currentProjectIndex == projectIndex;
		const bool isRemote = projects[projectIndex].RemoteIdentity().has_value();
		const auto projectName = ProjectDisplayName(projects[projectIndex]);
		std::wstring trailing;
		if (isRemote) {
			if (!current) trailing = texts.disconnected;
		} else if (projectIndex < branchSummaries.size()) trailing = branchSummaries[projectIndex].Label();
		rows.push_back({
			.kind = EProjectsRowKind::Project,
			.projectIndex = projectIndex,
			.label = projectName,
			.description = ProjectDescription(projects[projectIndex], current, texts),
			.trailing = std::move(trailing),
			.currentProject = current,
		});
		// The worktrees and agents supplied by this provider are local.
		if (!current || isRemote) continue;

		bool currentWorktreeEmitted = false;
		std::size_t currentWorktree = 0;
		if (worktrees && worktrees->CurrentRow()) {
			currentWorktree = *worktrees->CurrentIndex();
			const auto& currentRow = *worktrees->CurrentRow();
			const auto currentLabel = WorktreeLabel(currentRow);
			rows.push_back({
				.kind = EProjectsRowKind::CurrentWorktree,
				.projectIndex = projectIndex,
				.worktreeIndex = currentWorktree,
				.label = currentLabel,
				.description = WorktreeDescription(currentRow, projectName, currentLabel, texts),
				.currentProject = true,
				.primaryWorktree = currentWorktree == 0,
				.enabled = currentRow.CanActivate(),
			});
			currentWorktreeEmitted = true;
		}

		for (std::size_t agentIndex = 0; agentIndex < agents.size(); ++agentIndex) {
			const auto& agent = agents[agentIndex];
			rows.push_back({
				.kind = EProjectsRowKind::Agent,
				.projectIndex = projectIndex,
				.agentIndex = agentIndex,
				// Herdr's default agent row: the product name only. The agent's
				// own session name is hover text, unless it merely repeats the name.
				.label = agent.name,
				.tooltip = agent.sessionTitle == agent.name ? std::wstring{} : agent.sessionTitle,
				.currentProject = true,
			});
		}

		if (!currentWorktreeEmitted) continue;
		const auto hiddenCount = worktrees->Rows().size() - 1U;
		if (hiddenCount == 0) continue;
		rows.push_back({
			.kind = EProjectsRowKind::WorktreesToggle,
			.projectIndex = projectIndex,
			.label = std::wstring(worktreesExpanded
				? texts.hideLinkedWorktrees : texts.showLinkedWorktrees),
			.hiddenWorktreeCount = hiddenCount,
			.currentProject = true,
			.expanded = worktreesExpanded,
		});
		if (!worktreesExpanded) continue;
		for (std::size_t worktreeIndex = 0; worktreeIndex < worktrees->Rows().size(); ++worktreeIndex) {
			if (worktreeIndex == currentWorktree) continue;
			const auto& worktree = worktrees->Rows()[worktreeIndex];
			const auto worktreeLabel = WorktreeLabel(worktree);
			rows.push_back({
				.kind = EProjectsRowKind::Worktree,
				.projectIndex = projectIndex,
				.worktreeIndex = worktreeIndex,
				.label = worktreeLabel,
				.description = WorktreeDescription(worktree, projectName, worktreeLabel, texts),
				.currentProject = true,
				.primaryWorktree = worktreeIndex == 0,
				.enabled = worktree.CanActivate(),
			});
		}
	}

	if (preferredKind) {
		for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
			const auto& row = rows[rowIndex];
			if (row.kind != *preferredKind) continue;
			if (row.kind == EProjectsRowKind::Project && preferredProjectIndex
				&& row.projectIndex != *preferredProjectIndex) {
				continue;
			}
			if (row.worktreeIndex && worktrees
				&& *row.worktreeIndex < worktrees->Rows().size()
				&& !preferredWorktreeIdentity.empty()
				&& worktrees->Rows()[*row.worktreeIndex].identity != preferredWorktreeIdentity) {
				continue;
			}
			if (row.kind == EProjectsRowKind::Agent && row.agentIndex
				&& *row.agentIndex < agents.size()
				&& !preferredAgentIdentity.empty()
				&& agents[*row.agentIndex].identity != preferredAgentIdentity) {
				continue;
			}
			selectedRowIndex = rowIndex;
			break;
		}
	}
	if (!selectedRowIndex && currentProjectIndex) {
		const auto selected = std::ranges::find_if(rows, [currentProjectIndex](const auto& row) {
			return row.kind == EProjectsRowKind::Project
				&& row.projectIndex == *currentProjectIndex;
		});
		if (selected != rows.end()) {
			selectedRowIndex = static_cast<std::size_t>(selected - rows.begin());
		}
	}
	if (!selectedRowIndex && !rows.empty()) selectedRowIndex = 0;
	return { std::move(rows), currentProjectIndex, selectedRowIndex };
}

AgentSessionsProjection ProjectAgentSessions(
	const ProjectSessionsInput& sessions, const ProjectsTexts& texts)
{
	AgentSessionsProjection result;
	if (sessions.state == EProjectSessionsState::Unavailable) {
		result.emptyMessage = texts.unavailable;
		return result;
	}
	static const AgentSessionViewState kDefaultView;
	const auto& view = sessions.view != nullptr ? *sessions.view : kDefaultView;
	enum class EPart : std::uint8_t { Pinned, Listed, Archived };
	std::vector<std::wstring> identities;
	std::vector<EPart> parts;
	identities.reserve(sessions.sessions.size());
	parts.reserve(sessions.sessions.size());
	std::size_t archivedCount = 0;
	for (const auto& session : sessions.sessions) {
		identities.push_back(AgentSessionIdentity(session));
		const auto part = IsAgentSessionArchived(view, identities.back()) ? EPart::Archived
			: IsAgentSessionPinned(view, identities.back()) ? EPart::Pinned : EPart::Listed;
		if (part == EPart::Archived) ++archivedCount;
		parts.push_back(part);
	}
	const auto append = [&](const EPart part, const std::size_t maximum) {
		std::size_t added = 0;
		for (std::size_t sessionIndex = 0; sessionIndex < sessions.sessions.size(); ++sessionIndex) {
			if (parts[sessionIndex] != part) continue;
			if (added == maximum) break;
			++added;
			const auto& session = sessions.sessions[sessionIndex];
			const auto provider = std::wstring(AgentSessionProviderDisplayName(session.provider));
			const auto title = session.title.empty() ? texts.untitledSession : session.title;
			if (!result.selectedRowIndex && !sessions.preferredIdentity.empty()
				&& identities[sessionIndex] == sessions.preferredIdentity) {
				result.selectedRowIndex = result.rows.size();
			}
			result.rows.push_back({
				.sessionIndex = sessionIndex,
				.label = title,
				.description = provider,
				.trailing = FormatAgentSessionAge(session.lastActivityUnixSeconds,
					sessions.nowUnixSeconds, texts.sessionAge),
				.tooltip = title + L"\n" + provider + L" - " + session.id
					+ L"\n" + texts.resumeSessionHint,
				.pinned = part == EPart::Pinned,
				.archived = part == EPart::Archived,
			});
		}
	};
	append(EPart::Pinned, sessions.sessions.size());
	append(EPart::Listed, view.displayCount);
	if (archivedCount != 0) {
		if (sessions.preferredIdentity == kArchivedAgentSessionsRowIdentity) {
			result.selectedRowIndex = result.rows.size();
		}
		result.rows.push_back({
			.kind = EAgentSessionsRowKind::ArchivedToggle,
			.label = FormatCount(texts.archivedSessionsFormat, archivedCount),
			.expanded = sessions.archivedExpanded,
		});
		if (sessions.archivedExpanded) append(EPart::Archived, sessions.sessions.size());
	}
	if (result.rows.empty()) {
		result.emptyMessage = sessions.state == EProjectSessionsState::Loading
			? texts.loadingSessions : texts.noSessions;
	}
	return result;
}

std::size_t CountAgentsAwaitingSessionHistory(
	const std::span<const ProjectAgentSighting> agents,
	const std::span<const AgentSessionRecord> sessions)
{
	std::size_t waiting = 0;
	for (const auto provider : { EAgentSessionProvider::ClaudeCode, EAgentSessionProvider::Codex,
		EAgentSessionProvider::Devin, EAgentSessionProvider::Pi }) {
		const auto name = AgentSessionProviderDisplayName(provider);
		std::vector<std::int64_t> appeared;
		for (const auto& agent : agents) {
			if (agent.name == name) appeared.push_back(agent.firstSeenUnixSeconds);
		}
		if (appeared.empty()) continue;
		std::vector<std::int64_t> activity;
		for (const auto& session : sessions) {
			if (session.provider == provider && session.lastActivityUnixSeconds > 0) {
				activity.push_back(session.lastActivityUnixSeconds);
			}
		}
		// The latest agent is the hardest to cover, so it takes the newest
		// session first; a session too old for it may still cover an earlier one.
		std::ranges::sort(appeared, std::ranges::greater{});
		std::ranges::sort(activity, std::ranges::greater{});
		std::size_t next = 0;
		for (const auto firstSeen : appeared) {
			if (next < activity.size() && activity[next] >= firstSeen) {
				++next;
			} else {
				++waiting;
			}
		}
	}
	return waiting;
}

std::optional<ProjectDropGap> HitTestProjectDropGap(const std::span<const ProjectsRow> rows,
	const int firstRowTop, const int rowHeight, const int pointY) noexcept
{
	if (rows.empty() || rowHeight <= 0) return std::nullopt;
	const auto top = static_cast<long long>(firstRowTop);
	const auto height = static_cast<long long>(rowHeight);
	const auto bottom = top + height * static_cast<long long>(rows.size());
	const auto y = static_cast<long long>(pointY);
	if (y < top || y >= bottom) return std::nullopt;
	std::optional<ProjectDropGap> nearest;
	long long nearestDistance = 0;
	const auto consider = [&](const std::size_t insertionRow, std::optional<std::size_t> before) {
		const auto gapY = top + height * static_cast<long long>(insertionRow);
		const auto distance = gapY > y ? gapY - y : y - gapY;
		// Later gaps win ties, so an exact midpoint is the bottom half.
		if (!nearest || distance <= nearestDistance) {
			nearest = ProjectDropGap{ insertionRow, before };
			nearestDistance = distance;
		}
	};
	for (std::size_t index = 0; index < rows.size(); ++index) {
		if (rows[index].kind == EProjectsRowKind::Project) consider(index, rows[index].projectIndex);
	}
	if (!nearest) return std::nullopt;
	consider(rows.size(), std::nullopt);
	return nearest;
}

} // namespace workbench::projects
