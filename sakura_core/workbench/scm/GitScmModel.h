/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/decorations/FileDecorationModel.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::scm {

enum class EGitExecutionStatus : std::uint8_t;

//! Whether one status command produced a replacement repository snapshot.
//! Every non-success terminal state is retained as an execution diagnostic; it
//! is never an empty repository snapshot.
enum class EGitStatusRefreshDisposition : std::uint8_t {
	ApplySnapshot,
	RetainSnapshot,
};

//! Classify the status command without naming a presentation or SCM consumer.
[[nodiscard]] EGitStatusRefreshDisposition ClassifyGitStatusRefresh(
	EGitExecutionStatus status) noexcept;

//! A porcelain-v2 change owns both XY columns and, for renames, both
//! names. An untracked entry is encoded by ?? and never needs a second flag.
class GitChange final {
public:
	GitChange(std::wstring path, wchar_t index, wchar_t worktree, bool conflicted = false,
		std::wstring originalPath = {})
		: m_path(std::move(path)), m_originalPath(std::move(originalPath)),
		m_index(index), m_worktree(worktree), m_conflicted(conflicted) {}

	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] const std::wstring& OriginalPath() const noexcept { return m_originalPath; }
	//! IndexStatus describes HEAD -> index, WorktreeStatus the index -> worktree.
	[[nodiscard]] wchar_t IndexStatus() const noexcept { return m_index; }
	[[nodiscard]] wchar_t WorktreeStatus() const noexcept { return m_worktree; }
	[[nodiscard]] bool Untracked() const noexcept { return m_index == L'?' && m_worktree == L'?'; }
	[[nodiscard]] bool Conflicted() const noexcept { return m_conflicted; }
	[[nodiscard]] bool operator==(const GitChange& other) const noexcept
	{
		return m_index == other.m_index && m_worktree == other.m_worktree
			&& m_conflicted == other.m_conflicted && m_path == other.m_path && m_originalPath == other.m_originalPath;
	}

private:
	std::wstring m_path;
	std::wstring m_originalPath;
	wchar_t m_index;
	wchar_t m_worktree;
	bool m_conflicted;
};

//! Branch, divergence and changed paths come from a single status reply.
//! Consumers replace the entire snapshot and cannot splice two revisions.
class GitScmState final {
public:
	GitScmState() = default;
	GitScmState(bool repository, std::wstring branch, std::wstring commit, std::wstring upstream,
		int ahead, int behind, std::vector<GitChange> changes)
		: m_repository(repository), m_branch(std::move(branch)), m_commit(std::move(commit)),
		m_upstream(std::move(upstream)), m_ahead(ahead), m_behind(behind), m_changes(std::move(changes)) {}

	[[nodiscard]] bool IsRepository() const noexcept { return m_repository; }
	//! A detached HEAD has no branch. An unborn HEAD has no commit.
	[[nodiscard]] const std::wstring& Branch() const noexcept { return m_branch; }
	[[nodiscard]] const std::wstring& Commit() const noexcept { return m_commit; }
	[[nodiscard]] const std::wstring& Upstream() const noexcept { return m_upstream; }
	[[nodiscard]] int Ahead() const noexcept { return m_ahead; }
	[[nodiscard]] int Behind() const noexcept { return m_behind; }
	[[nodiscard]] const std::vector<GitChange>& Changes() const noexcept { return m_changes; }
	[[nodiscard]] bool operator==(const GitScmState& other) const noexcept
	{
		return m_repository == other.m_repository && m_branch == other.m_branch && m_commit == other.m_commit
			&& m_upstream == other.m_upstream && m_ahead == other.m_ahead && m_behind == other.m_behind
			&& m_changes == other.m_changes;
	}

private:
	bool m_repository{};
	std::wstring m_branch;
	std::wstring m_commit;
	std::wstring m_upstream;
	int m_ahead{};
	int m_behind{};
	std::vector<GitChange> m_changes;
};

[[nodiscard]] GitScmState ParsePorcelainV2(std::string_view bytes);

//!
//! @brief Which of Git's two comparison areas a row describes.
//!
//! Upstream reads `raw.x` for the index row and `raw.y` for the working-tree row
//! in two separate switches, so one path with both an `x` and a `y` becomes two
//! rows carrying two different statuses. The area is what selects between them;
//! a conflicted or untracked path is decided before either switch runs and does
//! not depend on it.
//!
enum class EGitChangeArea : std::uint8_t {
	Index,
	WorkingTree,
};

//!
//! @brief Upstream's `Status`, in its declaration order.
//!
//! `IGNORED` is deliberately absent: it comes from the `!!` porcelain code, which
//! this product never asks git to emit, so an enumerator for it would name a
//! state no parser here can produce.
//!
enum class EGitFileStatus : std::uint8_t {
	IndexModified,
	IndexAdded,
	IndexDeleted,
	IndexRenamed,
	IndexCopied,

	Modified,
	Deleted,
	Untracked,
	IntentToAdd,
	IntentToRename,
	TypeChanged,

	AddedByUs,
	AddedByThem,
	DeletedByUs,
	DeletedByThem,
	BothAdded,
	BothDeleted,
	BothModified,
};

//!
//! @brief The status of one row, exactly as upstream's three switches assign it.
//!
//! Returns no status when that area contributes no row at all, which is upstream
//! falling out of a `switch` with no matching `case`: an index `T` and a
//! working-tree `C` are both real porcelain codes that upstream lists nowhere, so
//! they produce no resource rather than an invented one.
//!
[[nodiscard]] std::optional<EGitFileStatus> ClassifyGitFileStatus(
	const GitChange& change, EGitChangeArea area) noexcept;

//! Upstream's `Resource.getStatusText`, unlocalized.
[[nodiscard]] std::string_view GitFileStatusText(EGitFileStatus status) noexcept;

//! Upstream's `Resource.getStatusLetter`.
[[nodiscard]] wchar_t GitFileStatusLetter(EGitFileStatus status) noexcept;

//! Upstream's `Resource.strikeThrough`: every flavour of deleted.
[[nodiscard]] bool IsGitFileStatusStruckThrough(EGitFileStatus status) noexcept;

//! Upstream's `Resource.getStatusColor`, as a theme-color role rather than a color.
[[nodiscard]] decorations::EFileDecorationColor GitFileStatusDecorationColor(
	EGitFileStatus status) noexcept;

/*!
	@brief Upstream's `Resource.resourceDecoration`: `propagate` for this status.

	Upstream sets `propagate` for every status except the two deleted ones, so a
	folder is never colored by a file it no longer contains. `IGNORED` is not a
	case here because this product never asks git for it; see `EGitFileStatus`.
*/
[[nodiscard]] bool DoesGitFileStatusPropagate(EGitFileStatus status) noexcept;

} // namespace workbench::scm
