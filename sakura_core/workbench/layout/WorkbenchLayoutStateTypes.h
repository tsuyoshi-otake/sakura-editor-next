/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchIds.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

//! HWND-independent, stable-ID layout state for the workbench.
namespace workbench::layout {

inline constexpr std::uint32_t kWorkbenchLayoutStateSchemaVersion = 2;
//! Generation of the shipped default ViewContainer ordering.
//!
//! A memento records every container's order, including the ones nobody ever
//! moved, so a changed default would otherwise never reach a profile that has
//! saved its layout even once. Bumping this retires the persisted orders - and
//! only the orders - so the new defaults take effect while each container's
//! visibility, location and active view survive untouched.
//! Generation 3 retires the orders written while unregistered containers still
//! carried theirs through the deferred path, and the ones written while the band
//! still swallowed the editor's own Projects navigation.
inline constexpr std::uint32_t kWorkbenchViewContainerOrderBaseline = 3;
//! Keep the state boundary no wider than the contribution registry's external-ID/replay limits.
inline constexpr std::size_t kMaxWorkbenchLayoutIdLength = 160;
inline constexpr std::size_t kMaxWorkbenchLayoutOperationIdLength = 160;
inline constexpr std::size_t kMaxWorkbenchLayoutCompletedOperations = 256;
//! A command may coordinate several logical changes, but the validation and copy cost stays bounded.
inline constexpr std::size_t kMaxWorkbenchLayoutTransactionChanges = 32;
//! Non-zero persisted divider extents are bounded so every accepted state is memento-encodable.
inline constexpr std::uint32_t kMaximumWorkbenchLayoutCommittedExtentDip = (std::numeric_limits<std::uint16_t>::max)();

[[nodiscard]] constexpr bool IsValidWorkbenchLayoutId(std::string_view value,
	std::size_t maximumLength = kMaxWorkbenchLayoutIdLength) noexcept
{
	return !value.empty() && value.size() <= maximumLength && value.find('\0') == std::string_view::npos;
}

//! Physical parts are distinct from view and container identities.
enum class EWorkbenchPartPosition : std::uint8_t {
	Top,
	Left,
	Center,
	Right,
	Bottom,
};

//! A view container can be placed independently of its physical part HWND.
enum class EWorkbenchViewContainerLocation : std::uint8_t {
	SideBar,
	Panel,
	AuxiliaryBar,
};

//! Model and projection must use the same Part for a container's physical location.
[[nodiscard]] constexpr std::string_view ContainerPartId(EWorkbenchViewContainerLocation location) noexcept
{
	switch (location) {
	case EWorkbenchViewContainerLocation::SideBar: return ids::part::Sidebar;
	case EWorkbenchViewContainerLocation::Panel: return ids::part::Panel;
	case EWorkbenchViewContainerLocation::AuxiliaryBar: return ids::part::Auxiliarybar;
	}
	return {};
}

//! Persisted logical panel alignment. Maximized and drag geometry remain window-local/transient.
enum class EWorkbenchPanelAlignment : std::uint8_t {
	Left,
	Center,
	Right,
	Justify,
};

class WorkbenchPartState final {
public:
	WorkbenchPartState() = default;
	explicit WorkbenchPartState(std::string newPartId)
		: WorkbenchPartState(std::move(newPartId), true) {}
	WorkbenchPartState(std::string newPartId,
		bool newVisible,
		EWorkbenchPartPosition newPosition = EWorkbenchPartPosition::Center,
		std::optional<std::uint32_t> newCommittedExtentDip = {})
		: partId(std::move(newPartId)),
		  visible(newVisible),
		  position(newPosition),
		  committedExtentDip(std::move(newCommittedExtentDip)) {}

	[[nodiscard]] const std::string& PartId() const noexcept { return partId; }
	[[nodiscard]] bool Visible() const noexcept { return visible; }
	[[nodiscard]] EWorkbenchPartPosition Position() const noexcept { return position; }
	[[nodiscard]] const std::optional<std::uint32_t>& CommittedExtentDip() const noexcept { return committedExtentDip; }

private:
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	friend class CWorkbenchLayoutMementoCodec;
	[[nodiscard]] friend bool operator==(const WorkbenchPartState&, const WorkbenchPartState&) noexcept = default;

	std::string partId;
	bool visible = true;
	EWorkbenchPartPosition position = EWorkbenchPartPosition::Center;
	//! Last committed extent in DIP. Hover and drag geometry stay in the adapter.
	std::optional<std::uint32_t> committedExtentDip;
};

class WorkbenchViewContainerState final {
public:
	WorkbenchViewContainerState() = default;
	explicit WorkbenchViewContainerState(std::string newContainerId)
		: WorkbenchViewContainerState(std::move(newContainerId), EWorkbenchViewContainerLocation::SideBar) {}
	WorkbenchViewContainerState(std::string newContainerId,
		EWorkbenchViewContainerLocation newLocation,
		std::int32_t newOrder = 0,
		bool newVisible = true,
		std::optional<std::string> newActiveViewId = {})
		: containerId(std::move(newContainerId)),
		  location(newLocation),
		  order(newOrder),
		  visible(newVisible),
		  activeViewId(std::move(newActiveViewId)) {}

	[[nodiscard]] const std::string& ContainerId() const noexcept { return containerId; }
	[[nodiscard]] EWorkbenchViewContainerLocation Location() const noexcept { return location; }
	[[nodiscard]] std::int32_t Order() const noexcept { return order; }
	[[nodiscard]] bool Visible() const noexcept { return visible; }
	[[nodiscard]] const std::optional<std::string>& ActiveViewId() const noexcept { return activeViewId; }

private:
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	friend class CWorkbenchLayoutMementoCodec;
	[[nodiscard]] friend bool operator==(const WorkbenchViewContainerState&, const WorkbenchViewContainerState&) noexcept = default;

	std::string containerId;
	EWorkbenchViewContainerLocation location = EWorkbenchViewContainerLocation::SideBar;
	std::int32_t order = 0;
	bool visible = true;
	std::optional<std::string> activeViewId;
};

class WorkbenchViewState final {
public:
	WorkbenchViewState() = default;
	explicit WorkbenchViewState(std::string newViewId)
		: WorkbenchViewState(std::move(newViewId), {}) {}
	WorkbenchViewState(std::string newViewId,
		std::string newContainerId,
		std::int32_t newOrder = 0,
		bool newVisible = true)
		: viewId(std::move(newViewId)),
		  containerId(std::move(newContainerId)),
		  order(newOrder),
		  visible(newVisible) {}

	[[nodiscard]] const std::string& ViewId() const noexcept { return viewId; }
	[[nodiscard]] const std::string& ContainerId() const noexcept { return containerId; }
	[[nodiscard]] std::int32_t Order() const noexcept { return order; }
	[[nodiscard]] bool Visible() const noexcept { return visible; }

private:
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	friend class CWorkbenchLayoutMementoCodec;
	[[nodiscard]] friend bool operator==(const WorkbenchViewState&, const WorkbenchViewState&) noexcept = default;

	std::string viewId;
	std::string containerId;
	std::int32_t order = 0;
	bool visible = true;
};

//! Focus keeps part, container, and view as independent concepts. Only one leaf needs to be present.
class WorkbenchFocusState final {
public:
	WorkbenchFocusState() = default;
	explicit WorkbenchFocusState(std::optional<std::string> newPartId)
		: WorkbenchFocusState(std::move(newPartId), std::nullopt, std::nullopt) {}
	WorkbenchFocusState(std::optional<std::string> newPartId,
		std::optional<std::string> newContainerId,
		std::optional<std::string> newViewId = {})
		: partId(std::move(newPartId)),
		  containerId(std::move(newContainerId)),
		  viewId(std::move(newViewId)) {}

	[[nodiscard]] const std::optional<std::string>& PartId() const noexcept { return partId; }
	[[nodiscard]] const std::optional<std::string>& ContainerId() const noexcept { return containerId; }
	[[nodiscard]] const std::optional<std::string>& ViewId() const noexcept { return viewId; }

private:
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;
	friend class CWorkbenchLayoutMementoCodec;
	[[nodiscard]] friend bool operator==(const WorkbenchFocusState&, const WorkbenchFocusState&) noexcept = default;

	std::optional<std::string> partId;
	std::optional<std::string> containerId;
	std::optional<std::string> viewId;
};

//! Exactly one ViewContainer can own each physical container location at a time.
//! Visibility, activation, and keyboard focus remain independent state axes.
class WorkbenchActiveContainerState final {
public:
	[[nodiscard]] const std::optional<std::string>& At(EWorkbenchViewContainerLocation location) const
	{
		return m_selected.at(static_cast<std::size_t>(location));
	}

	//! Set or clear exactly one selection in a detached snapshot. An invalid
	//! location must never alias the Sidebar or overwrite another selection.
	void Select(EWorkbenchViewContainerLocation location, std::optional<std::string> containerId)
	{
		Slot(location) = std::move(containerId);
	}

private:
	[[nodiscard]] friend bool operator==(const WorkbenchActiveContainerState&,
		const WorkbenchActiveContainerState&) noexcept = default;
	friend class WorkbenchLayoutStateService;
	friend struct WorkbenchLayoutStateMutator;

	//! Only the service can edit a pending selection during a layout transaction.
	[[nodiscard]] std::optional<std::string>& Slot(EWorkbenchViewContainerLocation location)
	{
		return m_selected.at(static_cast<std::size_t>(location));
	}

	std::array<std::optional<std::string>, 3> m_selected{};
};

//! A detached memento can be assembled before validation. Publication exposes
//! const snapshots only. Changes to the live layout go through the service's
//! revision checks, transaction validation and commit notifications.
class WorkbenchLayoutStateSnapshot final {
public:
	WorkbenchLayoutStateSnapshot() = default;
	WorkbenchLayoutStateSnapshot(std::uint64_t sourceGeneration, std::uint64_t sourceRevision)
		: generation(sourceGeneration), revision(sourceRevision) {}

	[[nodiscard]] std::uint32_t SchemaVersion() const noexcept { return schemaVersion; }
	[[nodiscard]] std::uint32_t ContainerOrderBaseline() const noexcept { return containerOrderBaseline; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] const std::vector<WorkbenchPartState>& Parts() const & noexcept { return parts; }
	[[nodiscard]] std::vector<WorkbenchPartState> Parts() && noexcept { return std::move(parts); }
	[[nodiscard]] const std::vector<WorkbenchViewContainerState>& Containers() const & noexcept { return containers; }
	[[nodiscard]] std::vector<WorkbenchViewContainerState> Containers() && noexcept { return std::move(containers); }
	[[nodiscard]] const std::vector<WorkbenchViewState>& Views() const & noexcept { return views; }
	[[nodiscard]] std::vector<WorkbenchViewState> Views() && noexcept { return std::move(views); }
	[[nodiscard]] const WorkbenchActiveContainerState& ActiveContainers() const & noexcept { return activeContainers; }
	[[nodiscard]] WorkbenchActiveContainerState ActiveContainers() && noexcept { return std::move(activeContainers); }
	[[nodiscard]] EWorkbenchPanelAlignment PanelAlignment() const noexcept { return panelAlignment; }
	[[nodiscard]] const WorkbenchFocusState& Focus() const & noexcept { return focus; }
	[[nodiscard]] WorkbenchFocusState Focus() && noexcept { return std::move(focus); }

	void SetSource(std::uint64_t sourceGeneration, std::uint64_t sourceRevision) noexcept
	{
		generation = sourceGeneration;
		revision = sourceRevision;
	}
	void SetSchemaVersion(std::uint32_t version) noexcept { schemaVersion = version; }
	void SetContainerOrderBaseline(std::uint32_t baseline) noexcept { containerOrderBaseline = baseline; }
	void SetPanelAlignment(EWorkbenchPanelAlignment value) noexcept { panelAlignment = value; }
	void SetFocus(WorkbenchFocusState target) noexcept { focus = std::move(target); }
	[[nodiscard]] auto& EditParts() & noexcept { return parts; }
	[[nodiscard]] auto& EditContainers() & noexcept { return containers; }
	[[nodiscard]] auto& EditViews() & noexcept { return views; }
	[[nodiscard]] WorkbenchActiveContainerState& Selections() & noexcept { return activeContainers; }

private:
	friend class WorkbenchLayoutStateService;
	friend class CWorkbenchLayoutMementoCodec;
	std::uint32_t schemaVersion = kWorkbenchLayoutStateSchemaVersion;
	//! Zero denotes a memento written before the baseline existed.
	std::uint32_t containerOrderBaseline = kWorkbenchViewContainerOrderBaseline;
	std::uint64_t generation = 0;
	std::uint64_t revision = 0;
	std::vector<WorkbenchPartState> parts;
	std::vector<WorkbenchViewContainerState> containers;
	std::vector<WorkbenchViewState> views;
	WorkbenchActiveContainerState activeContainers;
	EWorkbenchPanelAlignment panelAlignment = EWorkbenchPanelAlignment::Center;
	WorkbenchFocusState focus;
};

enum class EWorkbenchLayoutOperationStatus : std::uint8_t {
	Succeeded,
	NotApplicable,
	Conflict,
	Invalid,
	UnknownId,
	Unsupported,
	Failed,
};

enum class EWorkbenchLayoutOperationReason : std::uint8_t {
	None,
	InvalidOperationId,
	OperationIdConflict,
	RevisionConflict,
	RevisionExhausted,
	InvalidRequest,
	UnknownPart,
	UnknownContainer,
	UnknownView,
	CapabilityNotSupported,
	AlreadyInRequestedState,
	NoRegisteredFallback,
	InconsistentHierarchy,
	TargetNotVisible,
	TargetNotActive,
	InjectedFailure,
	InternalFailure,
};

//! Initial memento hydration has a separate, non-revisioned terminal result.
//! A successful hydration is deliberately not a user operation and therefore
//! does not emit a change batch or consume an operation replay entry.
enum class EWorkbenchLayoutHydrationStatus : std::uint8_t {
	Succeeded,
	InvalidSnapshot,
	AlreadyHydrated,
	Failed,
};

class WorkbenchLayoutHydrationResult final {
public:
	WorkbenchLayoutHydrationResult(EWorkbenchLayoutHydrationStatus outcome, WorkbenchLayoutStateSnapshot snapshot)
		: status(outcome), m_snapshot(std::move(snapshot)) {}
	const EWorkbenchLayoutHydrationStatus status;
	//! On failure this is still the last committed layout.
	[[nodiscard]] const WorkbenchLayoutStateSnapshot& Snapshot() const & noexcept { return m_snapshot; }
	[[nodiscard]] WorkbenchLayoutStateSnapshot Snapshot() && noexcept { return std::move(m_snapshot); }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkbenchLayoutHydrationStatus::Succeeded;
	}

private:
	WorkbenchLayoutStateSnapshot m_snapshot;
};

struct WorkbenchLayoutOperationMetadata {
	const std::string operationId;
	const std::optional<std::uint64_t> expectedRevision;
};

//! Transaction changes deliberately exclude Editor opening and native-window work.
struct WorkbenchLayoutSetPartVisibilityChange {
	const std::string partId;
	const bool visible = true;
};

struct WorkbenchLayoutRevealContainerChange {
	const std::string containerId;
};

struct WorkbenchLayoutActivateContainerChange {
	const std::string containerId;
};

struct WorkbenchLayoutRevealViewChange {
	const std::string viewId;
};

struct WorkbenchLayoutSetViewVisibilityChange {
	const std::string viewId;
	const bool visible = true;
};

struct WorkbenchLayoutActivateViewChange {
	const std::string viewId;
};

struct WorkbenchLayoutMoveContainerChange {
	const std::string containerId;
	const EWorkbenchViewContainerLocation location = EWorkbenchViewContainerLocation::SideBar;
	const std::int32_t order = 0;
};

struct WorkbenchLayoutSetFocusChange {
	const WorkbenchFocusState focus;
};

using WorkbenchLayoutTransactionChange = std::variant<
	WorkbenchLayoutSetPartVisibilityChange,
	WorkbenchLayoutRevealContainerChange,
	WorkbenchLayoutActivateContainerChange,
	WorkbenchLayoutRevealViewChange,
	WorkbenchLayoutSetViewVisibilityChange,
	WorkbenchLayoutActivateViewChange,
	WorkbenchLayoutMoveContainerChange,
	WorkbenchLayoutSetFocusChange>;

enum class EWorkbenchLayoutChangeKind : std::uint8_t {
	Initialized,
	Reconciled,
	PartVisibilityChanged,
	PartExtentChanged,
	ContainerRevealed,
	ContainerActivated,
	ContainerMoved,
	ViewRevealed,
	ViewMoved,
	FocusChanged,
};

struct WorkbenchLayoutChange {
	const EWorkbenchLayoutChangeKind kind = EWorkbenchLayoutChangeKind::Initialized;
	const std::optional<std::string> partId;
	const std::optional<std::string> containerId;
	const std::optional<std::string> viewId;
};

//! Replay, post-commit delivery and the caller share the same immutable change
//! sequence. None of those consumers can edit the batch behind the others.
class WorkbenchLayoutChangeBatch final {
public:
	WorkbenchLayoutChangeBatch(std::uint64_t generation, std::uint64_t baseRevision,
		std::uint64_t revision, std::vector<WorkbenchLayoutChange> changes)
		: m_generation(generation), m_baseRevision(baseRevision), m_revision(revision),
		  m_changes(std::make_shared<const std::vector<WorkbenchLayoutChange>>(std::move(changes))) {}

	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t BaseRevision() const noexcept { return m_baseRevision; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const std::vector<WorkbenchLayoutChange>& Changes() const noexcept { return *m_changes; }

private:
	std::uint64_t m_generation;
	std::uint64_t m_baseRevision;
	std::uint64_t m_revision;
	std::shared_ptr<const std::vector<WorkbenchLayoutChange>> m_changes;
};

//! A replay returns the original revision, even after subsequent mutations.
//! The retained record and its recipients share a single immutable snapshot.
class WorkbenchLayoutOperationResult final {
public:
	const EWorkbenchLayoutOperationStatus status;
	const EWorkbenchLayoutOperationReason reason;
	const std::uint64_t revision;
	const bool replayed;
	const std::optional<std::size_t> failedChangeIndex;
	//! Present only for a successful revision-changing operation.
	const std::optional<WorkbenchLayoutChangeBatch> changeBatch;

	[[nodiscard]] const WorkbenchLayoutStateSnapshot& Snapshot() const & noexcept { return *m_snapshot; }
	[[nodiscard]] WorkbenchLayoutStateSnapshot Snapshot() && { return *m_snapshot; }

private:
	friend class WorkbenchLayoutStateService;
	const std::shared_ptr<const WorkbenchLayoutStateSnapshot> m_snapshot;

	WorkbenchLayoutOperationResult(EWorkbenchLayoutOperationStatus outcome, EWorkbenchLayoutOperationReason why,
		WorkbenchLayoutStateSnapshot snapshot, std::optional<std::size_t> rejected = std::nullopt,
		std::optional<WorkbenchLayoutChangeBatch> committed = std::nullopt)
		: status(outcome), reason(why), revision(snapshot.Revision()), replayed(false),
		  failedChangeIndex(rejected), changeBatch(std::move(committed)),
		  m_snapshot(std::make_shared<const WorkbenchLayoutStateSnapshot>(std::move(snapshot))) {}

	WorkbenchLayoutOperationResult(const WorkbenchLayoutOperationResult& previous, bool isReplay) noexcept
		: status(previous.status), reason(previous.reason), revision(previous.revision), replayed(isReplay),
		  failedChangeIndex(previous.failedChangeIndex), changeBatch(previous.changeBatch),
		  m_snapshot(previous.m_snapshot) {}
};

using WorkbenchLayoutChangeCallback = std::function<void(const WorkbenchLayoutChangeBatch&)>;

class IWorkbenchLayoutSubscription {
public:
	virtual ~IWorkbenchLayoutSubscription() = default;
	virtual void Unsubscribe() noexcept = 0;
	[[nodiscard]] virtual bool IsSubscribed() const noexcept = 0;
};

} // namespace workbench::layout
