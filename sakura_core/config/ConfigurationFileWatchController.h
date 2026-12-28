/*! @file
 * @brief Cancellable, HWND-free watch lifecycle for file-backed configuration.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/filesystem/IFileService.h>

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace config {

//! A notification is advisory: its consumer must resnapshot through the
//! existing file-source controller before mutating configuration state.
enum class EConfigurationFileWatchChange : std::uint8_t {
	ProfileSettings,
	WorkspaceFolderSettings,
	WorkspaceConfiguration,
	//! An overflow, rescan, or disposed watch invalidated the topology. The
	//! consumer must resnapshot every configured document.
	FullRescan,
	//! A rebuild could not start its watch workers (for example, thread
	//! creation failed under memory pressure, #397). Every watch of the
	//! topology is cancelled and joined, so nothing is watched until a retried
	//! rebuild succeeds; that retry runs under the rebuild backoff and announces
	//! FullRescan when it succeeds. The consumer should report the gap.
	WatchUnavailable,
};

enum class EConfigurationFileWatchStatus : std::uint8_t {
	Started,
	Updated,
	Stopped,
	InvalidRequest,
	CapacityExceeded,
	StartFailed,
	NotStarted,
	ReentrantStopDenied,
};

struct ConfigurationFileWatchResult final {
	EConfigurationFileWatchStatus status{ EConfigurationFileWatchStatus::StartFailed };
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EConfigurationFileWatchStatus::Started
			|| status == EConfigurationFileWatchStatus::Updated
			|| status == EConfigurationFileWatchStatus::Stopped;
	}
};

//! The explicit resources forming one immutable watch topology. Folder roots,
//! rather than only `.vscode`, deliberately keep initially-missing `.vscode`
//! lifecycle visible through a non-recursive parent watch.
struct ConfigurationFileWatchRequest final {
	const platform::uri::Uri profileSettings;
	const std::vector<platform::uri::Uri> workspaceFolders;
	const std::optional<platform::uri::Uri> workspaceConfiguration;
};

//! Runtime-owned watch lifecycle. It owns cancellation and worker joins, but
//! borrows the filesystem service and never reads, parses, or applies settings.
//! Each requested directory watch is non-recursive. For each workspace folder,
//! the topology is exactly two levels: folder -> `.vscode` lifecycle and, when
//! present, `.vscode` -> `settings.json` membership.
//! A rebuild recreates every watch and is followed by one FullRescan
//! notification, or by one WatchUnavailable when its workers could not be
//! started (the retry then follows under the backoff). The first rebuild after a quiet period runs after the normal
//! debounce; consecutive rebuilds back off exponentially with jitter up to a
//! bounded maximum, and Stop interrupts that wait.
class CConfigurationFileWatchController final {
public:
	using ChangeCallback = std::function<void(EConfigurationFileWatchChange)>;
	//! Decorate a worker body or reject admission by throwing. Only the
	//! controller starts threads and owns their cancellation and join.
	using WorkerBody = std::function<void()>;
	using PrepareWorker = std::function<WorkerBody(WorkerBody)>;

	explicit CConfigurationFileWatchController(platform::filesystem::IFileService& fileService) noexcept;
	//! Test seam for worker creation failure (#397).
	CConfigurationFileWatchController(platform::filesystem::IFileService& fileService, PrepareWorker prepareWorker) noexcept;
	~CConfigurationFileWatchController();

	CConfigurationFileWatchController(const CConfigurationFileWatchController&) = delete;
	CConfigurationFileWatchController& operator=(const CConfigurationFileWatchController&) = delete;

	//! Replaces the complete topology. Watch failures are intentionally
	//! best-effort capability gaps; successful watches remain active. A watch
	//! worker that cannot be started makes the whole Start fail with
	//! `StartFailed`, every started worker joined.
	[[nodiscard]] ConfigurationFileWatchResult Start(const ConfigurationFileWatchRequest& request, ChangeCallback callback) noexcept;
	//! Replaces the topology and rebuilds it. A request whose resources have the
	//! same URI identity, in the same order, as the current request is
	//! idempotent: it returns `Updated` without rebuilding or notifying, so a
	//! consumer may refresh the topology from its own FullRescan handler.
	[[nodiscard]] ConfigurationFileWatchResult Update(const ConfigurationFileWatchRequest& request) noexcept;
	//! Cancels every watch, joins workers and the dispatcher, and guarantees that
	//! no callback can begin after it returns.
	//! Calling Stop from this controller's own callback is explicitly rejected:
	//! another lifecycle owner must finalize after the callback returns, avoiding
	//! a dispatcher self-join and destruction on the active callback stack.
	[[nodiscard]] ConfigurationFileWatchResult Stop() noexcept;

private:
	struct WatchSlot;

	//! Creates the topology's watches and their workers. On any failure it
	//! cancels every watch it holds and returns false; the caller joins the
	//! workers that did start, outside `m_mutex`.
	[[nodiscard]] bool StartWorkersLocked() noexcept;
	[[nodiscard]] ConfigurationFileWatchResult StopLocked(ChangeCallback& retired) noexcept;
	void CancelAndJoinWorkers() noexcept;
	void DispatchMain() noexcept;
	void Queue(EConfigurationFileWatchChange change, bool rebuild) noexcept;
	//! Returns false when the new topology's workers could not be started; the
	//! controller is then left with no watch and a rebuild requested.
	[[nodiscard]] bool RebuildTopology() noexcept;
	void Dispatch(EConfigurationFileWatchChange change) noexcept;
	[[nodiscard]] bool IsDispatcherThread() noexcept;
	[[nodiscard]] static EConfigurationFileWatchStatus ValidateRequest(const ConfigurationFileWatchRequest& request) noexcept;

	platform::filesystem::IFileService& m_fileService;
	PrepareWorker m_prepareWorker;
	//! Serializes ownership-changing Start/Stop operations. State callbacks never
	//! take this lock, so an external Stop can still join the dispatcher.
	std::mutex m_lifecycleMutex;
	std::mutex m_mutex;
	std::condition_variable m_pending;
	std::unique_ptr<const ConfigurationFileWatchRequest> m_request;
	//! Installed before dispatcher creation and retired only after its join.
	ChangeCallback m_callback;
	std::vector<std::unique_ptr<WatchSlot>> m_slots;
	std::optional<std::jthread> m_dispatcher;
	std::thread::id m_dispatcherThreadId;
	bool m_started = false;
	bool m_stopping = false;
	bool m_rebuildRequested = false;
	bool m_rebuilding = false;
	bool m_profilePending = false;
	bool m_folderPending = false;
	bool m_workspacePending = false;
};

} // namespace config
