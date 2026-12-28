/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "workbench/layout/WorkbenchLayoutStateTypes.h"
#include "workbench/viewcontainer/IViewContainerPageProjection.h"
#include "workbench/viewcontainer/ViewContainerPageRegistry.h"
#include "workbench/viewcontainer/ViewPaneLayout.h"
#include "cxx/WindowMessage.hpp"
#include <functional>
#include <utility>

namespace workbench::viewcontainer {

//! Native body implementation selected by product composition. A package never
//! receives this port or an HWND. A body owns its root and all descendants;
//! Close is idempotent, and destruction completes cleanup after failed Create.
class ISenpViewBody {
public:
	virtual ~ISenpViewBody() = default;
	[[nodiscard]] virtual cxx::WindowMessage::Handle Window() const noexcept = 0;
	[[nodiscard]] bool MountedIn(cxx::WindowMessage::Handle parent) const noexcept
	{
		const auto window = Window();
		return ::IsWindow(window) && parent && ::GetParent(window) == parent;
	}
	virtual void Layout(const RECT& bounds, unsigned int dpi) noexcept = 0;
	virtual void SetVisible(bool visible) noexcept = 0;
	virtual void SetPalette(const theme::ThemePalette& palette, layout::EViewContainerLocation location) noexcept = 0;
	[[nodiscard]] virtual bool Focus() noexcept = 0;
	[[nodiscard]] virtual bool PreTranslate(MSG& message) noexcept = 0;
	virtual void Close() noexcept = 0;
};

//! Immutable value; construction validates nothing here (ValidActions in the
//! .cpp is the acceptance boundary), but every field is set exactly once so a
//! title action can never be mutated in place after being handed to a pane.
struct SenpViewTitleAction final {
	SenpViewTitleAction(std::string commandId, std::wstring title, std::wstring icon, bool enabled = true) noexcept
		: m_commandId(std::move(commandId)), m_title(std::move(title)), m_icon(std::move(icon)), m_enabled(enabled) {}
	[[nodiscard]] const std::string& CommandId() const noexcept { return m_commandId; }
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] const std::wstring& Icon() const noexcept { return m_icon; }
	[[nodiscard]] bool Enabled() const noexcept { return m_enabled; }
private:
	std::string m_commandId;
	std::wstring m_title;
	std::wstring m_icon;
	bool m_enabled{ true };
	// A hidden friend is found by argument-dependent lookup regardless of which
	// access section declares it, so it sits beside the private state it
	// compares instead of in the accessor API above.
	[[nodiscard]]
	friend bool operator==(const SenpViewTitleAction&, const SenpViewTitleAction&) = default;
};
//! A body borrows its parent and owns the notifications until its first
//! terminal transition. Reentrant interaction can release the body.
class SenpViewBodyHost final {
public:
	SenpViewBodyHost() = default;
	SenpViewBodyHost(cxx::WindowMessage::Handle parent, std::function<void()> changed,
		std::function<void()> failed = {}) noexcept
		: m_parent(parent), m_interactionChanged(std::move(changed)), m_projectionFailed(std::move(failed)) {}
	SenpViewBodyHost(SenpViewBodyHost&&) noexcept = default;
	SenpViewBodyHost& operator=(SenpViewBodyHost&&) noexcept = default;
	[[nodiscard]] cxx::WindowMessage::Handle Parent() const noexcept { return m_parent; }
	//! Report focus and pointer entry/exit after a descendant changes state.
	//! The projection coalesces these into a single posted UI update.
	void NotifyInteraction() const { if (const auto notify = m_interactionChanged) notify(); }
	//! Stop interactions before teardown. A failure may report once after
	//! cleanup. The callback must not throw or destroy the calling body.
	[[nodiscard]] std::function<void()> DetachNotifications() noexcept {
		auto report = std::exchange(m_projectionFailed, {});
		m_interactionChanged = {};
		return report;
	}
private:
	cxx::WindowMessage::Handle m_parent{};
	std::function<void()> m_interactionChanged;
	std::function<void()> m_projectionFailed;
};
using SenpViewBodyFactory = std::function<std::unique_ptr<ISenpViewBody>(SenpViewBodyHost host)>;
class SenpNativeViewDefinition final {
public:
	SenpNativeViewDefinition(layout::WorkbenchViewDescriptor view, SenpViewBodyFactory factory,
		std::vector<SenpViewTitleAction> titleActions = {}, bool collapsed = false,
		int preferred = 180, int minimum = kViewPaneMinimumBodyDip) noexcept
		: descriptor(std::move(view)), createBody(std::move(factory)), actions(std::move(titleActions)),
		  initiallyCollapsed(collapsed), preferredBodyDip(preferred), minimumBodyDip(minimum) {}
	[[nodiscard]] const auto& Descriptor() const noexcept { return descriptor; }
private:
	friend class CSenpViewContainers;
	layout::WorkbenchViewDescriptor descriptor;
	SenpViewBodyFactory createBody;
	std::vector<SenpViewTitleAction> actions;
	bool initiallyCollapsed;
	int preferredBodyDip;
	int minimumBodyDip;
};

//! Borrowed staging window for inactive views. Never use a stale parent to
//! create or detach a pane after the host has been torn down.
class SenpParkingParent final {
public:
	SenpParkingParent() = default;
	explicit SenpParkingParent(cxx::WindowMessage::Handle window) noexcept : m_window(window) {}
	[[nodiscard]] cxx::WindowMessage::Handle Window() const noexcept {
		return ::IsWindow(m_window) ? m_window : nullptr;
	}
private:
	cxx::WindowMessage::Handle m_window{};
};

class SenpViewContainerOptions final {
public:
	SenpViewContainerOptions(cxx::WindowMessage::Handle parent, layout::WorkbenchContributionOwner contribution,
		std::vector<layout::WorkbenchViewContainerDescriptor> destinations, std::vector<SenpNativeViewDefinition> definitions,
		std::function<bool(std::string_view)> focus, std::function<bool(std::string_view, std::string_view)> command) noexcept
		: parkingParent(parent), owner(std::move(contribution)), containers(std::move(destinations)),
		  views(std::move(definitions)), requestFocus(std::move(focus)), execute(std::move(command)) {}
	[[nodiscard]] const auto& Containers() const noexcept { return containers; }
	[[nodiscard]] const auto& Views() const noexcept { return views; }
private:
	friend class CSenpViewContainers;
	SenpParkingParent parkingParent;
	layout::WorkbenchContributionOwner owner;
	std::vector<layout::WorkbenchViewContainerDescriptor> containers;
	std::vector<SenpNativeViewDefinition> views;
	//! Synchronous native command/context adapters. False rejects the gesture.
	//! They must not pump messages or release the last owning projection reference.
	std::function<bool(std::string_view viewId)> requestFocus;
	std::function<bool(std::string_view viewId, std::string_view commandId)> execute;
};

enum class ESenpViewProjectionStatus : std::uint8_t {
	Applied, Invalid, Unsupported, Conflict, Failed, Stopped,
};
struct SenpViewPaneSnapshot final {
	const std::string viewId;
	const std::string containerId;
	const cxx::WindowMessage::Handle pane{};
	const cxx::WindowMessage::Handle header{};
	const cxx::WindowMessage::Handle body{};
	const bool collapsed{};
	const bool visible{};
	const int preferredBodyDip{};
};

//! UI-thread-owned native View cohort for one contribution generation. Views
//! retain their bodies across collapse, visibility changes and container moves.
//! Containers own only their mounting surfaces; closing one never destroys a
//! View already moved elsewhere. No network/runtime polling is performed here.
class CSenpViewContainers final : public std::enable_shared_from_this<CSenpViewContainers> {
public:
	//! Prepares all native resources hidden. Missing bodies fail closed; there is
	//! no placeholder provider. Factories and callbacks remain native authority.
	[[nodiscard]] static std::shared_ptr<CSenpViewContainers> Create(SenpViewContainerOptions options) noexcept;
	~CSenpViewContainers();
	CSenpViewContainers(const CSenpViewContainers&) = delete;
	CSenpViewContainers& operator=(const CSenpViewContainers&) = delete;
	[[nodiscard]] std::vector<ViewContainerPageDescriptor> PageDescriptors();
	[[nodiscard]] bool IsUsable() const noexcept;
	//! Consumes a committed workbench placement/visibility snapshot. Unsupported
	//! destinations change nothing. Native failure compensates touched parents;
	//! failed compensation closes this generation instead of exposing partial UI.
	[[nodiscard]] ESenpViewProjectionStatus ApplyLayout(const layout::WorkbenchLayoutStateSnapshot& snapshot) noexcept;
	[[nodiscard]] bool FocusView(std::string_view viewId) noexcept;
	[[nodiscard]] bool SetCollapsed(std::string_view viewId, bool collapsed) noexcept;
	[[nodiscard]] ESenpViewProjectionStatus SetTitleActions(std::string_view viewId,
		std::vector<SenpViewTitleAction> actions) noexcept;
	[[nodiscard]] std::optional<SenpViewPaneSnapshot> Snapshot(std::string_view viewId) const;
	//! Revokes callbacks before destroying body resources; retained page factories
	//! and focus tokens cannot resurrect a closed contribution generation.
	void Close() noexcept;
private:
	struct Impl;
	class Page;
	explicit CSenpViewContainers(SenpViewContainerOptions options);
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::viewcontainer
