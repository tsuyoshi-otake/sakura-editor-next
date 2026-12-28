/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "config/ConfigurationFileWatchController.h"

#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <optional>
#include <utility>

namespace config {
namespace {

using platform::foundation::CallbackBoundary;
using platform::filesystem::EFileWatchEventType;
using platform::filesystem::FileWatchEvent;
using platform::filesystem::FileWatchOptions;
using platform::uri::Uri;
using platform::uri::UriIdentityService;

std::optional<Uri> ParentDirectory(const Uri& resource)
{
	if (resource.Path().empty() || resource.Query() || resource.Fragment()) return std::nullopt;
	const auto separator = resource.Path().find_last_of(L'/');
	if (separator == std::wstring::npos || separator == 0) return std::nullopt;
	return Uri::FromComponents(resource.Scheme(), resource.Authority(), resource.Path().substr(0, separator),
		std::nullopt, std::nullopt, resource.HasAuthority()).ToOptional();
}

std::optional<Uri> VscodeDirectory(const Uri& folder)
{
	if (folder.Path().empty() || folder.Query() || folder.Fragment()) return std::nullopt;
	std::wstring path = folder.Path();
	if (path.back() != L'/') path.push_back(L'/');
	path += L".vscode";
	return Uri::FromComponents(folder.Scheme(), folder.Authority(), std::move(path),
		std::nullopt, std::nullopt, folder.HasAuthority()).ToOptional();
}

std::optional<Uri> SettingsInVscode(const Uri& folder)
{
	auto directory = VscodeDirectory(folder);
	if (!directory) return std::nullopt;
	return Uri::FromComponents(directory->Scheme(), directory->Authority(), directory->Path() + L"/settings.json",
		std::nullopt, std::nullopt, directory->HasAuthority()).ToOptional();
}

bool IsUsableResource(const Uri& resource) noexcept
{
	return resource.Scheme() == L"file" && !resource.Path().empty()
		&& !resource.Query() && !resource.Fragment();
}

constexpr std::size_t kMaximumWorkspaceFolders = 64;
constexpr std::size_t kMaximumWatchTargets = 2 + (kMaximumWorkspaceFolders * 2);

//! Topology identity is URI identity, element by element and in order: two
//! requests that differ only in spelling (for example drive-letter case) watch
//! the same directories and must not cause a rebuild.
bool HasSameTopology(const ConfigurationFileWatchRequest& left, const ConfigurationFileWatchRequest& right)
{
	if (!UriIdentityService::IsEqual(left.profileSettings, right.profileSettings)) return false;
	if (left.workspaceConfiguration.has_value() != right.workspaceConfiguration.has_value()) return false;
	if (left.workspaceConfiguration
		&& !UriIdentityService::IsEqual(*left.workspaceConfiguration, *right.workspaceConfiguration)) {
		return false;
	}
	return std::equal(left.workspaceFolders.begin(), left.workspaceFolders.end(),
		right.workspaceFolders.begin(), right.workspaceFolders.end(),
		[](const Uri& first, const Uri& second) { return UriIdentityService::IsEqual(first, second); });
}

// A rebuild cancels and recreates every watch, and each watch owns two threads
// (the provider's reader and this controller's worker). A source that keeps
// invalidating the topology must therefore not drive rebuilds at the debounce
// rate: Issue #395 measured that churn as unbounded per-thread driver memory.
constexpr std::chrono::milliseconds kRebuildBackoffBase { 100 };
constexpr std::chrono::milliseconds kRebuildBackoffMaximum { 30'000 };
//! A rebuild first observed this long after the previous rebuild completed
//! starts a new episode and runs without a backoff delay.
constexpr std::chrono::milliseconds kRebuildQuietPeriod { 5'000 };

//! Dispatcher-owned spacing for consecutive topology rebuilds: no delay for the
//! first rebuild of an episode, then 100 ms doubling to a 30 s cap, each with up
//! to +25% jitter so windows sharing a faulty source do not rebuild in lockstep.
class RebuildBackoff final {
public:
	explicit RebuildBackoff(std::uint64_t seed) noexcept
		: m_randomState(seed | 1)
	{
	}

	[[nodiscard]] std::chrono::milliseconds DelayBefore(std::chrono::steady_clock::time_point requested) noexcept
	{
		if (!m_lastCompleted || requested - *m_lastCompleted >= kRebuildQuietPeriod) {
			m_delay = std::chrono::milliseconds::zero();
			return m_delay;
		}
		m_delay = m_delay == std::chrono::milliseconds::zero()
			? kRebuildBackoffBase
			: std::min(kRebuildBackoffMaximum, m_delay * 2);
		const auto jitterBound = static_cast<std::uint64_t>(m_delay.count() / 4) + 1;
		const auto jitter = std::chrono::milliseconds(static_cast<std::int64_t>(NextRandom() % jitterBound));
		return std::min(kRebuildBackoffMaximum, m_delay + jitter);
	}

	void Completed(std::chrono::steady_clock::time_point completed) noexcept { m_lastCompleted = completed; }

private:
	std::uint64_t NextRandom() noexcept
	{
		// xorshift64: jitter only needs decorrelation, not unpredictability.
		m_randomState ^= m_randomState << 13;
		m_randomState ^= m_randomState >> 7;
		m_randomState ^= m_randomState << 17;
		return m_randomState;
	}

	std::uint64_t m_randomState;
	std::chrono::milliseconds m_delay { 0 };
	std::optional<std::chrono::steady_clock::time_point> m_lastCompleted;
};

} // namespace

struct CConfigurationFileWatchController::WatchSlot final {
	struct Target final {
		Target(EConfigurationFileWatchChange eventType, std::optional<Uri>&& resource, bool rebuild)
			: change(eventType), member(std::move(resource)), rebuildOnRelevantChange(rebuild) {}

		const EConfigurationFileWatchChange change;
		const std::optional<Uri> member;
		const bool rebuildOnRelevantChange;

		[[nodiscard]] bool IsRelevant(const FileWatchEvent& event) const
		{
			return !member || UriIdentityService::IsEqual(event.Resource(), *member)
				|| (event.PreviousUri() && UriIdentityService::IsEqual(*event.PreviousUri(), *member));
		}
	};

	explicit WatchSlot(Uri rootValue)
		: root(std::move(rootValue))
	{
	}

	~WatchSlot() noexcept { Cancel(); }

	const Uri root;

	void AddTarget(EConfigurationFileWatchChange change, std::optional<Uri> member, bool rebuild)
	{
		const auto duplicate = std::any_of(m_targets.begin(), m_targets.end(), [&](const Target& target) {
			return target.change == change && target.rebuildOnRelevantChange == rebuild
				&& target.member.has_value() == member.has_value()
				&& (!target.member || UriIdentityService::IsEqual(*target.member, *member));
		});
		if (!duplicate) m_targets.emplace_back(change, std::move(member), rebuild);
	}

	[[nodiscard]] bool Open(platform::filesystem::IFileService& service)
	{
		auto watched = service.Watch(root, FileWatchOptions { .recursive = false });
		if (!watched.Succeeded() || !watched.Value() || !*watched.Value()) return false;
		watch = std::move(watched).TakeValue();
		return true;
	}

	void Run(CConfigurationFileWatchController& owner)
	{
		for (;;) {
			const auto event = watch->Next();
			if (!event.Succeeded() || !event.Value()) {
				owner.Queue(EConfigurationFileWatchChange::FullRescan, !event.Succeeded());
				return;
			}
			const auto type = event.Value()->Type();
			if (type == EFileWatchEventType::Overflow || type == EFileWatchEventType::RescanRequired
				|| type == EFileWatchEventType::Disposed) {
				owner.Queue(EConfigurationFileWatchChange::FullRescan, true);
				return;
			}
			for (const auto& target : m_targets) {
				if (target.IsRelevant(*event.Value())) owner.Queue(target.change, target.rebuildOnRelevantChange);
			}
		}
	}

	void Start(CConfigurationFileWatchController& owner, WorkerBody body)
	{
		if (!body) throw std::bad_function_call();
		m_worker.emplace([&owner, worker = std::move(body)] {
			// A throwing provider, URI comparison or worker decorator invalidates
			// this watch. Only the dispatcher may replace the topology.
			if (!CallbackBoundary::Try(worker)) owner.Queue(EConfigurationFileWatchChange::FullRescan, true);
		});
	}

	void Cancel() noexcept
	{
		if (!watch || m_cancelled) return;
		// A failed cancellation gets one final opportunity before the slot
		// joins its worker. A successful one already owns the terminal event.
		m_cancelled = CallbackBoundary::Invoke([&] { return watch->Cancel().Succeeded(); },
			[]() noexcept { return false; });
	}

private:
	std::vector<Target> m_targets;
	std::unique_ptr<platform::filesystem::IFileWatch> watch;
	bool m_cancelled = false;
	// Declared last so join precedes destruction of the watched source.
	std::optional<std::jthread> m_worker;
};

CConfigurationFileWatchController::CConfigurationFileWatchController(platform::filesystem::IFileService& fileService) noexcept
	: m_fileService(fileService)
{
}

CConfigurationFileWatchController::CConfigurationFileWatchController(
	platform::filesystem::IFileService& fileService, PrepareWorker prepareWorker) noexcept
	: m_fileService(fileService)
	, m_prepareWorker(std::move(prepareWorker))
{
}

CConfigurationFileWatchController::~CConfigurationFileWatchController()
{
	(void)Stop();
}

EConfigurationFileWatchStatus CConfigurationFileWatchController::ValidateRequest(const ConfigurationFileWatchRequest& request) noexcept
{
	if (!IsUsableResource(request.profileSettings)) return EConfigurationFileWatchStatus::InvalidRequest;
	if (request.workspaceFolders.size() > kMaximumWorkspaceFolders) return EConfigurationFileWatchStatus::CapacityExceeded;
	if (request.workspaceConfiguration && !IsUsableResource(*request.workspaceConfiguration)) {
		return EConfigurationFileWatchStatus::InvalidRequest;
	}
	if (!std::all_of(request.workspaceFolders.begin(), request.workspaceFolders.end(),
		[](const auto& folder) { return IsUsableResource(folder); })) {
		return EConfigurationFileWatchStatus::InvalidRequest;
	}
	return EConfigurationFileWatchStatus::Started;
}

ConfigurationFileWatchResult CConfigurationFileWatchController::Start(const ConfigurationFileWatchRequest& request, ChangeCallback callback) noexcept
{
	const auto validity = ValidateRequest(request);
	if (validity != EConfigurationFileWatchStatus::Started) return { validity };
	// A callback cannot replace the dispatcher whose stack it is executing on.
	// Check before taking the lifecycle lock so an external Stop that is joining
	// this dispatcher cannot deadlock with a reentrant Start.
	if (IsDispatcherThread()) return { EConfigurationFileWatchStatus::ReentrantStopDenied };
	ChangeCallback retired;
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	const auto stopped = StopLocked(retired);
	if (!stopped.Succeeded() && stopped.status != EConfigurationFileWatchStatus::NotStarted) return stopped;
	const bool started = CallbackBoundary::Invoke([&] {
		{
			std::lock_guard lock(m_mutex);
			m_request = std::make_unique<const ConfigurationFileWatchRequest>(request);
			m_callback.swap(callback);
			m_stopping = false;
			m_started = true;
			if (!StartWorkersLocked()) return false;
		}
		m_dispatcher.emplace(&CConfigurationFileWatchController::DispatchMain, this);
		return true;
	}, []() noexcept { return false; });
	if (started) return { EConfigurationFileWatchStatus::Started };

	// Both worker and dispatcher admission failures have the same join owner.
	// Release callbacks after the lifecycle lock, including the failed start's.
	(void)StopLocked(callback);
	return { EConfigurationFileWatchStatus::StartFailed };
}

ConfigurationFileWatchResult CConfigurationFileWatchController::Update(const ConfigurationFileWatchRequest& request) noexcept
{
	const auto validity = ValidateRequest(request);
	if (validity != EConfigurationFileWatchStatus::Started) return { validity };
	std::lock_guard lock(m_mutex);
	if (!m_started || m_stopping) return { EConfigurationFileWatchStatus::NotStarted };
	// The workbench refreshes the topology after every FullRescan it receives.
	// Rebuilding an identical topology would announce another FullRescan and
	// close a refresh loop that recreates every watch thread forever (#395).
	bool unchanged = false;
	try {
		unchanged = m_request && HasSameTopology(*m_request, request);
	} catch (const std::exception&) {
		// Comparison only allocates comparison keys (bad_alloc/length_error); a
		// rebuild is the costlier but still correct answer when it cannot finish.
		unchanged = false;
	}
	if (unchanged) return { EConfigurationFileWatchStatus::Updated };
	// Keep the working topology intact if copying its replacement fails.
	if (!CallbackBoundary::Try([&] { m_request = std::make_unique<const ConfigurationFileWatchRequest>(request); })) {
		return { EConfigurationFileWatchStatus::StartFailed };
	}
	m_rebuildRequested = true;
	m_pending.notify_one();
	return { EConfigurationFileWatchStatus::Updated };
}

bool CConfigurationFileWatchController::StartWorkersLocked() noexcept
{
	if (!m_request) return true;
	return CallbackBoundary::Invoke([&]() -> bool {
		const auto& request = *m_request;
		m_slots.reserve(std::min(kMaximumWatchTargets, 2 + 2 * request.workspaceFolders.size()));
		auto add = [this](EConfigurationFileWatchChange change, const Uri& root, std::optional<Uri> member, bool rebuildOnRelevantChange = false) {
			for (const auto& existing : m_slots) {
				if (!UriIdentityService::IsEqual(existing->root, root)) continue;
				existing->AddTarget(change, std::move(member), rebuildOnRelevantChange);
				return;
			}
			// Prepare all storage before acquiring the watch, so cancellation
			// ownership can transfer to the reserved slot without allocating.
			auto slot = std::make_unique<WatchSlot>(root);
			slot->AddTarget(change, std::move(member), rebuildOnRelevantChange);
			if (slot->Open(m_fileService)) m_slots.push_back(std::move(slot));
		};

		if (auto profileParent = ParentDirectory(request.profileSettings)) {
			add(EConfigurationFileWatchChange::ProfileSettings, *profileParent, request.profileSettings);
		}
		if (request.workspaceConfiguration) {
			if (auto workspaceParent = ParentDirectory(*request.workspaceConfiguration)) {
				add(EConfigurationFileWatchChange::WorkspaceConfiguration, *workspaceParent, request.workspaceConfiguration);
			}
		}
		for (const auto& folder : request.workspaceFolders) {
			const auto vscode = VscodeDirectory(folder);
			const auto settings = SettingsInVscode(folder);
			if (vscode) add(EConfigurationFileWatchChange::WorkspaceFolderSettings, folder, vscode, true);
			if (vscode && settings) add(EConfigurationFileWatchChange::WorkspaceFolderSettings, *vscode, settings);
		}
		for (const auto& slot : m_slots) {
			WatchSlot* const watched = slot.get();
			WorkerBody body = [this, watched] { watched->Run(*this); };
			if (m_prepareWorker) body = m_prepareWorker(std::move(body));
			slot->Start(*this, std::move(body));
		}
		return true;
	}, [&]() noexcept {
		// Thread creation (std::system_error), a watch provider, or an
		// allocation failed. A worker that did start must not keep a watch the
		// controller no longer stands behind (#397): cancel them all here, and
		// let the caller join outside m_mutex, which the worker takes in Queue.
		for (const auto& slot : m_slots) slot->Cancel();
		return false;
	});
}

void CConfigurationFileWatchController::CancelAndJoinWorkers() noexcept
{
	std::vector<std::unique_ptr<WatchSlot>> slots;
	{
		std::lock_guard lock(m_mutex);
		slots.swap(m_slots);
	}
	// Cancel the full batch before joining any one worker. A provider can
	// unblock WorkerMain, whose last Queue must be able to acquire m_mutex.
	for (const auto& slot : slots) slot->Cancel();
}

ConfigurationFileWatchResult CConfigurationFileWatchController::Stop() noexcept
{
	// Perform the self-join check before waiting for the lifecycle owner. An
	// external Stop may hold that lock while joining this callback thread.
	if (IsDispatcherThread()) return { EConfigurationFileWatchStatus::ReentrantStopDenied };
	ChangeCallback retired;
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	return StopLocked(retired);
}

ConfigurationFileWatchResult CConfigurationFileWatchController::StopLocked(ChangeCallback& retired) noexcept
{
	std::vector<std::unique_ptr<WatchSlot>> slots;
	{
		std::lock_guard lock(m_mutex);
		if (!m_started) return { EConfigurationFileWatchStatus::NotStarted };
		m_stopping = true;
		slots.swap(m_slots);
		m_pending.notify_all();
	}
	for (const auto& slot : slots) slot->Cancel();
	m_dispatcher.reset();
	slots.clear();
	std::lock_guard lock(m_mutex);
	m_started = false;
	m_callback.swap(retired);
	m_request.reset();
	m_dispatcherThreadId = {};
	m_profilePending = m_folderPending = m_workspacePending = m_rebuildRequested = m_rebuilding = false;
	return { EConfigurationFileWatchStatus::Stopped };
}

void CConfigurationFileWatchController::Dispatch(EConfigurationFileWatchChange change) noexcept
{
	{
		std::lock_guard lock(m_mutex);
		if (!m_started || m_stopping || !m_callback) return;
	}
	// The dispatcher has exclusive use until joined. Never copy arbitrary
	// callback state under a lock, and isolate each resource's notification.
	(void)CallbackBoundary::Try([&] { m_callback(change); });
}

bool CConfigurationFileWatchController::IsDispatcherThread() noexcept
{
	std::lock_guard lock(m_mutex);
	return m_dispatcherThreadId == std::this_thread::get_id();
}

void CConfigurationFileWatchController::Queue(EConfigurationFileWatchChange change, bool rebuild) noexcept
{
	std::lock_guard lock(m_mutex);
	if (m_stopping || (m_rebuilding && change == EConfigurationFileWatchChange::FullRescan)) return;
	switch (change) {
	case EConfigurationFileWatchChange::ProfileSettings: m_profilePending = true; break;
	case EConfigurationFileWatchChange::WorkspaceFolderSettings: m_folderPending = true; break;
	case EConfigurationFileWatchChange::WorkspaceConfiguration: m_workspacePending = true; break;
	case EConfigurationFileWatchChange::FullRescan: m_profilePending = m_folderPending = m_workspacePending = true; break;
	// Only the dispatcher announces this; no worker queues it.
	case EConfigurationFileWatchChange::WatchUnavailable: return;
	}
	m_rebuildRequested = m_rebuildRequested || rebuild;
	m_pending.notify_one();
}

bool CConfigurationFileWatchController::RebuildTopology() noexcept
{
	{
		std::lock_guard lock(m_mutex);
		if (m_stopping) return true;
		m_rebuilding = true;
	}
	CancelAndJoinWorkers();
	{
		std::lock_guard lock(m_mutex);
		if (m_stopping || StartWorkersLocked()) {
			m_rebuilding = false;
			return true;
		}
	}
	// The new topology is incomplete (#397). Join the workers that did start;
	// m_rebuilding stays set so their Disposed events queue no FullRescan.
	// The retry is an ordinary rebuild request, so the dispatcher spaces it
	// with the same bounded backoff as any consecutive rebuild.
	CancelAndJoinWorkers();
	std::lock_guard lock(m_mutex);
	m_rebuilding = false;
	if (!m_stopping) m_rebuildRequested = true;
	return false;
}

void CConfigurationFileWatchController::DispatchMain() noexcept
{
	{
		std::lock_guard lock(m_mutex);
		m_dispatcherThreadId = std::this_thread::get_id();
	}
	RebuildBackoff rebuildBackoff(
		static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())
		^ static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)));
	for (;;) {
		bool profile = false;
		bool folders = false;
		bool workspace = false;
		bool rebuild = false;
		{
			std::unique_lock lock(m_mutex);
			m_pending.wait(lock, [this] {
				return m_stopping || m_rebuildRequested || m_profilePending || m_folderPending || m_workspacePending;
			});
			if (m_stopping) return;
			const auto observed = std::chrono::steady_clock::now();
			// A short bounded debounce collapses atomic-save event bursts without
			// creating an unbounded refresh queue.
			const auto stopping = [this] { return m_stopping; };
			if (m_pending.wait_for(lock, std::chrono::milliseconds(25), stopping)) return;
			if (m_rebuildRequested) {
				// Requests arriving during the backoff coalesce into this rebuild,
				// whose FullRescan also covers any per-resource change held here.
				const auto delay = rebuildBackoff.DelayBefore(observed);
				if (delay > std::chrono::milliseconds::zero() && m_pending.wait_for(lock, delay, stopping)) return;
			}
			profile = m_profilePending;
			folders = m_folderPending;
			workspace = m_workspacePending;
			rebuild = m_rebuildRequested;
			m_profilePending = m_folderPending = m_workspacePending = m_rebuildRequested = false;
		}
		if (rebuild) {
			const bool watching = RebuildTopology();
			rebuildBackoff.Completed(std::chrono::steady_clock::now());
			Dispatch(watching ? EConfigurationFileWatchChange::FullRescan
				: EConfigurationFileWatchChange::WatchUnavailable);
			continue;
		}
		if (profile) Dispatch(EConfigurationFileWatchChange::ProfileSettings);
		if (folders) Dispatch(EConfigurationFileWatchChange::WorkspaceFolderSettings);
		if (workspace) Dispatch(EConfigurationFileWatchChange::WorkspaceConfiguration);
	}
}

} // namespace config
