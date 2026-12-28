/*! @file
 * @brief File-backed, cancellable source adapter for workspace artifacts.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/filesystem/IFileService.h>
#include "workbench/workspace/WorkspaceArtifactDocumentService.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace workbench::workspace {

enum class EWorkspaceArtifactDocumentSourceStatus : std::uint8_t {
	Started,
	Updated,
	Reloaded,
	Stopped,
	InvalidRequest,
	CapacityExceeded,
	StartFailed,
	RetirementUnavailable,
	NotStarted,
	ReentrantStopDenied,
	ReadFailed,
};

struct WorkspaceArtifactDocumentSourceResult final {
	WorkspaceArtifactDocumentSourceResult(EWorkspaceArtifactDocumentSourceStatus outcome,
		std::optional<platform::filesystem::EFileResultStatus> failure = {},
		std::vector<WorkspaceArtifactDocumentResult> documents = {}, bool finalized = false) noexcept
		: status(outcome), fileStatus(failure), retirementFinalized(finalized), m_documents(std::move(documents)) {}

	const EWorkspaceArtifactDocumentSourceStatus status;
	const std::optional<platform::filesystem::EFileResultStatus> fileStatus;
	//! Stop returns after handing live threads to the bounded reaper. These
	//! two outcomes are mutually exclusive for a successful Stop.
	const bool retirementFinalized;

	[[nodiscard]] const std::vector<WorkspaceArtifactDocumentResult>& Documents() const noexcept
	{
		return m_documents;
	}

	[[nodiscard]] bool RetirementPending() const noexcept
	{
		return status == EWorkspaceArtifactDocumentSourceStatus::Stopped && !retirementFinalized;
	}

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkspaceArtifactDocumentSourceStatus::Started
			|| status == EWorkspaceArtifactDocumentSourceStatus::Updated
			|| status == EWorkspaceArtifactDocumentSourceStatus::Reloaded
			|| status == EWorkspaceArtifactDocumentSourceStatus::Stopped;
	}

private:
	// Move the batch out of the controller without copying document diagnostics.
	std::vector<WorkspaceArtifactDocumentResult> m_documents;
};

//! Every request is a complete immutable topology. The generation must advance
//! whenever the workspace identity/topology changes; revisions are assigned by
//! this controller for each completed filesystem operation.
struct WorkspaceArtifactDocumentSourceRequest final {
	const std::uint64_t generation = 0;
	const std::vector<platform::uri::Uri> workspaceFolders;
	const std::optional<platform::uri::Uri> workspaceConfiguration;
};

//! Production composition boundary: it retains shared ownership of the
//! `IFileService` and pure artifact service while retired work is pending,
//! reads `.code-workspace` plus each `.vscode/{tasks,launch,extensions}.json`,
//! and owns only cancellable watches/workers. It never owns Task/DAP/extension
//! execution and does not stop either shared service.
class CWorkspaceArtifactDocumentSourceController final {
public:
	using ReloadCallback = std::function<void(const WorkspaceArtifactDocumentSourceResult&)>;

	explicit CWorkspaceArtifactDocumentSourceController(
		std::shared_ptr<platform::filesystem::IFileService> fileService,
		std::shared_ptr<CWorkspaceArtifactDocumentService> documentService) noexcept;
	~CWorkspaceArtifactDocumentSourceController();

	CWorkspaceArtifactDocumentSourceController(const CWorkspaceArtifactDocumentSourceController&) = delete;
	CWorkspaceArtifactDocumentSourceController& operator=(const CWorkspaceArtifactDocumentSourceController&) = delete;

	//! Installs watches after an initial bounded snapshot. Watch capability gaps
	//! are best effort; successful reads remain usable without a watch backend.
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Start(
		const WorkspaceArtifactDocumentSourceRequest& request, ReloadCallback callback = {}) noexcept;
	//! Replaces the topology and schedules one deduplicated rebuild/reload.
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Update(const WorkspaceArtifactDocumentSourceRequest& request) noexcept;
	//! Performs one bounded reload while started. Read/parse failures preserve the
	//! last accepted service document; only NotFound removes a contribution.
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Reload() noexcept;
	//! Cancels watches, wakes workers, and transfers every worker/dispatcher to
	//! the bounded retirement service. Return is non-blocking with respect to
	//! worker completion; the result exposes pending versus finalized retirement.
	//! Stop from this adapter callback is rejected.
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Stop() noexcept;
	//! Non-blocking observation of the last lifecycle's retirement terminal state.
	[[nodiscard]] bool IsRetirementFinalized() const noexcept;

private:
	struct SharedState;

	[[nodiscard]] static EWorkspaceArtifactDocumentSourceStatus ValidateRequest(
		const WorkspaceArtifactDocumentSourceRequest& request) noexcept;

	std::shared_ptr<platform::filesystem::IFileService> m_fileService;
	std::shared_ptr<CWorkspaceArtifactDocumentService> m_documentService;
	//! Serializes Start/Stop state transitions, including initial reload and
	//! dispatcher publication. A concurrent Stop waits for Start to publish a
	//! complete lifecycle or roll it back; ordinary Reload reads remain outside
	//! this gate and are fenced immediately before their service mutation.
	std::mutex m_lifecycleMutex;
	// Reload and dispatcher-origin checks take a snapshot before the lifecycle
	// lock, even while another Start publishes a replacement generation.
	std::atomic<std::shared_ptr<SharedState>> m_state;
};

} // namespace workbench::workspace
