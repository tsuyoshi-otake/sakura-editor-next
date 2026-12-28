/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/WorkspaceContextTypes.h"

namespace config {

//! Pure in-memory workspace context contract.
class IWorkspaceContextService {
public:
	virtual ~IWorkspaceContextService() = default;

	virtual WorkspaceContextSnapshot Snapshot() const = 0;
	virtual WorkspaceContextResult SetEmpty(const WorkspaceContextOperation& operation) = 0;
	virtual WorkspaceContextResult SetFolder(const SetFolderRequest& request) = 0;
	virtual WorkspaceContextResult SetWorkspace(const SetWorkspaceRequest& request) = 0;

	//! A nonempty listener receives changes in commit order. Reentrant or
	//! concurrent writes enqueue behind the current delivery. Empty listeners
	//! and exhausted IDs return an inactive token. Allocation failure propagates
	//! without registering. Reset cancels pending calls. An acquired call can
	//! finish and must own its captures. Service destruction detaches observers.
	//! IsActive reports ownership of cleanup until the token is reset or moved.
	[[nodiscard]] virtual WorkspaceContextSubscription ObserveChanges(WorkspaceContextListener listener) = 0;
};

} // namespace config
