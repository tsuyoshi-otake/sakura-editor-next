/*! @file
 * @brief UI-independent request planning shared by native workspace flows.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "config/WorkspaceContextTypes.h"
#include "workbench/workspace/WorkspaceEditingService.h"
#include "workbench/workspace/WorkspaceWindowTransitionService.h"

#include <utility>
#include <vector>

namespace workbench::workspace {

//! Builds document edit requests from an immutable context snapshot.  The
//! planner has no native-dialog, window, process, or persistence dependency so
//! the Empty/Folder/Workspace cases remain directly testable.
class CWorkspaceWindowTransitionPlanner final {
	using Window = WorkspaceWindowTransitionRequest::Window;
	using TargetOwner = WorkspaceWindowTransitionRequest::TargetOwner;

public:
	[[nodiscard]] static WorkspaceFoldersEditRequest BuildWorkspaceDocumentEdit(
		const config::WorkspaceContextSnapshot& current,
		platform::uri::Uri target,
		std::vector<WorkspaceFolderEdit> additionalFolders = {})
	{
		std::vector<WorkspaceFolderEdit> folders;
		folders.reserve(current.Folders().size() + additionalFolders.size());
		for (const auto& folder : current.Folders()) {
			// displayName may have been derived by the parser.  The editing service
			// recovers an explicitly stored `name` from the source document; omitting
			// it here prevents a derived label from becoming persistent metadata.
			folders.emplace_back(folder.uri, std::nullopt);
		}
		for (const auto& folder : additionalFolders) folders.push_back(folder);
		return {
			.source = current.WorkspaceConfigUri() ? *current.WorkspaceConfigUri() : target,
			.target = std::move(target),
			.folders = std::move(folders),
		};
	}

	[[nodiscard]] static constexpr WorkspaceWindowTransitionRequest ManagedReplacement() noexcept
	{
		return { Window::ReplaceCurrent, TargetOwner::Transition };
	}

	[[nodiscard]] static constexpr WorkspaceWindowTransitionRequest SaveAsReplacement() noexcept
	{
		// A user-selected target remains available for recovery if successor
		// launch fails; the previous window remains the active owner.
		return { Window::ReplaceCurrent, TargetOwner::Caller };
	}

	[[nodiscard]] static constexpr WorkspaceWindowTransitionRequest ManagedDuplicate() noexcept
	{
		return { Window::KeepCurrent, TargetOwner::Transition };
	}

	[[nodiscard]] static constexpr WorkspaceWindowTransitionRequest CloseToEmpty() noexcept
	{
		return { Window::ReplaceCurrent, TargetOwner::Caller };
	}
};

} // namespace workbench::workspace
