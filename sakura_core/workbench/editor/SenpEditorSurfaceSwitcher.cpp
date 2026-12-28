/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "cxx/WindowMessage.hpp"
#include "workbench/editor/SenpEditorSurfaceSwitcher.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

namespace workbench::editor {
namespace { constexpr wchar_t kSurfaceOwner[] = L"Sakura.Senp.EditorSurfaceOwner"; }

struct SenpEditorSurfaceSwitcher::Impl final {
private:
	friend class SenpEditorSurfaceSwitcher;
	class Surface final {
		friend struct Impl;
		friend class SenpEditorSurfaceSwitcher;
		BorrowedEditorSurface native;
		cxx::WindowMessage::Handle focus;
		RECT bounds{};
		bool positioned{};
	public:
		explicit Surface(BorrowedEditorSurface view) noexcept
			: native(view), focus(view.Focus() ? view.Focus() : view.Window()) {}
	};
	SenpReadonlyWorkbench& workbench;
	cxx::WindowMessage::Handle parent{};
	std::map<std::string, Surface, std::less<>> surfaces;
	RECT bounds{};
	std::string presented;
	bool closed{}, visible{ true }, hasBounds{}, projecting{}, projectedVisible{};
public:
	Impl(SenpReadonlyWorkbench& value, cxx::WindowMessage::Handle window) : workbench(value), parent(window) {}
private:
	bool CanRegister(BorrowedEditorSurface view) const noexcept {
		return view.BelongsTo(parent) && !::GetPropW(view.Window(), kSurfaceOwner);
	}
	bool Valid(const Surface& surface) const noexcept {
		return surface.native.BelongsTo(parent) && ::GetPropW(surface.native.Window(), kSurfaceOwner) == this;
	}
	bool OwnsFocus(const Surface& surface, cxx::WindowMessage::Handle focus) const noexcept {
		return Valid(surface) && surface.native.Contains(focus);
	}
	void CaptureFocus() noexcept {
		const auto found = surfaces.find(presented);
		if (found != surfaces.end() && OwnsFocus(found->second, ::GetFocus())) found->second.focus = ::GetFocus();
	}
	void HideAll() noexcept {
		CaptureFocus();
		bool ownedFocus = false;
		for (const auto& [id, surface] : surfaces) {
			ownedFocus = ownedFocus || OwnsFocus(surface, ::GetFocus());
			if (Valid(surface)) ::ShowWindow(surface.native.Window(), SW_HIDE);
		}
		if (ownedFocus && ::IsWindow(parent)) ::SetFocus(parent);
	}
	void Repaint() const noexcept {
		// Invalidate the vacated rectangle too. A new smaller/moved rectangle alone
		// cannot repair pixels outside its own bounds.
		if (::IsWindow(parent)) ::RedrawWindow(parent, nullptr, nullptr,
			RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
	}
	void Release(Surface& surface) const noexcept {
		if (Valid(surface)) ::RemovePropW(surface.native.Window(), kSurfaceOwner);
	}
	void FinishClose() noexcept {
		projecting = true;
		HideAll();
		for (auto& [id, surface] : surfaces) Release(surface);
		surfaces.clear(); presented.clear(); Repaint();
		projecting = false;
	}
	void FinishProjection() noexcept {
		projecting = false;
		if (closed) FinishClose();
	}
	SenpSurfaceProjection Present(const Surface& target, bool transferFocus, bool changed) {
		// Each synchronous window operation may request closure. FinishProjection
		// owns the registrations until this presentation returns.
		if (visible) {
			::ShowWindow(target.native.Window(), SW_SHOWNA);
			if (closed) return SenpSurfaceProjection::Closed;
			if (transferFocus) {
				const auto desired = OwnsFocus(target, target.focus) ? target.focus : target.native.Window();
				::SetFocus(desired);
			}
		} else if (transferFocus) ::SetFocus(parent);
		if (changed) Repaint();
		return closed ? SenpSurfaceProjection::Closed : SenpSurfaceProjection::Applied;
	}
	SenpSurfaceProjection Project(bool focus, std::optional<std::string_view> requested = {}) {
		if (closed) return SenpSurfaceProjection::Closed;
		if (projecting) return SenpSurfaceProjection::Unavailable;
		projecting = true;
		struct Reset final { Impl& state; ~Reset() { state.FinishProjection(); } } reset{ *this };
		// An active-input notification can unbind a surface synchronously.
		// Keep the projection guard through both the core change and HWND work.
		if (requested) {
			const auto status = workbench.Show(*requested);
			if (closed) return SenpSurfaceProjection::Closed;
			if (status != SenpReadonlyStatus::Succeeded) return SenpSurfaceProjection::Unavailable;
		}
		const auto snapshot = workbench.Snapshot();
		bool changed = false;
		// Prune registrations only after the core owns a committed close. Never
		// destroy a borrowed native control while its owner may be in a callback.
		for (auto it = surfaces.begin(); it != surfaces.end();) {
			const bool exists = std::ranges::any_of(snapshot.group.inputs, [&](const auto& input) {
				return input.descriptor.inputId == it->first;
			});
			if (!exists) {
				if (OwnsFocus(it->second, ::GetFocus())) ::SetFocus(parent);
				if (Valid(it->second)) ::ShowWindow(it->second.native.Window(), SW_HIDE);
				if (closed) return SenpSurfaceProjection::Closed;
				Release(it->second); changed = true;
				it = surfaces.erase(it);
			} else ++it;
		}
		const auto target = snapshot.group.activeInputId ? surfaces.find(*snapshot.group.activeInputId) : surfaces.end();
		if (target == surfaces.end() || !Valid(target->second)) {
			changed = changed || !presented.empty();
			HideAll();
			presented.clear();
			projectedVisible = false;
			if (changed) Repaint();
			if (closed) return SenpSurfaceProjection::Closed;
			return snapshot.group.activeInputId ? SenpSurfaceProjection::Unavailable : SenpSurfaceProjection::Empty;
		}
		const auto old = surfaces.find(presented);
		const bool transferFocus = focus || (old != surfaces.end() && OwnsFocus(old->second, ::GetFocus()));
		changed = changed || presented != target->first || projectedVisible != visible;
		CaptureFocus();
		for (const auto& [id, surface] : surfaces) {
			if (Valid(surface) && (id != target->first || !visible)) ::ShowWindow(surface.native.Window(), SW_HIDE);
			if (closed) return SenpSurfaceProjection::Closed;
		}
		const bool move = hasBounds && (!target->second.positioned || !::EqualRect(&target->second.bounds, &bounds));
		if (move && !::SetWindowPos(target->second.native.Window(), nullptr, bounds.left, bounds.top,
			bounds.right - bounds.left, bounds.bottom - bounds.top,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS)) {
			HideAll(); presented.clear(); Repaint();
			return SenpSurfaceProjection::Unavailable;
		}
		if (closed) return SenpSurfaceProjection::Closed;
		if (move) { target->second.bounds = bounds; target->second.positioned = true; changed = true; }
		presented = target->first;
		projectedVisible = visible;
		return Present(target->second, transferFocus, changed);
	}
};

SenpEditorSurfaceSwitcher::SenpEditorSurfaceSwitcher(SenpReadonlyWorkbench& workbench, cxx::WindowMessage::Handle parent)
	: m_impl(std::make_unique<Impl>(workbench, parent)) {}
SenpEditorSurfaceSwitcher::~SenpEditorSurfaceSwitcher() { Close(); }
bool SenpEditorSurfaceSwitcher::Bind(std::string inputId, BorrowedEditorSurface surface)
{
	auto& state = *m_impl;
	if (state.closed || state.projecting || state.surfaces.size() >= SenpReadonlyWorkbench::kMaximumInputs + 1
		|| !state.CanRegister(surface) || state.surfaces.contains(inputId)
		|| (surface.Focus() && !surface.Contains(surface.Focus()))) return false;
	const auto snapshot = state.workbench.Snapshot();
	if (!std::ranges::any_of(snapshot.group.inputs, [&](const auto& input) { return input.descriptor.inputId == inputId; })
		|| std::ranges::any_of(state.surfaces, [&](const auto& entry) { return entry.second.native.Window() == surface.Window(); })) return false;
	// Finish allocating the registration before publishing native ownership.
	const auto [entry, inserted] = state.surfaces.try_emplace(std::move(inputId), surface);
	if (!inserted) return false;
	if (::SetPropW(surface.Window(), kSurfaceOwner, &state)) return true;
	state.surfaces.erase(entry);
	return false;
}
bool SenpEditorSurfaceSwitcher::Replace(std::string_view inputId, BorrowedEditorSurface surface) noexcept
{
	auto& state = *m_impl;
	const auto found = state.surfaces.find(inputId);
	if (state.closed || state.projecting || found == state.surfaces.end()
		|| !state.CanRegister(surface) || !surface.Contains(surface.Focus())) return false;
	if (!::SetPropW(surface.Window(), kSurfaceOwner, &state)) return false;
	state.projecting = true;
	auto old = found->second;
	found->second = Impl::Surface(surface);
	if (state.presented == inputId) state.presented.clear();
	if (state.Valid(old)) {
		::ShowWindow(old.native.Window(), SW_HIDE);
		state.Release(old);
	}
	state.FinishProjection();
	return true;
}
bool SenpEditorSurfaceSwitcher::Unbind(std::string_view inputId) noexcept
{
	auto& state = *m_impl;
	if (state.projecting) return false;
	const auto found = state.surfaces.find(inputId);
	if (found == state.surfaces.end()) return true;
	state.projecting = true;
	struct Reset final { Impl& state; ~Reset() { state.FinishProjection(); } } reset{ state };
	if (state.OwnsFocus(found->second, ::GetFocus())) ::SetFocus(state.parent);
	if (state.Valid(found->second)) ::ShowWindow(found->second.native.Window(), SW_HIDE);
	state.Release(found->second);
	state.surfaces.erase(found);
	if (state.presented == inputId) state.presented.clear();
	state.Repaint();
	return true;
}
SenpSurfaceProjection SenpEditorSurfaceSwitcher::Show(std::string_view inputId, bool focus) noexcept
{
	auto& state = *m_impl;
	if (state.closed) return SenpSurfaceProjection::Closed;
	const auto found = state.surfaces.find(inputId);
	if (state.projecting || found == state.surfaces.end() || !state.Valid(found->second)) return SenpSurfaceProjection::Unavailable;
	return platform::foundation::CallbackBoundary::Invoke([&] { return state.Project(focus, inputId); },
		[&]() noexcept { Close(); return SenpSurfaceProjection::Unavailable; });
}
SenpSurfaceProjection SenpEditorSurfaceSwitcher::Apply(bool focus) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] { return m_impl->Project(focus); },
		[&]() noexcept { Close(); return SenpSurfaceProjection::Unavailable; });
}
SenpSurfaceProjection SenpEditorSurfaceSwitcher::Layout(RECT bounds) noexcept
{
	if (bounds.right < bounds.left || bounds.bottom < bounds.top
		|| static_cast<long long>(bounds.right) - bounds.left > INT_MAX
		|| static_cast<long long>(bounds.bottom) - bounds.top > INT_MAX) return SenpSurfaceProjection::Unavailable;
	m_impl->bounds = bounds;
	m_impl->hasBounds = true;
	return Apply();
}
void SenpEditorSurfaceSwitcher::SetVisible(bool visible) noexcept
{
	if (m_impl->closed || m_impl->visible == visible) return;
	m_impl->visible = visible;
	(void)Apply();
}
void SenpEditorSurfaceSwitcher::Close() noexcept
{
	if (m_impl->closed) return;
	m_impl->closed = true;
	if (!m_impl->projecting) m_impl->FinishClose();
}

} // namespace workbench::editor
