/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchLayoutStateTypes.h"
#include "config/WorkspaceContextTypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace workbench::commands {

inline constexpr std::size_t kMaxWorkbenchContextKeyLength = 160;
inline constexpr std::size_t kMaxWorkbenchContextValueLength = 1'024;

using WorkbenchContextValue = std::variant<bool, std::int64_t, std::string>;
using WorkbenchContextKeyMap = std::map<std::string, WorkbenchContextValue, std::less<>>;

//! Editor state supplied by the native composition root with the layout and
//! workspace snapshots. This pure value type avoids an editor implementation
//! dependency in the command/context layer.
struct WorkbenchEditorCommandContext {
	const bool hasActiveEditor = false;
	const bool activeEditorDirty = false;
	//! Upstream's `EditorContextKeys.inDiffEditor` (`isInDiffEditor`). It is a core
	//! editor key, not a Git one, even though the Git extension is what gates its
	//! selected-range commands on it: the question it answers is what kind of
	//! editor is active, which only the editor layer can know.
	const bool inDiffEditor = false;
	//! A saved file can reload external changes even when the editor is clean.
	const bool activeEditorCanRevert = false;
	//! VS Code's debugState of the focused session, sampled for this projection.
	const std::string_view debugState = "inactive";
	//! VS Code's remoteName (wsl or ssh-remote). Keep the authority type
	//! during disconnect. Only an explicitly local window has an empty name.
	const std::string_view remoteName{};
};

//! Source-control state the command surfaces gate on. Upstream's Git extension
//! publishes `gitOpenRepositoryCount` from its runtime; our Git provider
//! is native, so the core projection owns the key instead. Same key, same
//! meaning, different owner - see `workbench/scm/CLAUDE.md`.
struct WorkbenchScmCommandContext {
	const std::int64_t gitOpenRepositoryCount = 0;
};

//! The update state the `update.*` surfaces gate on. Upstream declares
//! `CONTEXT_UPDATE_STATE = new RawContextKey<string>('updateState',
//! StateType.Uninitialized)` and publishes the raw `StateType` string, so this
//! carries a string rather than an enum: the command layer must not depend on
//! `update/`, and the value that crosses is the one upstream's `when` clauses
//! compare against (`"checking for updates"`, spaces and all).
struct WorkbenchUpdateCommandContext {
	const std::string updateState{"uninitialized"};
};

//! A complete set of command inputs for one publication. Missing sources
//! mean the same defaults as an empty local window, never values borrowed
//! from the previous revision. The service copies editor string views while
//! projecting, so only the synchronously sampled input borrows those strings.
struct WorkbenchCommandProjection {
	const WorkbenchEditorCommandContext editor{};
	const bool recentlyOpenedAvailable = false;
	const WorkbenchScmCommandContext scm{};
	const WorkbenchUpdateCommandContext update{};
};

//! An owner/generation pair deliberately independent of the extension transport.
struct WorkbenchCommandOwner {
	const std::string ownerId;
	const std::uint64_t generation{};

	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]]
	friend bool operator==(const WorkbenchCommandOwner&, const WorkbenchCommandOwner&) noexcept = default;
	[[nodiscard]] bool operator<(const WorkbenchCommandOwner& other) const noexcept
	{
		return ownerId < other.ownerId || (ownerId == other.ownerId && generation < other.generation);
	}
};

enum class EWorkbenchContextMutationStatus : std::uint8_t {
	Succeeded,
	NotApplicable,
	Invalid,
	Conflict,
};

struct WorkbenchContextMutationResult {
	const EWorkbenchContextMutationStatus status = EWorkbenchContextMutationStatus::Invalid;
	const std::uint64_t revision{};

	[[nodiscard]] bool Succeeded() const noexcept { return status == EWorkbenchContextMutationStatus::Succeeded; }
};

//! An immutable read used by command evaluation. It cannot expose mutable service state.
struct WorkbenchContextKeySnapshot {
	const std::uint64_t revision{};
	const WorkbenchContextKeyMap values{};
};

/*! 
	@brief Window-local context keys with a core-owned `workbench.*` namespace.

	Only SetCoreProjection can publish keys. Writers serialize the comparison and
	publication of a complete projection. A reader pins one immutable revision and
	can copy it without holding the writer lock.
*/
class WorkbenchContextKeyService final {
public:
	WorkbenchContextKeyService() = default;
	WorkbenchContextKeyService(const WorkbenchContextKeyService&) = delete;
	WorkbenchContextKeyService& operator=(const WorkbenchContextKeyService&) = delete;

	[[nodiscard]] WorkbenchContextMutationResult SetCoreProjection(
		const layout::WorkbenchLayoutStateSnapshot& snapshot);
	[[nodiscard]] WorkbenchContextMutationResult SetCoreProjection(
		const layout::WorkbenchLayoutStateSnapshot& snapshot,
		const config::WorkspaceContextSnapshot& workspace);
	[[nodiscard]] WorkbenchContextMutationResult SetCoreProjection(
		const layout::WorkbenchLayoutStateSnapshot& snapshot,
		const config::WorkspaceContextSnapshot& workspace,
		const WorkbenchCommandProjection& context);
	[[nodiscard]] WorkbenchContextKeySnapshot Snapshot() const;
	[[nodiscard]] static bool IsValidKey(std::string_view key) noexcept;
	[[nodiscard]] static bool IsReservedCoreKey(std::string_view key) noexcept;

private:
	std::mutex m_writeMutex;
	std::atomic<std::shared_ptr<const WorkbenchContextKeySnapshot>> m_published;
};

//! Fail-closed subset of VS Code `when` expression semantics for the native command boundary.
class WorkbenchWhenClauseEvaluator final {
public:
	[[nodiscard]] static bool Evaluate(std::string_view expression,
		const WorkbenchContextKeySnapshot& context) noexcept;
};

} // namespace workbench::commands
