/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/win32/BuiltinPartProjection.h"

#include "workbench/layout/WorkbenchIds.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::win32 {
namespace {

struct RequiredBuiltinPart {
	const std::string_view id;
	const layout::EWorkbenchPartPosition position;

	constexpr RequiredBuiltinPart(std::string_view partId, layout::EWorkbenchPartPosition edge) noexcept
		: id(partId), position(edge) {}
};

constexpr std::array kRequiredBuiltinParts{
	RequiredBuiltinPart{ layout::ids::part::Sidebar, layout::EWorkbenchPartPosition::Left },
	RequiredBuiltinPart{ layout::ids::part::Panel, layout::EWorkbenchPartPosition::Bottom },
	RequiredBuiltinPart{ layout::ids::part::Auxiliarybar, layout::EWorkbenchPartPosition::Right },
};

[[nodiscard]] std::optional<std::size_t> RequiredPartIndex(std::string_view id) noexcept
{
	for (std::size_t index = 0; index < kRequiredBuiltinParts.size(); ++index) {
		if (id == kRequiredBuiltinParts[index].id) return index;
	}
	return std::nullopt;
}

[[nodiscard]] constexpr std::uint32_t LocationBit(
	layout::EWorkbenchViewContainerLocation location) noexcept
{
	return static_cast<std::uint32_t>(1u) << static_cast<std::uint32_t>(location);
}

//! VS Code renders the same composite bar in the Primary and Secondary Side Bar, so an
//! Activity Bar ViewContainer is valid in either one and moves between them.
constexpr std::uint32_t kSideBarLocations =
	LocationBit(layout::EWorkbenchViewContainerLocation::SideBar)
	| LocationBit(layout::EWorkbenchViewContainerLocation::AuxiliaryBar);
//! Panel containers stay in the Panel here. Moving the whole Panel to the Secondary Side
//! Bar is `workbench.action.movePanelToSecondarySideBar`, a separate unsupported gate.
constexpr std::uint32_t kPanelLocations =
	LocationBit(layout::EWorkbenchViewContainerLocation::Panel);

struct NativeSurfaceMapping {
	const std::string_view containerId;
	const std::string_view viewId;
	//! Every location whose native host can render this surface.
	const std::uint32_t locations;
	const BuiltinActiveSurface surface;

	constexpr NativeSurfaceMapping(std::string_view container, std::string_view view, std::uint32_t hosts,
		BuiltinActiveSurface nativeSurface) noexcept
		: containerId(container), viewId(view), locations(hosts), surface(nativeSurface) {}
	[[nodiscard]] constexpr bool Supports(layout::EWorkbenchViewContainerLocation location) const noexcept
	{
		return (locations & LocationBit(location)) != 0;
	}
};

constexpr std::array kNativeSurfaceMappings{
	NativeSurfaceMapping{ layout::ids::viewContainer::Explorer, layout::ids::view::Explorer,
		kSideBarLocations, BuiltinActiveSurface::Explorer },
	NativeSurfaceMapping{ layout::ids::viewContainer::Explorer, layout::ids::view::Outline,
		kSideBarLocations, BuiltinActiveSurface::Outline },
	NativeSurfaceMapping{ layout::ids::viewContainer::Search, layout::ids::view::Search,
		kSideBarLocations, BuiltinActiveSurface::Search },
	NativeSurfaceMapping{ layout::ids::viewContainer::SourceControl, layout::ids::view::SourceControl,
		kSideBarLocations, BuiltinActiveSurface::SourceControl },
	NativeSurfaceMapping{ layout::ids::viewContainer::Extensions, layout::ids::view::ExtensionsInstalled,
		kSideBarLocations, BuiltinActiveSurface::Extensions },
	NativeSurfaceMapping{ layout::ids::viewContainer::Terminal, layout::ids::view::Terminal,
		kPanelLocations, BuiltinActiveSurface::Terminal },
	NativeSurfaceMapping{ layout::ids::viewContainer::Problems, layout::ids::view::Problems,
		kPanelLocations, BuiltinActiveSurface::Problems },
	NativeSurfaceMapping{ layout::ids::viewContainer::Output, layout::ids::view::Output,
		kPanelLocations, BuiltinActiveSurface::Output },
	NativeSurfaceMapping{ layout::ids::viewContainer::RunAndDebug, layout::ids::view::DebugVariables,
		kSideBarLocations, BuiltinActiveSurface::RunAndDebug },
	NativeSurfaceMapping{ layout::ids::viewContainer::RunAndDebug, layout::ids::view::DebugCallStack,
		kSideBarLocations, BuiltinActiveSurface::RunAndDebug },
	NativeSurfaceMapping{ layout::ids::viewContainer::RunAndDebug, layout::ids::view::DebugBreakpoints,
		kSideBarLocations, BuiltinActiveSurface::RunAndDebug },
	NativeSurfaceMapping{ layout::ids::viewContainer::DebugConsole, layout::ids::view::DebugConsole,
		kPanelLocations, BuiltinActiveSurface::DebugConsole },
	NativeSurfaceMapping{ layout::ids::viewContainer::Ports, layout::ids::view::Ports,
		kPanelLocations, BuiltinActiveSurface::Ports },
};

template<typename T>
[[nodiscard]] const T* FindUniqueById(const std::vector<T>& states, std::string_view id,
	const std::string& (T::*idMember)() const noexcept, bool& duplicate) noexcept
{
	const T* found = nullptr;
	duplicate = false;
	for (const auto& state : states) {
		if (std::string_view((state.*idMember)()) != id) continue;
		if (found != nullptr) {
			duplicate = true;
			return nullptr;
		}
		found = &state;
	}
	return found;
}

[[nodiscard]] const NativeSurfaceMapping* FindNativeSurface(std::string_view containerId,
	std::string_view viewId) noexcept
{
	const auto found = std::ranges::find_if(kNativeSurfaceMappings, [&](const auto& mapping) {
		return mapping.containerId == containerId && mapping.viewId == viewId;
	});
	return found != kNativeSurfaceMappings.end() ? &*found : nullptr;
}

//! Every ViewContainer VS Code itself declares, whether or not this shell can render it.
//!
//! A known container may still name an unsupported child, for example Watch.
//! A native mapping does not authorize a connection or make the Ports page available.
constexpr std::array kBuiltinViewContainerIds{
	layout::ids::viewContainer::Explorer,
	layout::ids::viewContainer::Search,
	layout::ids::viewContainer::RunAndDebug,
	layout::ids::viewContainer::SourceControl,
	layout::ids::viewContainer::Extensions,
	layout::ids::viewContainer::Problems,
	layout::ids::viewContainer::Output,
	layout::ids::viewContainer::Terminal,
	layout::ids::viewContainer::Ports,
	layout::ids::viewContainer::DebugConsole,
};

//! True only for the ViewContainers the product itself declares.
//!
//! Unknown persisted container ids are outside this projector's vocabulary. They are neither a
//! supported surface nor malformed state, while an unimplemented built-in container still fails
//! closed as UnsupportedSurface.
[[nodiscard]] bool IsBuiltinViewContainer(std::string_view containerId) noexcept
{
	return std::ranges::find(kBuiltinViewContainerIds, containerId) != kBuiltinViewContainerIds.end();
}

using Location = layout::EWorkbenchViewContainerLocation;
constexpr std::array kActiveLocations{ Location::SideBar, Location::Panel, Location::AuxiliaryBar };

[[nodiscard]] BuiltinActiveSurfaceProjectionResult NativeSurfaceFailure(
	EBuiltinActiveSurfaceProjectionStatus status) noexcept
{
	return { status, std::nullopt };
}

} // namespace

BuiltinPartProjectionResult ProjectBuiltinParts(const layout::WorkbenchLayoutStateSnapshot& snapshot)
{
	if (snapshot.SchemaVersion() != layout::kWorkbenchLayoutStateSchemaVersion) {
		return { EBuiltinPartProjectionStatus::UnsupportedSchema, std::nullopt };
	}

	std::array<const layout::WorkbenchPartState*, kRequiredBuiltinParts.size()> parts{};
	std::array<std::size_t, kRequiredBuiltinParts.size()> counts{};
	for (const auto& part : snapshot.Parts()) {
		const auto requiredIndex = RequiredPartIndex(part.PartId());
		if (!requiredIndex) continue;
		++counts[*requiredIndex];
		if (counts[*requiredIndex] == 1) parts[*requiredIndex] = &part;
	}

	for (const auto count : counts) {
		if (count == 0) return { EBuiltinPartProjectionStatus::MissingRequiredPart, std::nullopt };
		if (count > 1) return { EBuiltinPartProjectionStatus::DuplicateRequiredPart, std::nullopt };
	}

	for (std::size_t index = 0; index < parts.size(); ++index) {
		const auto& part = *parts[index];
		if (part.Position() != kRequiredBuiltinParts[index].position) {
			return { EBuiltinPartProjectionStatus::UnsupportedPosition, std::nullopt };
		}
		if (part.CommittedExtentDip()
			&& (*part.CommittedExtentDip() == 0
				|| *part.CommittedExtentDip() > layout::kMaximumWorkbenchLayoutCommittedExtentDip)) {
			return { EBuiltinPartProjectionStatus::InvalidExtent, std::nullopt };
		}
	}

	BuiltinPartProjection projection{
		{ parts[0]->Visible(), parts[0]->CommittedExtentDip() },
		{ parts[1]->Visible(), parts[1]->CommittedExtentDip() },
		{ parts[2]->Visible(), parts[2]->CommittedExtentDip() },
	};
	return { EBuiltinPartProjectionStatus::Succeeded, std::move(projection) };
}

BuiltinActiveSurfaceProjectionResult ProjectBuiltinActiveSurfaces(
	const layout::WorkbenchLayoutStateSnapshot& snapshot)
{
	if (snapshot.SchemaVersion() != layout::kWorkbenchLayoutStateSchemaVersion) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::UnsupportedSchema);
	}

	// Keep partially resolved surfaces local. Publish all three positions and
	// their independently validated focus target only after every check passes.
	std::array<std::optional<BuiltinActiveSurface>, kActiveLocations.size()> surfaces{};
	const auto publish = [&](std::optional<BuiltinActiveSurface> focus = std::nullopt) {
		return BuiltinActiveSurfaceProjectionResult{ EBuiltinActiveSurfaceProjectionStatus::Succeeded,
			BuiltinActiveSurfaceProjection{ surfaces[0], surfaces[1], surfaces[2], focus } };
	};
	for (std::size_t index = 0; index < kActiveLocations.size(); ++index) {
		const auto activeLocation = kActiveLocations[index];
		const auto& activeId = snapshot.ActiveContainers().At(activeLocation);
		if (!activeId) continue;
		// Unknown persisted containers have no built-in native surface. Leave the slot unset so
		// stale state cannot abort projection of the supported shell.
		if (!IsBuiltinViewContainer(*activeId)) continue;

		bool duplicateContainer = false;
		const auto* container = FindUniqueById(snapshot.Containers(), *activeId,
			&layout::WorkbenchViewContainerState::ContainerId, duplicateContainer);
		if (duplicateContainer) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateContainer);
		if (container == nullptr || container->Location() != activeLocation || !container->Visible()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidActiveContainer);
		}
		if (!container->ActiveViewId()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidActiveView);
		}

		bool duplicateView = false;
		const auto* view = FindUniqueById(snapshot.Views(), *container->ActiveViewId(),
			&layout::WorkbenchViewState::ViewId, duplicateView);
		if (duplicateView) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateView);
		if (view == nullptr || view->ContainerId() != container->ContainerId() || !view->Visible()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidActiveView);
		}

		const auto* mapping = FindNativeSurface(container->ContainerId(), view->ViewId());
		if (mapping == nullptr || !mapping->Supports(activeLocation)) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::UnsupportedSurface);
		}
		surfaces[index] = mapping->surface;
	}

	const auto& focus = snapshot.Focus();
	if (!focus.PartId() && !focus.ContainerId() && !focus.ViewId()) {
		return publish();
	}
	if (!focus.ViewId() && !focus.ContainerId()) {
		bool duplicatePart = false;
		const auto* part = FindUniqueById(snapshot.Parts(), *focus.PartId(),
			&layout::WorkbenchPartState::PartId, duplicatePart);
		if (duplicatePart) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InconsistentHierarchy);
		if (part == nullptr || !part->Visible()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
		}
		if (part->PartId() == layout::ids::part::Editor) return publish(BuiltinActiveSurface::Editor);
		// Other valid part-only focus states have no supported ViewContainer/View host.
		return publish();
	}

	const layout::WorkbenchViewContainerState* focusedContainer = nullptr;
	if (focus.ContainerId()) {
		bool duplicateContainer = false;
		focusedContainer = FindUniqueById(snapshot.Containers(), *focus.ContainerId(),
			&layout::WorkbenchViewContainerState::ContainerId, duplicateContainer);
		if (duplicateContainer) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateContainer);
		if (focusedContainer == nullptr || !focusedContainer->Visible()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
		}
	}

	const layout::WorkbenchViewState* focusedView = nullptr;
	if (focus.ViewId()) {
		bool duplicateView = false;
		focusedView = FindUniqueById(snapshot.Views(), *focus.ViewId(),
			&layout::WorkbenchViewState::ViewId, duplicateView);
		if (duplicateView) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateView);
		if (focusedView == nullptr || !focusedView->Visible()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
		}
		if (focusedContainer != nullptr && focusedContainer->ContainerId() != focusedView->ContainerId()) {
			return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InconsistentHierarchy);
		}
		if (focusedContainer == nullptr) {
			bool duplicateContainer = false;
			focusedContainer = FindUniqueById(snapshot.Containers(), focusedView->ContainerId(),
				&layout::WorkbenchViewContainerState::ContainerId, duplicateContainer);
			if (duplicateContainer) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateContainer);
			if (focusedContainer == nullptr || !focusedContainer->Visible()) {
				return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
			}
		}
	}

	// Unknown persisted focus has no built-in surface and is left unset.
	if (!IsBuiltinViewContainer(focusedContainer->ContainerId())) {
		return publish();
	}
	if (!focusedContainer->ActiveViewId()) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
	}
	bool duplicateActiveView = false;
	const auto* activeView = FindUniqueById(snapshot.Views(), *focusedContainer->ActiveViewId(),
		&layout::WorkbenchViewState::ViewId, duplicateActiveView);
	if (duplicateActiveView) return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::DuplicateView);
	if (activeView == nullptr || !activeView->Visible() || activeView->ContainerId() != focusedContainer->ContainerId()) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
	}
	if (focusedView != nullptr && focusedView->ViewId() != activeView->ViewId()) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
	}

	const auto* mapping = FindNativeSurface(focusedContainer->ContainerId(), activeView->ViewId());
	if (mapping == nullptr || !mapping->Supports(focusedContainer->Location())) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::UnsupportedSurface);
	}
	// The container's own committed location decides the Part, so a relocated container
	// resolves against the Secondary Side Bar rather than its original home.
	const auto location = focusedContainer->Location();
	if (std::find(kActiveLocations.begin(), kActiveLocations.end(), location) == kActiveLocations.end()) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InconsistentHierarchy);
	}
	const auto& activeId = snapshot.ActiveContainers().At(location);
	if (!activeId || *activeId != focusedContainer->ContainerId()) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InvalidFocus);
	}

	const auto requiredPartId = layout::ContainerPartId(focusedContainer->Location());
	const auto& focusPartId = focus.PartId() ? *focus.PartId() : requiredPartId;
	bool duplicatePart = false;
	const auto* part = FindUniqueById(snapshot.Parts(), focusPartId,
		&layout::WorkbenchPartState::PartId, duplicatePart);
	if (duplicatePart || part == nullptr || !part->Visible() || part->PartId() != requiredPartId) {
		return NativeSurfaceFailure(EBuiltinActiveSurfaceProjectionStatus::InconsistentHierarchy);
	}

	return publish(mapping->surface);
}

BuiltinWorkbenchProjectionResult ProjectBuiltinWorkbench(
	const layout::WorkbenchLayoutStateSnapshot& snapshot)
{
	const auto parts = ProjectBuiltinParts(snapshot);
	if (!parts.Succeeded()) {
		return { EBuiltinWorkbenchProjectionStatus::PartProjectionFailed, std::nullopt };
	}

	const auto surfaces = ProjectBuiltinActiveSurfaces(snapshot);
	if (!surfaces.Succeeded()) {
		return { EBuiltinWorkbenchProjectionStatus::ActiveSurfaceProjectionFailed, std::nullopt };
	}

	return {
		EBuiltinWorkbenchProjectionStatus::Succeeded,
		BuiltinWorkbenchProjection{
			*parts.projection,
			*surfaces.projection,
		},
	};
}

} // namespace workbench::win32
