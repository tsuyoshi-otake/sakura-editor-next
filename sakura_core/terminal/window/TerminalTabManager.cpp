/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "terminal/presentation/TerminalTabManager.h"


#include <algorithm>
#include <iterator>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <windows.h>

namespace terminal {
namespace {

constexpr wchar_t kDefaultTabLabel[] = L"PowerShell";

HarnessOperationId MakeOperationId( const std::uint64_t value ) noexcept
{
	HarnessOperationId result;
	for( std::size_t index = 0; index < sizeof(value) && index < result.value.size(); ++index ) {
		result.value[index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
	return result;
}

using runtime::topology::TerminalCollectionSnapshot;
using runtime::topology::TerminalLayoutNode;
using runtime::topology::TerminalPaneSnapshot;

void CollectLeaves( const TerminalLayoutNode& node, std::vector<TerminalPaneId>& leaves )
{
	if( node.IsLeaf() ) {
		if( node.PaneId().IsValid() ) leaves.push_back(node.PaneId());
		return;
	}
	for( const auto& child : node.Children() ) CollectLeaves(child, leaves);
}

TerminalPaneId FirstLeaf( const TerminalLayoutNode& node ) noexcept
{
	const auto* current = &node;
	while( !current->IsLeaf() && !current->Children().empty() ) current = &current->Children().front();
	return current->IsLeaf() ? current->PaneId() : TerminalPaneId{};
}

//! The pane `paneId` sits beside under its parent split, and that split's
//! axis. SplitPane inserts the new leaf directly after the pane it split, so
//! the preceding sibling is the split source; a first child falls back to the
//! following one.
bool FindSplitNeighbor( const TerminalLayoutNode& node, const TerminalPaneId paneId,
	TerminalPaneId& neighbor, TerminalPaneOrientation& orientation ) noexcept
{
	if( node.IsLeaf() ) return false;
	for( std::size_t index = 0; index < node.Children().size(); ++index ) {
		const auto& child = node.Children()[index];
		if( child.IsLeaf() && child.PaneId() == paneId ) {
			if( node.Children().size() < 2 ) return false;
			neighbor = FirstLeaf(node.Children()[index > 0 ? index - 1 : 1]);
			orientation = node.Orientation();
			return neighbor.IsValid();
		}
		if( FindSplitNeighbor(child, paneId, neighbor, orientation) ) return true;
	}
	return false;
}

const TerminalPaneSnapshot* FindPaneSnapshot( const TerminalCollectionSnapshot& snapshot,
	const TerminalPaneId paneId ) noexcept
{
	for( const auto& session : snapshot.Sessions() ) {
		for( const auto& window : session.Windows() ) {
			const auto& panes = window.Panes();
			const auto pane = std::ranges::find(panes, paneId, &TerminalPaneSnapshot::id);
			if( pane != panes.end() ) return &*pane;
		}
	}
	return nullptr;
}

//! The runtime's current pane: the active session's current window's active
//! pane. A tmux command run outside every pane acts on this one.
TerminalPaneId CurrentPane( const TerminalCollectionSnapshot& snapshot ) noexcept
{
	if( !snapshot.ActiveSession() ) return {};
	for( const auto& session : snapshot.Sessions() ) {
		if( session.Id() != *snapshot.ActiveSession() ) continue;
		const auto& windows = session.Windows();
		const auto active = std::ranges::find(windows, session.ActiveWindow(),
			&runtime::topology::TerminalWindowSnapshot::Id);
		if( active != windows.end() ) return active->ActivePane();
	}
	return {};
}

} // namespace

struct TerminalTabManager::Impl {
	class Tab final {
		friend class TerminalTabManager;
		friend struct Impl;
	public:
		explicit Tab(std::uint64_t identity) noexcept : id(identity) {}
		~Tab()
		{
			if( task ) task->DetachTaskProjection();
		}
	private:
		// Adopt all coordinates from the same creation result. A replacement
		// with no topology must not inherit the old session or pane.
		void Bind(const TerminalTopologyResult& created) noexcept
		{
			instanceId = created.instanceId.value_or(TerminalInstanceId{});
			sessionId = created.sessionId.value_or(TerminalSessionId{});
			windowId = created.windowId.value_or(TerminalWindowId{});
			paneId = created.paneId.value_or(TerminalPaneId{});
		}

		const std::uint64_t id;
		TerminalInstanceId instanceId;
		TerminalSessionId sessionId;
		TerminalWindowId windowId;
		TerminalPaneId paneId;
		std::wstring taskLabel{};
		bool closeOnExit{};
		bool revealOnFailure{};
		// Pin the exact instance until the lease hands parsing back on
		// workspace detach, retirement, or a failed batch attach.
		std::shared_ptr<TerminalInstance> task;
	};

private:
	friend class TerminalTabManager;
	std::shared_ptr<const TerminalTabEventCallback> eventCallback;
	class EventRoute final {
	public:
		EventRoute(TerminalInstanceId source, std::uint64_t tab) noexcept
			: instanceId(source), tabId(tab) {}
		[[nodiscard]] bool Routes(TerminalInstanceId source) const noexcept { return instanceId == source; }
		[[nodiscard]] std::uint64_t Destination() const noexcept { return tabId; }
	private:
		TerminalInstanceId instanceId;
		std::uint64_t tabId;
	};
	std::mutex eventMutex;
	std::vector<EventRoute> eventRoutes;
	bool acceptingEvents{ true };
	std::shared_ptr<CTerminalRuntimeService> runtimeService;
	TerminalSubscription runtimeSubscription;
	bool ownsRuntimeService{};
	std::vector<std::unique_ptr<Tab>> tabs;
	std::optional<std::uint64_t> activeTabId;
	std::uint64_t nextTabId{ 1 };
	std::uint64_t nextReplacementId{ 1 };
	std::size_t scrollbackLimit{ TerminalModel::kDefaultScrollbackLines };
	bool closed{};
	bool startedAnySession{};
	//! Runtime current pane seen by the previous ReconcileTopology (#403), so a
	//! selection is reported once per change rather than on every reconcile.
	TerminalPaneId lastRuntimeCurrentPane;
public:

	void SelectTask( std::uint64_t id ) noexcept
	{
		// Task tabs have no topology pane of their own. A topology wake queued
		// before this local selection must not switch back to the shell.
		activeTabId = id;
		// Keep the local selection. The next topology wake can reconcile it.
		(void)platform::foundation::CallbackBoundary::Try([&] {
			if( const auto snapshot = runtimeService->CollectionSnapshot() ) {
				lastRuntimeCurrentPane = CurrentPane(*snapshot);
			}
		});
	}

	Tab* Find( std::uint64_t id ) noexcept
	{
		const auto found = std::find_if( tabs.begin(), tabs.end(), [id](const auto& tab) { return tab->id == id; } );
		return found == tabs.end() ? nullptr : found->get();
	}

	const Tab* Find( std::uint64_t id ) const noexcept
	{
		const auto found = std::find_if( tabs.begin(), tabs.end(), [id](const auto& tab) { return tab->id == id; } );
		return found == tabs.end() ? nullptr : found->get();
	}

	[[nodiscard]] Tab* FindRestartTarget( std::uint64_t tabId, TerminalInstanceId previous ) noexcept
	{
		auto* current = Find(tabId);
		if( closed || !current || current->instanceId != previous ) return nullptr;
		return current;
	}

	void RegisterEventRoute( const TerminalInstanceId instanceId, const std::uint64_t tabId )
	{
		{
			std::lock_guard lock(eventMutex);
			if( !acceptingEvents ) return;
			eventRoutes.push_back({ instanceId, tabId });
		}
		AnnounceUndrainedOutput(instanceId);
	}

	void ReplaceEventRoute( const TerminalInstanceId oldInstanceId,
		const TerminalInstanceId newInstanceId, const std::uint64_t tabId )
	{
		{
			std::lock_guard lock(eventMutex);
			const auto old = std::remove_if(eventRoutes.begin(), eventRoutes.end(),
				[oldInstanceId](const EventRoute& route) { return route.Routes(oldInstanceId); });
			eventRoutes.erase(old, eventRoutes.end());
			if( !acceptingEvents ) return;
			eventRoutes.push_back({ newInstanceId, tabId });
		}
		AnnounceUndrainedOutput(newInstanceId);
	}

	void RemoveEventRoute( const TerminalInstanceId instanceId ) noexcept
	{
		std::lock_guard lock(eventMutex);
		const auto found = std::remove_if(eventRoutes.begin(), eventRoutes.end(),
			[instanceId](const EventRoute& route) { return route.Routes(instanceId); });
		eventRoutes.erase(found, eventRoutes.end());
	}

	void StopEvents() noexcept
	{
		std::lock_guard lock(eventMutex);
		acceptingEvents = false;
		eventRoutes.clear();
	}

	void ClearEventRoutes() noexcept
	{
		std::lock_guard lock(eventMutex);
		eventRoutes.clear();
	}

	//! Announces one fact about an instance to the owner. An instance with no
	//! route is ignored on purpose: the runtime service can be process-wide, so
	//! this manager observes instances that belong to other projections.
	void PublishTabEvent( const TerminalInstanceId instanceId, const TerminalTabEventKind kind,
		const TerminalSessionState sessionState, const std::uint32_t errorCode,
		const std::optional<TerminalJobProcessEvent>& jobProcess = std::nullopt ) noexcept
	{
		// Pin immutable callback storage. Its user-defined copy constructor
		// must never run under eventMutex or during a worker notification.
		const auto callback = eventCallback;
		if( !callback ) return;
		(void)platform::foundation::CallbackBoundary::Try([&] {
			TerminalTabEvent translated;
			{
				std::lock_guard lock(eventMutex);
				if( !acceptingEvents ) return;
				if( kind != TerminalTabEventKind::TopologyChanged ) {
					const auto found = std::find_if(eventRoutes.begin(), eventRoutes.end(), [instanceId](const EventRoute& route) {
						return route.Routes(instanceId);
					});
					if( found == eventRoutes.end() ) return;
					translated.tabId = found->Destination();
				}
			}
			translated.kind = kind;
			translated.state = sessionState;
			translated.errorCode = errorCode;
			translated.jobProcess = jobProcess;
			(*callback)(translated);
		});
	}

	//! Output availability is an edge. A session raises it when its reader
	//! queues a batch and re-arms only once that batch is drained, so a route
	//! bound after the session started - AddTab binds after CreateSession has
	//! already started the reader, and an attach rebuilds every route beneath a
	//! live session - misses an edge that will never come again, leaving the
	//! pane unpainted until something else wakes it. Read the level that edge
	//! stood for and announce it once; the owner coalesces a repeat exactly as
	//! it coalesces two real ones. Call with eventMutex unheld.
	void AnnounceUndrainedOutput( const TerminalInstanceId instanceId ) noexcept
	{
		const auto instance = runtimeService ? runtimeService->AcquireProjection(instanceId) : nullptr;
		if( instance == nullptr || !instance->HasUndrainedOutput() ) return;
		PublishTabEvent(instanceId, TerminalTabEventKind::OutputAvailable,
			instance->SessionState(), instance->LastError());
	}

	//! Closes exactly one tab's terminal. A session can hold panes of other tabs
	//! once tmux has split it or added windows to it (#403), so a tab closes
	//! its own pane; the topology drops the window and the session with their
	//! last pane. A tab without a pane (no topology) closes its instance.
	void ClosePaneOrInstance( const TerminalPaneId paneId, const TerminalSessionId sessionId,
		const TerminalInstanceId instanceId, const HarnessOperationId operationId ) noexcept
	{
		if( paneId.IsValid() ) {
			const TerminalPaneCloseRequest request{ .operationId = operationId, .paneId = paneId };
			if( runtimeService->ClosePane(request).code == TerminalRuntimeOperationCode::Succeeded ) return;
		} else if( sessionId.IsValid() ) {
			const TerminalSessionCloseRequest request{ .operationId = operationId, .sessionId = sessionId };
			if( runtimeService->CloseSession(request).code == TerminalRuntimeOperationCode::Succeeded ) return;
		}
		// The pane may already be gone (a tmux kill-pane raced the panel). The
		// instance close is idempotent and keeps the process from outliving the tab.
		runtimeService->BeginCloseInstance(instanceId, TerminalInstanceCloseReason::Explicit);
	}

	//! Topology is not an instance fact, so it has no route: every change goes
	//! to the owner, which reconciles against the snapshot (#403).
	void PublishTopologyEvent() noexcept
	{
		PublishTabEvent({}, TerminalTabEventKind::TopologyChanged, TerminalSessionState::Idle, 0);
	}

	void OnRuntimeEvent( const TerminalInstanceEvent& event ) noexcept
	{
		if( event.kind == TerminalInstanceEventKind::TopologyChanged ) {
			PublishTopologyEvent();
			return;
		}
		if( event.kind == TerminalInstanceEventKind::JobProcess ) {
			// A hint is not a session state change; keep it out of the state wake.
			if( event.jobProcess ) {
				PublishTabEvent(event.coordinate.instanceId, TerminalTabEventKind::JobProcess,
					event.sessionState, event.errorCode, event.jobProcess);
			}
			return;
		}
		PublishTabEvent(event.coordinate.instanceId,
			event.kind == TerminalInstanceEventKind::OutputAvailable
				? TerminalTabEventKind::OutputAvailable : TerminalTabEventKind::StateChanged,
			event.sessionState, event.errorCode);
	}
};

TerminalTabManager::TerminalTabManager( TerminalTabManagerDependencies dependencies, TerminalTabEventCallback eventCallback )
	: m_impl(std::make_shared<Impl>())
{
	if( eventCallback ) {
		m_impl->eventCallback = std::make_shared<const TerminalTabEventCallback>(std::move(eventCallback));
	}
	if( dependencies.runtimeService ) {
		m_impl->runtimeService = std::move(dependencies.runtimeService);
		m_impl->ownsRuntimeService = false;
	} else {
		auto boundCreateSession = std::move(dependencies.createSession);
		auto boundResolveLaunch = std::move(dependencies.resolveLaunch);
		auto boundDecorateLaunch = std::move(dependencies.decorateLaunch);
		TerminalRuntimeServiceDependencies runtimeDependencies{
			std::move(boundCreateSession), std::move(boundResolveLaunch), std::move(boundDecorateLaunch),
			{}, {}, {}, { 80, 24 } };
		m_impl->runtimeService = std::make_shared<CTerminalRuntimeService>(std::move(runtimeDependencies));
		m_impl->ownsRuntimeService = true;
	}
	m_impl->runtimeSubscription = m_impl->runtimeService->ObserveEvents(m_impl, &Impl::OnRuntimeEvent);
	if( !m_impl->runtimeSubscription ) {
		// A tab with no output or topology route could never catch up.
		m_impl->StopEvents();
		m_impl->closed = true;
	}
}

TerminalTabManager::~TerminalTabManager()
{
	Close();
}

void TerminalTabManager::ContinueTabIdsAfter( const TerminalTabManager& previous ) noexcept
{
	m_impl->nextTabId = std::max(m_impl->nextTabId, previous.m_impl->nextTabId);
}

std::optional<std::uint64_t> TerminalTabManager::Activate( TerminalSize size, std::wstring_view workingDirectory )
{
	if( m_impl->closed ) return std::nullopt;
	if( m_impl->tabs.empty() ) return AddTab(size, workingDirectory);
	if( !m_impl->activeTabId ) m_impl->activeTabId = m_impl->tabs.front()->id;
	return m_impl->activeTabId;
}

std::optional<std::uint64_t> TerminalTabManager::AddTab( TerminalSize size, std::wstring_view workingDirectory )
{
	const auto impl = m_impl;
	if( impl->closed || !impl->runtimeService || impl->nextTabId == std::numeric_limits<std::uint64_t>::max() ) return std::nullopt;
	const auto id = impl->nextTabId++;
	std::optional<TerminalTopologyResult> created;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<std::uint64_t> {
		auto tab = std::make_unique<Impl::Tab>(id);
		const auto name = std::to_string(id);
		TerminalLaunchOptions launch{ {}, {}, std::wstring(workingDirectory), size.WithMinimumCell() };
		const TerminalSessionCreateRequest request{ MakeOperationId(id), {}, name, true, std::move(launch) };
		created.emplace(impl->runtimeService->CreateSession(request));
		if( !created->instanceId || !created->instanceId->IsValid() ) return std::nullopt;
		tab->Bind(*created);
		if( auto* model = impl->runtimeService->Model(tab->instanceId) ) {
			model->SetScrollbackLimit(impl->scrollbackLimit);
			static_cast<void>(model->ConsumeScrollbackChange());
		}
		impl->tabs.emplace_back(std::move(tab));
		impl->RegisterEventRoute(*created->instanceId, id);
		// The output notification may have synchronously detached this tab.
		if( impl->closed || !impl->Find(id) ) return std::nullopt;
		impl->startedAnySession = true;
		impl->activeTabId = id;
		return id;
	}, [&]() noexcept -> std::optional<std::uint64_t> {
		// A launch can succeed before the tab or its event route is allocated.
		// Retire exactly that new process when its projection cannot commit.
		if( created && created->instanceId && created->instanceId->IsValid() ) {
			impl->RemoveEventRoute(*created->instanceId);
			if( !impl->tabs.empty() && impl->tabs.back()->id == id ) impl->tabs.pop_back();
			impl->ClosePaneOrInstance(created->paneId.value_or(TerminalPaneId{}),
				created->sessionId.value_or(TerminalSessionId{}), *created->instanceId, MakeOperationId(id));
		}
		return std::nullopt;
	});
}

std::optional<std::uint64_t> TerminalTabManager::AttachTaskTab( TerminalInstanceId instanceId,
	std::wstring_view label, bool reveal, bool closeOnExit, bool revealOnFailure )
{
	if( m_impl->closed || !m_impl->runtimeService || !instanceId || label.empty() ) return std::nullopt;
	for( const auto& existing : m_impl->tabs ) {
		if( existing->instanceId != instanceId ) continue;
		if( !existing->task ) return std::nullopt;
		if( reveal ) m_impl->SelectTask(existing->id);
		return existing->id;
	}
	if( m_impl->nextTabId == std::numeric_limits<std::uint64_t>::max() ) return std::nullopt;
	const auto instance = m_impl->runtimeService->AcquireProjection(instanceId);
	if( !instance || instance->Origin() != TerminalInstanceOrigin::Task ) return std::nullopt;
	const auto id = m_impl->nextTabId++;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<std::uint64_t> {
		auto tab = std::make_unique<Impl::Tab>(id);
		tab->instanceId = instanceId;
		tab->taskLabel = label;
		tab->closeOnExit = closeOnExit;
		tab->revealOnFailure = revealOnFailure;
		if( !instance->AttachTaskProjection() ) return std::nullopt;
		tab->task = instance;
		if( auto* model = instance->Model() ) {
			model->SetScrollbackLimit(m_impl->scrollbackLimit);
			static_cast<void>(model->ConsumeScrollbackChange());
		}
		m_impl->tabs.emplace_back(std::move(tab));
		m_impl->RegisterEventRoute(instanceId, id);
		m_impl->startedAnySession = true;
		if( reveal || !m_impl->activeTabId ) m_impl->SelectTask(id);
		// Fast exits may have happened before the route was registered.
		m_impl->PublishTabEvent(instanceId, TerminalTabEventKind::StateChanged,
			instance->SessionState(), instance->LastError());
		return id;
	}, [&]() -> std::optional<std::uint64_t> {
		m_impl->RemoveEventRoute(instanceId);
		if( !m_impl->tabs.empty() && m_impl->tabs.back()->id == id ) m_impl->tabs.pop_back();
		return std::nullopt;
	});
}

TerminalTabManager::TaskCompletionAction TerminalTabManager::TakeTaskCompletionAction(
	const TerminalTabSnapshot& snapshot ) noexcept
{
	auto* tab = m_impl->Find(snapshot.Id());
	if( !tab || !tab->task || !snapshot.TaskOutcome() ) return TaskCompletionAction::None;
	if( std::exchange(tab->closeOnExit, false) ) {
		tab->revealOnFailure = false;
		return TaskCompletionAction::Close;
	}
	return std::exchange(tab->revealOnFailure, false) && snapshot.Failed()
		? TaskCompletionAction::Reveal : TaskCompletionAction::None;
}

bool TerminalTabManager::SelectTab( std::uint64_t tabId ) noexcept
{
	if( m_impl->closed ) return false;
	const auto* tab = m_impl->Find(tabId);
	if( tab == nullptr ) return false;
	if( tab->task ) {
		m_impl->SelectTask(tabId);
		return true;
	}
	if( m_impl->runtimeService && tab->paneId.IsValid() ) {
		const TerminalPaneSelectRequest request{ .operationId = MakeOperationId(tabId), .paneId = tab->paneId };
		const auto selected = m_impl->runtimeService->SelectPane(request);
		if( selected.code != TerminalRuntimeOperationCode::Succeeded
			&& selected.code != TerminalRuntimeOperationCode::TargetMissing) return false;
		// The coalesced runtime wake may also contain a later external selection.
		// Record this local selection now so that later selection is not mistaken
		// for the last runtime pane reconciled before the local change.
		if( selected.code == TerminalRuntimeOperationCode::Succeeded ) m_impl->lastRuntimeCurrentPane = tab->paneId;
	}
	m_impl->activeTabId = tabId;
	return true;
}

bool TerminalTabManager::RestartTab( std::uint64_t tabId, TerminalSize size, std::wstring_view workingDirectory )
{
	const auto impl = m_impl;
	if( impl->closed ) return false;
	const auto* original = impl->Find(tabId);
	// A task rerun must pass through the task service's launch/observer path.
	if( original == nullptr || original->task ) return false;
	const auto oldInstance = original->instanceId;
	const auto oldSession = original->sessionId;
	const auto oldPane = original->paneId;
	const auto name = std::to_string(tabId) + "-replacement-" + std::to_string(impl->nextReplacementId++);
	TerminalLaunchOptions launch{ {}, {}, std::wstring(workingDirectory), size.WithMinimumCell() };
	const TerminalSessionCreateRequest request{ MakeOperationId(tabId), {}, name, true, std::move(launch) };
	const auto created = impl->runtimeService
		? impl->runtimeService->CreateSession(request) : TerminalTopologyResult{};
	if( !created.instanceId || !created.instanceId->IsValid() ) return false;
	// Creation can dispatch an owner callback. Never install a replacement
	// into a detached tab or into a newer restart of the same tab id.
	auto* tab = impl->FindRestartTarget(tabId, oldInstance);
	if( !tab ) {
		impl->ClosePaneOrInstance(created.paneId.value_or(TerminalPaneId{}),
			created.sessionId.value_or(TerminalSessionId{}), *created.instanceId, MakeOperationId(tabId));
		return false;
	}
	tab->Bind(created);
	if( auto* model = impl->runtimeService->Model(tab->instanceId) ) {
		model->SetScrollbackLimit(impl->scrollbackLimit);
		static_cast<void>(model->ConsumeScrollbackChange());
	}
	impl->startedAnySession = true;
	// The wake can synchronously release tab. Use no raw tab after it.
	impl->ReplaceEventRoute(oldInstance, *created.instanceId, tabId);
	if( impl->runtimeService ) {
		impl->ClosePaneOrInstance(oldPane, oldSession, oldInstance,
			MakeOperationId(tabId ^ 0x8000000000000000ULL));
	}
	return created.code == TerminalRuntimeOperationCode::Succeeded;
}

bool TerminalTabManager::DeleteTab( std::uint64_t tabId ) noexcept
{
	if( m_impl->closed ) return false;
	const auto found = std::find_if( m_impl->tabs.begin(), m_impl->tabs.end(), [tabId](const auto& tab) { return tab->id == tabId; } );
	if( found == m_impl->tabs.end() ) return false;
	m_impl->RemoveEventRoute((*found)->instanceId);
	if( (*found)->task ) {
		(*found)->task->BeginClose(TerminalInstanceCloseReason::Cancel);
	} else if( m_impl->runtimeService ) {
		m_impl->ClosePaneOrInstance((*found)->paneId, (*found)->sessionId, (*found)->instanceId,
			MakeOperationId(tabId));
	}
	const auto index = static_cast<std::size_t>(found - m_impl->tabs.begin());
	m_impl->tabs.erase(found);
	if( m_impl->activeTabId == tabId ) {
		if( m_impl->tabs.empty() ) m_impl->activeTabId.reset();
		else m_impl->activeTabId = m_impl->tabs[std::min(index, m_impl->tabs.size() - 1)]->id;
	}
	return true;
}

TerminalTabClearResult TerminalTabManager::ClearTabs( std::chrono::steady_clock::time_point deadline ) noexcept
{
	TerminalTabClearResult result;
	if( !m_impl || m_impl->closed ) {
		result.status = TerminalTabClearStatus::Unavailable;
		return result;
	}
	// The old deadline was a synchronous join budget.  UI ownership now ends at
	// the nonblocking handoff, so no reporting deadline can make this method wait.
	static_cast<void>(deadline);
	result.clearedTabCount = m_impl->tabs.size();
	m_impl->ClearEventRoutes();
	if( m_impl->runtimeService ) {
		for( const auto& tab : m_impl->tabs ) {
			if( !tab->sessionId.IsValid() ) {
				m_impl->runtimeService->BeginCloseInstance(tab->instanceId, terminal::TerminalInstanceCloseReason::Explicit);
				continue;
			}
			const TerminalSessionCloseRequest request{ .operationId = MakeOperationId(tab->id), .sessionId = tab->sessionId };
			static_cast<void>(m_impl->runtimeService->CloseSession(request));
		}
	}
	m_impl->tabs.clear();
	m_impl->activeTabId.reset();
	return result;
}

TerminalDetachedTabProjection TerminalTabManager::DetachTabs() noexcept
{
	TerminalDetachedTabProjection result;
	if( !m_impl || m_impl->closed ) return result;
	result.tabs.reserve(m_impl->tabs.size());
	for( auto& tab : m_impl->tabs ) {
		result.tabs.push_back({ tab->id, tab->instanceId, tab->sessionId, tab->windowId, tab->paneId,
			std::move(tab->taskLabel), tab->closeOnExit, tab->revealOnFailure });
	}
	result.activeTabId = m_impl->activeTabId;
	m_impl->ClearEventRoutes();
	m_impl->tabs.clear();
	m_impl->activeTabId.reset();
	return result;
}

TerminalTabProjectionAttachResult TerminalTabManager::AttachTabs(
	TerminalDetachedTabProjection projection ) noexcept
{
	using Code = TerminalTabProjectionAttachCode;
	const auto impl = m_impl;
	if( !impl || impl->closed ) return {};
	if( !impl->tabs.empty() ) return { Code::Busy, 0, ERROR_BUSY };

	// Prepare all leases, routing and the next identity before making any
	// part of the workspace visible. Uncommitted tabs release their leases.
	std::vector<std::shared_ptr<TerminalInstance>> tasks;
	bool activeTask = false;
	try {
		std::vector<std::unique_ptr<Impl::Tab>> pending;
		std::vector<Impl::EventRoute> routes;
		std::unordered_set<std::uint64_t> ids;
		pending.reserve(projection.tabs.size());
		routes.reserve(projection.tabs.size());
		ids.reserve(projection.tabs.size());
		auto next = impl->nextTabId;
		for( const auto& record : projection.tabs ) {
			if( record.tabId == 0 || !record.instanceId.IsValid() ) return { Code::InvalidState, 0, ERROR_NOT_FOUND };
			if( !ids.insert(record.tabId).second ) return { Code::InvalidState, 0, ERROR_DUP_NAME };
			if( record.tabId >= next ) {
				next = record.tabId == std::numeric_limits<std::uint64_t>::max()
					? record.tabId : record.tabId + 1;
			}
		}
		if( projection.activeTabId && !ids.contains(*projection.activeTabId) ) {
			return { Code::InvalidState, 0, ERROR_NOT_FOUND };
		}
		if( !projection.activeTabId && !projection.tabs.empty() ) {
			projection.activeTabId = projection.tabs.front().tabId;
		}
		for( auto& record : projection.tabs ) {
			const auto instance = impl->runtimeService ? impl->runtimeService->AcquireProjection(record.instanceId) : nullptr;
			if( !instance ) return { Code::TargetMissing, 0, ERROR_NOT_FOUND };
			auto tab = std::make_unique<Impl::Tab>(record.tabId);
			tab->instanceId = record.instanceId;
			tab->sessionId = record.sessionId;
			tab->windowId = record.windowId;
			tab->paneId = record.paneId;
			if( instance->Origin() == TerminalInstanceOrigin::Task || !record.taskLabel.empty() ) {
				if( record.taskLabel.empty() || record.paneId || record.sessionId || record.windowId
					|| !instance->AttachTaskProjection() ) {
					return { Code::InvalidState, 0, ERROR_INVALID_STATE };
				}
				tab->task = instance;
				tab->taskLabel = std::move(record.taskLabel);
				tab->closeOnExit = record.closeOnExit;
				tab->revealOnFailure = record.revealOnFailure;
				if( projection.activeTabId == record.tabId ) activeTask = true;
				tasks.push_back(instance);
			}
			routes.push_back({ tab->instanceId, tab->id });
			pending.push_back(std::move(tab));
		}
		std::lock_guard lock(impl->eventMutex);
		if( !impl->acceptingEvents ) return {};
		impl->tabs.swap(pending);
		impl->eventRoutes.swap(routes);
		impl->nextTabId = next;
		impl->activeTabId = projection.activeTabId;
		if( !impl->tabs.empty() ) impl->startedAnySession = true;
	} catch( const std::bad_alloc& ) {
		return { Code::InvalidState, 0, ERROR_NOT_ENOUGH_MEMORY };
	} catch( const std::length_error& ) {
		return { Code::InvalidState, 0, ERROR_NOT_ENOUGH_MEMORY };
	} catch( const std::system_error& ) {
		return { Code::InvalidState, 0, ERROR_INVALID_STATE };
	}

	// Reentrant notifications can replace the whole projection. Iterate the
	// committed identities and pinned tasks instead of live tab iterators.
	if( activeTask && projection.activeTabId ) impl->SelectTask(*projection.activeTabId);
	for( const auto& record : projection.tabs ) impl->AnnounceUndrainedOutput(record.instanceId);
	for( const auto& task : tasks ) {
		impl->PublishTabEvent(task->Id(), TerminalTabEventKind::StateChanged, task->SessionState(), task->LastError());
	}
	return { Code::Succeeded, projection.tabs.size(), 0 };
}

TerminalTabTopologyReconcileResult TerminalTabManager::ReconcileTopology()
{
	TerminalTabTopologyReconcileResult result;
	if( !m_impl || m_impl->closed || !m_impl->runtimeService ) return result;
	// Partial progress stays consistent: every adopted tab is fully routed
	// before the next one starts, and a removed tab never comes back.
	(void)platform::foundation::CallbackBoundary::Try([&] {
		const auto snapshot = m_impl->runtimeService->CollectionSnapshot();
		if( !snapshot ) return;

		// A pane that left the topology was closed by whoever removed it, so the
		// tab goes without another close request.
		for( std::size_t index = 0; index < m_impl->tabs.size(); ) {
			const auto& tab = *m_impl->tabs[index];
			if( !tab.paneId.IsValid() || FindPaneSnapshot(*snapshot, tab.paneId) != nullptr ) {
				++index;
				continue;
			}
			const auto tabId = tab.id;
			m_impl->RemoveEventRoute(tab.instanceId);
			m_impl->tabs.erase(m_impl->tabs.begin() + static_cast<std::ptrdiff_t>(index));
			if( m_impl->activeTabId == tabId ) {
				if( m_impl->tabs.empty() ) m_impl->activeTabId.reset();
				else m_impl->activeTabId = m_impl->tabs[(std::min)(index, m_impl->tabs.size() - 1)]->id;
			}
			result.removed.push_back(tabId);
		}

		const auto tabForPane = [this]( const TerminalPaneId paneId ) -> std::optional<std::uint64_t> {
			const auto& tabs = m_impl->tabs;
			const auto found = std::ranges::find_if(tabs, [paneId](const auto& tab) { return tab->paneId == paneId; });
			return found == tabs.end() ? std::nullopt : std::optional((*found)->id);
		};
		const auto projectsSession = [this]( const TerminalSessionId sessionId ) {
			return std::any_of(m_impl->tabs.begin(), m_impl->tabs.end(),
				[sessionId]( const auto& tab ) { return tab->sessionId == sessionId; });
		};
		for( const auto& session : snapshot->Sessions() ) {
			if( !projectsSession(session.Id()) ) continue;
			for( const auto windowId : session.Order() ) {
				const auto window = std::find_if(session.Windows().begin(), session.Windows().end(),
					[windowId]( const auto& item ) { return item.Id() == windowId; });
				if( window == session.Windows().end() ) continue;
				std::vector<TerminalPaneId> leaves;
				CollectLeaves(window->Root(), leaves);
				for( const auto paneId : leaves ) {
					if( tabForPane(paneId) ) continue;
					const auto* pane = FindPaneSnapshot(*snapshot, paneId);
					// A pane whose instance is still being created is adopted on the
					// event that follows its creation.
					if( pane == nullptr || m_impl->runtimeService->Instance(pane->instanceId) == nullptr ) continue;
					if( m_impl->nextTabId == std::numeric_limits<std::uint64_t>::max() ) return;
					TerminalTabAdoption adoption;
					TerminalPaneId neighbor;
					TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
					if( FindSplitNeighbor(window->Root(), paneId, neighbor, orientation) ) {
						adoption.splitOf = tabForPane(neighbor);
						adoption.orientation = orientation;
					}
					if( !adoption.splitOf ) {
						for( const auto sibling : leaves ) {
							if( sibling == paneId ) continue;
							if( const auto siblingTab = tabForPane(sibling) ) {
								adoption.splitOf = siblingTab;
								break;
							}
						}
					}
					auto tab = std::make_unique<Impl::Tab>(m_impl->nextTabId++);
					tab->instanceId = pane->instanceId;
					tab->sessionId = session.Id();
					tab->windowId = window->Id();
					tab->paneId = paneId;
					if( auto* model = m_impl->runtimeService->Model(tab->instanceId) ) {
						model->SetScrollbackLimit(m_impl->scrollbackLimit);
						static_cast<void>(model->ConsumeScrollbackChange());
					}
					adoption.tabId = tab->id;
					m_impl->tabs.emplace_back(std::move(tab));
					m_impl->startedAnySession = true;
					m_impl->RegisterEventRoute(pane->instanceId, adoption.tabId);
					if( !m_impl->activeTabId ) m_impl->activeTabId = adoption.tabId;
					result.adopted.push_back(adoption);
				}
			}
		}

		const auto current = CurrentPane(*snapshot);
		if( current.IsValid() && current != m_impl->lastRuntimeCurrentPane ) {
			m_impl->lastRuntimeCurrentPane = current;
			const auto currentTab = tabForPane(current);
			if( currentTab && currentTab != m_impl->activeTabId ) result.selected = currentTab;
		}
	});
	return result;
}

void TerminalTabManager::Resize( TerminalSize rawSize )
{
	if( m_impl->closed ) return;
	const auto size = rawSize.WithMinimumCell();
	for( auto& tab : m_impl->tabs ) {
		if( auto* instance = m_impl->runtimeService->Instance(tab->instanceId) ) {
			static_cast<void>(instance->Resize(size));
		}
	}
}

bool TerminalTabManager::ResizeTab( std::uint64_t tabId, TerminalSize rawSize )
{
	if( m_impl->closed ) return false;
	auto* tab = m_impl->Find(tabId);
	if( tab == nullptr ) return false;
	const auto size = rawSize.WithMinimumCell();
	auto* instance = m_impl->runtimeService->Instance(tab->instanceId);
	return instance != nullptr && instance->Resize(size).succeeded;
}

std::vector<TerminalTabScrollbackChange> TerminalTabManager::SetScrollbackLimit( std::size_t lines )
{
	std::vector<TerminalTabScrollbackChange> changes;
	if( m_impl->closed ) return changes;
	m_impl->scrollbackLimit = std::min(lines, TerminalModel::kMaxScrollbackLines);
	changes.reserve(m_impl->tabs.size());
	for( auto& tab : m_impl->tabs ) {
		if( auto* model = m_impl->runtimeService->Model(tab->instanceId) ) {
			model->SetScrollbackLimit(m_impl->scrollbackLimit);
			auto change = model->ConsumeScrollbackChange();
			if( !change.Steps().empty() ) changes.emplace_back(tab->id, std::move(change));
		}
	}
	return changes;
}

std::size_t TerminalTabManager::ScrollbackLimit() const noexcept
{
	return m_impl && !m_impl->closed ? m_impl->scrollbackLimit : 0;
}

void TerminalTabManager::Close() noexcept
{
	if( !m_impl || m_impl->closed ) return;
	m_impl->StopEvents();
	m_impl->runtimeSubscription.Reset();
	if( m_impl->ownsRuntimeService ) {
		const auto deadline = std::chrono::steady_clock::now()
			+ CTerminalSession::kGracefulCloseTimeout + CTerminalSession::kForcedCloseTimeout;
		static_cast<void>(ClearTabs(deadline));
		if( m_impl->runtimeService ) m_impl->runtimeService->BeginClose();
	} else {
		// The shared runtime outlives this projection. Destroy only the tab
		// projection and subscription; logical sessions/instances remain live.
		m_impl->tabs.clear();
		m_impl->activeTabId.reset();
	}
	m_impl->closed = true;
	m_impl->tabs.clear();
	m_impl->activeTabId.reset();
}

TerminalDrainResult TerminalTabManager::DrainOutput( std::uint64_t tabId )
{
	const auto impl = m_impl;
	if( impl->closed ) return {};
	const auto* tab = impl->Find(tabId);
	if( tab == nullptr || !impl->runtimeService ) return {};
	// Draining may reenter the UI. Capture identity and policy before any
	// callback can remove the tab or replace this manager.
	const auto instanceId = tab->instanceId;
	const bool task = static_cast<bool>(tab->task);
	const bool active = impl->activeTabId == tabId;
	auto drained = impl->runtimeService->DrainOutput(instanceId);
	// The session clears callbacks on completion. A final queue larger than
	// one frame still needs a wake for each remaining bounded publication.
	if( task && drained.BytesDrained() != 0 ) impl->AnnounceUndrainedOutput(instanceId);
	return { true, active, std::move(drained) };
}

TerminalQueueInputResult TerminalTabManager::QueueActiveInput( std::span<const std::uint8_t> bytes )
{
	if( m_impl->closed || !m_impl->activeTabId ) return TerminalQueueInputResult::NotRunning;
	return QueueInput(*m_impl->activeTabId, bytes);
}

TerminalQueueInputResult TerminalTabManager::QueueInput( std::uint64_t tabId, std::span<const std::uint8_t> bytes,
	TerminalInputSource source )
{
	if( m_impl->closed ) return TerminalQueueInputResult::NotRunning;
	auto* tab = m_impl->Find(tabId);
	if( !tab || !m_impl->runtimeService ) return TerminalQueueInputResult::NotRunning;
	auto* instance = m_impl->runtimeService->Instance(tab->instanceId);
	return instance ? instance->QueueInput(bytes, source)
		: TerminalQueueInputResult::NotRunning;
}

TerminalQueueInputResult TerminalTabManager::FlushPendingProtocolInput( std::uint64_t tabId )
{
	if( m_impl->closed ) return TerminalQueueInputResult::NotRunning;
	auto* tab = m_impl->Find(tabId);
	if( !tab || !m_impl->runtimeService ) return TerminalQueueInputResult::NotRunning;
	auto* instance = m_impl->runtimeService->Instance(tab->instanceId);
	return instance ? instance->FlushPendingProtocolInput()
		: TerminalQueueInputResult::NotRunning;
}

void TerminalTabManager::RecordViewportDiagnostic(
	std::uint64_t tabId,
	const TerminalViewportDiagnosticSnapshot& snapshot ) noexcept
{
	if( m_impl->closed ) return;
	auto* tab = m_impl->Find(tabId);
	if( tab && m_impl->runtimeService ) {
		if( auto* instance = m_impl->runtimeService->Instance(tab->instanceId) ) {
			instance->RecordViewportDiagnostic(snapshot);
		}
	}
}

bool TerminalTabManager::HasPendingProtocolInput( std::uint64_t tabId ) const noexcept
{
	if( m_impl->closed ) return false;
	const auto* tab = m_impl->Find(tabId);
	const auto* instance = tab && m_impl->runtimeService
		? m_impl->runtimeService->Instance(tab->instanceId) : nullptr;
	return instance != nullptr && instance->HasPendingProtocolInput();
}

const TerminalModel* TerminalTabManager::Model( std::uint64_t tabId ) const noexcept
{
	if( m_impl->closed ) return nullptr;
	const auto* tab = m_impl->Find(tabId);
	return tab && m_impl->runtimeService ? m_impl->runtimeService->Model(tab->instanceId) : nullptr;
}

TerminalModel* TerminalTabManager::Model( std::uint64_t tabId ) noexcept
{
	return const_cast<TerminalModel*>(std::as_const(*this).Model(tabId));
}

const TerminalModel* TerminalTabManager::ActiveModel() const noexcept
{
	if( m_impl->closed || !m_impl->activeTabId ) return nullptr;
	const auto* tab = m_impl->Find(*m_impl->activeTabId);
	return tab && m_impl->runtimeService ? m_impl->runtimeService->Model(tab->instanceId) : nullptr;
}

TerminalModel* TerminalTabManager::ActiveModel() noexcept
{
	return const_cast<TerminalModel*>(std::as_const(*this).ActiveModel());
}

std::shared_ptr<TerminalInstance> TerminalTabManager::AcquireProjection( std::uint64_t tabId ) noexcept
{
	if( m_impl->closed ) return nullptr;
	const auto* tab = m_impl->Find(tabId);
	return tab && m_impl->runtimeService ? m_impl->runtimeService->AcquireProjection(tab->instanceId) : nullptr;
}

std::optional<std::uint64_t> TerminalTabManager::ActiveTabId() const noexcept
{
	return m_impl->closed ? std::nullopt : m_impl->activeTabId;
}

std::vector<TerminalTabSnapshot> TerminalTabManager::Snapshot() const
{
	std::vector<TerminalTabSnapshot> result;
	if( m_impl->closed ) return result;
	result.reserve(m_impl->tabs.size());
	for( const auto& tab : m_impl->tabs ) {
		const auto* instance = m_impl->runtimeService
			? m_impl->runtimeService->Instance(tab->instanceId) : nullptr;
		if( !instance ) continue;
		result.emplace_back(tab->id, instance->Snapshot(), m_impl->activeTabId == tab->id,
			tab->taskLabel, static_cast<bool>(tab->task));
	}
	return result;
}

bool IsTerminalAtFirstPrompt( const TerminalTabSnapshot& tab, std::wstring_view workingDirectory ) noexcept
{
	if( !tab.TaskLabel().empty() || tab.State() != TerminalSessionState::Running || tab.InteractiveInputAccepted() ) return false;
	const auto trim = []( std::wstring_view path ) noexcept {
		while( path.size() > 1 && (path.back() == L'\\' || path.back() == L'/') ) path.remove_suffix(1);
		return path;
	};
	const auto left = trim(tab.InitialWorkingDirectory());
	const auto right = trim(workingDirectory);
	if( left.empty() || right.empty() ) return false;
	constexpr auto kMaximumLength = static_cast<std::size_t>((std::numeric_limits<int>::max)());
	if( left.size() > kMaximumLength || right.size() > kMaximumLength ) return false;
	return ::CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
		right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

std::vector<TerminalTabProjectionRecord> TerminalTabManager::ProjectionSnapshot() const
{
	std::vector<TerminalTabProjectionRecord> result;
	if( m_impl->closed ) return result;
	result.reserve(m_impl->tabs.size());
	std::ranges::transform(m_impl->tabs, std::back_inserter(result), [](const auto& tab) {
		return TerminalTabProjectionRecord{ tab->id, tab->instanceId, tab->sessionId,
			tab->windowId, tab->paneId, tab->taskLabel, tab->closeOnExit, tab->revealOnFailure };
	});
	return result;
}

std::optional<TerminalBackendJobProcesses> TerminalTabManager::ObserveJobProcesses( std::uint64_t tabId ) const noexcept
{
	if( m_impl->closed || !m_impl->runtimeService ) return std::nullopt;
	const auto found = std::find_if(m_impl->tabs.begin(), m_impl->tabs.end(), [tabId](const auto& tab) { return tab->id == tabId; });
	if( found == m_impl->tabs.end() ) return std::nullopt;
	const auto* instance = std::as_const(*m_impl->runtimeService).Instance((*found)->instanceId);
	return instance ? instance->ObserveJobProcesses() : std::nullopt;
}

std::size_t TerminalTabManager::TabCount() const noexcept
{
	return m_impl->closed ? 0 : m_impl->tabs.size();
}

bool TerminalTabManager::HasStartedAnySession() const noexcept
{
	return m_impl->startedAnySession;
}

} // namespace terminal
