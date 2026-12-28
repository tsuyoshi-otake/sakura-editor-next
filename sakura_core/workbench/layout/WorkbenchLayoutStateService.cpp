/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/layout/WorkbenchLayoutStateService.h"

#include "workbench/layout/WorkbenchContributionRegistry.h"
#include "workbench/layout/WorkbenchIds.h"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace workbench::layout {
namespace {

void AppendField(std::string& output, std::string_view field)
{
	output.append(std::to_string(field.size()));
	output.push_back(':');
	output.append(field);
}

void AppendUnsigned(std::string& output, std::uint64_t value)
{
	AppendField(output, std::to_string(value));
}

void AppendOperation(std::string& output, const WorkbenchLayoutOperationMetadata& operation)
{
	AppendField(output, operation.expectedRevision ? "expected" : "any");
	if (operation.expectedRevision) AppendUnsigned(output, *operation.expectedRevision);
}

[[nodiscard]] EWorkbenchViewContainerLocation ToStateLocation(EViewContainerLocation value) noexcept
{
	switch (value) {
	case EViewContainerLocation::Sidebar: return EWorkbenchViewContainerLocation::SideBar;
	case EViewContainerLocation::Panel: return EWorkbenchViewContainerLocation::Panel;
	case EViewContainerLocation::AuxiliaryBar: return EWorkbenchViewContainerLocation::AuxiliaryBar;
	}
	return EWorkbenchViewContainerLocation::SideBar;
}

[[nodiscard]] EViewContainerLocation ToContributionLocation(
	EWorkbenchViewContainerLocation value) noexcept
{
	switch (value) {
	case EWorkbenchViewContainerLocation::SideBar: return EViewContainerLocation::Sidebar;
	case EWorkbenchViewContainerLocation::Panel: return EViewContainerLocation::Panel;
	case EWorkbenchViewContainerLocation::AuxiliaryBar: return EViewContainerLocation::AuxiliaryBar;
	}
	return static_cast<EViewContainerLocation>(255);
}

[[nodiscard]] EWorkbenchPartPosition DefaultPartPosition(std::string_view id) noexcept
{
	if (id == ids::part::Titlebar) return EWorkbenchPartPosition::Top;
	if (id == ids::part::Activitybar || id == ids::part::Sidebar) return EWorkbenchPartPosition::Left;
	if (id == ids::part::Panel || id == ids::part::Statusbar) return EWorkbenchPartPosition::Bottom;
	if (id == ids::part::Auxiliarybar) return EWorkbenchPartPosition::Right;
	return EWorkbenchPartPosition::Center;
}

[[nodiscard]] bool DefaultPartVisibility(std::string_view id) noexcept
{
	// Match VS Code's fresh-workspace visibility: the primary side bar is shown,
	// while the bottom panel and secondary side bar open only on demand. Extension
	// parts remain visible by default unless their owner contributes another policy.
	return id != ids::part::Panel && id != ids::part::Auxiliarybar;
}

[[nodiscard]] bool IsValidFocus(const WorkbenchFocusState& focus) noexcept
{
	return (!focus.PartId() || WorkbenchContributionRegistry::IsValidStableId(*focus.PartId()))
		&& (!focus.ContainerId() || WorkbenchContributionRegistry::IsValidStableId(*focus.ContainerId()))
		&& (!focus.ViewId() || WorkbenchContributionRegistry::IsValidStableId(*focus.ViewId()));
}

[[nodiscard]] bool IsValidLocation(EWorkbenchViewContainerLocation value) noexcept
{
	return value == EWorkbenchViewContainerLocation::SideBar || value == EWorkbenchViewContainerLocation::Panel
		|| value == EWorkbenchViewContainerLocation::AuxiliaryBar;
}

constexpr std::array<EWorkbenchViewContainerLocation, 3> kWorkbenchContainerLocations{
	EWorkbenchViewContainerLocation::SideBar,
	EWorkbenchViewContainerLocation::Panel,
	EWorkbenchViewContainerLocation::AuxiliaryBar,
};

[[nodiscard]] std::optional<std::string> FirstVisibleContainer(
	const std::map<std::string, WorkbenchViewContainerState>& containers,
	EWorkbenchViewContainerLocation location)
{
	std::optional<std::pair<std::int32_t, std::string>> first;
	for (const auto& [containerId, container] : containers) {
		if (!container.Visible() || container.Location() != location) continue;
		const auto candidate = std::pair{ container.Order(), containerId };
		if (!first || candidate < *first) first = candidate;
	}
	return first ? std::optional<std::string>{ std::move(first->second) } : std::nullopt;
}

[[nodiscard]] EWorkbenchLayoutOperationReason ValidateLiveFocus(
	const WorkbenchFocusState& focus,
	const std::map<std::string, WorkbenchPartState>& parts,
	const std::map<std::string, WorkbenchViewContainerState>& containers,
	const std::map<std::string, WorkbenchViewState>& views,
	const WorkbenchActiveContainerState& activeContainers)
{
	const WorkbenchPartState* explicitPart = nullptr;
	if (focus.PartId()) {
		const auto found = parts.find(*focus.PartId());
		if (found == parts.end()) return EWorkbenchLayoutOperationReason::UnknownPart;
		explicitPart = &found->second;
		if (!explicitPart->Visible()) return EWorkbenchLayoutOperationReason::TargetNotVisible;
	}

	const WorkbenchViewContainerState* resolvedContainer = nullptr;
	if (focus.ContainerId()) {
		const auto found = containers.find(*focus.ContainerId());
		if (found == containers.end()) return EWorkbenchLayoutOperationReason::UnknownContainer;
		resolvedContainer = &found->second;
	}

	const WorkbenchViewState* resolvedView = nullptr;
	if (focus.ViewId()) {
		const auto found = views.find(*focus.ViewId());
		if (found == views.end()) return EWorkbenchLayoutOperationReason::UnknownView;
		resolvedView = &found->second;
		const auto parent = containers.find(resolvedView->ContainerId());
		if (parent == containers.end()) return EWorkbenchLayoutOperationReason::UnknownContainer;
		if (resolvedContainer && resolvedContainer->ContainerId() != resolvedView->ContainerId())
			return EWorkbenchLayoutOperationReason::InconsistentHierarchy;
		resolvedContainer = &parent->second;
		if (!resolvedView->Visible()) return EWorkbenchLayoutOperationReason::TargetNotVisible;
	}

	if (resolvedContainer) {
		if (!resolvedContainer->Visible()) return EWorkbenchLayoutOperationReason::TargetNotVisible;
		const auto requiredPartId = ContainerPartId(resolvedContainer->Location());
		if (explicitPart && explicitPart->PartId() != requiredPartId)
			return EWorkbenchLayoutOperationReason::InconsistentHierarchy;
		const auto parentPart = parts.find(std::string(requiredPartId));
		if (parentPart == parts.end()) return EWorkbenchLayoutOperationReason::UnknownPart;
		if (!parentPart->second.Visible()) return EWorkbenchLayoutOperationReason::TargetNotVisible;
		const auto& active = activeContainers.At(resolvedContainer->Location());
		if (!active || *active != resolvedContainer->ContainerId())
			return EWorkbenchLayoutOperationReason::TargetNotActive;
	}
	if (resolvedView && (!resolvedContainer->ActiveViewId()
		|| *resolvedContainer->ActiveViewId() != resolvedView->ViewId())) {
		return EWorkbenchLayoutOperationReason::TargetNotActive;
	}
	return EWorkbenchLayoutOperationReason::None;
}

[[nodiscard]] WorkbenchFocusState FallbackFocus(
	const std::map<std::string, WorkbenchPartState>& parts,
	const std::map<std::string, WorkbenchViewContainerState>& containers,
	const std::map<std::string, WorkbenchViewState>& views,
	const WorkbenchActiveContainerState& activeContainers)
{
	const auto editor = parts.find(std::string(ids::part::Editor));
	if (editor != parts.end() && editor->second.Visible())
		return WorkbenchFocusState{ editor->first };

	for (const auto location : kWorkbenchContainerLocations) {
		const auto& activeId = activeContainers.At(location);
		if (!activeId) continue;
		const auto container = containers.find(*activeId);
		if (container == containers.end() || !container->second.Visible()
			|| container->second.Location() != location) continue;
		const auto partId = std::string(ContainerPartId(location));
		const auto part = parts.find(partId);
		if (part == parts.end() || !part->second.Visible()) continue;
		std::optional<std::string> activeView;
		if (container->second.ActiveViewId()) {
			const auto view = views.find(*container->second.ActiveViewId());
			if (view != views.end() && view->second.Visible()
				&& view->second.ContainerId() == container->first) {
				activeView = view->first;
			}
		}
		return { partId, container->first, std::move(activeView) };
	}
	for (const auto& [partId, part] : parts)
		if (part.Visible()) return WorkbenchFocusState{ partId };
	return {};
}

[[nodiscard]] bool IsValidPartPosition(EWorkbenchPartPosition value) noexcept
{
	return value == EWorkbenchPartPosition::Top || value == EWorkbenchPartPosition::Left
		|| value == EWorkbenchPartPosition::Center || value == EWorkbenchPartPosition::Right
		|| value == EWorkbenchPartPosition::Bottom;
}

[[nodiscard]] bool IsValidPanelAlignment(EWorkbenchPanelAlignment value) noexcept
{
	return value == EWorkbenchPanelAlignment::Left || value == EWorkbenchPanelAlignment::Center
		|| value == EWorkbenchPanelAlignment::Right || value == EWorkbenchPanelAlignment::Justify;
}

} // namespace

struct WorkbenchLayoutStateService::ContributionIndex {
private:
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	struct Part { bool supportsVisibility = false; EWorkbenchPartPosition position = EWorkbenchPartPosition::Center; };
	struct Container { EWorkbenchViewContainerLocation location = EWorkbenchViewContainerLocation::SideBar; std::int32_t order = 0; bool hideIfEmpty = false; SupportedViewContainerLocations supportedLocations; };
	struct View { std::string defaultContainerId; std::int32_t order = 0; bool canToggleVisibility = false; bool canMove = false; };
	std::map<std::string, Part> parts;
	std::map<std::string, Container> containers;
	std::map<std::string, View> views;
};

// All state that changes atomically with a revision. Contribution descriptors
// are immutable and can be shared until a successful Reconcile replaces them.
class WorkbenchLayoutStateService::Model final {
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	std::uint64_t revision = 0;
	std::shared_ptr<const ContributionIndex> contributionIndex;
	std::map<std::string, WorkbenchPartState> parts;
	std::map<std::string, WorkbenchViewContainerState> containers;
	std::map<std::string, WorkbenchViewState> views;
	//! Structurally valid memento entries for contributions not registered yet.
	//! They are intentionally separate from live state so regular APIs continue
	//! to reject unknown IDs and disposed entries can never be resurrected.
	std::map<std::string, WorkbenchPartState> deferredParts;
	std::map<std::string, WorkbenchViewContainerState> deferredContainers;
	std::map<std::string, WorkbenchViewState> deferredViews;
	//! A registered View may be persisted inside a container whose contribution
	//! is not registered yet. Keep rendering it at its live/default placement
	//! while preserving the unknown target exclusively for the memento.
	std::map<std::string, WorkbenchViewState> deferredViewPlacements;
	//! A persisted active/focus target may be valid but unavailable until an
	//! extension registers it.  It must not become live focus prematurely.
	std::map<std::string, std::string> deferredActiveViews;
	std::optional<WorkbenchFocusState> deferredFocus;
	//! Deterministic per-container fallback index: (order, stable view ID).
	std::map<std::string, std::set<std::pair<std::int32_t, std::string>>> viewsByContainer;
	//! One live active ViewContainer per physical location. Unknown persisted
	//! targets stay in the separate deferred state until their contribution exists.
	WorkbenchActiveContainerState activeContainers;
	WorkbenchActiveContainerState deferredActiveContainers;
	EWorkbenchPanelAlignment panelAlignment = EWorkbenchPanelAlignment::Center;
	WorkbenchFocusState focus;

public:
	explicit Model(std::shared_ptr<const ContributionIndex> index) : contributionIndex(std::move(index)) {}
};

class WorkbenchLayoutStateService::Publication final {
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	friend class PendingReplay;

	struct CompletedOperation {
		CompletedOperation(std::string key, const WorkbenchLayoutOperationResult& completed)
			: fingerprint(std::move(key)), result(completed) {}
		const std::string fingerprint;
		const WorkbenchLayoutOperationResult result;
	};

	std::mutex mutex;
	const std::size_t limit;
	std::map<std::string, CompletedOperation> completedOperations;
	std::deque<std::string> completedOperationOrder;

public:
	explicit Publication(std::size_t maximum)
		: limit(std::clamp<std::size_t>(maximum, 1, kMaxWorkbenchLayoutCompletedOperations)) {}
};

// Under the publication lock there is at most one provisional entry. Keep the
// oldest one until notification admission succeeds. This avoids copying up to
// 256 historical snapshots for each transaction.
class WorkbenchLayoutStateService::PendingReplay final {
	Publication& m_history;
	using Records = decltype(Publication::completedOperations);
	Records::iterator m_record;
	bool m_queued = false;

public:
	explicit PendingReplay(Publication& history) noexcept
		: m_history(history), m_record(history.completedOperations.end()) {}
	PendingReplay(const PendingReplay&) = delete;
	PendingReplay& operator=(const PendingReplay&) = delete;

	void Stage(const std::string& id, std::string fingerprint, const WorkbenchLayoutOperationResult& result)
	{
		const auto [record, inserted] = m_history.completedOperations.try_emplace(id, std::move(fingerprint), result);
		if (!inserted) throw std::logic_error("duplicate layout replay");
		m_record = record;
		m_history.completedOperationOrder.push_back(id);
		m_queued = true;
	}

	void Commit() noexcept
	{
		auto& order = m_history.completedOperationOrder;
		if (order.size() > m_history.limit) {
			m_history.completedOperations.erase(order.front());
			order.pop_front();
		}
		m_record = m_history.completedOperations.end();
		m_queued = false;
	}

	~PendingReplay()
	{
		if (m_queued) m_history.completedOperationOrder.pop_back();
		if (m_record != m_history.completedOperations.end()) m_history.completedOperations.erase(m_record);
	}
};

namespace {

[[nodiscard]] std::string FingerprintPrefix(std::string_view operation, const WorkbenchLayoutOperationMetadata& metadata)
{
	std::string result;
	AppendField(result, operation);
	AppendOperation(result, metadata);
	return result;
}

void AppendTransactionChange(std::string& output, const WorkbenchLayoutTransactionChange& change)
{
	AppendUnsigned(output, change.index());
	std::visit([&output](const auto& value) {
		using TValue = std::decay_t<decltype(value)>;
		if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetPartVisibilityChange>) {
			AppendField(output, value.partId);
			AppendField(output, value.visible ? "1" : "0");
		} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutRevealContainerChange>
			|| std::is_same_v<TValue, WorkbenchLayoutActivateContainerChange>) {
			AppendField(output, value.containerId);
		} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutRevealViewChange>
			|| std::is_same_v<TValue, WorkbenchLayoutActivateViewChange>) {
			AppendField(output, value.viewId);
		} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetViewVisibilityChange>) {
			AppendField(output, value.viewId);
			AppendField(output, value.visible ? "1" : "0");
		} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutMoveContainerChange>) {
			AppendField(output, value.containerId);
			AppendUnsigned(output, static_cast<std::uint8_t>(value.location));
			AppendField(output, std::to_string(value.order));
		} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetFocusChange>) {
			AppendField(output, value.focus.PartId().value_or(""));
			AppendField(output, value.focus.ContainerId().value_or(""));
			AppendField(output, value.focus.ViewId().value_or(""));
		}
	}, change);
}

} // namespace

std::unique_ptr<WorkbenchLayoutStateService::ContributionIndex> WorkbenchLayoutStateService::MakeContributionIndex(
	const WorkbenchContributionSnapshot& contributions)
{
	if (!WorkbenchContributionRegistry::IsValidContributionSnapshot(contributions))
		throw std::invalid_argument("invalid workbench contribution snapshot");
	auto index = std::make_unique<ContributionIndex>();
	for (const auto& registered : contributions.Parts()) index->parts.emplace(registered.Descriptor().Id(),
		ContributionIndex::Part{ .supportsVisibility = registered.Descriptor().SupportsVisibility(),
			.position = DefaultPartPosition(registered.Descriptor().Id()) });
	for (const auto& registered : contributions.ViewContainers()) index->containers.emplace(registered.Descriptor().id,
		ContributionIndex::Container{ .location = ToStateLocation(registered.Descriptor().location),
			.order = registered.Descriptor().order, .hideIfEmpty = registered.Descriptor().hideIfEmpty,
			.supportedLocations = registered.Descriptor().supportedLocations });
	for (const auto& registered : contributions.Views()) index->views.emplace(registered.Descriptor().id,
		ContributionIndex::View{ .defaultContainerId = registered.Descriptor().containerId,
			.order = registered.Descriptor().order, .canToggleVisibility = registered.Descriptor().canToggleVisibility,
			.canMove = registered.Descriptor().canMove });
	return index;
}

WorkbenchLayoutStateService::WorkbenchLayoutStateService(const WorkbenchContributionSnapshot& contributions)
	: WorkbenchLayoutStateService(contributions, Session{}) {}

WorkbenchLayoutStateService::WorkbenchLayoutStateService(const WorkbenchContributionSnapshot& contributions,
	Session session)
	: m_generation(session.generation == 0 ? 1 : session.generation)
	, m_publication(std::make_unique<Publication>(session.maxCompletedOperations))
	, m_model(std::make_unique<Model>(MakeContributionIndex(contributions)))
{
	for (const auto& [id, descriptor] : m_model->contributionIndex->parts) {
		m_model->parts.emplace(id, WorkbenchPartState{ id,
			DefaultPartVisibility(id),
			descriptor.position });
	}
	for (const auto& [id, descriptor] : m_model->contributionIndex->containers) {
		m_model->containers.emplace(id, WorkbenchViewContainerState{ id, descriptor.location,
			descriptor.order, !descriptor.hideIfEmpty });
	}
	for (const auto& [id, descriptor] : m_model->contributionIndex->views) {
		m_model->views.emplace(id, WorkbenchViewState{ id, descriptor.defaultContainerId,
			descriptor.order, true });
		m_model->viewsByContainer[descriptor.defaultContainerId].emplace(descriptor.order, id);
	}
	for (auto& [containerId, container] : m_model->containers) {
		if (const auto found = m_model->viewsByContainer.find(containerId); found != m_model->viewsByContainer.end()) {
			if (m_model->contributionIndex->containers.at(containerId).hideIfEmpty && !found->second.empty()) container.visible = true;
			if (!found->second.empty()) container.activeViewId = found->second.begin()->second;
		}
	}
	for (const auto location : kWorkbenchContainerLocations) {
		std::optional<std::pair<std::int32_t, std::string>> first;
		for (const auto& [containerId, container] : m_model->containers) {
			if (!container.visible || container.location != location) continue;
			const auto candidate = std::pair{ container.order, containerId };
			if (!first || candidate < *first) first = candidate;
		}
		if (first) m_model->activeContainers.Slot(location) = std::move(first->second);
	}
}

WorkbenchLayoutStateService::~WorkbenchLayoutStateService() = default;

WorkbenchLayoutStateSnapshot WorkbenchLayoutStateService::SnapshotOf(const Model& state) const
{
	WorkbenchLayoutStateSnapshot snapshot(m_generation, state.revision);
	snapshot.Selections() = state.activeContainers;
	snapshot.SetPanelAlignment(state.panelAlignment);
	snapshot.SetFocus(state.focus);
	snapshot.EditParts().reserve(state.parts.size() + state.deferredParts.size());
	snapshot.EditContainers().reserve(state.containers.size() + state.deferredContainers.size());
	snapshot.EditViews().reserve(state.views.size() + state.deferredViews.size());
	for (const auto& [id, value] : state.parts) { (void)id; snapshot.EditParts().push_back(value); }
	for (const auto& [id, value] : state.containers) { (void)id; snapshot.EditContainers().push_back(value); }
	for (const auto& [id, value] : state.views) { (void)id; snapshot.EditViews().push_back(value); }
	for (const auto& [id, value] : state.deferredParts) { (void)id; snapshot.EditParts().push_back(value); }
	for (const auto& [id, value] : state.deferredContainers) { (void)id; snapshot.EditContainers().push_back(value); }
	for (const auto& [id, value] : state.deferredViews) { (void)id; snapshot.EditViews().push_back(value); }
	return snapshot;
}

WorkbenchLayoutStateSnapshot WorkbenchLayoutStateService::Snapshot() const
{
	std::scoped_lock lock(m_publication->mutex);
	return SnapshotOf(*m_model);
}

WorkbenchLayoutStateSnapshot WorkbenchLayoutStateService::MementoSnapshot() const
{
	std::scoped_lock lock(m_publication->mutex);
	auto snapshot = SnapshotOf(*m_model);
	for (const auto location : kWorkbenchContainerLocations) {
		if (const auto& deferred = m_model->deferredActiveContainers.At(location)) {
			snapshot.activeContainers.Slot(location) = *deferred;
		}
	}
	if (m_model->deferredFocus) snapshot.focus = *m_model->deferredFocus;
	for (auto& view : snapshot.EditViews()) {
		if (const auto deferred = m_model->deferredViewPlacements.find(view.viewId);
			deferred != m_model->deferredViewPlacements.end()) view = deferred->second;
	}
	for (auto& container : snapshot.containers) {
		if (const auto deferred = m_model->deferredActiveViews.find(container.containerId);
			deferred != m_model->deferredActiveViews.end()) container.activeViewId = deferred->second;
	}
	return snapshot;
}

bool WorkbenchLayoutStateService::IsValidPersistedSnapshot(const WorkbenchLayoutStateSnapshot& persisted) noexcept
{
	if (persisted.schemaVersion != kWorkbenchLayoutStateSchemaVersion
		|| !IsValidPanelAlignment(persisted.panelAlignment) || !IsValidFocus(persisted.focus)) return false;
	std::set<std::string, std::less<>> activeContainerIds;
	for (const auto location : kWorkbenchContainerLocations) {
		const auto& active = persisted.activeContainers.At(location);
		if (active && (!IsValidWorkbenchLayoutId(*active)
			|| !activeContainerIds.emplace(*active).second)) return false;
	}
	for (std::size_t index = 0; index < persisted.parts.size(); ++index) {
		const auto& part = persisted.parts[index];
		if (!IsValidWorkbenchLayoutId(part.partId) || !IsValidPartPosition(part.position)
			|| (part.committedExtentDip && (*part.committedExtentDip == 0
				|| *part.committedExtentDip > kMaximumWorkbenchLayoutCommittedExtentDip))) return false;
		for (std::size_t prior = 0; prior < index; ++prior)
			if (persisted.parts[prior].partId == part.partId) return false;
	}
	for (std::size_t index = 0; index < persisted.containers.size(); ++index) {
		const auto& container = persisted.containers[index];
		if (!IsValidWorkbenchLayoutId(container.containerId) || !IsValidLocation(container.location)
			|| (container.activeViewId && !IsValidWorkbenchLayoutId(*container.activeViewId))) return false;
		for (std::size_t prior = 0; prior < index; ++prior)
			if (persisted.containers[prior].containerId == container.containerId) return false;
	}
	for (std::size_t index = 0; index < persisted.views.size(); ++index) {
		const auto& view = persisted.views[index];
		if (!IsValidWorkbenchLayoutId(view.viewId) || !IsValidWorkbenchLayoutId(view.containerId)) return false;
		for (std::size_t prior = 0; prior < index; ++prior)
			if (persisted.views[prior].viewId == view.viewId) return false;
	}
	return true;
}

WorkbenchLayoutHydrationResult WorkbenchLayoutStateService::HydrateInitialState(
	const WorkbenchLayoutStateSnapshot& persisted)
{
	std::scoped_lock lock(m_publication->mutex);
	if (m_initialHydrationCompleted)
		return { EWorkbenchLayoutHydrationStatus::AlreadyHydrated, SnapshotOf(*m_model) };
	if (!IsValidPersistedSnapshot(persisted))
		return { EWorkbenchLayoutHydrationStatus::InvalidSnapshot, SnapshotOf(*m_model) };
	for (const auto& container : persisted.containers) {
		const auto descriptor = m_model->contributionIndex->containers.find(container.containerId);
		if (descriptor != m_model->contributionIndex->containers.end()
			&& !descriptor->second.supportedLocations.Contains(
				ToContributionLocation(container.location))) {
			return { EWorkbenchLayoutHydrationStatus::InvalidSnapshot, SnapshotOf(*m_model) };
		}
	}

	return platform::foundation::CallbackBoundary::Invoke([&]() -> WorkbenchLayoutHydrationResult {
		auto nextParts = m_model->parts;
		auto nextContainers = m_model->containers;
		auto nextViews = m_model->views;
		std::map<std::string, WorkbenchPartState> deferredParts;
		std::map<std::string, WorkbenchViewContainerState> deferredContainers;
		std::map<std::string, WorkbenchViewState> deferredViews;
		std::map<std::string, WorkbenchViewState> deferredViewPlacements;
		std::map<std::string, std::string> deferredActiveViews;
		for (const auto& part : persisted.parts) {
			if (m_model->contributionIndex->parts.contains(part.partId)) nextParts.at(part.partId) = part;
			else deferredParts.emplace(part.partId, part);
		}
		// A memento from an older default ordering still names every container,
		// so believing its orders would pin the bar to the layout that shipped
		// then. The arrangement the user chose - what is visible, where it lives,
		// which view is active - is theirs and survives; the ordinal does not.
		const bool trustPersistedOrder =
			persisted.containerOrderBaseline == kWorkbenchViewContainerOrderBaseline;
		for (const auto& container : persisted.containers) {
			const auto descriptor = m_model->contributionIndex->containers.find(container.containerId);
			if (descriptor != m_model->contributionIndex->containers.end()) {
				auto& target = nextContainers.at(container.containerId);
				const auto order = trustPersistedOrder ? container.order : descriptor->second.order;
				target = container;
				target.order = order;
			} else if (trustPersistedOrder) {
				deferredContainers.emplace(container.containerId, container);
			}
			// A container whose descriptor has not arrived yet - every
			// extension-contributed one, since packages register after the memento
			// is read - cannot have its order corrected here, and Reconcile adopts a
			// deferred entry verbatim once the package registers. Holding the entry
			// would smuggle the retired ordinal straight back into the Activity Bar,
			// which is exactly the ordering the baseline bump exists to retire. The
			// container is rebuilt from its descriptor instead.
		}
		for (const auto& view : persisted.views) {
			if (m_model->contributionIndex->views.contains(view.viewId)) {
				if (nextContainers.contains(view.containerId))
					nextViews.at(view.viewId) = view;
				else
					deferredViewPlacements.emplace(view.viewId, view);
			} else {
				deferredViews.emplace(view.viewId, view);
			}
		}
		std::map<std::string, std::set<std::pair<std::int32_t, std::string>>> nextIndex;
		for (auto& [id, view] : nextViews) {
			if (!nextContainers.contains(view.containerId)) {
				const auto& descriptor = m_model->contributionIndex->views.at(id);
				view = { id, descriptor.defaultContainerId, descriptor.order, true };
			}
			nextIndex[view.containerId].emplace(view.order, id);
		}
		for (auto& [id, container] : nextContainers) {
			if (container.activeViewId && (!nextViews.contains(*container.activeViewId)
				|| nextViews.at(*container.activeViewId).containerId != id
				|| !nextViews.at(*container.activeViewId).visible)) {
				deferredActiveViews.emplace(id, *container.activeViewId);
				container.activeViewId.reset();
			}
			if (!container.activeViewId) {
				const auto found = nextIndex.find(id);
				if (found != nextIndex.end()) for (const auto& [order, viewId] : found->second) {
					(void)order;
					if (nextViews.at(viewId).visible) { container.activeViewId = viewId; break; }
				}
			}
		}
		WorkbenchActiveContainerState nextActiveContainers;
		WorkbenchActiveContainerState deferredActiveContainers;
		for (const auto location : kWorkbenchContainerLocations) {
			const auto& persistedActive = persisted.activeContainers.At(location);
			if (persistedActive) {
				const auto found = nextContainers.find(*persistedActive);
				if (found != nextContainers.end() && found->second.location == location
					&& found->second.visible) {
					nextActiveContainers.Slot(location) = *persistedActive;
				} else {
					deferredActiveContainers.Slot(location) = *persistedActive;
				}
			}
			if (!nextActiveContainers.At(location)) {
				nextActiveContainers.Slot(location) =
					FirstVisibleContainer(nextContainers, location);
			}
		}
		const bool focusLive = ValidateLiveFocus(persisted.focus, nextParts, nextContainers,
			nextViews, nextActiveContainers) == EWorkbenchLayoutOperationReason::None;
		WorkbenchFocusState nextFocus = focusLive ? persisted.focus : WorkbenchFocusState{};
		std::optional<WorkbenchFocusState> deferredFocus;
		if (!focusLive) deferredFocus = persisted.focus;

		auto hydrated = std::make_unique<Model>(m_model->contributionIndex);
		hydrated->revision = m_model->revision;
		hydrated->parts = std::move(nextParts);
		hydrated->containers = std::move(nextContainers);
		hydrated->views = std::move(nextViews);
		hydrated->viewsByContainer = std::move(nextIndex);
		hydrated->deferredParts = std::move(deferredParts);
		hydrated->deferredContainers = std::move(deferredContainers);
		hydrated->deferredViews = std::move(deferredViews);
		hydrated->deferredViewPlacements = std::move(deferredViewPlacements);
		hydrated->deferredActiveViews = std::move(deferredActiveViews);
		hydrated->activeContainers = std::move(nextActiveContainers);
		hydrated->deferredActiveContainers = std::move(deferredActiveContainers);
		hydrated->deferredFocus = std::move(deferredFocus);
		hydrated->focus = std::move(nextFocus);
		hydrated->panelAlignment = persisted.panelAlignment;
		WorkbenchLayoutHydrationResult succeeded{ EWorkbenchLayoutHydrationStatus::Succeeded, SnapshotOf(*hydrated) };
		m_model.swap(hydrated);
		m_initialHydrationCompleted = true;
		return succeeded;
	}, [&]() -> WorkbenchLayoutHydrationResult {
		return { EWorkbenchLayoutHydrationStatus::Failed, SnapshotOf(*m_model) };
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::ResultLocked(EWorkbenchLayoutOperationStatus status,
	EWorkbenchLayoutOperationReason reason, std::optional<std::size_t> rejected) const
{
	return { status, reason, SnapshotOf(*m_model), rejected };
}

bool WorkbenchLayoutStateService::IsExpectedRevisionCurrentLocked(const WorkbenchLayoutOperationMetadata& operation) const noexcept
{
	return !operation.expectedRevision || *operation.expectedRevision == m_model->revision;
}

std::optional<WorkbenchLayoutOperationResult> WorkbenchLayoutStateService::CheckOperationLocked(
	const WorkbenchLayoutOperationMetadata& operation, const std::string& fingerprint) const
{
	const auto found = m_publication->completedOperations.find(operation.operationId);
	if (found == m_publication->completedOperations.end()) return std::nullopt;
	if (found->second.fingerprint == fingerprint) {
		return WorkbenchLayoutOperationResult(found->second.result, true);
	}
	return ResultLocked(EWorkbenchLayoutOperationStatus::Conflict, EWorkbenchLayoutOperationReason::OperationIdConflict);
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::CommitLocked(std::vector<WorkbenchLayoutChange> changes)
{
	if (m_model->revision == std::numeric_limits<std::uint64_t>::max())
		return ResultLocked(EWorkbenchLayoutOperationStatus::Conflict, EWorkbenchLayoutOperationReason::RevisionExhausted);
	const auto previous = m_model->revision;
	++m_model->revision;
	return { EWorkbenchLayoutOperationStatus::Succeeded, EWorkbenchLayoutOperationReason::None,
		SnapshotOf(*m_model), std::nullopt,
		WorkbenchLayoutChangeBatch(m_generation, previous, m_model->revision, std::move(changes)) };
}

struct WorkbenchLayoutStateMutator {
	template <class TRequest, class TAction>
	static WorkbenchLayoutOperationResult Run(WorkbenchLayoutStateService& service, const TRequest& request,
		std::string fingerprint, TAction&& action, const bool rememberUnsupported = true)
	{
		std::optional<WorkbenchLayoutOperationResult> result;
		bool drain = false;
		{
			std::scoped_lock lock(service.m_publication->mutex);
			const auto& operation = request.operation;
			if (!WorkbenchContributionRegistry::IsValidStableId(operation.operationId))
				return service.ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidOperationId);
			if (auto replay = service.CheckOperationLocked(operation, fingerprint)) return *replay;

			// The action mutates only a private candidate. A failed allocation while
			// preparing replay or listener delivery must restore every map, including
			// deferred identities and the registration index, without allocating.
			std::unique_ptr<WorkbenchLayoutStateService::Model> previous;
			const bool completed = platform::foundation::CallbackBoundary::Try([&] {
				if (!service.IsExpectedRevisionCurrentLocked(operation)) {
					result.emplace(service.ResultLocked(EWorkbenchLayoutOperationStatus::Conflict,
						EWorkbenchLayoutOperationReason::RevisionConflict));
				} else if (service.m_model->revision == std::numeric_limits<std::uint64_t>::max()) {
					result.emplace(service.ResultLocked(EWorkbenchLayoutOperationStatus::Conflict,
						EWorkbenchLayoutOperationReason::RevisionExhausted));
				} else {
					auto candidate = std::make_unique<WorkbenchLayoutStateService::Model>(*service.m_model);
					previous = std::exchange(service.m_model, std::move(candidate));
					result.emplace(platform::foundation::CallbackBoundary::Invoke(action, [&] {
						service.m_model.swap(previous);
						previous.reset();
						return service.ResultLocked(EWorkbenchLayoutOperationStatus::Failed,
							EWorkbenchLayoutOperationReason::InternalFailure);
					}));
				}
				if (!rememberUnsupported && result->status == EWorkbenchLayoutOperationStatus::Unsupported) {
					if (previous) service.m_model.swap(previous);
					return;
				}
				WorkbenchLayoutStateService::PendingReplay pending(*service.m_publication);
				pending.Stage(operation.operationId, std::move(fingerprint), *result);
				if (result->changeBatch) {
					drain = service.m_notifications.Enqueue(*result->changeBatch, [&]() noexcept { pending.Commit(); });
				} else {
					pending.Commit();
				}
			});
			if (!completed) {
				if (previous) service.m_model.swap(previous);
				return service.ResultLocked(EWorkbenchLayoutOperationStatus::Failed, EWorkbenchLayoutOperationReason::InternalFailure);
			}
		}
		if (drain) service.m_notifications.Drain();
		return *result;
	}

	[[nodiscard]] static std::optional<std::string> FirstVisibleView(const WorkbenchLayoutStateService& service, const std::string& containerId)
	{
	const auto indexed = service.m_model->viewsByContainer.find(containerId);
	if (indexed == service.m_model->viewsByContainer.end()) return std::nullopt;
	for (const auto& [order, id] : indexed->second) {
		(void)order;
		const auto view = service.m_model->views.find(id);
		if (view != service.m_model->views.end() && view->second.visible) return id;
	}
		return std::nullopt;
	}

	struct TransactionFailure {
		const EWorkbenchLayoutOperationStatus status;
		const EWorkbenchLayoutOperationReason reason;
	};

	[[nodiscard]] static std::optional<std::string> FirstVisibleView(
		const WorkbenchLayoutStateService::Model& shadow, const std::string& containerId)
	{
		const auto indexed = shadow.viewsByContainer.find(containerId);
		if (indexed == shadow.viewsByContainer.end()) return std::nullopt;
		for (const auto& [order, id] : indexed->second) {
			(void)order;
			const auto view = shadow.views.find(id);
			if (view != shadow.views.end() && view->second.visible) return id;
		}
		return std::nullopt;
	}

	[[nodiscard]] static std::optional<TransactionFailure> ApplyTransactionChange(
		WorkbenchLayoutStateService::Model& shadow,
		const WorkbenchLayoutTransactionChange& change,
		std::vector<WorkbenchLayoutChange>& changes)
	{
		return std::visit([&](const auto& value) -> std::optional<TransactionFailure> {
			using TValue = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetPartVisibilityChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.partId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				const auto descriptor = shadow.contributionIndex->parts.find(value.partId);
				if (descriptor == shadow.contributionIndex->parts.end())
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownPart };
				if (!descriptor->second.supportsVisibility)
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Unsupported,
						EWorkbenchLayoutOperationReason::CapabilityNotSupported };
				auto& part = shadow.parts.at(value.partId);
				if (part.visible != value.visible) {
					part.visible = value.visible;
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::PartVisibilityChanged,
						.partId = value.partId });
				}
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutRevealContainerChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.containerId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				if (!shadow.contributionIndex->containers.contains(value.containerId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownContainer };
				auto& container = shadow.containers.at(value.containerId);
				auto& active = shadow.activeContainers.Slot(container.location);
				auto& deferred = shadow.deferredActiveContainers.Slot(container.location);
				if (!container.visible) {
					container.visible = true;
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerRevealed,
						.containerId = value.containerId });
				}
				if (!active || (deferred && *deferred == value.containerId)) {
					active = value.containerId;
					if (deferred && *deferred == value.containerId) deferred.reset();
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
						.containerId = value.containerId });
				}
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutActivateContainerChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.containerId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				if (!shadow.contributionIndex->containers.contains(value.containerId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownContainer };
				auto& container = shadow.containers.at(value.containerId);
				auto& active = shadow.activeContainers.Slot(container.location);
				auto& deferred = shadow.deferredActiveContainers.Slot(container.location);
				const bool selectedViewIsLive = container.activeViewId
					&& shadow.views.contains(*container.activeViewId)
					&& shadow.views.at(*container.activeViewId).containerId == value.containerId
					&& shadow.views.at(*container.activeViewId).visible;
				const auto selectedView = selectedViewIsLive
					? container.activeViewId : FirstVisibleView(shadow, value.containerId);
				const bool alreadyActive = active && *active == value.containerId;
				const bool hasDeferredIntent = deferred.has_value()
					|| shadow.deferredActiveViews.contains(value.containerId);
				const bool revealed = !container.visible;
				const bool selectionChanged = container.activeViewId != selectedView;
				container.visible = true;
				container.activeViewId = selectedView;
				active = value.containerId;
				deferred.reset();
				shadow.deferredActiveViews.erase(value.containerId);
				if (revealed) changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerRevealed,
					.containerId = value.containerId });
				if (!alreadyActive || selectionChanged || hasDeferredIntent)
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
						.containerId = value.containerId });
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutRevealViewChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.viewId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				const auto descriptor = shadow.contributionIndex->views.find(value.viewId);
				if (descriptor == shadow.contributionIndex->views.end())
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownView };
				auto& view = shadow.views.at(value.viewId);
				auto& container = shadow.containers.at(view.containerId);
				if (!view.visible && !descriptor->second.canToggleVisibility)
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Unsupported,
						EWorkbenchLayoutOperationReason::CapabilityNotSupported };
				auto& active = shadow.activeContainers.Slot(container.location);
				auto& deferredContainer = shadow.deferredActiveContainers.Slot(container.location);
				const auto deferredView = shadow.deferredActiveViews.find(view.containerId);
				const bool materializeView = deferredView != shadow.deferredActiveViews.end()
					&& deferredView->second == value.viewId;
				const bool materializeContainer = !active
					|| (deferredContainer && *deferredContainer == view.containerId);
				const bool revealed = !view.visible || !container.visible;
				view.visible = true;
				container.visible = true;
				if (revealed || materializeView || materializeContainer)
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
						.containerId = view.containerId, .viewId = value.viewId });
				if (materializeView) {
					container.activeViewId = value.viewId;
					shadow.deferredActiveViews.erase(deferredView);
				}
				if (materializeContainer) {
					active = view.containerId;
					if (deferredContainer && *deferredContainer == view.containerId)
						deferredContainer.reset();
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
						.containerId = view.containerId });
				}
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetViewVisibilityChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.viewId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				const auto descriptor = shadow.contributionIndex->views.find(value.viewId);
				if (descriptor == shadow.contributionIndex->views.end())
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownView };
				if (!descriptor->second.canToggleVisibility)
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Unsupported,
						EWorkbenchLayoutOperationReason::CapabilityNotSupported };
				auto& view = shadow.views.at(value.viewId);
				if (view.visible != value.visible) {
					view.visible = value.visible;
					auto& container = shadow.containers.at(view.containerId);
					if (!view.visible && container.activeViewId
						&& *container.activeViewId == value.viewId) {
						container.activeViewId = FirstVisibleView(shadow, view.containerId);
					}
					if (view.visible) {
						const auto deferred = shadow.deferredActiveViews.find(view.containerId);
						if (deferred != shadow.deferredActiveViews.end()
							&& deferred->second == value.viewId) {
							container.activeViewId = value.viewId;
							shadow.deferredActiveViews.erase(deferred);
						}
					}
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
						.containerId = view.containerId, .viewId = value.viewId });
				}
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutActivateViewChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.viewId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				const auto descriptor = shadow.contributionIndex->views.find(value.viewId);
				if (descriptor == shadow.contributionIndex->views.end())
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownView };
				auto& view = shadow.views.at(value.viewId);
				auto& container = shadow.containers.at(view.containerId);
				if (!view.visible && !descriptor->second.canToggleVisibility)
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Unsupported,
						EWorkbenchLayoutOperationReason::CapabilityNotSupported };
				auto& active = shadow.activeContainers.Slot(container.location);
				auto& deferred = shadow.deferredActiveContainers.Slot(container.location);
				const bool alreadyActive = active && *active == view.containerId;
				const bool hasDeferredIntent = deferred.has_value()
					|| shadow.deferredActiveViews.contains(view.containerId);
				const bool changed = !container.visible || !view.visible
					|| container.activeViewId != std::optional<std::string>{ value.viewId };
				view.visible = true;
				container.visible = true;
				container.activeViewId = value.viewId;
				active = view.containerId;
				deferred.reset();
				shadow.deferredActiveViews.erase(view.containerId);
				if (changed) changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
					.containerId = view.containerId, .viewId = value.viewId });
				if (!alreadyActive || hasDeferredIntent)
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
						.containerId = view.containerId });
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutMoveContainerChange>) {
				if (!WorkbenchContributionRegistry::IsValidStableId(value.containerId)
					|| !IsValidLocation(value.location))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				const auto descriptor = shadow.contributionIndex->containers.find(value.containerId);
				if (descriptor == shadow.contributionIndex->containers.end())
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownContainer };
				if (!descriptor->second.supportedLocations.Contains(ToContributionLocation(value.location)))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Unsupported,
						EWorkbenchLayoutOperationReason::CapabilityNotSupported };
				auto& container = shadow.containers.at(value.containerId);
				if (container.location != value.location || container.order != value.order) {
					const auto formerLocation = container.location;
					const bool wasActive = shadow.activeContainers.At(formerLocation)
						== std::optional<std::string>{ value.containerId };
					container.location = value.location;
					container.order = value.order;
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerMoved,
						.containerId = value.containerId });
					if (wasActive && formerLocation != value.location) {
						const auto fallback = FirstVisibleContainer(shadow.containers, formerLocation);
						shadow.activeContainers.Slot(formerLocation) = fallback;
						shadow.activeContainers.Slot(value.location) = value.containerId;
						shadow.deferredActiveContainers.Slot(formerLocation).reset();
						shadow.deferredActiveContainers.Slot(value.location).reset();
						if (fallback) changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
							.containerId = *fallback });
						changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
							.containerId = value.containerId });
					} else if (!shadow.activeContainers.At(value.location)
						&& container.visible) {
						shadow.activeContainers.Slot(value.location) = value.containerId;
						changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
							.containerId = value.containerId });
					}
				}
			} else if constexpr (std::is_same_v<TValue, WorkbenchLayoutSetFocusChange>) {
				if (!IsValidFocus(value.focus))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid,
						EWorkbenchLayoutOperationReason::InvalidRequest };
				if (value.focus.partId
					&& !shadow.contributionIndex->parts.contains(*value.focus.partId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownPart };
				if (value.focus.containerId
					&& !shadow.contributionIndex->containers.contains(*value.focus.containerId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownContainer };
				if (value.focus.viewId
					&& !shadow.contributionIndex->views.contains(*value.focus.viewId))
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::UnknownId,
						EWorkbenchLayoutOperationReason::UnknownView };
				const auto liveReason = ValidateLiveFocus(value.focus, shadow.parts,
					shadow.containers, shadow.views, shadow.activeContainers);
				if (liveReason != EWorkbenchLayoutOperationReason::None)
					return TransactionFailure{ EWorkbenchLayoutOperationStatus::Invalid, liveReason };
				if (shadow.focus != value.focus || shadow.deferredFocus) {
					shadow.focus = value.focus;
					shadow.deferredFocus.reset();
					changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
						.partId = value.focus.partId, .containerId = value.focus.containerId,
						.viewId = value.focus.viewId });
				}
			}
			return std::nullopt;
		}, change);
	}
};

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::SetPartVisibility(const SetWorkbenchPartVisibilityRequest& request)
{
	auto fingerprint = FingerprintPrefix("part-visibility", request.operation); AppendField(fingerprint, request.partId); AppendField(fingerprint, request.visible ? "1" : "0");
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.partId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto descriptor = m_model->contributionIndex->parts.find(request.partId);
		if (descriptor == m_model->contributionIndex->parts.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownPart);
		if (!descriptor->second.supportsVisibility) return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		auto& part = m_model->parts.at(request.partId);
		if (part.visible == request.visible) return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		part.visible = request.visible;
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::PartVisibilityChanged, .partId = request.partId },
		};
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::SetPartExtent(const SetWorkbenchPartExtentRequest& request)
{
	auto fingerprint = FingerprintPrefix("part-extent", request.operation); AppendField(fingerprint, request.partId); AppendField(fingerprint, request.committedExtentDip ? std::to_string(*request.committedExtentDip) : "none");
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.partId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (request.committedExtentDip && (*request.committedExtentDip == 0 || *request.committedExtentDip > kMaximumWorkbenchLayoutCommittedExtentDip))
			return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (!m_model->contributionIndex->parts.contains(request.partId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownPart);
		auto& part = m_model->parts.at(request.partId);
		if (part.committedExtentDip == request.committedExtentDip) return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		part.committedExtentDip = request.committedExtentDip;
		return CommitLocked({ { .kind = EWorkbenchLayoutChangeKind::PartExtentChanged, .partId = request.partId } });
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::RevealContainer(const RevealWorkbenchContainerRequest& request)
{
	auto fingerprint = FingerprintPrefix("reveal-container", request.operation); AppendField(fingerprint, request.containerId);
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.containerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (!m_model->contributionIndex->containers.contains(request.containerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownContainer);
		auto& container = m_model->containers.at(request.containerId);
		auto& active = m_model->activeContainers.Slot(container.location);
		auto& deferred = m_model->deferredActiveContainers.Slot(container.location);
		const bool reveal = !container.visible;
		const bool activate = !active || (deferred && *deferred == request.containerId);
		if (!reveal && !activate)
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable,
				EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		std::vector<WorkbenchLayoutChange> changes;
		if (reveal) {
			container.visible = true;
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerRevealed,
				.containerId = request.containerId });
		}
		if (activate) {
			active = request.containerId;
			if (deferred && *deferred == request.containerId) deferred.reset();
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = request.containerId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::ActivateContainer(const ActivateWorkbenchContainerRequest& request)
{
	auto fingerprint = FingerprintPrefix("activate-container", request.operation); AppendField(fingerprint, request.containerId);
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.containerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (!m_model->contributionIndex->containers.contains(request.containerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownContainer);
		auto& container = m_model->containers.at(request.containerId);
		auto& active = m_model->activeContainers.Slot(container.location);
		auto& deferred = m_model->deferredActiveContainers.Slot(container.location);
		const bool selectedViewIsLive = container.activeViewId
			&& m_model->views.contains(*container.activeViewId)
			&& m_model->views.at(*container.activeViewId).containerId == request.containerId
			&& m_model->views.at(*container.activeViewId).visible;
		const auto selectedView = selectedViewIsLive
			? container.activeViewId
			: WorkbenchLayoutStateMutator::FirstVisibleView(*this, request.containerId);
		const bool alreadyActive = active && *active == request.containerId;
		const bool hasDeferredIntent = deferred.has_value()
			|| m_model->deferredActiveViews.contains(request.containerId);
		if (container.visible && container.activeViewId == selectedView
			&& alreadyActive && !hasDeferredIntent) {
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable,
				EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		}
		const bool revealed = !container.visible;
		container.visible = true;
		container.activeViewId = selectedView;
		active = request.containerId;
		deferred.reset();
		m_model->deferredActiveViews.erase(request.containerId);
		std::vector<WorkbenchLayoutChange> changes;
		if (revealed) changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerRevealed,
			.containerId = request.containerId });
		if (!alreadyActive || !selectedViewIsLive || hasDeferredIntent)
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = request.containerId });
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::RevealView(const RevealWorkbenchViewRequest& request)
{
	auto fingerprint = FingerprintPrefix("reveal-view", request.operation); AppendField(fingerprint, request.viewId);
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.viewId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto meta = m_model->contributionIndex->views.find(request.viewId);
		if (meta == m_model->contributionIndex->views.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownView);
		auto& view = m_model->views.at(request.viewId); auto& container = m_model->containers.at(view.containerId);
		auto& active = m_model->activeContainers.Slot(container.location);
		auto& deferredContainer = m_model->deferredActiveContainers.Slot(container.location);
		const auto deferredView = m_model->deferredActiveViews.find(view.containerId);
		const bool materializeView = deferredView != m_model->deferredActiveViews.end()
			&& deferredView->second == request.viewId;
		const bool materializeContainer = !active
			|| (deferredContainer && *deferredContainer == view.containerId);
		if (view.visible && container.visible && !materializeView && !materializeContainer)
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		if (!view.visible && !meta->second.canToggleVisibility) return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		view.visible = true; container.visible = true;
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
				.containerId = view.containerId, .viewId = request.viewId },
		};
		if (materializeView) {
			container.activeViewId = request.viewId;
			m_model->deferredActiveViews.erase(deferredView);
		}
		if (materializeContainer) {
			active = view.containerId;
			if (deferredContainer && *deferredContainer == view.containerId)
				deferredContainer.reset();
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = view.containerId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::SetViewVisibility(const SetWorkbenchViewVisibilityRequest& request)
{
	auto fingerprint = FingerprintPrefix("view-visibility", request.operation); AppendField(fingerprint, request.viewId); AppendField(fingerprint, request.visible ? "1" : "0");
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.viewId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto meta = m_model->contributionIndex->views.find(request.viewId);
		if (meta == m_model->contributionIndex->views.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownView);
		if (!meta->second.canToggleVisibility) return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		auto& view = m_model->views.at(request.viewId);
		if (view.visible == request.visible) return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		view.visible = request.visible;
		auto& container = m_model->containers.at(view.containerId);
		if (!view.visible && container.activeViewId && *container.activeViewId == request.viewId)
			container.activeViewId = WorkbenchLayoutStateMutator::FirstVisibleView(*this, view.containerId);
		if (view.visible) {
			if (const auto deferred = m_model->deferredActiveViews.find(view.containerId);
				deferred != m_model->deferredActiveViews.end() && deferred->second == request.viewId) {
				container.activeViewId = request.viewId;
				m_model->deferredActiveViews.erase(deferred);
			}
		}
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
				.containerId = view.containerId, .viewId = request.viewId },
		};
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::ActivateView(const ActivateWorkbenchViewRequest& request)
{
	auto fingerprint = FingerprintPrefix("activate-view", request.operation); AppendField(fingerprint, request.viewId);
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.viewId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto meta = m_model->contributionIndex->views.find(request.viewId);
		if (meta == m_model->contributionIndex->views.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownView);
		auto& view = m_model->views.at(request.viewId); auto& container = m_model->containers.at(view.containerId);
		auto& active = m_model->activeContainers.Slot(container.location);
		auto& deferred = m_model->deferredActiveContainers.Slot(container.location);
		const bool alreadyActive = active && *active == view.containerId;
		const bool hasDeferredIntent = deferred.has_value()
			|| m_model->deferredActiveViews.contains(view.containerId);
		if (container.visible && view.visible && container.activeViewId
			&& *container.activeViewId == request.viewId && alreadyActive && !hasDeferredIntent)
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		if (!view.visible && !meta->second.canToggleVisibility) return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		view.visible = true; container.visible = true; container.activeViewId = request.viewId;
		active = view.containerId;
		deferred.reset();
		m_model->deferredActiveViews.erase(view.containerId);
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::ViewRevealed,
				.containerId = view.containerId, .viewId = request.viewId },
			{ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = view.containerId },
		};
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::MoveContainer(const MoveWorkbenchContainerRequest& request)
{
	auto fingerprint = FingerprintPrefix("move-container", request.operation); AppendField(fingerprint, request.containerId); AppendUnsigned(fingerprint, static_cast<std::uint8_t>(request.location)); AppendField(fingerprint, std::to_string(request.order));
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.containerId) || !IsValidLocation(request.location)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto descriptor = m_model->contributionIndex->containers.find(request.containerId);
		if (descriptor == m_model->contributionIndex->containers.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownContainer);
		if (!descriptor->second.supportedLocations.Contains(ToContributionLocation(request.location)))
			return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		auto& container = m_model->containers.at(request.containerId);
		if (container.location == request.location && container.order == request.order)
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		const auto formerLocation = container.location;
		const bool wasActive = m_model->activeContainers.At(formerLocation)
			== std::optional<std::string>{ request.containerId };
		container.location = request.location;
		container.order = request.order;
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::ContainerMoved, .containerId = request.containerId },
		};
		if (wasActive && formerLocation != request.location) {
			const auto fallback = FirstVisibleContainer(m_model->containers, formerLocation);
			m_model->activeContainers.Slot(formerLocation) = fallback;
			m_model->activeContainers.Slot(request.location) = request.containerId;
			m_model->deferredActiveContainers.Slot(formerLocation).reset();
			m_model->deferredActiveContainers.Slot(request.location).reset();
			if (fallback) changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = *fallback });
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = request.containerId });
		} else if (!m_model->activeContainers.At(request.location) && container.visible) {
			m_model->activeContainers.Slot(request.location) = request.containerId;
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::ContainerActivated,
				.containerId = request.containerId });
		}
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	}, false);
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::MoveView(const MoveWorkbenchViewRequest& request)
{
	auto fingerprint = FingerprintPrefix("move-view", request.operation); AppendField(fingerprint, request.viewId); AppendField(fingerprint, request.targetContainerId); AppendField(fingerprint, std::to_string(request.order));
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!WorkbenchContributionRegistry::IsValidStableId(request.viewId) || !WorkbenchContributionRegistry::IsValidStableId(request.targetContainerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		const auto meta = m_model->contributionIndex->views.find(request.viewId);
		if (meta == m_model->contributionIndex->views.end()) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownView);
		if (!m_model->contributionIndex->containers.contains(request.targetContainerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownContainer);
		if (!meta->second.canMove) return ResultLocked(EWorkbenchLayoutOperationStatus::Unsupported, EWorkbenchLayoutOperationReason::CapabilityNotSupported);
		auto& view = m_model->views.at(request.viewId);
		if (view.containerId == request.targetContainerId && view.order == request.order) return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		const auto formerContainer = view.containerId;
		m_model->viewsByContainer.at(formerContainer).erase({ view.order, request.viewId });
		m_model->viewsByContainer[request.targetContainerId].emplace(request.order, request.viewId);
		view.containerId = request.targetContainerId; view.order = request.order;
		m_model->deferredViewPlacements.erase(request.viewId);
		auto& prior = m_model->containers.at(formerContainer);
		if (prior.activeViewId && *prior.activeViewId == request.viewId) prior.activeViewId = WorkbenchLayoutStateMutator::FirstVisibleView(*this, formerContainer);
		auto& target = m_model->containers.at(request.targetContainerId);
		if (!target.activeViewId && view.visible) target.activeViewId = request.viewId;
		std::vector<WorkbenchLayoutChange> changes{
			{ .kind = EWorkbenchLayoutChangeKind::ViewMoved,
				.containerId = request.targetContainerId, .viewId = request.viewId },
		};
		if (ValidateLiveFocus(m_model->focus, m_model->parts, m_model->containers, m_model->views, m_model->activeContainers)
			!= EWorkbenchLayoutOperationReason::None) {
			m_model->focus = FallbackFocus(m_model->parts, m_model->containers, m_model->views, m_model->activeContainers);
			changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
				.partId = m_model->focus.partId, .containerId = m_model->focus.containerId, .viewId = m_model->focus.viewId });
		}
		return CommitLocked(std::move(changes));
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::SetFocus(const SetWorkbenchFocusRequest& request)
{
	auto fingerprint = FingerprintPrefix("focus", request.operation); AppendField(fingerprint, request.focus.partId.value_or("")); AppendField(fingerprint, request.focus.containerId.value_or("")); AppendField(fingerprint, request.focus.viewId.value_or(""));
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!IsValidFocus(request.focus)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (request.focus.partId && !m_model->contributionIndex->parts.contains(*request.focus.partId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownPart);
		if (request.focus.containerId && !m_model->contributionIndex->containers.contains(*request.focus.containerId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownContainer);
		if (request.focus.viewId && !m_model->contributionIndex->views.contains(*request.focus.viewId)) return ResultLocked(EWorkbenchLayoutOperationStatus::UnknownId, EWorkbenchLayoutOperationReason::UnknownView);
		const auto liveReason = ValidateLiveFocus(request.focus, m_model->parts, m_model->containers, m_model->views,
			m_model->activeContainers);
		if (liveReason != EWorkbenchLayoutOperationReason::None)
			return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, liveReason);
		if (m_model->focus.partId == request.focus.partId
			&& m_model->focus.containerId == request.focus.containerId
			&& m_model->focus.viewId == request.focus.viewId && !m_model->deferredFocus) {
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable,
				EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		}
		m_model->focus = request.focus;
		m_model->deferredFocus.reset();
		return CommitLocked({ { .kind = EWorkbenchLayoutChangeKind::FocusChanged, .partId = request.focus.partId, .containerId = request.focus.containerId, .viewId = request.focus.viewId } });
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::SetPanelAlignment(const SetWorkbenchPanelAlignmentRequest& request)
{
	auto fingerprint = FingerprintPrefix("panel-alignment", request.operation); AppendUnsigned(fingerprint, static_cast<std::uint8_t>(request.alignment));
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		if (!IsValidPanelAlignment(request.alignment)) return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid, EWorkbenchLayoutOperationReason::InvalidRequest);
		if (m_model->panelAlignment == request.alignment) return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		m_model->panelAlignment = request.alignment;
		return CommitLocked({ { .kind = EWorkbenchLayoutChangeKind::Reconciled } });
	});
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::ApplyTransaction(
	const ApplyWorkbenchLayoutTransactionRequest& request)
{
	std::optional<WorkbenchLayoutOperationResult> result;
	bool drain = false;
	{
		std::scoped_lock lock(m_publication->mutex);
		if (!WorkbenchContributionRegistry::IsValidStableId(request.operation.operationId))
			return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid,
				EWorkbenchLayoutOperationReason::InvalidOperationId);
		if (request.changes.empty()
			|| request.changes.size() > kMaxWorkbenchLayoutTransactionChanges) {
			return ResultLocked(EWorkbenchLayoutOperationStatus::Invalid,
				EWorkbenchLayoutOperationReason::InvalidRequest);
		}

		std::optional<std::size_t> applyingIndex;
		result.emplace(platform::foundation::CallbackBoundary::Invoke([&]() -> WorkbenchLayoutOperationResult {
			auto fingerprint = FingerprintPrefix("layout-transaction", request.operation);
			AppendUnsigned(fingerprint, request.changes.size());
			for (const auto& change : request.changes) AppendTransactionChange(fingerprint, change);

			if (auto replay = CheckOperationLocked(request.operation, fingerprint)) return *replay;
			if (!IsExpectedRevisionCurrentLocked(request.operation))
				return ResultLocked(EWorkbenchLayoutOperationStatus::Conflict,
					EWorkbenchLayoutOperationReason::RevisionConflict);
			if (m_model->revision == std::numeric_limits<std::uint64_t>::max())
				return ResultLocked(EWorkbenchLayoutOperationStatus::Conflict,
					EWorkbenchLayoutOperationReason::RevisionExhausted);

			auto next = std::make_unique<Model>(*m_model);
			auto& shadow = *next;
			std::vector<WorkbenchLayoutChange> changes;
			changes.reserve(request.changes.size() * 2U + 1U);
			for (std::size_t index = 0; index < request.changes.size(); ++index) {
				applyingIndex = index;
				if (m_transactionChangeHookForTesting
					&& !m_transactionChangeHookForTesting(index)) {
					return ResultLocked(EWorkbenchLayoutOperationStatus::Failed,
						EWorkbenchLayoutOperationReason::InjectedFailure, index);
				}
				if (const auto failure = WorkbenchLayoutStateMutator::ApplyTransactionChange(
					shadow, request.changes[index], changes)) {
					return ResultLocked(failure->status, failure->reason, index);
				}
			}

			if (ValidateLiveFocus(shadow.focus, shadow.parts, shadow.containers,
				shadow.views, shadow.activeContainers) != EWorkbenchLayoutOperationReason::None) {
				shadow.focus = FallbackFocus(shadow.parts, shadow.containers,
					shadow.views, shadow.activeContainers);
				shadow.deferredFocus.reset();
				changes.push_back({ .kind = EWorkbenchLayoutChangeKind::FocusChanged,
					.partId = shadow.focus.partId, .containerId = shadow.focus.containerId,
					.viewId = shadow.focus.viewId });
			}
			applyingIndex.reset();

			if (changes.empty()) {
				const auto candidate = ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable,
					EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
				PendingReplay pending(*m_publication);
				pending.Stage(request.operation.operationId, std::move(fingerprint), candidate);
				pending.Commit();
				return candidate;
			}

			const auto baseRevision = m_model->revision;
			const auto nextRevision = baseRevision + 1U;
			shadow.revision = nextRevision;
			WorkbenchLayoutChangeBatch batch(m_generation, baseRevision, nextRevision, std::move(changes));
			const WorkbenchLayoutOperationResult candidate{
				EWorkbenchLayoutOperationStatus::Succeeded, EWorkbenchLayoutOperationReason::None,
				SnapshotOf(shadow), std::nullopt, batch };

			PendingReplay pending(*m_publication);
			pending.Stage(request.operation.operationId, std::move(fingerprint), candidate);
			drain = m_notifications.Enqueue(batch, [&]() noexcept {
				m_model.swap(next);
				pending.Commit();
			});
			return candidate;
		}, [&] {
			return ResultLocked(EWorkbenchLayoutOperationStatus::Failed,
				EWorkbenchLayoutOperationReason::InternalFailure, applyingIndex);
		}));
	}
	if (drain) m_notifications.Drain();
	return *result;
}

WorkbenchLayoutOperationResult WorkbenchLayoutStateService::Reconcile(const WorkbenchContributionSnapshot& contributions,
	const ReconcileWorkbenchContributionsRequest& request)
{
	auto fingerprint = FingerprintPrefix("reconcile", request.operation); AppendUnsigned(fingerprint, contributions.Revision());
	return WorkbenchLayoutStateMutator::Run(*this, request, std::move(fingerprint), [&]() {
		std::shared_ptr<const ContributionIndex> next = MakeContributionIndex(contributions);
		auto nextParts = m_model->parts; auto nextContainers = m_model->containers; auto nextViews = m_model->views;
		auto nextDeferredParts = m_model->deferredParts;
		auto nextDeferredContainers = m_model->deferredContainers;
		auto nextDeferredViews = m_model->deferredViews;
		auto nextDeferredViewPlacements = m_model->deferredViewPlacements;
		auto nextDeferredActiveViews = m_model->deferredActiveViews;
		auto nextActiveContainers = m_model->activeContainers;
		auto nextDeferredActiveContainers = m_model->deferredActiveContainers;
		auto nextDeferredFocus = m_model->deferredFocus;
		const auto partWasDisposed = [&](const std::string& id) {
			return m_model->contributionIndex->parts.contains(id) && !next->parts.contains(id);
		};
		const auto containerWasDisposed = [&](const std::string& id) {
			return m_model->contributionIndex->containers.contains(id) && !next->containers.contains(id);
		};
		const auto viewWasDisposed = [&](const std::string& id) {
			return m_model->contributionIndex->views.contains(id) && !next->views.contains(id);
		};
		for (auto it = nextDeferredViewPlacements.begin();
			it != nextDeferredViewPlacements.end();) {
			if (viewWasDisposed(it->first))
				it = nextDeferredViewPlacements.erase(it);
			else
				++it;
		}
		for (const auto location : kWorkbenchContainerLocations) {
			auto& deferred = nextDeferredActiveContainers.Slot(location);
			if (deferred && containerWasDisposed(*deferred)) deferred.reset();
		}
		for (auto it = nextDeferredActiveViews.begin(); it != nextDeferredActiveViews.end();) {
			if (containerWasDisposed(it->first) || viewWasDisposed(it->second))
				it = nextDeferredActiveViews.erase(it);
			else
				++it;
		}
		if (nextDeferredFocus
			&& ((nextDeferredFocus->partId && partWasDisposed(*nextDeferredFocus->partId))
				|| (nextDeferredFocus->containerId
					&& containerWasDisposed(*nextDeferredFocus->containerId))
				|| (nextDeferredFocus->viewId && viewWasDisposed(*nextDeferredFocus->viewId)))) {
			nextDeferredFocus.reset();
		}
		// Removing an entry that was live in the previous contribution index is a
		// disposal, not an unregistered memento entry.  Never move it into the
		// deferred maps: a later owner generation must not resurrect stale state.
		for (auto it = nextParts.begin(); it != nextParts.end();) { if (!next->parts.contains(it->first)) it = nextParts.erase(it); else ++it; }
		for (const auto& [id, descriptor] : next->parts) {
			if (!nextParts.contains(id)) {
				if (const auto deferred = nextDeferredParts.find(id); deferred != nextDeferredParts.end()) {
					nextParts.emplace(id, deferred->second);
					nextDeferredParts.erase(deferred);
				} else nextParts.emplace(id, WorkbenchPartState{ id, true, descriptor.position });
			}
			else nextParts.at(id).position = descriptor.position;
		}
		for (auto it = nextContainers.begin(); it != nextContainers.end();) { if (!next->containers.contains(it->first)) it = nextContainers.erase(it); else ++it; }
		for (const auto& [id, descriptor] : next->containers) {
			if (!nextContainers.contains(id)) {
				if (const auto deferred = nextDeferredContainers.find(id);
					deferred != nextDeferredContainers.end()) {
					nextContainers.emplace(id, deferred->second);
					nextDeferredContainers.erase(deferred);
				} else nextContainers.emplace(id,
					WorkbenchViewContainerState{ id, descriptor.location,
						descriptor.order, !descriptor.hideIfEmpty });
			}
			auto& container = nextContainers.at(id);
			if (!descriptor.supportedLocations.Contains(
				ToContributionLocation(container.location))) {
				container.location = descriptor.location;
				container.order = descriptor.order;
			}
		}
		for (auto it = nextViews.begin(); it != nextViews.end();) { if (!next->views.contains(it->first)) it = nextViews.erase(it); else ++it; }
		for (const auto& [id, descriptor] : next->views) {
			if (!nextViews.contains(id)) {
				if (const auto deferred = nextDeferredViews.find(id); deferred != nextDeferredViews.end()
					&& nextContainers.contains(deferred->second.containerId)) {
					nextViews.emplace(id, deferred->second);
					nextDeferredViews.erase(deferred);
				} else nextViews.emplace(id, WorkbenchViewState{ id, descriptor.defaultContainerId, descriptor.order, true });
			}
			if (const auto placement = nextDeferredViewPlacements.find(id);
				placement != nextDeferredViewPlacements.end()
				&& nextContainers.contains(placement->second.containerId)) {
				nextViews.at(id) = placement->second;
				nextDeferredViewPlacements.erase(placement);
			}
			else if (!next->containers.contains(nextViews.at(id).containerId)) { nextViews.at(id).containerId = descriptor.defaultContainerId; nextViews.at(id).order = descriptor.order; }
		}
		std::map<std::string, std::set<std::pair<std::int32_t, std::string>>> nextIndex;
		for (const auto& [id, view] : nextViews) nextIndex[view.containerId].emplace(view.order, id);
		for (auto& [id, container] : nextContainers) {
			if (const auto deferred = nextDeferredActiveViews.find(id); deferred != nextDeferredActiveViews.end()
				&& nextViews.contains(deferred->second)
				&& nextViews.at(deferred->second).containerId == id
				&& nextViews.at(deferred->second).visible) {
				container.activeViewId = deferred->second;
				nextDeferredActiveViews.erase(deferred);
			}
			if (container.activeViewId && (!nextViews.contains(*container.activeViewId)
				|| nextViews.at(*container.activeViewId).containerId != id
				|| !nextViews.at(*container.activeViewId).visible)) {
				// A hydrated memento may select a registered view that remains hidden
				// until its owner or user reveals it.  It is not a disposed target:
				// retain the selection intent for MementoSnapshot() and materialize it
				// only after the view is live and visible.  Runtime visibility changes
				// clear activeViewId before Reconcile(), so this never resurrects a
				// deliberately hidden current selection.
				if (nextViews.contains(*container.activeViewId)
					&& nextViews.at(*container.activeViewId).containerId == id) {
					nextDeferredActiveViews.insert_or_assign(id, *container.activeViewId);
				}
				container.activeViewId.reset();
			}
			if (!container.activeViewId) {
				const auto found = nextIndex.find(id);
				if (found != nextIndex.end()) for (const auto& [order, viewId] : found->second) { (void)order; if (nextViews.at(viewId).visible) { container.activeViewId = viewId; break; } }
			}
		}
		for (const auto location : kWorkbenchContainerLocations) {
			auto& active = nextActiveContainers.Slot(location);
			auto& deferred = nextDeferredActiveContainers.Slot(location);
			if (deferred) {
				const auto found = nextContainers.find(*deferred);
				if (found != nextContainers.end() && found->second.location == location
					&& found->second.visible) {
					active = *deferred;
					deferred.reset();
				}
			}
			if (active) {
				const auto found = nextContainers.find(*active);
				if (found == nextContainers.end() || found->second.location != location
					|| !found->second.visible) {
					active.reset();
				}
			}
			if (!active) active = FirstVisibleContainer(nextContainers, location);
		}
		WorkbenchFocusState nextFocus = m_model->focus;
		const auto isLiveFocus = [&](const WorkbenchFocusState& focus) {
			return ValidateLiveFocus(focus, nextParts, nextContainers, nextViews,
				nextActiveContainers) == EWorkbenchLayoutOperationReason::None;
		};
		if (!isLiveFocus(nextFocus)) {
			nextFocus = FallbackFocus(nextParts, nextContainers, nextViews, nextActiveContainers);
		}
		if (nextDeferredFocus && isLiveFocus(*nextDeferredFocus)) {
			nextFocus = *nextDeferredFocus;
			nextDeferredFocus.reset();
		}
		const bool unchanged = nextParts == m_model->parts && nextContainers == m_model->containers && nextViews == m_model->views
			&& nextDeferredParts == m_model->deferredParts && nextDeferredContainers == m_model->deferredContainers
			&& nextDeferredViews == m_model->deferredViews
			&& nextDeferredViewPlacements == m_model->deferredViewPlacements
			&& nextDeferredActiveViews == m_model->deferredActiveViews
			&& nextActiveContainers == m_model->activeContainers
			&& nextDeferredActiveContainers == m_model->deferredActiveContainers
			&& nextDeferredFocus == m_model->deferredFocus && nextFocus == m_model->focus;
		if (unchanged) {
			m_model->contributionIndex = std::move(next);
			return ResultLocked(EWorkbenchLayoutOperationStatus::NotApplicable, EWorkbenchLayoutOperationReason::AlreadyInRequestedState);
		}
		m_model->parts = std::move(nextParts); m_model->containers = std::move(nextContainers); m_model->views = std::move(nextViews); m_model->viewsByContainer = std::move(nextIndex); m_model->focus = std::move(nextFocus);
		m_model->deferredParts = std::move(nextDeferredParts); m_model->deferredContainers = std::move(nextDeferredContainers); m_model->deferredViews = std::move(nextDeferredViews);
		m_model->deferredViewPlacements = std::move(nextDeferredViewPlacements);
		m_model->deferredActiveViews = std::move(nextDeferredActiveViews);
		m_model->activeContainers = std::move(nextActiveContainers);
		m_model->deferredActiveContainers = std::move(nextDeferredActiveContainers);
		m_model->deferredFocus = std::move(nextDeferredFocus);
		auto result = CommitLocked({ { .kind = EWorkbenchLayoutChangeKind::Reconciled } });
		m_model->contributionIndex = std::move(next);
		return result;
	});
}

std::unique_ptr<IWorkbenchLayoutSubscription> WorkbenchLayoutStateService::Observe(WorkbenchLayoutChangeCallback callback) noexcept
{
	return m_notifications.Observe(std::move(callback));
}

} // namespace workbench::layout
