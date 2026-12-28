/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchLayoutStateTypes.h"

#include <cstdint>
#include <optional>

namespace workbench::win32 {

//! HWND-free state for one of the currently materialized native workbench parts.
struct BuiltinPartProjectionState {
	const bool visible = true;
	const std::optional<std::uint32_t> committedExtentDip;

private:
	[[nodiscard]] friend constexpr bool operator==(const BuiltinPartProjectionState&, const BuiltinPartProjectionState&) noexcept = default;
};

//! The built-in physical surfaces supported by the current native shell.
struct BuiltinPartProjection {
	const BuiltinPartProjectionState left;
	const BuiltinPartProjectionState bottom;
	const BuiltinPartProjectionState right;

private:
	[[nodiscard]] friend constexpr bool operator==(const BuiltinPartProjection&, const BuiltinPartProjection&) noexcept = default;
};

//! Every projection attempt reaches exactly one terminal status.
enum class EBuiltinPartProjectionStatus : std::uint8_t {
	Succeeded,
	UnsupportedSchema,
	MissingRequiredPart,
	DuplicateRequiredPart,
	UnsupportedPosition,
	InvalidExtent,
};

//! A failed result never exposes a partial native projection.
struct BuiltinPartProjectionResult {
	const EBuiltinPartProjectionStatus status = EBuiltinPartProjectionStatus::UnsupportedSchema;
	const std::optional<BuiltinPartProjection> projection;

	[[nodiscard]] constexpr bool Succeeded() const noexcept
	{
		return status == EBuiltinPartProjectionStatus::Succeeded && projection.has_value();
	}
};

//! Stable native shell surfaces that currently have a concrete ViewContainer/View host.
enum class BuiltinActiveSurface : std::uint8_t {
	//! Focus-only native editor surface; never an active ViewContainer/View slot.
	Editor,
	Explorer,
	Outline,
	Search,
	SourceControl,
	Extensions,
	Terminal,
	Problems,
	Output,
	RunAndDebug,
	DebugConsole,
	Ports,
};

//! HWND-free active logical surfaces for the native shell.
struct BuiltinActiveSurfaceProjection {
	const std::optional<BuiltinActiveSurface> sidebar;
	const std::optional<BuiltinActiveSurface> panel;
	const std::optional<BuiltinActiveSurface> auxiliaryBar;
	//! Keyboard focus is independent from activation and is absent unless explicitly projected.
	const std::optional<BuiltinActiveSurface> focus;

private:
	[[nodiscard]] friend constexpr bool operator==(const BuiltinActiveSurfaceProjection&, const BuiltinActiveSurfaceProjection&) noexcept = default;
};

//! Every native ViewContainer/View projection attempt reaches exactly one terminal status.
enum class EBuiltinActiveSurfaceProjectionStatus : std::uint8_t {
	Succeeded,
	UnsupportedSchema,
	DuplicateContainer,
	DuplicateView,
	InvalidActiveContainer,
	InvalidActiveView,
	UnsupportedSurface,
	InconsistentHierarchy,
	InvalidFocus,
};

//! A failed result never exposes a partial logical native-surface projection.
struct BuiltinActiveSurfaceProjectionResult {
	const EBuiltinActiveSurfaceProjectionStatus status = EBuiltinActiveSurfaceProjectionStatus::UnsupportedSchema;
	const std::optional<BuiltinActiveSurfaceProjection> projection;

	[[nodiscard]] constexpr bool Succeeded() const noexcept
	{
		return status == EBuiltinActiveSurfaceProjectionStatus::Succeeded && projection.has_value();
	}
};

//! The complete native shell projection for one committed Workbench snapshot.
//!
//! VS Code keeps physical Parts and the active ViewContainer/View projection as
//! separate responsibilities, but the native shell must apply them from the same
//! committed snapshot.  This value is the boundary between those two model
//! concerns and HWND-bearing controls.
struct BuiltinWorkbenchProjection {
	const BuiltinPartProjection parts;
	const BuiltinActiveSurfaceProjection surfaces;

private:
	[[nodiscard]] friend constexpr bool operator==(const BuiltinWorkbenchProjection&, const BuiltinWorkbenchProjection&) noexcept = default;
};

//! A failed composite projection never exposes a half-applicable native state.
enum class EBuiltinWorkbenchProjectionStatus : std::uint8_t {
	Succeeded,
	PartProjectionFailed,
	ActiveSurfaceProjectionFailed,
};

struct BuiltinWorkbenchProjectionResult {
	const EBuiltinWorkbenchProjectionStatus status = EBuiltinWorkbenchProjectionStatus::PartProjectionFailed;
	const std::optional<BuiltinWorkbenchProjection> projection;

	[[nodiscard]] constexpr bool Succeeded() const noexcept
	{
		return status == EBuiltinWorkbenchProjectionStatus::Succeeded && projection.has_value();
	}
};

/*!
	@brief Projects only the built-in physical parts from one model snapshot.

	The current native mapping is Sidebar -> Left, Panel -> Bottom, and
	Auxiliarybar -> Right; these three are required. Unknown unrelated parts
	are intentionally ignored so later contributions do not become an
	accidental native-shell contract.
*/
[[nodiscard]] BuiltinPartProjectionResult ProjectBuiltinParts(
	const layout::WorkbenchLayoutStateSnapshot& snapshot);

/*!
	@brief Projects active built-in ViewContainer/View pairs to supported native surfaces.

	This does not project physical part extent or visibility; use ProjectBuiltinParts for
	that independent boundary. Unsupported active pairs, malformed active hierarchies,
	or an explicit focus that cannot resolve to a supported active leaf fail atomically.
*/
[[nodiscard]] BuiltinActiveSurfaceProjectionResult ProjectBuiltinActiveSurfaces(
	const layout::WorkbenchLayoutStateSnapshot& snapshot);

/*!
	@brief Projects a complete native shell view from one model snapshot.

	The individual functions above remain useful for focused validation, while this
	composite adapter is the only boundary used by the window projection path.  It
	prevents a valid Part projection from being applied when the active surface
	projection for the same snapshot is malformed.
*/
[[nodiscard]] BuiltinWorkbenchProjectionResult ProjectBuiltinWorkbench(
	const layout::WorkbenchLayoutStateSnapshot& snapshot);

} // namespace workbench::win32
