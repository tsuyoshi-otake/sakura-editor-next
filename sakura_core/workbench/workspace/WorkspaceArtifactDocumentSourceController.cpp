/*! @file
 * @brief File-backed, cancellable source adapter for workspace artifacts.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/workspace/WorkspaceArtifactDocumentSourceController.h"
#include "workbench/RetiringWorker.h"
#include "workbench/workspace/WorkspaceFolderLimits.h"

#include <sakura/serialization/JsoncDocument.h>
#include <sakura/uri/UriIdentity.h>

#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <unordered_map>
#include <utility>

namespace workbench::workspace {
namespace {

using platform::filesystem::EFileResultStatus;
using platform::filesystem::EFileWatchEventType;
using platform::filesystem::FileReadOptions;
using platform::filesystem::FileWatchEvent;
using platform::filesystem::FileWatchOptions;
using platform::foundation::CallbackBoundary;
using platform::uri::Uri;
using platform::uri::UriIdentityService;

using TopologySnapshot = std::shared_ptr<const WorkspaceArtifactDocumentSourceRequest>;

bool IsUsableResource(const Uri& resource) noexcept
{
	return resource.Scheme() == L"file" && !resource.Path().empty()
		&& !resource.Query() && !resource.Fragment();
}

std::optional<Uri> ParentDirectory(const Uri& resource)
{
	const auto separator = resource.Path().find_last_of(L'/');
	if (separator == std::wstring::npos || separator == 0) return std::nullopt;
	return Uri::FromComponents(resource.Scheme(), resource.Authority(), resource.Path().substr(0, separator),
		std::nullopt, std::nullopt, resource.HasAuthority()).ToOptional();
}

std::optional<Uri> ChildResource(const Uri& directory, const wchar_t* name)
{
	if (directory.Path().empty() || directory.Query() || directory.Fragment()) return std::nullopt;
	std::wstring path = directory.Path();
	if (path.back() != L'/') path.push_back(L'/');
	path += name;
	return Uri::FromComponents(directory.Scheme(), directory.Authority(), std::move(path),
		std::nullopt, std::nullopt, directory.HasAuthority()).ToOptional();
}

std::optional<Uri> VscodeDirectory(const Uri& folder) { return ChildResource(folder, L".vscode"); }

std::optional<Uri> ArtifactInFolder(const Uri& folder, EWorkspaceArtifactDocumentKind kind)
{
	auto vscode = VscodeDirectory(folder);
	if (!vscode) return std::nullopt;
	switch (kind) {
	case EWorkspaceArtifactDocumentKind::Tasks: return ChildResource(*vscode, L"tasks.json");
	case EWorkspaceArtifactDocumentKind::Launch: return ChildResource(*vscode, L"launch.json");
	}
	return std::nullopt;
}

class TopologyEntry final {
public:
	explicit TopologyEntry(Uri root) : m_root(std::move(root)) {}
	const Uri& Root() const noexcept { return m_root; }

	void Add(Uri member, bool rebuild)
	{
		if (!Contains(member, rebuild)) m_targets.emplace_back(std::move(member), rebuild);
	}

	bool SameTargets(const TopologyEntry& desired) const noexcept
	{
		return m_targets.size() == desired.m_targets.size()
			&& std::all_of(desired.m_targets.begin(), desired.m_targets.end(), [&](const auto& target) {
				return Contains(target.member, target.rebuild);
			});
	}

	//! A rename can affect both the old and new member. A directory change
	//! wins over an ordinary file reload when one watch serves both roles.
	[[nodiscard]] std::optional<bool> RebuildFor(const FileWatchEvent& event) const noexcept
	{
		std::optional<bool> rebuild;
		for (const auto& target : m_targets) {
			if (!UriIdentityService::IsEqual(event.Resource(), target.member)
				&& (!event.PreviousUri() || !UriIdentityService::IsEqual(*event.PreviousUri(), target.member))) continue;
			if (target.rebuild) return true;
			rebuild = false;
		}
		return rebuild;
	}

private:
	struct Target final {
		Target(Uri resource, bool rebuildTopology)
			: member(std::move(resource)), rebuild(rebuildTopology) {}
		const Uri member;
		const bool rebuild;
	};
	[[nodiscard]] bool Contains(const Uri& member, bool rebuild) const noexcept
	{
		return std::any_of(m_targets.begin(), m_targets.end(), [&](const auto& target) {
			return target.rebuild == rebuild && UriIdentityService::IsEqual(target.member, member);
		});
	}
	Uri m_root;
	std::vector<Target> m_targets;
};

std::vector<TopologyEntry> BuildTopology(const WorkspaceArtifactDocumentSourceRequest& request)
{
	std::vector<TopologyEntry> topology;
	std::unordered_map<std::wstring, std::size_t> roots;
	auto add = [&](const Uri& root, Uri member, bool rebuild) {
		const auto [slot, inserted] = roots.try_emplace(UriIdentityService::MakeComparisonKey(root), topology.size());
		if (inserted) topology.emplace_back(root);
		topology[slot->second].Add(std::move(member), rebuild);
	};

	if (request.workspaceConfiguration) {
		if (auto parent = ParentDirectory(*request.workspaceConfiguration)) {
			add(*parent, *request.workspaceConfiguration, false);
		}
	}
	for (const auto& folder : request.workspaceFolders) {
		auto vscode = VscodeDirectory(folder);
		if (!vscode) continue;
		add(folder, *vscode, true);
		for (const auto kind : { EWorkspaceArtifactDocumentKind::Tasks, EWorkspaceArtifactDocumentKind::Launch }) {
			if (auto artifact = ArtifactInFolder(folder, kind)) add(*vscode, std::move(*artifact), false);
		}
	}
	return topology;
}

} // namespace

struct CWorkspaceArtifactDocumentSourceController::SharedState final {
	SharedState(
		std::shared_ptr<platform::filesystem::IFileService> fileServiceValue,
		std::shared_ptr<CWorkspaceArtifactDocumentService> documentServiceValue)
		: fileService(std::move(fileServiceValue))
		, documentService(std::move(documentServiceValue))
	{
	}

	// The controller selects the active generation. Only that generation can
	// mutate its watches, dispatcher, pending work and retirement accounting.
	[[nodiscard]] bool IsDispatcherThread() noexcept
	{
		std::lock_guard lock(mutex);
		return dispatcher.IsCurrentThread();
	}
	[[nodiscard]] bool IsRetirementFinalized() noexcept
	{
		std::lock_guard lock(mutex);
		return retirementFinalized;
	}

	[[nodiscard]] static WorkspaceArtifactDocumentSourceResult Start(
		const std::shared_ptr<SharedState>& state, const WorkspaceArtifactDocumentSourceRequest& initialRequest,
		ReloadCallback onReload) noexcept;
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Update(const WorkspaceArtifactDocumentSourceRequest& replacement) noexcept;
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult Stop() noexcept;
	[[nodiscard]] WorkspaceArtifactDocumentSourceResult ReloadSnapshot(bool initial = false) noexcept;

private:
	struct WatchSlot;
	struct ReloadOneResult;
	class ThreadCompletion final {
	public:
		explicit ThreadCompletion(SharedState& owner) noexcept : m_owner(owner) {}
		~ThreadCompletion() { m_owner.MarkThreadFinished(); }
		ThreadCompletion(const ThreadCompletion&) = delete;
		ThreadCompletion& operator=(const ThreadCompletion&) = delete;
	private:
		SharedState& m_owner;
	};

	[[nodiscard]] static bool StartWorkersLocked(const std::shared_ptr<SharedState>& state);
	void MarkThreadFinished() noexcept;
	static void RebuildTopology(const std::shared_ptr<SharedState>& state) noexcept;
	static void DispatchMain(const std::shared_ptr<SharedState>& state) noexcept;
	static void WorkerMain(const std::shared_ptr<SharedState>& state,
		const std::shared_ptr<WatchSlot>& slot) noexcept;
	[[nodiscard]] bool AcceptsUpdatesLocked() const noexcept { return started && !stopping; }
	void QueueLocked(bool rebuild) noexcept;
	void NotifyReload(const WorkspaceArtifactDocumentSourceResult& result) noexcept;
	[[nodiscard]] ReloadOneResult ReloadOne(
		EWorkspaceArtifactDocumentKind kind, EWorkspaceArtifactDocumentSource source,
		const std::optional<Uri>& folderUri, const Uri& resource, std::uint64_t generation) noexcept;
	[[nodiscard]] std::uint64_t NextRevision() noexcept;
	[[nodiscard]] bool CanDispatch() noexcept;

	std::shared_ptr<platform::filesystem::IFileService> fileService;
	std::shared_ptr<CWorkspaceArtifactDocumentService> documentService;
	std::mutex mutex;
	std::condition_variable pending;
	TopologySnapshot request;
	std::shared_ptr<const ReloadCallback> callback;
	std::vector<std::shared_ptr<WatchSlot>> slots;
	std::uint64_t nextRevision = 1;
	bool started = false;
	bool stopping = false;
	bool rebuildRequested = false;
	bool reloadPending = false;
	bool rebuilding = false;
	std::size_t liveThreads = 0;
	bool retirementFinalized = false;
	workbench::RetiringWorker dispatcher;
};

struct CWorkspaceArtifactDocumentSourceController::SharedState::WatchSlot final {
	class WatchHandle final {
	public:
		static std::shared_ptr<WatchHandle> Open(platform::filesystem::IFileService& service,
			const Uri& directory) noexcept
		{
			// A watch is optional. Stage its cancellation owner before calling
			// the provider so an allocation failure cannot orphan a watch.
			return CallbackBoundary::Invoke([&]() -> std::shared_ptr<WatchHandle> {
				auto owner = std::make_shared<WatchHandle>();
				auto result = service.Watch(directory, FileWatchOptions { .recursive = false });
				if (!result.Succeeded() || !result.Value() || !*result.Value()) return {};
				owner->m_watch = std::move(result).TakeValue();
				return owner;
			}, []() noexcept { return std::shared_ptr<WatchHandle>{}; });
		}

		~WatchHandle() { Cancel(); }
		void Cancel() noexcept
		{
			// A prepared handle may never be installed. For a live watch the
			// reaper retains the worker even if cancellation is rejected.
			if (!m_watch || std::exchange(m_cancelled, true)) return;
			(void)CallbackBoundary::Try([&] { (void)m_watch->Cancel(); });
		}
		platform::filesystem::FileResult<FileWatchEvent> Next() noexcept
		{
			return CallbackBoundary::Invoke([&] { return m_watch->Next(); }, []() noexcept {
				return platform::filesystem::FileResult<FileWatchEvent>::Failure(EFileResultStatus::Failed);
			});
		}

	private:
		std::unique_ptr<platform::filesystem::IFileWatch> m_watch;
		bool m_cancelled = false;
	};

	WatchSlot(TopologyEntry entry, workbench::WorkerRetirementService::Reservation slot,
		std::shared_ptr<WatchHandle> initialHandle)
		: binding(std::move(entry)), handle(std::move(initialHandle)), worker(std::move(slot)) {}

	bool Watches(const Uri& directory) const noexcept
	{
		return UriIdentityService::IsEqual(binding.Root(), directory);
	}
	bool NeedsReplacementLocked(const TopologyEntry& desired) const noexcept
	{
		return !handle || !binding.SameTargets(desired);
	}
	void ObserveChangeLocked(SharedState& owner, const FileWatchEvent& event) noexcept
	{
		canRepair = true;
		const auto rebuild = binding.RebuildFor(event);
		if (rebuild && !(owner.rebuilding && *rebuild)) owner.QueueLocked(*rebuild);
	}

	// All handle transitions use the generation lock. A lost watch keeps its
	// admitted worker asleep until repair or removal, even if Watch fails.
	std::shared_ptr<WatchHandle> AwaitHandleLocked(std::unique_lock<std::mutex>& lock)
	{
		changed.wait(lock, [this] { return removed || handle; });
		return removed ? nullptr : handle;
	}
	bool IsCurrentLocked(const std::shared_ptr<WatchHandle>& observed) const noexcept
	{
		return !removed && handle == observed;
	}
	bool InvalidateLocked() noexcept
	{
		handle.reset();
		// If the provider immediately returns another broken watch, wait for
		// a topology refresh. Never drive an unbounded re-open loop.
		return std::exchange(canRepair, false);
	}
	std::shared_ptr<WatchHandle> ReplaceLocked(TopologyEntry replacementBinding,
		std::shared_ptr<WatchHandle> replacement) noexcept
	{
		binding = std::move(replacementBinding);
		auto previous = std::exchange(handle, std::move(replacement));
		changed.notify_one();
		return previous;
	}
	void RemoveLocked() noexcept
	{
		removed = true;
		changed.notify_one();
	}
	void CancelRemoved() noexcept { if (handle) handle->Cancel(); }

	static bool Start(const std::shared_ptr<SharedState>& state,
		const std::shared_ptr<WatchSlot>& slot) noexcept
	{
		return slot->worker.TryStart(WorkerMain, state, slot);
	}
	void Retire() noexcept { worker.Retire(); }

private:
	TopologyEntry binding;
	std::shared_ptr<WatchHandle> handle;
	std::condition_variable changed;
	bool removed = false;
	bool canRepair = true;
	workbench::RetiringWorker worker;
};

struct CWorkspaceArtifactDocumentSourceController::SharedState::ReloadOneResult final {
	ReloadOneResult(WorkspaceArtifactDocumentResult result, std::optional<EFileResultStatus> status) noexcept
		: fileStatus(status), m_document(std::move(result)) {}

	const std::optional<EFileResultStatus> fileStatus;
	[[nodiscard]] WorkspaceArtifactDocumentResult TakeDocument() && noexcept { return std::move(m_document); }

private:
	WorkspaceArtifactDocumentResult m_document;
};

CWorkspaceArtifactDocumentSourceController::CWorkspaceArtifactDocumentSourceController(
	std::shared_ptr<platform::filesystem::IFileService> fileService,
	std::shared_ptr<CWorkspaceArtifactDocumentService> documentService) noexcept
	: m_fileService(std::move(fileService))
	, m_documentService(std::move(documentService))
	, m_state(std::make_shared<SharedState>(m_fileService, m_documentService))
{
}

CWorkspaceArtifactDocumentSourceController::~CWorkspaceArtifactDocumentSourceController()
{
	(void)Stop();
}

EWorkspaceArtifactDocumentSourceStatus CWorkspaceArtifactDocumentSourceController::ValidateRequest(
	const WorkspaceArtifactDocumentSourceRequest& request) noexcept
{
	if (request.generation == 0) return EWorkspaceArtifactDocumentSourceStatus::InvalidRequest;
	if (request.workspaceFolders.size() > kMaximumWorkspaceFolders) return EWorkspaceArtifactDocumentSourceStatus::CapacityExceeded;
	if (request.workspaceConfiguration && !IsUsableResource(*request.workspaceConfiguration)) {
		return EWorkspaceArtifactDocumentSourceStatus::InvalidRequest;
	}
	if (!std::ranges::all_of(request.workspaceFolders, IsUsableResource)) {
		return EWorkspaceArtifactDocumentSourceStatus::InvalidRequest;
	}
	return EWorkspaceArtifactDocumentSourceStatus::Started;
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::Start(
	const WorkspaceArtifactDocumentSourceRequest& request, ReloadCallback callback) noexcept
{
	const auto validity = ValidateRequest(request);
	if (validity != EWorkspaceArtifactDocumentSourceStatus::Started) return { validity };
	if (m_state.load(std::memory_order_acquire)->IsDispatcherThread()) {
		return { EWorkspaceArtifactDocumentSourceStatus::ReentrantStopDenied };
	}
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	const auto stopped = m_state.load(std::memory_order_acquire)->Stop();
	if (!stopped.Succeeded() && stopped.status != EWorkspaceArtifactDocumentSourceStatus::NotStarted) return stopped;

	auto state = CallbackBoundary::Invoke([&] {
		return std::make_shared<SharedState>(m_fileService, m_documentService);
	}, []() noexcept { return std::shared_ptr<SharedState>{}; });
	if (!state) return { EWorkspaceArtifactDocumentSourceStatus::StartFailed };
	m_state.store(state, std::memory_order_release);
	return SharedState::Start(state, request, std::move(callback));
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::Update(
	const WorkspaceArtifactDocumentSourceRequest& request) noexcept
{
	const auto validity = ValidateRequest(request);
	if (validity != EWorkspaceArtifactDocumentSourceStatus::Started) return { validity };
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	return m_state.load(std::memory_order_acquire)->Update(request);
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::Reload() noexcept
{
	return m_state.load(std::memory_order_acquire)->ReloadSnapshot();
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::Stop() noexcept
{
	if (m_state.load(std::memory_order_acquire)->IsDispatcherThread()) {
		return { EWorkspaceArtifactDocumentSourceStatus::ReentrantStopDenied };
	}
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	return m_state.load(std::memory_order_acquire)->Stop();
}

bool CWorkspaceArtifactDocumentSourceController::IsRetirementFinalized() const noexcept
{
	return m_state.load(std::memory_order_acquire)->IsRetirementFinalized();
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::SharedState::Start(
	const std::shared_ptr<SharedState>& state, const WorkspaceArtifactDocumentSourceRequest& initialRequest,
	ReloadCallback onReload) noexcept
{
	auto snapshot = CallbackBoundary::Invoke([&] {
		return std::make_shared<const WorkspaceArtifactDocumentSourceRequest>(initialRequest);
	}, []() noexcept { return TopologySnapshot{}; });
	if (!snapshot) return { EWorkspaceArtifactDocumentSourceStatus::StartFailed };
	{
		std::lock_guard lock(state->mutex);
		if (!state->dispatcher.TryReserve()) return { EWorkspaceArtifactDocumentSourceStatus::RetirementUnavailable };
		state->request = std::move(snapshot);
		state->started = true;
	}

	std::optional<WorkspaceArtifactDocumentSourceResult> initial;
	const bool ready = CallbackBoundary::Invoke([&] {
		if (!state->fileService || !state->documentService) return false;
		const auto generationResult = state->documentService->BeginGeneration(state->request->generation);
		if (!generationResult.Succeeded()) return false;
		initial.emplace(state->ReloadSnapshot(true));
		std::lock_guard lock(state->mutex);
		if (onReload) state->callback = std::make_shared<const ReloadCallback>(std::move(onReload));
		if (!StartWorkersLocked(state) || !state->dispatcher.TryStart(DispatchMain, state)) return false;
		++state->liveThreads;
		return true;
	}, []() noexcept { return false; });
	if (!ready) {
		// Roll back partial admission only after releasing the generation lock.
		(void)state->Stop();
		return { EWorkspaceArtifactDocumentSourceStatus::StartFailed };
	}
	return std::move(initial).value();
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::SharedState::Update(
	const WorkspaceArtifactDocumentSourceRequest& replacement) noexcept
{
	const auto generation = replacement.generation;
	{
		std::lock_guard lock(mutex);
		if (!AcceptsUpdatesLocked()) return { EWorkspaceArtifactDocumentSourceStatus::NotStarted };
		if (!request || generation <= request->generation) return { EWorkspaceArtifactDocumentSourceStatus::InvalidRequest };
	}
	// Prepare the immutable replacement before the service advances generation.
	// No filesystem operation or observer callback runs under the worker lock.
	auto snapshot = CallbackBoundary::Invoke([&] {
		return std::make_shared<const WorkspaceArtifactDocumentSourceRequest>(replacement);
	}, []() noexcept { return TopologySnapshot{}; });
	if (!snapshot) return { EWorkspaceArtifactDocumentSourceStatus::StartFailed };
	if (!documentService) return { EWorkspaceArtifactDocumentSourceStatus::NotStarted };
	const auto advanced = documentService->BeginGeneration(generation);
	if (!advanced.Succeeded()) {
		return { advanced.status == EWorkspaceArtifactDocumentStatus::Stopped
			? EWorkspaceArtifactDocumentSourceStatus::NotStarted : EWorkspaceArtifactDocumentSourceStatus::InvalidRequest };
	}
	{
		std::lock_guard lock(mutex);
		if (!AcceptsUpdatesLocked()) return { EWorkspaceArtifactDocumentSourceStatus::NotStarted };
		request = std::move(snapshot);
		QueueLocked(true);
	}
	return { EWorkspaceArtifactDocumentSourceStatus::Updated };
}

bool CWorkspaceArtifactDocumentSourceController::SharedState::StartWorkersLocked(const std::shared_ptr<SharedState>& state)
{
	if (!state->request || !state->fileService) return false;
	// All later topology updates share this bound. Registration after a
	// successful watch acquisition cannot require vector growth.
	state->slots.reserve(workbench::WorkerRetirementService::kMaximumWorkers);
	for (auto& entry : BuildTopology(*state->request)) {
		auto retirement = workbench::WorkerRetirementService::Instance().TryReserve();
		if (!retirement) continue;
		auto handle = WatchSlot::WatchHandle::Open(*state->fileService, entry.Root());
		if (!handle) continue;
		state->slots.push_back(std::make_shared<WatchSlot>(
			std::move(entry), std::move(*retirement), std::move(handle)));
	}

	for (const auto& slot : state->slots) {
		// Registration precedes launch so that even a partial start can be
		// retired. The worker cannot finish its accounting under this lock.
		if (!WatchSlot::Start(state, slot)) return false;
		++state->liveThreads;
	}
	return true;
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::SharedState::Stop() noexcept
{
	std::vector<std::shared_ptr<WatchSlot>> retiring;
	std::shared_ptr<const ReloadCallback> observer;
	{
		std::lock_guard lock(mutex);
		if (!started) {
			return { EWorkspaceArtifactDocumentSourceStatus::NotStarted, std::nullopt, {}, retirementFinalized };
		}
		stopping = true;
		pending.notify_all();
		started = false;
		observer = std::move(callback);
		request.reset();
		rebuildRequested = reloadPending = rebuilding = false;
		retiring.swap(slots);
		for (const auto& slot : retiring) slot->RemoveLocked();
	}

	// Cancellation can call back into the provider. Keep it outside the state
	// lock and signal every watch before handing its worker to the reaper.
	for (const auto& slot : retiring) {
		slot->CancelRemoved();
	}
	for (const auto& slot : retiring) {
		slot->Retire();
	}

	std::lock_guard lock(mutex);
	dispatcher.Retire();
	retirementFinalized = liveThreads == 0;
	return { EWorkspaceArtifactDocumentSourceStatus::Stopped, std::nullopt, {}, retirementFinalized };
}

void CWorkspaceArtifactDocumentSourceController::SharedState::MarkThreadFinished() noexcept
{
	std::lock_guard lock(mutex);
	if (liveThreads != 0) --liveThreads;
	if (stopping && liveThreads == 0) retirementFinalized = true;
}

bool CWorkspaceArtifactDocumentSourceController::SharedState::CanDispatch() noexcept
{
	std::lock_guard lock(mutex);
	return started && !stopping;
}

void CWorkspaceArtifactDocumentSourceController::SharedState::QueueLocked(bool rebuild) noexcept
{
	reloadPending = true;
	rebuildRequested = rebuildRequested || rebuild;
	pending.notify_one();
}

void CWorkspaceArtifactDocumentSourceController::SharedState::WorkerMain(
	const std::shared_ptr<SharedState>& state,
	const std::shared_ptr<WatchSlot>& slot) noexcept
{
	ThreadCompletion completion(*state);

	for (;;) {
		std::shared_ptr<WatchSlot::WatchHandle> handle;
		{
			std::unique_lock lock(state->mutex);
			handle = slot->AwaitHandleLocked(lock);
		}
		if (!handle) return;

		const auto event = handle->Next();
		if (!event.Succeeded() || !event.Value()
			|| event.Value()->Type() == EFileWatchEventType::Overflow
			|| event.Value()->Type() == EFileWatchEventType::RescanRequired
			|| event.Value()->Type() == EFileWatchEventType::Disposed) {
			{
				std::lock_guard lock(state->mutex);
				if (!slot->IsCurrentLocked(handle)) continue;
				if (slot->InvalidateLocked()) state->QueueLocked(true);
			}
			handle->Cancel();
			continue;
		}

		std::lock_guard lock(state->mutex);
		if (!slot->IsCurrentLocked(handle)) continue;
		slot->ObserveChangeLocked(*state, *event.Value());
	}
}

void CWorkspaceArtifactDocumentSourceController::SharedState::RebuildTopology(
	const std::shared_ptr<SharedState>& state) noexcept
{
	TopologySnapshot snapshot;
	{
		std::lock_guard lock(state->mutex);
		if (state->stopping || !state->request || state->rebuilding) return;
		snapshot = state->request;
		state->rebuilding = true;
	}

	// Stage every fallible provider request before changing the live binding.
	// An uninstalled handle or a replaced handle is cancelled outside the lock.
	class Prepared final {
	public:
		Prepared(TopologyEntry entry, std::shared_ptr<WatchSlot::WatchHandle> handle,
			std::optional<workbench::WorkerRetirementService::Reservation> reservation)
			: m_entry(std::move(entry)), m_handle(std::move(handle)), m_reservation(std::move(reservation)) {}

		void InstallLocked(const std::shared_ptr<SharedState>& owner) noexcept
		{
			for (const auto& current : owner->slots) {
				if (!current->Watches(m_entry.Root())) continue;
				m_handle = current->ReplaceLocked(std::move(m_entry), std::move(m_handle));
				return;
			}
			if (!m_reservation) return;
			auto slot = CallbackBoundary::Invoke([&] {
				return std::make_shared<WatchSlot>(std::move(m_entry), std::move(*m_reservation), m_handle);
			}, []() noexcept { return std::shared_ptr<WatchSlot>{}; });
			if (!slot) return;
			owner->slots.push_back(slot); // capacity reserved at Start
			if (!WatchSlot::Start(owner, slot)) {
				owner->slots.pop_back();
				return;
			}
			++owner->liveThreads;
			m_handle.reset();
		}

		void CancelDiscarded() noexcept { if (m_handle) m_handle->Cancel(); }

	private:
		TopologyEntry m_entry;
		std::shared_ptr<WatchSlot::WatchHandle> m_handle;
		std::optional<workbench::WorkerRetirementService::Reservation> m_reservation;
	};

	std::vector<TopologyEntry> desired;
	std::vector<Prepared> prepared;
	std::vector<std::shared_ptr<WatchSlot>> removed;
	const bool complete = CallbackBoundary::Try([&] {
		desired = BuildTopology(*snapshot);
		prepared.reserve(desired.size());
		removed.reserve(workbench::WorkerRetirementService::kMaximumWorkers);
		for (const auto& entry : desired) {
			bool exists = false;
			{
				std::lock_guard lock(state->mutex);
				if (state->stopping) return;
				const auto current = std::find_if(state->slots.begin(), state->slots.end(),
					[&entry](const auto& slot) { return slot->Watches(entry.Root()); });
				exists = current != state->slots.end();
				if (exists && !(*current)->NeedsReplacementLocked(entry)) continue;
			}
			std::optional<workbench::WorkerRetirementService::Reservation> retirement;
			if (!exists) {
				retirement = workbench::WorkerRetirementService::Instance().TryReserve();
				if (!retirement) continue;
			}
			auto handle = WatchSlot::WatchHandle::Open(*state->fileService, entry.Root());
			if (handle) prepared.emplace_back(entry, std::move(handle), std::move(retirement));
		}
	});

	{
		std::lock_guard lock(state->mutex);
		if (complete && !state->stopping && state->request == snapshot) {
			for (auto iterator = state->slots.begin(); iterator != state->slots.end();) {
				const auto found = std::find_if(desired.begin(), desired.end(), [&iterator](const auto& entry) {
					return (*iterator)->Watches(entry.Root());
				});
				if (found == desired.end()) {
					(*iterator)->RemoveLocked();
					removed.push_back(std::move(*iterator));
					iterator = state->slots.erase(iterator);
					continue;
				}
				++iterator;
			}
			for (auto& item : prepared) item.InstallLocked(state);
		}
		state->rebuilding = false;
	}
	for (auto& item : prepared) item.CancelDiscarded();
	for (const auto& slot : removed) slot->CancelRemoved();
	for (const auto& slot : removed) slot->Retire();
}

std::uint64_t CWorkspaceArtifactDocumentSourceController::SharedState::NextRevision() noexcept
{
	std::lock_guard lock(mutex);
	if (nextRevision == (std::numeric_limits<std::uint64_t>::max)()) return 0;
	return nextRevision++;
}

CWorkspaceArtifactDocumentSourceController::SharedState::ReloadOneResult
CWorkspaceArtifactDocumentSourceController::SharedState::ReloadOne(
	EWorkspaceArtifactDocumentKind kind, EWorkspaceArtifactDocumentSource source,
	const std::optional<Uri>& folderUri, const Uri& resource, std::uint64_t generation) noexcept
{
	std::optional<EFileResultStatus> failureStatus{ EFileResultStatus::Failed };
	return CallbackBoundary::Invoke([&]() -> ReloadOneResult {
		const auto read = fileService->Read(resource,
			FileReadOptions { .maximumBytes = platform::serialization::CJsoncDocument::kMaximumInputBytes });
		const auto revision = NextRevision();
		if (!read.Succeeded()) failureStatus = read.Status();
		if (!CanDispatch()) {
			return { { EWorkspaceArtifactDocumentStatus::Stopped, std::nullopt,
				"workspace artifact source controller is stopped" }, read.Status() };
		}
		if (read.Succeeded() && read.Value()) {
			auto result = documentService->Apply({ kind, source, folderUri, resource, generation, revision,
				std::string(read.Value()->begin(), read.Value()->end()) });
			return { std::move(result), std::nullopt };
		}
		if (read.Status() == EFileResultStatus::NotFound) {
			auto result = documentService->Remove({ kind, source, folderUri, resource, generation, revision });
			return { std::move(result), read.Status() };
		}
		return { { EWorkspaceArtifactDocumentStatus::JsoncParseFailed, std::nullopt,
			"workspace artifact file could not be read" }, read.Status() };
	}, [&]() noexcept -> ReloadOneResult {
		return { { EWorkspaceArtifactDocumentStatus::JsoncParseFailed, std::nullopt,
			"workspace artifact source operation failed" }, failureStatus };
	});
}

WorkspaceArtifactDocumentSourceResult CWorkspaceArtifactDocumentSourceController::SharedState::ReloadSnapshot(bool initial) noexcept
{
	return CallbackBoundary::Invoke([&]() -> WorkspaceArtifactDocumentSourceResult {
		TopologySnapshot snapshot;
		{
			std::lock_guard lock(mutex);
			if (!started || stopping || !request || !fileService || !documentService) {
				return { EWorkspaceArtifactDocumentSourceStatus::NotStarted };
			}
			snapshot = request;
		}
		std::optional<EFileResultStatus> failure;
		std::vector<WorkspaceArtifactDocumentResult> documents;
		documents.reserve(2U * (snapshot->workspaceFolders.size() + (snapshot->workspaceConfiguration ? 1U : 0U)));
		auto reload = [&](EWorkspaceArtifactDocumentKind kind, EWorkspaceArtifactDocumentSource source,
			const std::optional<Uri>& folder, const Uri& resource) {
			auto reloaded = ReloadOne(kind, source, folder, resource, snapshot->generation);
			if (reloaded.fileStatus && *reloaded.fileStatus != EFileResultStatus::NotFound) {
				failure = reloaded.fileStatus;
			}
			documents.push_back(std::move(reloaded).TakeDocument());
		};
		if (snapshot->workspaceConfiguration) {
			for (const auto kind : { EWorkspaceArtifactDocumentKind::Tasks, EWorkspaceArtifactDocumentKind::Launch }) {
				reload(kind, EWorkspaceArtifactDocumentSource::WorkspaceFile, std::nullopt, *snapshot->workspaceConfiguration);
			}
		}
		for (const auto& folder : snapshot->workspaceFolders) {
			for (const auto kind : { EWorkspaceArtifactDocumentKind::Tasks, EWorkspaceArtifactDocumentKind::Launch }) {
				if (auto resource = ArtifactInFolder(folder, kind)) reload(kind, EWorkspaceArtifactDocumentSource::Folder, folder, *resource);
			}
		}
		// Start reports admission independently of initial read diagnostics.
		const auto status = initial ? EWorkspaceArtifactDocumentSourceStatus::Started
			: (failure ? EWorkspaceArtifactDocumentSourceStatus::ReadFailed : EWorkspaceArtifactDocumentSourceStatus::Reloaded);
		return { status, failure, std::move(documents) };
	}, [initial]() noexcept -> WorkspaceArtifactDocumentSourceResult {
		return { initial ? EWorkspaceArtifactDocumentSourceStatus::Started : EWorkspaceArtifactDocumentSourceStatus::ReadFailed,
			EFileResultStatus::Failed };
	});
}

void CWorkspaceArtifactDocumentSourceController::SharedState::NotifyReload(
	const WorkspaceArtifactDocumentSourceResult& result) noexcept
{
	std::shared_ptr<const ReloadCallback> observer;
	{
		std::lock_guard lock(mutex);
		if (stopping || !callback) return;
		observer = callback;
	}
	// The service mutation is already complete. Isolate even a throwing
	// observer copy, without retrying the notification or losing the next one.
	(void)CallbackBoundary::Try([&] {
		const auto deliver = *observer;
		if (CanDispatch()) deliver(result);
	});
}

void CWorkspaceArtifactDocumentSourceController::SharedState::DispatchMain(
	const std::shared_ptr<SharedState>& state) noexcept
{
	ThreadCompletion completion(*state);

	for (;;) {
		bool rebuild = false;
		{
			std::unique_lock lock(state->mutex);
			state->pending.wait(lock, [state] { return state->stopping || state->rebuildRequested || state->reloadPending; });
			if (state->stopping) return;
			(void)state->pending.wait_for(lock, std::chrono::milliseconds(25), [state] { return state->stopping; });
			if (state->stopping) return;
			rebuild = state->rebuildRequested;
			state->rebuildRequested = state->reloadPending = false;
		}
		if (rebuild) RebuildTopology(state);
		state->NotifyReload(state->ReloadSnapshot());
	}
}

} // namespace workbench::workspace
