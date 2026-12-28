/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchContributionRegistry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace workbench::viewcontainer {

//! Opaque native values are interpreted only by the page implementation.
using ViewContainerNativeHandle = std::uintptr_t;

class ViewContainerPageHost final {
public:
	ViewContainerPageHost(std::string id, layout::EViewContainerLocation location,
		ViewContainerNativeHandle nativeParent) noexcept
		: m_id(std::move(id)), m_location(location), m_nativeParent(nativeParent) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] layout::EViewContainerLocation Location() const noexcept { return m_location; }
	[[nodiscard]] ViewContainerNativeHandle NativeParent() const noexcept { return m_nativeParent; }
	[[nodiscard]] bool IsValid() const noexcept
	{
		return layout::WorkbenchContributionRegistry::IsValidStableId(m_id)
			&& layout::SupportedViewContainerLocations{ m_location }.IsValid() && m_nativeParent != 0;
	}

private:
	friend bool operator==(const ViewContainerPageHost&, const ViewContainerPageHost&) noexcept = default;
	std::string m_id;
	layout::EViewContainerLocation m_location;
	ViewContainerNativeHandle m_nativeParent;
};

class ViewContainerFocusToken final {
public:
	explicit constexpr ViewContainerFocusToken(ViewContainerNativeHandle value) noexcept : m_value(value) {}
	[[nodiscard]] constexpr ViewContainerNativeHandle Value() const noexcept { return m_value; }

private:
	friend constexpr bool operator==(const ViewContainerFocusToken&, const ViewContainerFocusToken&) noexcept = default;
	ViewContainerNativeHandle m_value;
};

enum class EViewContainerFocusCaptureStatus : std::uint8_t {
	Captured,
	NoFocus,
	Failed,
};

struct ViewContainerFocusCaptureResult final {
	const EViewContainerFocusCaptureStatus status{ EViewContainerFocusCaptureStatus::Failed };
	const std::optional<ViewContainerFocusToken> token;
};

enum class EViewContainerPageDetachStatus : std::uint8_t {
	Detached,
	Failed,
};

enum class EViewContainerPageReparentStatus : std::uint8_t {
	Reparented,
	Failed,
};

enum class EViewContainerPageAttachStatus : std::uint8_t {
	Attached,
	Failed,
};

enum class EViewContainerFocusRestoreStatus : std::uint8_t {
	Restored,
	Failed,
};

enum class EViewContainerPageCloseStatus : std::uint8_t {
	Closed,
	Failed,
};

//! One logical ViewContainer page. The page owns every native window it creates.
//!
//! A host is borrowed and never owns the page. Failed Detach, Reparent, or Attach
//! calls must leave that step's input state unchanged. Close is invoked at most
//! once by the pool; after a failed Close, the page destructor owns final cleanup.
class IViewContainerPage {
public:
	virtual ~IViewContainerPage() = default;

	[[nodiscard]] virtual std::string_view ContainerId() const noexcept = 0;
	[[nodiscard]] virtual ViewContainerFocusCaptureResult CaptureFocusToken() noexcept = 0;
	[[nodiscard]] virtual EViewContainerPageDetachStatus Detach(
		const ViewContainerPageHost& host) noexcept = 0;
	//! Reparents every native window owned by this page. Zero means no physical host.
	[[nodiscard]] virtual EViewContainerPageReparentStatus Reparent(
		ViewContainerNativeHandle nativeParent) noexcept = 0;
	[[nodiscard]] virtual EViewContainerPageAttachStatus Attach(
		const ViewContainerPageHost& host) noexcept = 0;
	[[nodiscard]] virtual EViewContainerFocusRestoreStatus RestoreFocusToken(
		ViewContainerFocusToken token) noexcept = 0;
	[[nodiscard]] virtual EViewContainerPageCloseStatus Close() noexcept = 0;
};

} // namespace workbench::viewcontainer
