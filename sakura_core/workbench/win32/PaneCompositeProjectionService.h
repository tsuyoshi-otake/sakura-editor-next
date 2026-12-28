/*! @file
	@brief Atomic native projection for the three Workbench Pane Composite Parts
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchLayoutStateTypes.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::win32 {

inline constexpr std::size_t kPaneCompositeHostCount = 3;

class PaneCompositeHostState final {
public:
	PaneCompositeHostState() = default;
	PaneCompositeHostState(layout::EWorkbenchViewContainerLocation hostLocation,
		std::string_view part, bool isVisible, std::optional<std::uint32_t> extentDip,
		std::optional<std::string> activeId, std::optional<std::string> attachedId)
		: location(hostLocation), partId(part), visible(isVisible), committedExtentDip(extentDip),
		activeContainerId(std::move(activeId)), attachedContainerId(std::move(attachedId)) {}

	[[nodiscard]] auto Location() const noexcept { return location; }
	[[nodiscard]] const auto& PartId() const noexcept { return partId; }
	[[nodiscard]] auto Visible() const noexcept { return visible; }
	[[nodiscard]] auto CommittedExtentDip() const noexcept { return committedExtentDip; }
	[[nodiscard]] const auto& ActiveContainerId() const noexcept { return activeContainerId; }
	[[nodiscard]] const auto& AttachedContainerId() const noexcept { return attachedContainerId; }

private:
	layout::EWorkbenchViewContainerLocation location{
		layout::EWorkbenchViewContainerLocation::SideBar };
	std::string partId;
	bool visible{};
	std::optional<std::uint32_t> committedExtentDip;
	std::optional<std::string> activeContainerId;
	//! The page physically owned by this host. It is separate from logical activation.
	std::optional<std::string> attachedContainerId;

	friend bool operator==(const PaneCompositeHostState&, const PaneCompositeHostState&) noexcept = default;
};

class PaneCompositeFocusProjection final {
public:
	PaneCompositeFocusProjection(std::string part, std::optional<layout::EWorkbenchViewContainerLocation> target,
		std::optional<std::string> container, std::optional<std::string> view) noexcept
		: partId(std::move(part)), location(target), containerId(std::move(container)), viewId(std::move(view)) {}

	[[nodiscard]] const auto& PartId() const noexcept { return partId; }
	[[nodiscard]] auto Location() const noexcept { return location; }
	[[nodiscard]] const auto& ContainerId() const noexcept { return containerId; }
	[[nodiscard]] const auto& ViewId() const noexcept { return viewId; }

private:
	std::string partId;
	std::optional<layout::EWorkbenchViewContainerLocation> location;
	std::optional<std::string> containerId;
	std::optional<std::string> viewId;

	friend bool operator==(const PaneCompositeFocusProjection&, const PaneCompositeFocusProjection&) noexcept = default;
};

class PaneCompositeProjection final {
public:
	[[nodiscard]] auto Generation() const noexcept { return generation; }
	[[nodiscard]] auto Revision() const noexcept { return revision; }
	[[nodiscard]] const auto& Hosts() const noexcept { return hosts; }
	[[nodiscard]] const auto& Focus() const noexcept { return focus; }

private:
	friend class PaneCompositeProjectionService;
	std::uint64_t generation{};
	std::uint64_t revision{};
	std::array<PaneCompositeHostState, kPaneCompositeHostCount> hosts;
	//! Absent unless the committed snapshot contains one explicit coherent focus target.
	std::optional<PaneCompositeFocusProjection> focus;
};

enum class EPaneCompositeHostApplyStatus : std::uint8_t {
	Applied,
	AlreadyApplied,
	Failed,
};

struct PaneCompositeHostBinding final {
	layout::EWorkbenchViewContainerLocation location{
		layout::EWorkbenchViewContainerLocation::SideBar };
	//! Fast capability query used by movement menus and pre-transaction validation.
	std::function<bool(std::string_view)> supportsContainer;
	//! Complete non-mutating validation for the staged native host state.
	std::function<bool(const PaneCompositeHostState&)> canApply;
	//! Returns the current stable native owner. Empty means the host cannot be observed.
	std::function<std::optional<PaneCompositeHostState>()> readState;
	//! Applies one staged state. A failure may be partial; the service always compensates.
	std::function<EPaneCompositeHostApplyStatus(const PaneCompositeHostState&)> applyState;
	//! Ends this adapter's projection lifetime. It must not destroy the borrowed physical host.
	std::function<bool()> closeProjection;
};

enum class EPaneCompositePrepareStatus : std::uint8_t {
	Prepared,
	InvalidSnapshot,
	MissingRequiredPart,
	DuplicateRequiredPart,
	UnsupportedPartPosition,
	InvalidExtent,
	DuplicateActiveContainer,
	InvalidActiveContainer,
	UnsupportedContainerLocation,
	InvalidFocus,
	HostUnavailable,
	HostPrepareFailed,
	Busy,
	Faulted,
	Closed,
	InternalFailure,
};

class PaneCompositePreparationToken final {
public:
	PaneCompositePreparationToken() = default;

private:
	friend class PaneCompositeProjectionService;
	explicit PaneCompositePreparationToken(std::uint64_t id) noexcept : value(id) {}
	std::uint64_t value{};
	[[nodiscard]] bool operator==(const PaneCompositePreparationToken&) const noexcept = default;
};

class PaneCompositePrepareResult final {
public:
	[[nodiscard]] auto Status() const noexcept { return status; }
	[[nodiscard]] auto Token() const noexcept { return token; }
	[[nodiscard]] auto FailedLocation() const noexcept { return failedLocation; }
	[[nodiscard]] const auto& FinalStates() const noexcept { return finalStates; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EPaneCompositePrepareStatus::Prepared && token.has_value();
	}

private:
	friend class PaneCompositeProjectionService;
	EPaneCompositePrepareStatus status{ EPaneCompositePrepareStatus::InternalFailure };
	std::optional<PaneCompositePreparationToken> token;
	std::optional<layout::EWorkbenchViewContainerLocation> failedLocation;
	std::array<std::optional<PaneCompositeHostState>, kPaneCompositeHostCount> finalStates;
};

enum class EPaneCompositeCommitStatus : std::uint8_t {
	Committed,
	HostCommitFailedCompensated,
	HostVerificationFailedCompensated,
	CompensationFailed,
	StalePreparation,
	Faulted,
	Closed,
	InternalFailure,
};

class PaneCompositeCommitResult final {
public:
	[[nodiscard]] auto Status() const noexcept { return status; }
	[[nodiscard]] auto FailedLocation() const noexcept { return failedLocation; }
	[[nodiscard]] auto CompensationFailedLocation() const noexcept { return compensationFailedLocation; }
	[[nodiscard]] const auto& FinalStates() const noexcept { return finalStates; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EPaneCompositeCommitStatus::Committed;
	}

private:
	friend class PaneCompositeProjectionService;
	EPaneCompositeCommitStatus status{ EPaneCompositeCommitStatus::InternalFailure };
	std::optional<layout::EWorkbenchViewContainerLocation> failedLocation;
	std::optional<layout::EWorkbenchViewContainerLocation> compensationFailedLocation;
	std::array<std::optional<PaneCompositeHostState>, kPaneCompositeHostCount> finalStates;
};

enum class EPaneCompositeCancelStatus : std::uint8_t {
	Cancelled,
	StalePreparation,
	Closed,
};

enum class EPaneCompositeCloseStatus : std::uint8_t {
	Closed,
	AlreadyClosed,
	HostCloseFailed,
};

class PaneCompositeSupportedLocationsResult final {
public:
	[[nodiscard]] const auto& Locations() const noexcept { return locations; }
	[[nodiscard]] auto Complete() const noexcept { return complete; }

	[[nodiscard]] bool Contains(layout::EWorkbenchViewContainerLocation location) const noexcept;

private:
	friend class PaneCompositeProjectionService;
	std::vector<layout::EWorkbenchViewContainerLocation> locations;
	bool complete{};
};

//! One staged owner for Primary Side Bar, Panel, and Auxiliary Bar projection.
//! The bindings borrow physical hosts; this service owns only projection state.
class PaneCompositeProjectionService final {
public:
	explicit PaneCompositeProjectionService(
		std::array<PaneCompositeHostBinding, kPaneCompositeHostCount> bindings);
	~PaneCompositeProjectionService();
	PaneCompositeProjectionService(const PaneCompositeProjectionService&) = delete;
	PaneCompositeProjectionService& operator=(const PaneCompositeProjectionService&) = delete;

	[[nodiscard]] PaneCompositePrepareResult Prepare(
		const layout::WorkbenchLayoutStateSnapshot& snapshot) noexcept;
	[[nodiscard]] PaneCompositeCommitResult Commit(
		PaneCompositePreparationToken token) noexcept;
	[[nodiscard]] EPaneCompositeCancelStatus Cancel(
		PaneCompositePreparationToken token) noexcept;
	[[nodiscard]] PaneCompositeSupportedLocationsResult SupportedLocations(
		std::string_view containerId) const noexcept;
	[[nodiscard]] const PaneCompositeProjection* LastCommittedProjection() const noexcept;
	[[nodiscard]] EPaneCompositeCloseStatus Close() noexcept;

private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::win32
