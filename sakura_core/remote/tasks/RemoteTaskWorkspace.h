/*! @file @brief One explicitly selected Linux task workspace and its diagnostics. */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/tasks/RemoteTaskCatalog.h"
#include "workbench/output/OutputService.h"
#include "workbench/problems/MarkerService.h"
#include "workbench/tasks/FolderTaskCatalogRegistry.h"
#include "workbench/tasks/TaskExecutionService.h"

namespace terminal { class CTerminalRuntimeService; }

namespace remote {

//! UI-thread owner for one epoch. The session and files must outlive this
//! object. Permission only covers the definition displayed by Confirm.
//! Cancellation, rejection and disconnect do not enqueue another start.
class RemoteTaskWorkspace final {
public:
	using Definition = workbench::tasks::TaskConfigurationDefinition;
	using Result = workbench::tasks::TaskExecutionOperationResult;
	using Confirm = std::function<bool(const Definition&)>;
	using Completion = std::function<void(std::wstring error, Result)>;

	RemoteTaskWorkspace(RemoteSession& session, RemoteFiles& files,
		std::shared_ptr<terminal::CTerminalRuntimeService> runtime);
	~RemoteTaskWorkspace();

	[[nodiscard]] bool Ready() const noexcept;
	[[nodiscard]] bool Busy() const noexcept;
	void Load(std::function<void(std::wstring)> callback);
	[[nodiscard]] workbench::tasks::TaskCommandSelection Select(std::wstring_view group) const;
	void Start(Definition definition, std::string operation, Confirm confirm, Completion complete);
	void Disconnect() noexcept;

	[[nodiscard]] workbench::tasks::TaskExecutionServiceSnapshot Snapshot() const;
	[[nodiscard]] workbench::problems::MarkerService& Markers() noexcept;
	[[nodiscard]] workbench::output::OutputService& Output() noexcept;

private:
	RemoteSession& m_session;
	RemoteTaskCatalog m_catalog;
	std::uint64_t m_epoch{};
	bool m_prompting{};
	struct Projection;
	std::shared_ptr<Projection> m_projection;
	std::unique_ptr<workbench::tasks::TaskExecutionService> m_execution;
};

} // namespace remote
