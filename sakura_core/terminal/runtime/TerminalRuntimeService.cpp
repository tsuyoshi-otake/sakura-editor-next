/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include <sakura/foundation/CallbackBoundary.h>
#include "terminal/runtime/TerminalRuntimeService.h"

#include "terminal/input/SakuraTerminalInputAdapter.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/runtime/TerminalCaptureExtraction.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iterator>
#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

namespace terminal {
namespace {

bool IsValidOperation(const HarnessOperationId& operationId) noexcept
{
	return operationId.IsValid();
}

HarnessOperationId MakeOperationId(const std::uint64_t value) noexcept
{
	HarnessOperationId result;
	for (std::size_t index = 0; index < sizeof(value) && index < result.value.size(); ++index) {
		result.value[index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
	return result;
}

TerminalRuntimeOperationCode MapTopologyCode(
	const runtime::topology::ETerminalCollectionResultCode code) noexcept
{
	using Code = runtime::topology::ETerminalCollectionResultCode;
	switch (code) {
	case Code::Succeeded: return TerminalRuntimeOperationCode::Succeeded;
	case Code::InvalidRequest: return TerminalRuntimeOperationCode::InvalidRequest;
	case Code::StaleRevision: return TerminalRuntimeOperationCode::TopologyChanged;
	case Code::TargetMissing: return TerminalRuntimeOperationCode::TargetMissing;
	case Code::NameConflict: return TerminalRuntimeOperationCode::InvalidRequest;
	case Code::ResourceExhausted: return TerminalRuntimeOperationCode::ResourceExhausted;
	case Code::IdentityExhausted: return TerminalRuntimeOperationCode::ResourceExhausted;
	case Code::Stopped: return TerminalRuntimeOperationCode::ServerStopping;
	}
	return TerminalRuntimeOperationCode::InternalError;
}

TerminalTopologyResult MapTopologyResult(
	const runtime::topology::TerminalTopologyResult& source) noexcept
{
	return { MapTopologyCode(source.code), source.revision, source.sessionId, source.windowId,
		source.paneId, source.instanceId };
}

bool IsDeadlineExpired(const std::chrono::steady_clock::time_point deadline) noexcept
{
	return deadline != std::chrono::steady_clock::time_point{}
		&& std::chrono::steady_clock::now() >= deadline;
}

struct WindowLocation final {
	const runtime::topology::TerminalSessionId sessionId;
	const runtime::topology::TerminalWindowSnapshot window;
};

std::optional<WindowLocation> FindWindow(
	const runtime::topology::TerminalCollectionSnapshot& snapshot,
	const TerminalWindowId id)
{
	for (const auto& session : snapshot.Sessions()) {
		const auto& windows = session.Windows();
		const auto found = std::ranges::find(windows, id, &runtime::topology::TerminalWindowSnapshot::Id);
		if (found != windows.end()) return WindowLocation{ session.Id(), *found };
	}
	return std::nullopt;
}

void AppendDirtyRanges(std::vector<TerminalRowRange>& ranges, const std::vector<std::size_t>& rows)
{
	for (const auto row : rows) {
		const auto coordinate = row > static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)())
			? (std::numeric_limits<std::int64_t>::max)()
			: static_cast<std::int64_t>(row);
		if (!ranges.empty() && ranges.back().last != (std::numeric_limits<std::int64_t>::max)()
			&& ranges.back().last + 1 == coordinate) {
			ranges.back().last = coordinate;
		} else {
			ranges.push_back({ coordinate, coordinate });
		}
	}
}

} // namespace

struct CTerminalRuntimeService::Impl final : std::enable_shared_from_this<Impl> {
	template<typename Id>
	struct IdHash final {
		std::size_t operator()(const Id id) const noexcept
		{
			return static_cast<std::size_t>(id.value ^ (id.value >> 32));
		}
	};

	class CaptureState final {
		friend struct Impl;
		friend class CTerminalRuntimeService;
		std::uint64_t screenEpoch{ 1 };
		//! Last reflow layout generation the index recorded; cursors from a
		//  different generation are stale because reflow renumbered the rows.
		std::uint64_t layoutEpoch{};
		std::uint64_t lastHistoryAppendedTotal{};
		std::uint64_t lastHistoryEvictedTotal{};
		std::optional<TerminalCaptureIndex> index;

		void CommitHistory(std::uint64_t appended, std::uint64_t evicted) noexcept
		{
			lastHistoryAppendedTotal = appended;
			lastHistoryEvictedTotal = evicted;
		}
	};

	// Exit and explicit topology removal can arrive in either order. Until
	// both have happened, keep the final frame or the closing session alive.
	// Late waiters need only the result, not the parser, queues and model.
	class InstanceRecord final {
		friend struct Impl;
		friend class CTerminalRuntimeService;
		std::shared_ptr<TerminalInstance> instance;
		// Publish the capture index and its instance in a single insertion.
		// Late close waiters retain neither the index nor its history.
		std::unique_ptr<CaptureState> capture{ std::make_unique<CaptureState>() };
		std::optional<TerminalInstanceOutcome> outcome;
		bool removed{};

	public:
		explicit InstanceRecord(std::shared_ptr<TerminalInstance> live) : instance(std::move(live)) {}
	};

private:
	friend class CTerminalRuntimeService;
	const TerminalRuntimeServiceDependencies dependencies;
	TerminalRuntimeGeneration runtimeGeneration;
	std::mutex mutex;
	runtime::topology::TerminalCollectionModel collection;
	std::unordered_map<TerminalInstanceId, InstanceRecord, IdHash<TerminalInstanceId>> instances;
	using Routes = std::vector<EventRoute>;
	std::shared_ptr<const Routes> subscribers;
	std::uint64_t nextInstanceId{ 1 };
	std::uint64_t nextInstanceGeneration{ 1 };
	bool closing{};
public:

	Impl(TerminalRuntimeServiceDependencies dependenciesValue, TerminalRuntimeGeneration generation)
		: dependencies(std::move(dependenciesValue))
		, runtimeGeneration(generation.IsValid() ? generation : TerminalRuntimeGeneration{ 1 })
	{
	}

	[[nodiscard]] TerminalRuntimeOperationCode ValidateTargetLocked(
		const TerminalTargetCoordinate& target,
		const std::shared_ptr<TerminalInstance>& instance) const noexcept
	{
		if (!target.runtimeGeneration.IsValid() || target.runtimeGeneration != runtimeGeneration) {
			return TerminalRuntimeOperationCode::TargetMissing;
		}
		if (!instance || !target.instanceId.IsValid()) return TerminalRuntimeOperationCode::TargetMissing;
		if (target.instanceGeneration != 0 && target.instanceGeneration != instance->InstanceGeneration()) {
			return TerminalRuntimeOperationCode::TopologyChanged;
		}
		return instance->MatchesTopology(target) ? TerminalRuntimeOperationCode::Succeeded
			: TerminalRuntimeOperationCode::TargetMissing;
	}

	[[nodiscard]] std::shared_ptr<TerminalInstance> FindLocked(const TerminalInstanceId id) const
	{
		const auto found = instances.find(id);
		return found == instances.end() || found->second.removed ? nullptr : found->second.instance;
	}

	// The per-instance generation is mandatory for a coordinate supplied by
	// the bridge. Same-runtime ID lookups already carry the local identity.
	[[nodiscard]] std::shared_ptr<TerminalInstance> PinInstance(
		const TerminalInstanceId id, const TerminalTargetCoordinate* target = nullptr) noexcept
	{
		if (!id.IsValid() || (target && (target->instanceId != id || target->instanceGeneration == 0))) return {};
		try {
			const std::lock_guard lock(mutex);
			auto instance = FindLocked(id);
			if (target && ValidateTargetLocked(*target, instance) != TerminalRuntimeOperationCode::Succeeded) {
				return {};
			}
			return instance;
		} catch (const std::system_error&) {
			return {};
		}
	}

	[[nodiscard]] std::optional<TerminalInstanceId> AllocateInstanceIdLocked()
	{
		if (nextInstanceId == 0) return std::nullopt;
		for (;;) {
			const auto candidate = TerminalInstanceId{ nextInstanceId };
			if (instances.find(candidate) == instances.end()) {
				if (nextInstanceId != (std::numeric_limits<std::uint64_t>::max)()) ++nextInstanceId;
				else nextInstanceId = 0;
				return candidate;
			}
			if (nextInstanceId == (std::numeric_limits<std::uint64_t>::max)()) {
				nextInstanceId = 0;
				return std::nullopt;
			}
			++nextInstanceId;
		}
	}

	[[nodiscard]] std::optional<std::uint64_t> AllocateInstanceGenerationLocked()
	{
		if (nextInstanceGeneration == 0) return std::nullopt;
		// Unsigned wrap leaves the exhausted zero sentinel for the next request.
		return nextInstanceGeneration++;
	}

	void EnsureCollectionInstanceIdLocked() noexcept
	{
		collection.EnsureNextInstanceId(nextInstanceId);
	}

	[[nodiscard]] TerminalCreateRequest BuildLaunchRequest(
		TerminalSessionId sessionId,
		std::optional<TerminalWindowId> windowId,
		TerminalPaneId paneId,
		const HarnessOperationId& operationId,
		const std::optional<TerminalLaunchOptions>& launch) const
	{
		auto options = launch.value_or(TerminalLaunchOptions{});
		if (!launch) options.SetContext(dependencies.defaultWorkingDirectory, dependencies.defaultSize);
		options.PrepareContext(dependencies.defaultWorkingDirectory);
		return TerminalCreateRequest::Interactive(operationId, sessionId, windowId, paneId, std::move(options));
	}

	void PrepareCreateRequest(TerminalCreateRequest& request) const
	{
		request.m_launch.PrepareContext({});
		if (request.Origin() == TerminalInstanceOrigin::Task && dependencies.createTaskSession) return;
		if (request.m_launch.ExecutablePath().empty() && dependencies.resolveLaunch) {
			auto resolved = platform::foundation::CallbackBoundary::Invoke([&] {
				return dependencies.resolveLaunch(request.m_launch.InitialSize(), request.m_launch.WorkingDirectory());
			}, []() noexcept { return std::optional<TerminalLaunchOptions>{}; });
			if (resolved) request.m_launch = std::move(*resolved);
		}
		request.m_launch.PrepareContext(dependencies.defaultWorkingDirectory);
		if (dependencies.decorateLaunch && !platform::foundation::CallbackBoundary::Try([&] {
			dependencies.decorateLaunch(request, request.m_launch);
		})) {
			// Partially decorated launches cannot reach the backend. Keep the
			// reserved identity and publish the usual StartFailed outcome.
			request.m_launch.InvalidateCommand();
		}
	}

	[[nodiscard]] TerminalCreateResult CreateOwnedInstance(
		const TerminalInstanceId id,
		TerminalCreateRequest request)
	{
		std::shared_ptr<TerminalInstance> instance;
		std::uint64_t generation{};
		try {
			std::lock_guard lock(mutex);
			if (closing || !id.IsValid() || instances.find(id) != instances.end()) {
				return { closing ? TerminalRuntimeOperationCode::ServerStopping
					: TerminalRuntimeOperationCode::InternalError, id };
			}
			const auto generated = AllocateInstanceGenerationLocked();
			if (!generated) {
				return { TerminalRuntimeOperationCode::ResourceExhausted, id };
			}
			generation = *generated;
			if (nextInstanceId != 0 && id.value >= nextInstanceId) {
				nextInstanceId = id.value == (std::numeric_limits<std::uint64_t>::max)()
					? 0 : id.value + 1;
			}
		} catch (const std::system_error&) {
			return { TerminalRuntimeOperationCode::InternalError };
		}
		request.m_instanceId = id;
		request.m_instanceGeneration = generation;
		try {
			PrepareCreateRequest(request);
			const auto weak = weak_from_this();
			TerminalRuntimeSessionFactory factory;
			const bool dedicated = request.Origin() == TerminalInstanceOrigin::Task && dependencies.createTaskSession;
			if (dedicated) {
				if (request.EnvironmentPolicy() != TerminalChildEnvironmentPolicy::TaskWithoutHarnessShim ||
					request.m_launch.ExecutablePath().empty() || request.m_launch.WorkingDirectory().empty() ||
					!request.m_launch.PrependPathDirectories().empty()) {
					return { TerminalRuntimeOperationCode::InvalidRequest };
				}
			}
			// A user-provided callable can also throw from its copy constructor.
			// This is still before publication, so there is no instance to close.
			if (!platform::foundation::CallbackBoundary::Try([&] {
				if (dedicated) {
					factory = [start = dependencies.createTaskSession, id](TerminalSessionCallbacks callbacks) {
						return start(id, std::move(callbacks));
					};
				} else {
					factory = dependencies.createSession;
				}
			})) return { TerminalRuntimeOperationCode::InternalError };
			instance = std::make_shared<TerminalInstance>(id, runtimeGeneration, generation,
				std::move(request), TerminalInstanceDependencies{ std::move(factory), dependencies.coordinateBase },
				[weak](const TerminalInstanceEvent& event) {
					if (const auto service = weak.lock()) service->Dispatch(event);
				});
			InstanceRecord record{ instance };
			std::lock_guard lock(mutex);
			if (closing || instances.find(id) != instances.end()) {
				return { closing ? TerminalRuntimeOperationCode::ServerStopping
					: TerminalRuntimeOperationCode::InternalError, id };
			}
			instances.emplace(id, std::move(record));
		} catch (const std::exception&) {
			return { TerminalRuntimeOperationCode::InternalError };
		}

		const auto start = instance->Start();
		auto code = TerminalRuntimeOperationCode::InternalError;
		switch (start.status) {
		case TerminalInstanceStartStatus::Started:
			code = TerminalRuntimeOperationCode::Succeeded;
			break;
		case TerminalInstanceStartStatus::StartCancelled:
			code = TerminalRuntimeOperationCode::Cancelled;
			break;
		case TerminalInstanceStartStatus::StartFailed:
			code = TerminalRuntimeOperationCode::InternalError;
			break;
		case TerminalInstanceStartStatus::AlreadyStarted:
			code = TerminalRuntimeOperationCode::AlreadyTerminal;
			break;
		case TerminalInstanceStartStatus::Unavailable:
			code = TerminalRuntimeOperationCode::InternalError;
			break;
		}
		return { code, id, generation, instance->Outcome() };
	}

	[[nodiscard]] TerminalCreateResult CreateInstance(const TerminalCreateRequest& request)
	{
		if (!IsValidOperation(request.OperationId())) {
			return { TerminalRuntimeOperationCode::InvalidRequest };
		}
		std::optional<TerminalInstanceId> id;
		{
			std::lock_guard lock(mutex);
			if (closing) {
				return { TerminalRuntimeOperationCode::ServerStopping };
			}
			id = AllocateInstanceIdLocked();
		}
		if (!id) {
			return { TerminalRuntimeOperationCode::ResourceExhausted };
		}
		TerminalCreateRequest owned;
		if (!platform::foundation::CallbackBoundary::Try([&] { owned = request; })) {
			return { TerminalRuntimeOperationCode::InternalError };
		}
		return CreateOwnedInstance(*id, std::move(owned));
	}

	void Dispatch(const TerminalInstanceEvent& event) noexcept
	{
		std::shared_ptr<TerminalInstance> retired;
		std::shared_ptr<const Routes> routes;
		try {
			std::lock_guard lock(mutex);
			if (event.kind != TerminalInstanceEventKind::TopologyChanged) {
				const auto found = instances.find(event.coordinate.instanceId);
				// A close racing creation can destroy a reservation before
				// insertion. It never owned a published instance or an event.
				if (found == instances.end()) return;
				auto& record = found->second;
				if (!record.instance || record.instance->InstanceGeneration() != event.coordinate.instanceGeneration) return;
				if (event.kind == TerminalInstanceEventKind::Completed && event.outcome) {
					record.outcome = event.outcome;
					if (record.removed) retired = std::move(record.instance);
				}
			}
			routes = subscribers;
		} catch (const std::system_error&) {
			return;
		}
		if (!routes) return;
		for (const auto& route : *routes) {
			const auto listener = route.lock();
			if (!listener) continue;
			// Listener failures are independent. Completion has already been
			// committed and every remaining live listener still gets its turn.
			(void)platform::foundation::CallbackBoundary::Try([&] { listener->Deliver(event); });
		}
	}

	//! Announces a committed topology change (#403). Call with `mutex` unheld,
	//! after any instance the change created exists, so a projection that
	//! rereads CollectionSnapshot() can also resolve the new pane's instance.
	void PublishTopologyChanged(const runtime::topology::TerminalTopologyResult& result) noexcept
	{
		if (!result.Succeeded() || !result.changed) return;
		try {
			auto coordinate = dependencies.coordinateBase;
			coordinate.runtimeGeneration = runtimeGeneration;
			if (result.sessionId) coordinate.sessionId = *result.sessionId;
			Dispatch({ TerminalInstanceEventKind::TopologyChanged, std::move(coordinate) });
		} catch (const std::bad_alloc&) {
			// Topology is committed. Observers can still read CollectionSnapshot.
			return;
		}
	}

	// Once closing is set no insertion is permitted. Records stay in the
	// map for late waiters. Completion may still release the live instance,
	// so pin just that owner under the lock and call out without the lock.
	template<class Action>
	void ForEachClosingInstance(Action action) noexcept
	{
		for (const auto& entry : instances) {
			std::shared_ptr<TerminalInstance> instance;
			{
				const std::lock_guard lock(mutex);
				instance = entry.second.instance;
			}
			if (instance && !action(*instance)) return;
		}
	}

	void BeginCloseAll() noexcept
	{
		{
			std::lock_guard lock(mutex);
			if (closing) return;
			closing = true;
		}
		ForEachClosingInstance([](TerminalInstance& instance) noexcept {
			instance.BeginClose(TerminalInstanceCloseReason::Shutdown);
			return true;
		});
	}

	void BeginCloseInstance(
		const TerminalInstanceId id, const TerminalInstanceCloseReason reason) noexcept
	{
		std::shared_ptr<TerminalInstance> instance;
		{
			std::lock_guard lock(mutex);
			instance = FindLocked(id);
		}
		if (instance) instance->BeginClose(reason);
	}

	void CloseRemovedPane(const TerminalInstanceId id) noexcept
	{
		std::shared_ptr<TerminalInstance> instance;
		{
			std::lock_guard lock(mutex);
			const auto found = instances.find(id);
			if (found == instances.end() || found->second.removed) return;
			auto& record = found->second;
			record.removed = true;
			record.capture.reset();
			instance = record.outcome ? std::move(record.instance) : record.instance;
		}
		// Never call the backend or destroy its last owner under the service lock.
		if (instance) instance->BeginClose(TerminalInstanceCloseReason::Explicit);
	}

	[[nodiscard]] TerminalRuntimeCloseResult WaitForCloseAll(
		const std::chrono::steady_clock::time_point deadline) noexcept
	{
		BeginCloseAll();
		TerminalRuntimeCloseResult result{ TerminalRuntimeCloseWaitStatus::Closed };
		ForEachClosingInstance([&](TerminalInstance& instance) noexcept {
			const auto wait = instance.WaitForClose(deadline);
			if (wait.status == TerminalInstanceCloseWaitStatus::InProgress) {
				result.status = TerminalRuntimeCloseWaitStatus::InProgress;
			} else if (wait.status == TerminalInstanceCloseWaitStatus::DeadlineExceeded) {
				result.status = TerminalRuntimeCloseWaitStatus::DeadlineExceeded;
			}
			// A forced but complete exit can be followed by another instance.
			return result.IsQuiescent();
		});
		return result;
	}

	// Records one change at `revision`.  History ordinals come from the
	// model's lifetime totals, so rows pushed by a resize and rows evicted
	// by a limit change reach the index regardless of who consumed the
	// TerminalScrollbackChange.
	void RecordCaptureChange(CaptureState& state, const TerminalInstanceId id,
		const std::shared_ptr<TerminalInstance>& instance,
		const bool fullInvalidation, const TerminalContentRevision revision,
		const std::uint64_t layoutGeneration, const std::uint64_t appendedTotal,
		const std::uint64_t evictedTotal, const std::vector<std::size_t>& dirtyRows)
	{
		const auto rebuildIndex = [&]() {
			state.index.reset();
			state.index.emplace(runtimeGeneration, id, instance->InstanceGeneration(),
				state.screenEpoch, revision, evictedTotal + 1);
		};
		if (layoutGeneration != state.layoutEpoch) {
			// A column reflow renumbered retained rows: every cursor from an
			// older layout is stale, so the index restarts on a new screen
			// epoch whose ordinals address the new layout.
			const auto screenEpoch = state.screenEpoch + 1;
			const auto current = state.index->CurrentCursor().revision;
			if (revision.value != current.value + 1
				|| state.index->ResetScreen(screenEpoch, evictedTotal + 1)
					!= ETerminalCaptureIndexRecordCode::Succeeded) {
				state.index.emplace(runtimeGeneration, id, instance->InstanceGeneration(),
					screenEpoch, revision, evictedTotal + 1);
			}
			state.screenEpoch = screenEpoch;
			state.layoutEpoch = layoutGeneration;
			// The epoch marker makes the new retained set the baseline; the
			// resize's own pushes need no appended range of their own.
			state.CommitHistory(appendedTotal, evictedTotal);
			return;
		}
		std::vector<TerminalRowRange> dirty;
		AppendDirtyRanges(dirty, dirtyRows);
		const bool appended = appendedTotal != state.lastHistoryAppendedTotal;
		const bool evicted = evictedTotal != state.lastHistoryEvictedTotal;
		if (state.index->Record({ revision, state.screenEpoch, std::move(dirty),
			appended ? state.lastHistoryAppendedTotal + 1 : 0, appended ? appendedTotal : 0,
			evicted ? evictedTotal : 0, fullInvalidation }) != ETerminalCaptureIndexRecordCode::Succeeded) {
			rebuildIndex();
		}
		state.CommitHistory(appendedTotal, evictedTotal);
	}

	void RecordDrain(const TerminalInstanceId id, const TerminalInstanceDrainResult& drain)
	{
		if (!drain.Found() || !drain.ContentRevision().IsValid()) return;
		std::lock_guard lock(mutex);
		const auto entry = instances.find(id);
		if (entry == instances.end() || !entry->second.capture) return;
		const auto& instance = entry->second.instance;
		auto& state = *entry->second.capture;
		if (!state.index) {
			// The index starts on the current retained set; every append and
			// eviction at or before this drain is baseline.
			state.index.emplace(runtimeGeneration, id, instance->InstanceGeneration(),
				state.screenEpoch, drain.ContentRevision(), drain.HistoryEvictedTotal() + 1);
			state.CommitHistory(drain.HistoryAppendedTotal(), drain.HistoryEvictedTotal());
			state.layoutEpoch = drain.LayoutGeneration();
			return;
		}
		for (const auto& resize : drain.ResizeRecords()) {
			static const std::vector<std::size_t> noDirtyRows;
			RecordCaptureChange(state, id, instance, resize.droppedPriorRecords, resize.revision,
				resize.layoutGeneration, resize.historyAppendedTotal,
				resize.historyEvictedTotal, noDirtyRows);
		}
		const auto current = state.index->CurrentCursor().revision;
		if (drain.ContentRevision().value <= current.value) return;
		RecordCaptureChange(state, id, instance, drain.ScrollbackChange().Cleared(), drain.ContentRevision(),
			drain.LayoutGeneration(), drain.HistoryAppendedTotal(), drain.HistoryEvictedTotal(),
			drain.DirtyRows());
	}

	[[nodiscard]] TerminalCaptureCursor MakeCursor(const TerminalInstanceId id,
		const TerminalInstanceSnapshot& snapshot, const CaptureState& state) const noexcept
	{
		if (state.index) return state.index->CurrentCursor();
		return { 1, runtimeGeneration, id, snapshot.Coordinate().instanceGeneration, state.screenEpoch,
			snapshot.grid.contentRevision, snapshot.grid.historyEvictedTotal + 1 };
	}
};

CTerminalRuntimeService::CTerminalRuntimeService(
	TerminalRuntimeServiceDependencies dependencies,
	TerminalRuntimeGeneration runtimeGeneration)
	: m_impl(std::make_shared<Impl>(std::move(dependencies), runtimeGeneration))
{
}

CTerminalRuntimeService::CTerminalRuntimeService()
	: CTerminalRuntimeService(TerminalRuntimeServiceDependencies{})
{
}

CTerminalRuntimeService::CTerminalRuntimeService(TerminalRuntimeSessionFactory createSession)
	: CTerminalRuntimeService(TerminalRuntimeServiceDependencies{
		std::move(createSession), {}, {}, {}, {}, {}, { 80, 24 } })
{
}

CTerminalRuntimeService::CTerminalRuntimeService(TerminalRuntimeServiceDependencies dependencies)
	: CTerminalRuntimeService(std::move(dependencies), TerminalRuntimeGeneration{ 1 })
{
}

CTerminalRuntimeService::~CTerminalRuntimeService()
{
	if (!m_impl) return;
	m_impl->BeginCloseAll();
	static_cast<void>(m_impl->WaitForCloseAll(std::chrono::steady_clock::time_point::max()));
}

bool CTerminalRuntimeService::HasDedicatedTaskSessionFactory() const noexcept
{
	return m_impl && static_cast<bool>(m_impl->dependencies.createTaskSession);
}

TerminalCreateResult CTerminalRuntimeService::CreateInstance(const TerminalCreateRequest& request)
{
	// Launch hooks run synchronously and may release their last public owner.
	const auto impl = m_impl;
	return impl ? impl->CreateInstance(request)
		: TerminalCreateResult{ TerminalRuntimeOperationCode::ServerStopping };
}

TerminalTopologyResult CTerminalRuntimeService::CreateSession(const TerminalSessionCreateRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId)) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	m_impl->EnsureCollectionInstanceIdLocked();
	const runtime::topology::TerminalCollectionSessionCreateRequest topologyRequest{ request.name, {}, {}, true };
	const auto topologyResult = m_impl->collection.CreateSession(topologyRequest);
	topologyLock.unlock();
	const auto result = MapTopologyResult(topologyResult);
	if (!topologyResult.Succeeded() || !topologyResult.sessionId || !topologyResult.windowId
		|| !topologyResult.paneId || !topologyResult.instanceId) return result;
	const auto impl = m_impl;
	auto createRequest = impl->BuildLaunchRequest(*topologyResult.sessionId, *topologyResult.windowId,
		*topologyResult.paneId, request.operationId, request.launch);
	const auto create = impl->CreateOwnedInstance(*topologyResult.instanceId, std::move(createRequest));
	if (!create.Succeeded()) {
		impl->BeginCloseInstance(*topologyResult.instanceId, TerminalInstanceCloseReason::Explicit);
		{
			std::lock_guard lock(impl->mutex);
			static_cast<void>(impl->collection.CloseSession({ *topologyResult.sessionId, {} }));
		}
	}
	impl->PublishTopologyChanged(topologyResult);
	return { create.Succeeded() ? result.code : create.code, result.revision,
		result.sessionId, result.windowId, result.paneId, result.instanceId };
}

TerminalTopologyResult CTerminalRuntimeService::CreateTerminalWindow(const TerminalWindowCreateRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.sessionId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	m_impl->EnsureCollectionInstanceIdLocked();
	const runtime::topology::TerminalCollectionWindowCreateRequest topologyRequest{
		request.sessionId, request.name, {}, request.detached };
	const auto topologyResult = m_impl->collection.CreateTerminalWindow(topologyRequest);
	topologyLock.unlock();
	const auto result = MapTopologyResult(topologyResult);
	if (!topologyResult.Succeeded() || !topologyResult.sessionId || !topologyResult.windowId
		|| !topologyResult.paneId || !topologyResult.instanceId) return result;
	const auto impl = m_impl;
	auto createRequest = impl->BuildLaunchRequest(*topologyResult.sessionId, *topologyResult.windowId,
		*topologyResult.paneId, request.operationId, request.launch);
	const auto create = impl->CreateOwnedInstance(*topologyResult.instanceId, std::move(createRequest));
	if (!create.Succeeded()) {
		impl->BeginCloseInstance(*topologyResult.instanceId, TerminalInstanceCloseReason::Explicit);
		{
			std::lock_guard lock(impl->mutex);
			static_cast<void>(impl->collection.CloseWindow({ *topologyResult.sessionId, *topologyResult.windowId, {} }));
		}
	}
	impl->PublishTopologyChanged(topologyResult);
	return { create.Succeeded() ? result.code : create.code, result.revision,
		result.sessionId, result.windowId, result.paneId, result.instanceId };
}

TerminalTopologyResult CTerminalRuntimeService::SplitPane(const TerminalPaneSplitRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.paneId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	m_impl->EnsureCollectionInstanceIdLocked();
	const auto found = m_impl->collection.FindPane(request.paneId);
	if (!found) return { TerminalRuntimeOperationCode::TargetMissing,
		m_impl->collection.Revision() };
	const runtime::topology::TerminalCollectionPaneSplitRequest topologyRequest{
		found->sessionId, found->windowId, request.paneId, request.orientation, {}, request.detached };
	const auto topologyResult = m_impl->collection.SplitPane(topologyRequest);
	topologyLock.unlock();
	const auto result = MapTopologyResult(topologyResult);
	if (!topologyResult.Succeeded() || !topologyResult.sessionId || !topologyResult.windowId
		|| !topologyResult.paneId || !topologyResult.instanceId) return result;
	const auto impl = m_impl;
	auto createRequest = impl->BuildLaunchRequest(*topologyResult.sessionId, *topologyResult.windowId,
		*topologyResult.paneId, request.operationId, request.launch);
	const auto create = impl->CreateOwnedInstance(*topologyResult.instanceId, std::move(createRequest));
	if (!create.Succeeded()) {
		impl->BeginCloseInstance(*topologyResult.instanceId, TerminalInstanceCloseReason::Explicit);
		{
			std::lock_guard lock(impl->mutex);
			static_cast<void>(impl->collection.ClosePane({ *topologyResult.sessionId,
				*topologyResult.windowId, *topologyResult.paneId, {} }));
		}
	}
	impl->PublishTopologyChanged(topologyResult);
	return { create.Succeeded() ? result.code : create.code, result.revision,
		result.sessionId, result.windowId, result.paneId, result.instanceId };
}

TerminalTopologyResult CTerminalRuntimeService::SelectWindow(const TerminalWindowSelectRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.windowId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	const auto window = FindWindow(m_impl->collection.Snapshot(), request.windowId);
	if (!window) return { TerminalRuntimeOperationCode::TargetMissing, m_impl->collection.Revision() };
	const auto topologyResult = m_impl->collection.SelectWindow({ window->sessionId, request.windowId, {} });
	topologyLock.unlock();
	const auto impl = m_impl;
	impl->PublishTopologyChanged(topologyResult);
	return MapTopologyResult(topologyResult);
}

TerminalTopologyResult CTerminalRuntimeService::SelectPane(const TerminalPaneSelectRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.paneId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	const auto pane = m_impl->collection.FindPane(request.paneId);
	if (!pane) return { TerminalRuntimeOperationCode::TargetMissing, m_impl->collection.Revision() };
	const auto topologyResult = m_impl->collection.SelectPane({ request.paneId, {}, {}, {} });
	topologyLock.unlock();
	const auto impl = m_impl;
	impl->PublishTopologyChanged(topologyResult);
	return MapTopologyResult(topologyResult);
}

TerminalTopologyResult CTerminalRuntimeService::ClosePane(const TerminalPaneCloseRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.paneId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::optional<TerminalInstanceId> instanceId;
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	const auto pane = m_impl->collection.FindPane(request.paneId);
	if (!pane) return { TerminalRuntimeOperationCode::TargetMissing, m_impl->collection.Revision() };
	instanceId = pane->instanceId;
	const auto topologyResult = m_impl->collection.ClosePane({ pane->sessionId, pane->windowId, pane->id, {} });
	topologyLock.unlock();
	const auto impl = m_impl;
	if (topologyResult.Succeeded() && instanceId) impl->CloseRemovedPane(*instanceId);
	impl->PublishTopologyChanged(topologyResult);
	return MapTopologyResult(topologyResult);
}

TerminalTopologyResult CTerminalRuntimeService::CloseWindow(const TerminalWindowCloseRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.windowId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::vector<TerminalInstanceId> instanceIds;
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	const auto window = FindWindow(m_impl->collection.Snapshot(), request.windowId);
	if (!window) return { TerminalRuntimeOperationCode::TargetMissing, m_impl->collection.Revision() };
	std::ranges::transform(window->window.Panes(), std::back_inserter(instanceIds),
		&runtime::topology::TerminalPaneSnapshot::instanceId);
	const auto topologyResult = m_impl->collection.CloseWindow({ window->sessionId, request.windowId, {} });
	topologyLock.unlock();
	const auto impl = m_impl;
	if (topologyResult.Succeeded()) {
		for (const auto id : instanceIds) impl->CloseRemovedPane(id);
	}
	impl->PublishTopologyChanged(topologyResult);
	return MapTopologyResult(topologyResult);
}

TerminalTopologyResult CTerminalRuntimeService::CloseSession(const TerminalSessionCloseRequest& request)
{
	if (!m_impl || !IsValidOperation(request.operationId) || !request.sessionId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	std::vector<TerminalInstanceId> instanceIds;
	std::unique_lock topologyLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalRuntimeOperationCode::ServerStopping };
	const auto session = m_impl->collection.FindSession(request.sessionId);
	if (!session) return { TerminalRuntimeOperationCode::TargetMissing, m_impl->collection.Revision() };
	for (const auto& window : session->Windows()) {
		std::ranges::transform(window.Panes(), std::back_inserter(instanceIds),
			&runtime::topology::TerminalPaneSnapshot::instanceId);
	}
	const auto topologyResult = m_impl->collection.CloseSession({ request.sessionId, {} });
	topologyLock.unlock();
	const auto impl = m_impl;
	if (topologyResult.Succeeded()) {
		for (const auto id : instanceIds) impl->CloseRemovedPane(id);
	}
	impl->PublishTopologyChanged(topologyResult);
	return MapTopologyResult(topologyResult);
}

TerminalInputResult CTerminalRuntimeService::QueueInputBatch(const TerminalInputBatch& batch)
{
	if (!m_impl || !batch.operationId.IsValid() || !batch.target.instanceId.IsValid()) {
		return { TerminalInputResultCode::InvalidInput };
	}
	std::shared_ptr<TerminalInstance> instance;
	SakuraTerminalInputAdapter* adapter{};
	bool bracketedPaste{};
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->closing) {
			return { TerminalInputResultCode::BrokerStopping };
		}
		instance = m_impl->FindLocked(batch.target.instanceId);
		const auto validation = m_impl->ValidateTargetLocked(batch.target, instance);
		if (validation != TerminalRuntimeOperationCode::Succeeded) {
			return { validation == TerminalRuntimeOperationCode::TopologyChanged
				? TerminalInputResultCode::StaleGeneration : TerminalInputResultCode::TargetMissing };
		}
		adapter = instance ? instance->InputAdapter() : nullptr;
		const auto* model = instance ? instance->Model() : nullptr;
		if (model) bracketedPaste = model->Modes().bracketedPaste;
	}
	if (!instance || !adapter) {
		return { TerminalInputResultCode::NotRunning };
	}
	TerminalInputBatchCommitter committer;
	const auto result = committer.EncodeAndCommit(batch, *adapter, bracketedPaste,
		std::chrono::steady_clock::now(), [instance](const std::span<const std::uint8_t> bytes) {
			return instance->QueueInput(bytes);
		});
	const auto revision = instance->Snapshot().grid.contentRevision;
	return { result.code, instance->LastError(), revision };
}

TerminalCaptureResult CTerminalRuntimeService::Capture(const TerminalCaptureRequest& request)
{
	if (!m_impl || !request.operationId.IsValid() || !request.target.instanceId.IsValid()) {
		return { TerminalCaptureResultCode::InvalidRequest };
	}
	std::unique_lock captureLock(m_impl->mutex);
	if (m_impl->closing) return { TerminalCaptureResultCode::NotRunning };
	const auto instance = m_impl->FindLocked(request.target.instanceId);
	const auto validation = m_impl->ValidateTargetLocked(request.target, instance);
	if (validation != TerminalRuntimeOperationCode::Succeeded) {
		return { validation == TerminalRuntimeOperationCode::TopologyChanged
			? TerminalCaptureResultCode::StaleCursor : TerminalCaptureResultCode::TargetMissing };
	}
	const auto snapshot = instance->Snapshot();
	if (snapshot.activity.state == TerminalInstanceState::Reserved || snapshot.activity.state == TerminalInstanceState::Starting) {
		return { TerminalCaptureResultCode::NotRunning };
	}
	const auto& capture = *m_impl->instances.at(request.target.instanceId).capture;
	const auto recordedLayoutEpoch = capture.layoutEpoch;
	const bool hasIndex = capture.index.has_value();
	const auto next = m_impl->MakeCursor(request.target.instanceId, snapshot, capture);
	const auto earliest = hasIndex ? capture.index->EarliestCursor() : next;
	std::optional<TerminalCaptureDelta> delta;
	if (hasIndex && request.since) delta.emplace(capture.index->ChangesSince(*request.since));
	const TerminalCaptureCoordinates coordinates{ m_impl->runtimeGeneration, request.target.instanceId,
		instance->InstanceGeneration(), capture.screenEpoch, snapshot.grid.contentRevision,
		snapshot.grid.historyEvictedTotal + 1 };
	captureLock.unlock();

	// A stale or empty delta still describes this exact observation. Never
	// return rows with cursors copied from a different model revision.
	const auto empty = [&](TerminalCaptureResultCode code, bool gap, bool resync) {
		return TerminalCaptureResult{ code, coordinates, {}, earliest, next, snapshot.grid.alternateScreen, gap, resync };
	};
	if (request.since) {
		const auto& since = *request.since;
		if (since.version != 1 || since.runtimeGeneration != m_impl->runtimeGeneration
			|| since.instanceId != request.target.instanceId
			|| since.instanceGeneration != coordinates.instanceGeneration) {
			return empty(TerminalCaptureResultCode::StaleCursor, true, true);
		}
		// A column reflow after the last recorded drain renumbered every
		// retained row, so a cursor taken before it is stale even though the
		// index has not observed the new layout yet.
		if (hasIndex && snapshot.grid.layoutGeneration != recordedLayoutEpoch) {
			return empty(TerminalCaptureResultCode::StaleCursor, true, true);
		}
		if (since == next) {
			return empty(TerminalCaptureResultCode::Succeeded, false, false);
		}
		if (hasIndex) {
			if (!delta || delta->code == ETerminalCaptureDeltaCode::InvalidCursor
				|| delta->code == ETerminalCaptureDeltaCode::Gap) {
				return empty(TerminalCaptureResultCode::StaleCursor, delta && delta->gap, delta && delta->resyncSnapshot);
			}
		}
		if (!hasIndex && since.revision != next.revision) {
			return empty(TerminalCaptureResultCode::StaleCursor, true, true);
		}
	}

	const auto* model = instance->Model();
	if (!model) {
		return empty(TerminalCaptureResultCode::TargetMissing, false, false);
	}
	auto startLine = request.startLine;
	std::optional<std::vector<TerminalRowRange>> selectedRanges;
	if (request.since && delta && delta->code == ETerminalCaptureDeltaCode::Delta) {
		selectedRanges = delta->dirtyScreenRanges;
		if (delta->appendedHistoryBeginOrdinal != 0) {
			const auto historySize = model->ScrollbackSize();
			const auto base = coordinates.scrollbackBaseOrdinal;
			if (base == 0 || delta->appendedHistoryBeginOrdinal < base
				|| delta->appendedHistoryEndOrdinal < delta->appendedHistoryBeginOrdinal) {
				return empty(TerminalCaptureResultCode::StaleCursor, true, true);
			}
			const auto firstIndex = delta->appendedHistoryBeginOrdinal - base;
			const auto lastIndex = delta->appendedHistoryEndOrdinal - base;
			if (lastIndex >= historySize
				|| historySize > static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)())) {
				return empty(TerminalCaptureResultCode::StaleCursor, true, true);
			}
			const auto history = static_cast<std::int64_t>(historySize);
			const auto firstRow = static_cast<std::int64_t>(firstIndex) - history;
			selectedRanges->push_back({
				firstRow, static_cast<std::int64_t>(lastIndex) - history });
			// Appended history lives at negative coordinates; without an
			// explicit startLine the extraction window must be widened to
			// reach it, or the appended rows are clamped away.
			if (!request.startLine) startLine = firstRow;
		}
	}
	auto extracted = ExtractTerminalCapture(*model, { startLine, request.endLine, std::move(selectedRanges),
		request.joinWrappedLines, request.limits, request.deadline });
	const auto alternate = extracted.AlternateScreen();
	const auto truncated = extracted.Truncated();
	const auto reason = extracted.TruncationReason();
	return { extracted.Code(), coordinates, std::move(extracted).TakeLines(), earliest, next,
		alternate, false, false, truncated, reason };
}

TerminalSnapshotResult CTerminalRuntimeService::Snapshot(const TerminalSnapshotRequest& request) const
{
	if (!m_impl || !request.target.instanceId.IsValid()) {
		return { TerminalRuntimeOperationCode::InvalidRequest, {} };
	}
	std::lock_guard lock(m_impl->mutex);
	const auto instance = m_impl->FindLocked(request.target.instanceId);
	const auto validation = m_impl->ValidateTargetLocked(request.target, instance);
	if (validation != TerminalRuntimeOperationCode::Succeeded) return { validation, {} };
	return { TerminalRuntimeOperationCode::Succeeded, instance->Snapshot() };
}

std::optional<TerminalBackendProcessIdentity> CTerminalRuntimeService::GetProcessIdentity(
	const TerminalTargetCoordinate& target) const noexcept
{
	const auto instance = m_impl ? m_impl->PinInstance(target.instanceId, &target) : nullptr;
	return instance ? instance->GetProcessIdentity() : std::nullopt;
}

bool CTerminalRuntimeService::OwnsProcess(
	const TerminalTargetCoordinate& target,
	const std::uint32_t processId,
	const std::uint64_t creationTime) const noexcept
{
	if (!m_impl || processId == 0 || creationTime == 0) return false;
	const auto instance = m_impl->PinInstance(target.instanceId, &target);
	return instance && instance->OwnsProcess(processId, creationTime);
}

std::optional<TerminalBackendProcessIdentity> CTerminalRuntimeService::GetProcessIdentity(
	const TerminalInstanceId id) const noexcept
{
	const auto instance = m_impl ? m_impl->PinInstance(id) : nullptr;
	return instance ? instance->GetProcessIdentity() : std::nullopt;
}

bool CTerminalRuntimeService::OwnsProcess(
	const TerminalInstanceId id,
	const std::uint32_t processId,
	const std::uint64_t creationTime) const noexcept
{
	if (!m_impl || processId == 0 || creationTime == 0) return false;
	const auto instance = m_impl->PinInstance(id);
	return instance && instance->OwnsProcess(processId, creationTime);
}

TerminalResizeResult CTerminalRuntimeService::Resize(const TerminalResizeRequest& request)
{
	if (!m_impl || !request.operationId.IsValid() || !request.target.instanceId.IsValid()
		|| request.size.Empty()) {
		return { TerminalRuntimeOperationCode::InvalidRequest };
	}
	if (IsDeadlineExpired(request.deadline)) {
		return { TerminalRuntimeOperationCode::DeadlineExceeded };
	}
	std::shared_ptr<TerminalInstance> instance;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->closing) {
			return { TerminalRuntimeOperationCode::ServerStopping };
		}
		instance = m_impl->FindLocked(request.target.instanceId);
		const auto validation = m_impl->ValidateTargetLocked(request.target, instance);
		if (validation != TerminalRuntimeOperationCode::Succeeded) {
			return { validation };
		}
	}
	return { instance->Resize(request.size).succeeded
		? TerminalRuntimeOperationCode::Succeeded : TerminalRuntimeOperationCode::NotRunning };
}

TerminalInstanceDrainResult CTerminalRuntimeService::DrainOutput(const TerminalInstanceId id)
{
	const auto impl = m_impl;
	if (!impl || !id.IsValid()) return {};
	std::shared_ptr<TerminalInstance> instance;
	{
		std::lock_guard lock(impl->mutex);
		instance = impl->FindLocked(id);
	}
	if (!instance) return {};
	auto result = instance->DrainOutput();
	impl->RecordDrain(id, result);
	return result;
}

bool CTerminalRuntimeService::RegisterListener(EventRoute route)
{
	if (!m_impl || route.expired()) return false;
	std::lock_guard lock(m_impl->mutex);
	if (m_impl->closing) return false;
	// Only registration allocates. Publish a complete immutable snapshot so
	// output and post-quiescence delivery cannot fail to copy a route list.
	auto next = std::make_shared<Impl::Routes>();
	if (const auto& current = m_impl->subscribers) {
		next->reserve(current->size() + 1);
		std::ranges::copy_if(*current, std::back_inserter(*next),
			[](const auto& entry) { return !entry.expired(); });
	}
	next->emplace_back(std::move(route));
	m_impl->subscribers = std::move(next);
	return true;
}

void CTerminalRuntimeService::BeginClose() noexcept
{
	const auto impl = m_impl;
	if (impl) impl->BeginCloseAll();
}

TerminalRuntimeCloseResult CTerminalRuntimeService::WaitForClose(
	const std::chrono::steady_clock::time_point absoluteDeadline) noexcept
{
	const auto impl = m_impl;
	return impl ? impl->WaitForCloseAll(absoluteDeadline)
		: TerminalRuntimeCloseResult{ TerminalRuntimeCloseWaitStatus::Unavailable };
}

std::shared_ptr<TerminalInstance> CTerminalRuntimeService::AcquireProjection(const TerminalInstanceId id) noexcept
{
	return m_impl ? m_impl->PinInstance(id) : nullptr;
}

TerminalInstance* CTerminalRuntimeService::Instance(const TerminalInstanceId id) noexcept
{
	return const_cast<TerminalInstance*>(std::as_const(*this).Instance(id));
}

const TerminalInstance* CTerminalRuntimeService::Instance(const TerminalInstanceId id) const noexcept
{
	if (!m_impl) return nullptr;
	std::lock_guard lock(m_impl->mutex);
	const auto instance = m_impl->FindLocked(id);
	return instance.get();
}

void CTerminalRuntimeService::BeginCloseInstance(
	const TerminalInstanceId id, const TerminalInstanceCloseReason reason) noexcept
{
	const auto instance = AcquireProjection(id);
	if (instance) instance->BeginClose(reason);
}

TerminalInstanceCloseWaitResult CTerminalRuntimeService::WaitForInstanceClose(
	const TerminalInstanceId id, const std::chrono::steady_clock::time_point deadline) noexcept
{
	if (!m_impl) return { TerminalInstanceCloseWaitStatus::Unavailable, std::nullopt };
	std::shared_ptr<TerminalInstance> instance;
	{
		std::lock_guard lock(m_impl->mutex);
		const auto found = m_impl->instances.find(id);
		if (found != m_impl->instances.end()) {
			const auto& record = found->second;
			if (!record.instance && record.outcome) {
				return { TerminalInstanceCloseWaitStatus::Closed, record.outcome };
			}
			instance = record.instance;
		}
	}
	return instance ? instance->WaitForClose(deadline)
		: TerminalInstanceCloseWaitResult{ TerminalInstanceCloseWaitStatus::Unavailable, std::nullopt };
}

TerminalModel* CTerminalRuntimeService::Model(const TerminalInstanceId id) noexcept
{
	const auto* self = std::as_const(*this).Instance(id);
	return self ? const_cast<TerminalModel*>(self->Model()) : nullptr;
}

const TerminalModel* CTerminalRuntimeService::Model(const TerminalInstanceId id) const noexcept
{
	const auto* instance = Instance(id);
	return instance ? instance->Model() : nullptr;
}

TerminalRuntimeGeneration CTerminalRuntimeService::RuntimeGeneration() const noexcept
{
	return m_impl ? m_impl->runtimeGeneration : TerminalRuntimeGeneration{};
}

std::optional<runtime::topology::TerminalCollectionSnapshot> CTerminalRuntimeService::CollectionSnapshot() const
{
	if (!m_impl) return std::nullopt;
	std::lock_guard lock(m_impl->mutex);
	return m_impl->collection.Snapshot();
}

} // namespace terminal
