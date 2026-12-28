/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "workbench/editor/SenpReadonlyWorkbench.h"
#include "cxx/WindowMessage.hpp"

#include <windows.h>

namespace workbench::editor {

enum class SenpSurfaceProjection : std::uint8_t { Applied, Empty, Unavailable, Closed };

//! A frame keeps ownership of both windows. The focus target must belong to
//! the borrowed surface and can be revalidated after a synchronous UI callback.
class BorrowedEditorSurface final {
public:
	BorrowedEditorSurface(cxx::WindowMessage::Handle window, cxx::WindowMessage::Handle focus) noexcept
		: m_window(window), m_focus(focus) {}
	[[nodiscard]] cxx::WindowMessage::Handle Window() const noexcept { return m_window; }
	[[nodiscard]] cxx::WindowMessage::Handle Focus() const noexcept { return m_focus; }
	[[nodiscard]] bool BelongsTo(cxx::WindowMessage::Handle parent) const noexcept {
		return ::IsWindow(parent) && ::IsWindow(m_window) && ::GetParent(m_window) == parent;
	}
	[[nodiscard]] bool Contains(cxx::WindowMessage::Handle target) const noexcept {
		return target && ::IsWindow(m_window) && (target == m_window || ::IsChild(m_window, target));
	}
private:
	cxx::WindowMessage::Handle m_window;
	cxx::WindowMessage::Handle m_focus;
};

//! Native projection of one existing editor group, with borrowed, retained surfaces.
//! Bind before Show. Unbind/Close before destroying the borrowed HWND. The frame owns
//! tabs and surface construction; this adapter owns visibility, placement and focus.
//! It never creates, clears, saves, or destroys a CEditDoc or any borrowed surface.
//! Call Apply after a coalesced core notification, including closes outside this API.
class SenpEditorSurfaceSwitcher final {
public:
	SenpEditorSurfaceSwitcher(SenpReadonlyWorkbench& workbench, cxx::WindowMessage::Handle parent);
	~SenpEditorSurfaceSwitcher();
	SenpEditorSurfaceSwitcher(const SenpEditorSurfaceSwitcher&) = delete;
	SenpEditorSurfaceSwitcher& operator=(const SenpEditorSurfaceSwitcher&) = delete;
	//! A missing focus target on first bind defaults to the root. A replacement
	//! must supply its own live target before relinquishing the previous root.
	[[nodiscard]] bool Bind(std::string inputId, BorrowedEditorSurface surface);
	//! Replace a resolved snapshot on the same Core input. A rejected replacement
	//! leaves the old window bound, and the caller retains both windows until return.
	[[nodiscard]] bool Replace(std::string_view inputId, BorrowedEditorSurface surface) noexcept;
	//! False during a synchronous projection callback: the caller retains its HWND
	//! and retries from the next UI message rather than destroying it in that callback.
	[[nodiscard]] bool Unbind(std::string_view inputId) noexcept;
	[[nodiscard]] SenpSurfaceProjection Show(std::string_view inputId, bool focus = true) noexcept;
	[[nodiscard]] SenpSurfaceProjection Apply(bool focus = false) noexcept;
	[[nodiscard]] SenpSurfaceProjection Layout(RECT bounds) noexcept;
	//! Hide the complete editor part for Panel maximization without changing active input.
	void SetVisible(bool visible) noexcept;
	void Close() noexcept;
private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::editor
