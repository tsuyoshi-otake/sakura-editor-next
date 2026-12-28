/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "workbench/controls/COverlayScrollbar.h"

#include <windowsx.h>

#include <algorithm>
#include <utility>

namespace workbench::controls {
namespace {

constexpr wchar_t kOverlayScrollbarClass[] = L"SakuraWorkbenchOverlayScrollbar";
constexpr int kMinimumThumbDip = 20;

} // namespace

COverlayScrollbar::~COverlayScrollbar()
{
	Destroy();
}

int COverlayScrollbar::ScaleDip(int value) const noexcept
{
	return std::max(1, ::MulDiv(value, static_cast<int>(m_dpi == 0 ? 96u : m_dpi), 96));
}

bool COverlayScrollbar::EnsureClass(HINSTANCE instance)
{
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.lpfnWndProc = &COverlayScrollbar::WindowProc;
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
	windowClass.lpszClassName = kOverlayScrollbarClass;
	return ::RegisterClassExW(&windowClass) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool COverlayScrollbar::Create(cxx::WindowMessage::Handle parent, cxx::WindowMessage::Handle target,
	SetTopRowCallback setTopRow, OverlayScrollbarSource source)
{
	// Creation itself sends messages. Reserve the binding before those callbacks,
	// including the interval before WM_NCCREATE publishes the native handle.
	if (m_setTopRow || parent == nullptr || target == nullptr || !setTopRow) return false;
	auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (instance == nullptr) instance = ::GetModuleHandleW(nullptr);
	if (!EnsureClass(instance)) return false;
	const auto binding = std::make_shared<const SetTopRowCallback>(std::move(setTopRow));
	m_setTopRow = binding;
	m_parent = parent;
	m_target = target;
	m_source = source;
	const auto window = ::CreateWindowExW(0, kOverlayScrollbarClass, L"", WS_CHILD | WS_CLIPSIBLINGS,
		0, 0, 0, 0, parent, nullptr, instance, this);
	// Parent notification can already have destroyed or replaced this child.
	// Complete only the binding that started this creation.
	if (window == nullptr && m_setTopRow == binding) Detach();
	return StillBound(window, this, binding);
}

void COverlayScrollbar::Destroy() noexcept
{
	const auto window = m_window;
	Detach();
	if (!window) return;
	if (::GetCapture() == window) ::ReleaseCapture();
	::DestroyWindow(window);
}

void COverlayScrollbar::Detach() noexcept
{
	if (m_window && ::GetWindowLongPtrW(m_window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this)) {
		::SetWindowLongPtrW(m_window, GWLP_USERDATA, 0);
	}
	m_window = nullptr;
	m_parent = nullptr;
	m_target = nullptr;
	m_source = OverlayScrollbarSource::TargetWindowBar;
	m_bounds = RECT{};
	m_hasBounds = false;
	m_hideNativeBar = false;
	m_scrollModel.reset();
	m_hover = false;
	m_trackingMouseLeave = false;
	m_dragging = false;
	m_thumbGrabOffset = 0;
	m_setTopRow.reset();
}

void COverlayScrollbar::SetScrollModel(const OverlayScrollbarModel& model) noexcept
{
	m_scrollModel = NormalizeOverlayScrollbarModel(model);
}

COverlayScrollbar::Layout COverlayScrollbar::GetLayout() const noexcept
{
	Layout layout;
	if (m_target == nullptr || m_window == nullptr) return layout;
	if (m_source == OverlayScrollbarSource::ExplicitModel) {
		if (!m_scrollModel) return layout;
		const auto model = NormalizeOverlayScrollbarModel(*m_scrollModel);
		layout.contentExtent = model.contentExtent;
		layout.viewportExtent = model.viewportExtent;
		layout.offset = model.offset;
	} else {
		SCROLLINFO info{ sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS };
		const int bar = m_source == OverlayScrollbarSource::ScrollbarControl
			? SB_CTL : (IsHorizontal() ? SB_HORZ : SB_VERT);
		if (!::GetScrollInfo(m_target, bar, &info)) return layout;
		layout.contentExtent = std::max(0, info.nMax - info.nMin + 1);
		layout.viewportExtent = std::max(1, static_cast<int>(info.nPage));
		layout.offset = info.nPos - info.nMin;
	}
	layout.maximumOffset = std::max(0, layout.contentExtent - layout.viewportExtent);
	layout.offset = std::clamp(layout.offset, 0, layout.maximumOffset);
	RECT client{};
	if (!::GetClientRect(m_window, &client)) return layout;
	const int extent = IsHorizontal() ? (client.right - client.left) : (client.bottom - client.top);
	if (extent <= 0) return layout;
	layout.track = client;
	if (layout.maximumOffset == 0) return layout;
	const int minimumThumb = std::min(extent, ScaleDip(kMinimumThumbDip));
	const int proportionalThumb = static_cast<int>(
		(static_cast<long long>(extent) * layout.viewportExtent)
			/ std::max(1, layout.contentExtent));
	const int thumbExtent = std::clamp(std::max(minimumThumb, proportionalThumb), 1, extent);
	const int travel = extent - thumbExtent;
	const int offset = static_cast<int>(
		(static_cast<long long>(travel) * layout.offset) / layout.maximumOffset);
	layout.thumb = IsHorizontal()
		? RECT{ client.left + offset, client.top, client.left + offset + thumbExtent, client.bottom }
		: RECT{ client.left, client.top + offset, client.right, client.top + offset + thumbExtent };
	layout.scrollable = true;
	return layout;
}

void COverlayScrollbar::Paint(HDC dc) const
{
	const auto layout = GetLayout();
	if (dc == nullptr) return;
	const bool active = m_hover || m_dragging;
	if (const HBRUSH background = ::CreateSolidBrush(m_colors.Track(active));
		background != nullptr) {
		::FillRect(dc, &layout.track, background);
		::DeleteObject(background);
	}
	if (!layout.scrollable) return;
	const RECT thumb = layout.thumb;
	const COLORREF thumbColor = m_colors.Thumb(m_hover, m_dragging);
	if (const HBRUSH thumbBrush = ::CreateSolidBrush(thumbColor);
		thumbBrush != nullptr) {
		::FillRect(dc, &thumb, thumbBrush);
		::DeleteObject(thumbBrush);
	}
}

void COverlayScrollbar::UpdateHover(POINT point)
{
	const auto layout = GetLayout();
	const bool hover = layout.scrollable && ::PtInRect(&layout.thumb, point) != FALSE;
	if (m_hover != hover) {
		m_hover = hover;
		Invalidate();
	}
	if (hover && !m_trackingMouseLeave && m_window != nullptr) {
		TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, m_window, 0 };
		m_trackingMouseLeave = ::TrackMouseEvent(&tracking) != FALSE;
	}
}

void COverlayScrollbar::EndDrag(bool releaseCapture) noexcept
{
	const bool wasInteractive = m_dragging;
	m_dragging = false;
	m_thumbGrabOffset = 0;
	if (wasInteractive) Invalidate();
	if (releaseCapture && m_window != nullptr && ::GetCapture() == m_window) ::ReleaseCapture();
}

bool COverlayScrollbar::StillBound(cxx::WindowMessage::Handle window,
	const COverlayScrollbar* owner, const ScrollBinding& binding) noexcept
{
	return window && binding && ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(owner)
		&& owner->m_window == window && owner->m_setTopRow == binding;
}

void COverlayScrollbar::ScrollToPosition(int position)
{
	const auto window = m_window;
	const auto binding = m_setTopRow;
	if (!binding) return;
	const auto layout = GetLayout();
	(*binding)(std::clamp(position, 0, layout.maximumOffset));
	if (StillBound(window, this, binding)) Update();
}

void COverlayScrollbar::DragTo(int pointerPosition)
{
	if (!m_dragging) return;
	const auto layout = GetLayout();
	if (!layout.scrollable) {
		EndDrag(true);
		return;
	}
	const int thumbExtent = IsHorizontal()
		? (layout.thumb.right - layout.thumb.left) : (layout.thumb.bottom - layout.thumb.top);
	const int trackExtent = IsHorizontal()
		? (layout.track.right - layout.track.left) : (layout.track.bottom - layout.track.top);
	const int travel = trackExtent - thumbExtent;
	if (travel <= 0) return;
	const int trackOrigin = static_cast<int>(IsHorizontal() ? layout.track.left : layout.track.top);
	const int position = std::clamp(pointerPosition - m_thumbGrabOffset - trackOrigin, 0, travel);
	ScrollToPosition(static_cast<int>((static_cast<long long>(layout.maximumOffset) * position) / travel));
}

cxx::WindowMessage::Handle COverlayScrollbar::ScrolledWindow() const noexcept
{
	// A hidden ScrollbarControl target only stores metadata, so focus and wheel
	// input belong to its owner. Other sources use the target as the surface.
	return m_source == OverlayScrollbarSource::ScrollbarControl ? m_parent : m_target;
}

void COverlayScrollbar::Invalidate() const noexcept
{
	if (m_window != nullptr) ::InvalidateRect(m_window, nullptr, FALSE);
}

void COverlayScrollbar::Update()
{
	if (m_window == nullptr || m_target == nullptr || m_parent == nullptr) return;
	if (m_source == OverlayScrollbarSource::ScrollbarControl) {
		// The control stays alive as the scroll model and stops being drawn.
		if ((::GetWindowLongPtrW(m_target, GWL_STYLE) & WS_VISIBLE) != 0) {
			::ShowWindow(m_target, SW_HIDE);
		}
	} else {
		const LONG_PTR style = ::GetWindowLongPtrW(m_target, GWL_STYLE);
		// Native list controls used with an explicit presentation model can opt
		// into the same suppression. Pure pixel-model surfaces (for example the
		// Markdown preview) deliberately leave their target untouched.
		if ((m_source == OverlayScrollbarSource::TargetWindowBar || m_hideNativeBar)
			&& (style & (WS_HSCROLL | WS_VSCROLL)) != 0) {
			(void)::ShowScrollBar(m_target, SB_BOTH, FALSE);
		}
		// The workbench may lay out a page while its parent ViewContainer is hidden.
		// Keep the target control's own visibility state as the source of truth:
		// IsWindowVisible would include the hidden parent and suppress the overlay
		// until an unrelated layout pass.
		if ((::GetWindowLongPtrW(m_target, GWL_STYLE) & WS_VISIBLE) == 0) {
			::ShowWindow(m_window, SW_HIDE);
			return;
		}
	}
	RECT client{};
	if (m_hasBounds) {
		client = m_bounds;
	} else {
		if (!::GetClientRect(m_target, &client)) return;
		(void)::MapWindowPoints(m_target, m_parent, reinterpret_cast<LPPOINT>(&client), 2);
	}
	const int clientWidth = std::max(0, static_cast<int>(client.right - client.left));
	const int clientHeight = std::max(0, static_cast<int>(client.bottom - client.top));
	if (clientWidth <= 0 || clientHeight <= 0) {
		::ShowWindow(m_window, SW_HIDE);
		return;
	}
	if (m_source == OverlayScrollbarSource::ScrollbarControl) {
		// The editor reserves the platform scrollbar rectangle for its hidden
		// SCROLLINFO authority. Cover that complete rectangle so pixels from the
		// former native control cannot survive beside the thin VS Code slider.
		::SetWindowPos(m_window, HWND_TOP, static_cast<int>(client.left),
			static_cast<int>(client.top), clientWidth, clientHeight,
			SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
	}
	else if (IsHorizontal()) {
		const int overlayHeight = std::min(OverlayScrollbarThickness(m_dpi), clientHeight);
		::SetWindowPos(m_window, HWND_TOP, static_cast<int>(client.left),
			static_cast<int>(client.bottom) - overlayHeight, clientWidth, overlayHeight,
			SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
	} else {
		const int overlayWidth = std::min(OverlayScrollbarThickness(m_dpi), clientWidth);
		::SetWindowPos(m_window, HWND_TOP, static_cast<int>(client.right) - overlayWidth,
			static_cast<int>(client.top), overlayWidth, clientHeight,
			SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
	}
	const bool show = m_source == OverlayScrollbarSource::ScrollbarControl
		|| GetLayout().scrollable;
	::ShowWindow(m_window, show ? SW_SHOWNOACTIVATE : SW_HIDE);
	if (!show) {
		m_hover = false;
		m_trackingMouseLeave = false;
		EndDrag(true);
		return;
	}
	Invalidate();
}

LRESULT CALLBACK COverlayScrollbar::WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		auto* owner = static_cast<COverlayScrollbar*>(create->lpCreateParams);
		if (owner == nullptr || owner->m_window || !owner->m_setTopRow) return FALSE;
		const auto data = reinterpret_cast<LONG_PTR>(owner);
		::SetWindowLongPtrW(window, GWLP_USERDATA, data);
		if (::GetWindowLongPtrW(window, GWLP_USERDATA) != data) return FALSE;
		owner->m_window = window;
	}
	auto* self = reinterpret_cast<COverlayScrollbar*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (self == nullptr) return ::DefWindowProcW(window, message, wParam, lParam);
	switch (message) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(window, &paint);
		self->Paint(dc);
		::EndPaint(window, &paint);
		return 0;
	}
	case WM_MOUSEMOVE: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		self->UpdateHover(point);
		self->DragTo(self->IsHorizontal() ? point.x : point.y);
		return 0;
	}
	case WM_MOUSELEAVE:
		self->m_trackingMouseLeave = false;
		if (!self->m_dragging && self->m_hover) {
			self->m_hover = false;
			self->Invalidate();
		}
		return 0;
	case WM_LBUTTONDOWN: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const auto layout = self->GetLayout();
		if (!layout.scrollable) return 0;
		const auto binding = self->m_setTopRow;
		::SetFocus(self->ScrolledWindow());
		if (!StillBound(window, self, binding)) return 0;
		const int pointer = self->IsHorizontal() ? point.x : point.y;
		const int thumbStart = static_cast<int>(self->IsHorizontal() ? layout.thumb.left : layout.thumb.top);
		const int thumbEnd = static_cast<int>(self->IsHorizontal() ? layout.thumb.right : layout.thumb.bottom);
		if (pointer >= thumbStart && pointer < thumbEnd) {
			self->m_dragging = true;
			self->m_thumbGrabOffset = pointer - thumbStart;
		} else {
			const int extent = self->IsHorizontal()
				? layout.track.right - layout.track.left : layout.track.bottom - layout.track.top;
			const int thumbExtent = thumbEnd - thumbStart;
			const int origin = self->IsHorizontal() ? layout.track.left : layout.track.top;
			const int travel = extent - thumbExtent;
			const int sliderPosition = std::clamp(pointer - origin - thumbExtent / 2, 0, travel);
			self->ScrollToPosition(travel > 0
				? static_cast<int>((static_cast<long long>(layout.maximumOffset) * sliderPosition) / travel)
				: 0);
			if (!StillBound(window, self, binding)) return 0;
			self->m_dragging = true;
			self->m_thumbGrabOffset = thumbExtent / 2;
		}
		::SetCapture(window);
		if (!StillBound(window, self, binding)) return 0;
		if (::GetCapture() != window) {
			self->EndDrag(false);
			return 0;
		}
		self->UpdateHover(point);
		self->Invalidate();
		return 0;
	}
	case WM_LBUTTONUP:
		self->EndDrag(true);
		return 0;
	case WM_CAPTURECHANGED:
		self->EndDrag(false);
		return 0;
	case WM_CANCELMODE:
		self->EndDrag(true);
		return 0;
	case WM_MOUSEWHEEL: {
		const auto binding = self->m_setTopRow;
		if (const auto scrolled = self->ScrolledWindow()) {
			cxx::WindowMessage::Send<void>(scrolled, message, wParam, lParam);
		}
		if (StillBound(window, self, binding)) self->Update();
		return 0;
	}
	case WM_NCDESTROY:
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		if (self->m_window == window) self->Detach();
		break;
	default:
		break;
	}
	return ::DefWindowProcW(window, message, wParam, lParam);
}

} // namespace workbench::controls
