/*! @file
 * @brief Pure read-only projection for one Project's worktree children.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/worktree/GitWorktreePorcelainParser.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace workbench::agent {

enum class EAgentWorktreeWindowState : std::uint8_t {
	ThisWindow,
	OpenInNewWindow,
};

struct AgentWorktreeRow final {
	const std::wstring path;
	const std::wstring identity;
	const std::wstring name;
	const std::wstring branch;
	const std::wstring head;
	const EAgentWorktreeWindowState windowState{ EAgentWorktreeWindowState::OpenInNewWindow };
	const bool detached = false;
	const bool bare = false;
	const bool locked = false;
	const bool prunable = false;

	[[nodiscard]] bool CanActivate() const noexcept { return !locked && !prunable && !bare; }
	friend bool operator==(const AgentWorktreeRow&, const AgentWorktreeRow&) noexcept = default;
};

enum class EAgentWorkspacesProjectionStatus : std::uint8_t {
	Succeeded,
	NoWorkspace,
	InvalidWorkspacePath,
	CurrentWorktreeUnavailable,
	AmbiguousCurrentWorktree,
};

//! Selection and the current row are derived together. A failed projection
//! exposes no stale rows or indices, including when more than one row is current.
class AgentWorkspacesProjectionResult final {
public:
	explicit AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus failure) noexcept
		: m_status(failure == EAgentWorkspacesProjectionStatus::Succeeded
			? EAgentWorkspacesProjectionStatus::InvalidWorkspacePath : failure) {}
	explicit AgentWorkspacesProjectionResult(std::vector<AgentWorktreeRow> rows, std::wstring_view selectedIdentity = {});

	[[nodiscard]] EAgentWorkspacesProjectionStatus Status() const noexcept { return m_status; }
	[[nodiscard]] bool Succeeded() const noexcept { return m_status == EAgentWorkspacesProjectionStatus::Succeeded; }
	[[nodiscard]] const std::vector<AgentWorktreeRow>& Rows() const noexcept { return m_rows; }
	[[nodiscard]] std::optional<std::size_t> CurrentIndex() const noexcept { return m_currentIndex; }
	[[nodiscard]] std::optional<std::size_t> SelectedIndex() const noexcept { return m_selectedIndex; }
	[[nodiscard]] const AgentWorktreeRow* CurrentRow() const noexcept
	{
		return m_currentIndex && *m_currentIndex < m_rows.size() ? &m_rows[*m_currentIndex] : nullptr;
	}

private:
	EAgentWorkspacesProjectionStatus m_status;
	std::vector<AgentWorktreeRow> m_rows;
	std::optional<std::size_t> m_currentIndex;
	std::optional<std::size_t> m_selectedIndex;
};

//! True when `candidateIdentity` names `worktreeIdentity` itself or one of its
//! descendants. Both arguments must be identities emitted by the worktree path
//! normalizer, never display paths.
[[nodiscard]] bool IsWorktreeIdentityAtOrBelow(
	std::wstring_view candidateIdentity, std::wstring_view worktreeIdentity) noexcept;

//! Resolves an existing directory through junctions, symlinks, and volume
//! aliases into a comparison-only final-path identity. Missing or inaccessible
//! directories fail closed.
[[nodiscard]] std::optional<std::wstring> ResolvePhysicalDirectoryIdentity(
	std::wstring_view path) noexcept;

using AgentDirectoryIdentityResolver =
	std::function<std::optional<std::wstring>(std::wstring_view)>;

//! Builds the navigation-only row model. It does not read status, SCM provider
//! state, terminals, or other windows. The longest containing worktree wins for
//! an opened subdirectory; two equally specific matches fail closed.
[[nodiscard]] AgentWorkspacesProjectionResult ProjectAgentWorkspaces(
	std::span<const worktree::GitWorktreeRecord> records,
	std::wstring_view workspacePath,
	std::wstring_view selectedIdentity = {},
	const AgentDirectoryIdentityResolver& identityResolver = ResolvePhysicalDirectoryIdentity);

} // namespace workbench::agent
