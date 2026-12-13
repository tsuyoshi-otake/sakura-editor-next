/*! @file
 * @brief Explicit, version-pinned Linux folder task selection.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/tasks/TaskConfigurationCatalog.h"

#include <functional>
#include <memory>
#include <string>

namespace remote {

class RemoteFiles;
class RemoteSession;

//! Owner-thread service. Session and files must outlive the catalog.
//! Nothing is loaded or run at startup. Poll the owning RemoteSession for
//! progress. Reset before destroying callback targets.
class RemoteTaskCatalog final {
public:
	RemoteTaskCatalog(RemoteSession& session, RemoteFiles& files);
	~RemoteTaskCatalog();
	RemoteTaskCatalog(const RemoteTaskCatalog&) = delete;
	RemoteTaskCatalog& operator=(const RemoteTaskCatalog&) = delete;

	//! Fresh load for an explicit command. Empty code means success. A failed
	//! or pending reload cannot expose a previously accepted task command.
	void Load(std::function<void(std::wstring)> callback);
	//! Recheck the captured selection and stat the pinned source after the
	//! picker and trust prompt. False never authorizes execution or a retry.
	void Validate(const workbench::tasks::TaskConfigurationDefinition& selected,
		std::function<void(bool)> callback);
	[[nodiscard]] workbench::tasks::TaskConfigurationCatalogSnapshot Snapshot() const;
	[[nodiscard]] bool Busy() const noexcept;
	//! Invalidates all definitions and completes pending requests once.
	void Reset() noexcept;

private:
	struct State;
	std::shared_ptr<State> m_state;
};

} // namespace remote
