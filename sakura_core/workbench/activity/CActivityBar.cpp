/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/activity/CActivityBar.h"
#include "CSelectLang.h"
#include "workbench/IconMetrics.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CodiconsActivityIcons.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/GitHubActionsContainerIcon.h"
#include "workbench/layout/WorkbenchIds.h"
#include "util/string_ex.h"

#include <CommCtrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <exception>
#include <string>
#include <string_view>
#include <type_traits>

namespace workbench {
namespace {

constexpr wchar_t kActivityBarClass[] = L"SakuraWorkbenchActivityBar";
constexpr int kIndicatorWidthDip = 2;
constexpr UINT kLocationDefaultCommand = 1;
constexpr UINT kLocationTopCommand = 2;
constexpr UINT kLocationBottomCommand = 3;

[[nodiscard]] bool EnsureWindowClass(HINSTANCE instance)
{
	static ATOM atom = 0;
	if (atom != 0) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
	windowClass.lpfnWndProc = CActivityBar::WindowProc;
	windowClass.lpszClassName = kActivityBarClass;
	atom = ::RegisterClassExW(&windowClass);
	if (atom != 0) return true;
	if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		atom = 1;
		return true;
	}
	return false;
}

[[nodiscard]] wchar_t CodiconGlyph(std::wstring_view name) noexcept
{
	return icons::FindCodiconGlyph(name).value_or(L'\0');
}

[[nodiscard]] bool PaintFontGlyph(
	HDC dc,
	const icons::IconRect& box,
	HFONT font,
	wchar_t glyph,
	COLORREF color
) noexcept
{
	if (dc == nullptr || font == nullptr || glyph == L'\0' || box.Width() <= 0 || box.Height() <= 0) {
		return false;
	}
	const int saved = ::SaveDC(dc);
	if (saved == 0) return false;
	const HGDIOBJ oldFont = ::SelectObject(dc, font);
	if (oldFont == nullptr || oldFont == HGDI_ERROR) {
		::RestoreDC(dc, saved);
		return false;
	}
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, color);
	RECT glyphRect{ box.left, box.top, box.right, box.bottom };
	const wchar_t text[] = { glyph, L'\0' };
	const int drawn = ::DrawTextW(dc, text, 1, &glyphRect,
		DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
	::RestoreDC(dc, saved);
	return drawn != 0;
}

/*
	The hand-drawn vector paths remain only as the explicit fallback for Sakura's own containers
	when codicon.ttf could not be registered. Keyed by container id rather than by an enum so
	that adding a container never means teaching this function a second identity system.
*/
[[nodiscard]] bool PaintBuiltinGlyph(
	HDC dc, const icons::IconRect& box, std::string_view containerId, COLORREF color) noexcept
{
	if (containerId == layout::ids::viewContainer::Explorer) {
		icons::codicons::DrawFiles(dc, box, color);
		return true;
	}
	if (containerId == layout::ids::viewContainer::SourceControl) {
		icons::codicons::DrawSourceControl(dc, box, color);
		return true;
	}
	return false;
}

/*
	Fallback for a built-in ViewContainer without a bundled glyph. A blank square is
	indistinguishable from a broken button, so the container's initial is drawn.
*/
[[nodiscard]] bool PaintInitialTile(
	HDC dc, const icons::IconRect& box, std::wstring_view label, COLORREF color, unsigned int dpi) noexcept
{
	if (dc == nullptr || label.empty() || box.Width() <= 0 || box.Height() <= 0) return false;
	LOGFONTW description{};
	description.lfHeight = -ActivityBarModel::ScaleDip(14, dpi);
	description.lfWeight = FW_SEMIBOLD;
	description.lfCharSet = DEFAULT_CHARSET;
	description.lfQuality = CLEARTYPE_QUALITY;
	description.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
	const HFONT font = ::CreateFontIndirectW(&description);
	if (font == nullptr) return false;
	const int saved = ::SaveDC(dc);
	if (saved == 0) {
		::DeleteObject(font);
		return false;
	}
	::SelectObject(dc, font);
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, color);
	RECT bounds{ box.left, box.top, box.right, box.bottom };
	const wchar_t initial[] = { static_cast<wchar_t>(::towupper(label.front())), L'\0' };
	const int drawn = ::DrawTextW(dc, initial, 1, &bounds,
		DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
	::RestoreDC(dc, saved);
	::DeleteObject(font);
	return drawn != 0;
}

} // namespace

ActivityBarPalette ActivityBarPalette::Dark() noexcept
{
	return {};
}

ActivityBarPalette ActivityBarPalette::Light() noexcept
{
	return {
		.background = RGB(245, 245, 245),
		.hoverBackground = RGB(230, 230, 230),
		.pressedBackground = RGB(210, 210, 210),
		.selectedBackground = RGB(225, 225, 225),
		.activeIndicator = RGB(0, 95, 184),
		.icon = RGB(92, 101, 115),
		.activeIcon = RGB(31, 35, 41),
		.disabledIcon = RGB(150, 150, 150),
		.focusBorder = RGB(0, 0, 0),
		.border = RGB(0xCD, 0xD2, 0xDB),
	};
}

ActivityBarPalette ActivityBarPalette::HighContrast(COLORREF window, COLORREF windowText,
	COLORREF highlight, COLORREF highlightText) noexcept
{
	return {
		.background = window,
		.hoverBackground = highlight,
		.pressedBackground = highlight,
		.selectedBackground = highlight,
		.activeIndicator = highlightText,
		.icon = windowText,
		.activeIcon = highlightText,
		.disabledIcon = windowText,
		.focusBorder = highlightText,
		.border = windowText,
		.highContrast = true,
	};
}

// Pin the selected callback across projection, self-replacement or destruction.
// An in-progress gesture cannot dispatch recursively into the same registration.
template<class Callback>
class CActivityBar::Request final {
public:
	explicit Request(Callback callback) : m_callback(std::move(callback)) {}

	template<class... Args>
	[[nodiscard]] bool Invoke(Args&&... args) noexcept
	{
		if (m_running) return false;
		m_running = true;
		const bool delivered = platform::foundation::CallbackBoundary::Try([&] {
			m_callback(std::forward<Args>(args)...);
		});
		m_running = false;
		return delivered;
	}

private:
	const Callback m_callback;
	bool m_running = false;
};

CActivityBar::CActivityBar(ToggleRequestCallback onToggleRequest)
{
	SetToggleRequestCallback(std::move(onToggleRequest));
}

void CActivityBar::SetToggleRequestCallback(ToggleRequestCallback callback)
{
	m_onToggleRequest = callback ? std::make_shared<Request<ToggleRequestCallback>>(std::move(callback)) : nullptr;
}

void CActivityBar::SetGlobalActionCallback(GlobalActionCallback callback)
{
	m_onGlobalAction = callback ? std::make_shared<Request<GlobalActionCallback>>(std::move(callback)) : nullptr;
}

void CActivityBar::SetContainerDragCallback(ContainerDragCallback callback)
{
	m_onContainerDrag = callback ? std::make_shared<Request<ContainerDragCallback>>(std::move(callback)) : nullptr;
}

void CActivityBar::SetLocationRequestCallback(LocationRequestCallback callback)
{
	m_onLocationRequest = callback ? std::make_shared<Request<LocationRequestCallback>>(std::move(callback)) : nullptr;
}

CActivityBar::~CActivityBar()
{
	m_accessibilityLifetime->Invalidate();
	Destroy();
}

void CActivityBar::SetLocation(ActivityBarLocation location) noexcept
{
	switch (location) {
	case ActivityBarLocation::Default:
		m_location = location;
		m_model.SetOrientation(ActivityBarOrientation::Vertical);
		break;
	case ActivityBarLocation::Top:
	case ActivityBarLocation::Bottom:
		m_location = location;
		m_model.SetOrientation(ActivityBarOrientation::Horizontal);
		break;
	default:
		// The settings boundary is typed, but callers can still manufacture an
		// invalid enum. Fail closed to the supported VS Code default.
		m_location = ActivityBarLocation::Default;
		m_model.SetOrientation(ActivityBarOrientation::Vertical);
		break;
	}
	UpdateTooltipRects();
	Invalidate();
}

bool CActivityBar::Create(cxx::WindowMessage::Handle parent, HINSTANCE instance)
{
	if (m_destroyed || m_window != nullptr || parent == nullptr || instance == nullptr || !EnsureWindowClass(instance)) return false;
	m_window = ::CreateWindowExW(0, kActivityBarClass, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS,
		0, 0, 0, 0, parent, nullptr, instance, this);
	if (m_window == nullptr) return false;

	m_tooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		m_window, nullptr, instance, nullptr);
	RebuildTooltips();
	UpdateClientLayout(static_cast<unsigned int>(::GetDpiForWindow(m_window)));
	return true;
}

bool CActivityBar::Create(cxx::WindowMessage::Handle parent, HINSTANCE instance, ToggleRequestCallback onToggleRequest)
{
	SetToggleRequestCallback(std::move(onToggleRequest));
	return Create(parent, instance);
}

void CActivityBar::Destroy() noexcept
{
	if (m_destroyed || m_destroying) return;
	m_destroying = true;
	m_accessibilityLifetime->Invalidate();
	m_captureItem.clear();
	m_dragging = false;
	m_dropInsertionIndex.reset();
	m_iconFont.reset(nullptr);
	if (m_tooltip != nullptr && ::IsWindow(m_tooltip)) ::DestroyWindow(m_tooltip);
	m_tooltip = nullptr;
	if (m_window != nullptr && ::IsWindow(m_window)) ::DestroyWindow(m_window);
	m_window = nullptr;
	m_destroyed = true;
	m_destroying = false;
}

void CActivityBar::Layout(const RECT& bounds, unsigned int dpi)
{
	if (m_destroyed) return;
	const int width = std::max(0L, bounds.right - bounds.left);
	const int height = std::max(0L, bounds.bottom - bounds.top);
	m_model.SetViewport(width, height, dpi);
	if (m_window != nullptr) {
		::SetWindowPos(m_window, nullptr, bounds.left, bounds.top, width, height,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
	}
	UpdateTooltipRects();
	Invalidate();
}

void CActivityBar::SetPalette(ActivityBarPalette palette) noexcept
{
	m_palette.emplace(palette);
	Invalidate();
}

void CActivityBar::SetEntries(std::vector<ActivityBarEntry> entries)
{
	// A container the user was dragging may not exist any more.
	const auto label = CSelectLang::LoadStringW(STR_WORKBENCH_ACTIVITY_ADDITIONAL_VIEWS);
	m_model.SetEntries(std::move(entries), label.empty() ? L"Additional Views" : std::wstring(label));
	m_dropInsertionIndex.reset();
	if (!m_captureItem.empty() && !m_model.Contains(m_captureItem)) {
		m_captureItem.clear();
		m_dragging = false;
		if (m_window != nullptr && ::GetCapture() == m_window) ::ReleaseCapture();
	}
	RebuildTooltips();
	Invalidate();
}

void CActivityBar::SetSelectedItem(std::string_view containerId) noexcept
{
	m_model.SetSelectedItem(containerId);
	UpdateTooltipRects();
	Invalidate();
}

void CActivityBar::SetPressed(std::string_view containerId) noexcept
{
	m_model.SetPressedItem(containerId);
	Invalidate();
}

void CActivityBar::SetItemEnabled(std::string_view containerId, bool enabled) noexcept
{
	const auto index = m_model.IndexOf(containerId);
	if (index == ActivityBarModel::kNoIndex) return;
	const bool oldEnabled = m_model.IsEnabled(containerId);
	m_model.SetEnabled(containerId, enabled);
	UpdateTooltipRects();
	if (oldEnabled != enabled) {
		accessibility::RaiseEnabledChanged(*this, static_cast<int>(index), oldEnabled, enabled);
	}
	Invalidate();
}

void CActivityBar::SetItemVisible(std::string_view containerId, bool visible) noexcept
{
	if (m_model.IsVisible(containerId) == visible) return;
	if (!visible && m_captureItem == containerId) {
		m_captureItem.clear();
		m_dragging = false;
		if (::GetCapture() == m_window) ::ReleaseCapture();
	}
	m_model.SetItemVisible(containerId, visible);
	// Every remaining entry moved, so the tooltip rectangles are stale.
	UpdateTooltipRects();
	Invalidate();
}

void CActivityBar::SetViewContainerBadge(std::string_view containerId, std::optional<int> count)
{
	const auto previous = m_model.GetViewContainerBadge(containerId);
	std::optional<activity::ActivityBarNumberBadge> badge;
	if (count) {
		const activity::ActivityBarNumberBadge candidate(*count);
		if (candidate.IsDisplayed()) badge = candidate;
	}
	if (previous == badge) return;
	m_model.SetViewContainerBadge(containerId, badge);
	Invalidate();
}

bool CActivityBar::Invoke(std::string_view containerId) noexcept
{
	if (m_destroyed || m_destroying) return false;
	const auto lifetime = m_accessibilityLifetime;
	return platform::foundation::CallbackBoundary::Invoke([&] {
		// UI Automation may reenter and reproject the entry list. Own the ID
		// before raising the event and resolve its position again afterwards.
		const std::string requested(m_model.Invoke(containerId));
		if (requested.empty()) return false;
		accessibility::RaiseInvoked(*this, static_cast<int>(m_model.IndexOf(requested)));
		if (!lifetime->IsAlive() || m_model.Invoke(requested) != requested) return false;
		if (requested == activity::kOverflowActivityId) return ShowOverflowMenu();
		if (m_model.GetButton(m_model.IndexOf(requested)).IsGlobalAction()) return InvokeGlobalAction(requested);
		const auto toggle = m_onToggleRequest;
		return toggle && toggle->Invoke(requested);
	}, []() noexcept { return false; });
}

bool CActivityBar::PreTranslateMessage(MSG& message) noexcept
{
	if (m_destroyed || m_window == nullptr || message.hwnd != m_window) return false;
	if (message.message == WM_KEYDOWN) return HandleNavigationKey(message.wParam);
	if (message.message == WM_CHAR && (message.wParam == VK_SPACE || message.wParam == VK_RETURN)) return true;
	return false;
}

LRESULT CALLBACK CActivityBar::WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		auto* activityBar = static_cast<CActivityBar*>(create->lpCreateParams);
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(activityBar));
		if (activityBar != nullptr) activityBar->m_window = window;
	}
	auto* activityBar = reinterpret_cast<CActivityBar*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (activityBar == nullptr) return ::DefWindowProcW(window, message, wParam, lParam);
	if (message == WM_NCDESTROY) {
		activityBar->m_accessibilityLifetime->Invalidate();
		activityBar->m_window = nullptr;
		activityBar->m_tooltip = nullptr;
		activityBar->m_iconFont.reset(nullptr);
		activityBar->m_captureItem.clear();
		activityBar->m_dragging = false;
		activityBar->m_dropInsertionIndex.reset();
		if (!activityBar->m_destroying) activityBar->m_destroyed = true;
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		return ::DefWindowProcW(window, message, wParam, lParam);
	}
	return activityBar->HandleMessage(message, wParam, lParam);
}

LRESULT CActivityBar::HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	switch (message) {
	case WM_GETOBJECT:
		if (lParam == cxx::WindowMessage::ToLong(UiaRootObjectId) || lParam == cxx::WindowMessage::ToLong(OBJID_CLIENT)) {
			return accessibility::HandleGetObject(*this, wParam, lParam);
		}
		break;
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		UpdateClientLayout(m_model.GetDpi());
		return 0;
	case WM_DPICHANGED:
		UpdateClientLayout(HIWORD(wParam));
		return 0;
	case WM_PAINT:
		Paint();
		return 0;
	case WM_CONTEXTMENU: {
		POINT screenPoint{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (screenPoint.x == -1 && screenPoint.y == -1) {
			RECT bounds{};
			::GetWindowRect(m_window, &bounds);
			screenPoint = { bounds.left + (bounds.right - bounds.left) / 2,
				bounds.top + (bounds.bottom - bounds.top) / 2 };
		}
		return ShowLocationContextMenu(screenPoint) ? 0 : ::DefWindowProcW(m_window, message, wParam, lParam);
	}
	case WM_GETDLGCODE:
		return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTTAB;
	case WM_SETFOCUS:
		if (m_model.GetFocusedItem().empty()) static_cast<void>(m_model.MoveFocus(1));
		if (const auto item = m_model.GetFocusedItem(); !item.empty()) {
			accessibility::RaiseFocusChanged(*this, static_cast<int>(m_model.IndexOf(item)));
		}
		Invalidate();
		return 0;
	case WM_KILLFOCUS:
		m_model.SetFocusedItem({});
		Invalidate();
		return 0;
	case WM_KEYDOWN:
		if (HandleNavigationKey(wParam)) return 0;
		break;
	case WM_CHAR:
		if (wParam == VK_SPACE || wParam == VK_RETURN) return 0;
		break;
	case WM_MOUSEMOVE: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (!m_captureItem.empty() && BeginDragIfPastThreshold(point)) {
			// A drag has started, so the press affordance must stop pretending a click
			// is still pending.
			m_model.SetPressedItem({});
			m_model.SetHoveredItem({});
			m_dropInsertionIndex = m_model.ContainerInsertionIndexAt(point.x, point.y);
			Invalidate();
			return 0;
		}
		SetHoverFromPoint(point);
		if (!m_captureItem.empty()) {
			m_model.SetPressedItem(m_model.HitTest(point.x, point.y) == m_captureItem ? m_captureItem : std::string_view{});
		}
		if (!m_trackingMouseLeave) {
			TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, m_window, 0 };
			m_trackingMouseLeave = ::TrackMouseEvent(&tracking) != FALSE;
		}
		Invalidate();
		return 0;
	}
	case WM_MOUSELEAVE:
		m_trackingMouseLeave = false;
		m_model.SetHoveredItem({});
		if (m_dragging) m_dropInsertionIndex.reset();
		if (m_captureItem.empty()) m_model.SetPressedItem({});
		Invalidate();
		return 0;
	case WM_LBUTTONDOWN: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const std::string item(m_model.HitTest(point.x, point.y));
		if (item.empty()) break;
		m_dropInsertionIndex.reset();
		::SetFocus(m_window);
		m_model.SetFocusedItem(item);
		accessibility::RaiseFocusChanged(*this, static_cast<int>(m_model.IndexOf(item)));
		m_model.SetPressedItem(item);
		m_captureItem = item;
		m_dragOrigin = point;
		m_dragging = false;
		::SetCapture(m_window);
		Invalidate();
		return 0;
	}
	case WM_SETCURSOR:
		if (m_dragging) {
			::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
			return TRUE;
		}
		break;
	case WM_LBUTTONUP: {
		if (m_captureItem.empty()) break;
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const std::string captured = std::move(m_captureItem);
		const bool dragged = m_dragging;
		m_captureItem.clear();
		m_dragging = false;
		m_dropInsertionIndex.reset();
		m_model.SetPressedItem({});
		const auto lifetime = m_accessibilityLifetime;
		if (::GetCapture() == m_window) ::ReleaseCapture();
		if (!lifetime->IsAlive()) return 0;
		if (dragged) {
			// A completed drag is a move gesture, never the toggle it started as.
			Invalidate();
			static_cast<void>(FinishDrag(captured, point));
			return 0;
		}
		SetHoverFromPoint(point);
		Invalidate();
		if (m_model.HitTest(point.x, point.y) != captured) return 0;
		static_cast<void>(Invoke(captured));
		return 0;
	}
	case WM_CAPTURECHANGED:
		m_captureItem.clear();
		m_dragging = false;
		m_dropInsertionIndex.reset();
		m_model.SetPressedItem({});
		Invalidate();
		return 0;
	default:
		break;
	}
	return ::DefWindowProcW(m_window, message, wParam, lParam);
}

void CActivityBar::UpdateClientLayout(unsigned int dpi) noexcept
{
	if (m_window == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	m_model.SetViewport(std::max(0L, client.right - client.left), std::max(0L, client.bottom - client.top), dpi);
	UpdateTooltipRects();
	Invalidate();
}

void CActivityBar::RebuildTooltips()
{
	if (m_tooltip == nullptr || !::IsWindow(m_tooltip)) return;
	// Tools are addressed by slot, so shrinking the strip must delete the tail rather than
	// leave a tool pointing at a label whose container is gone.
	for (std::size_t index = 0; index < m_tooltipLabels.size(); ++index) {
		TOOLINFOW tool{};
		tool.cbSize = sizeof(tool);
		tool.hwnd = m_window;
		tool.uId = static_cast<UINT_PTR>(index + 1);
		::SendMessageW(m_tooltip, TTM_DELTOOLW, 0, cxx::WindowMessage::ToLong(&tool));
	}

	m_tooltipLabels.clear();
	// Keep the last tool registered with empty bounds while the menu is absent.
	m_tooltipLabels.reserve(m_model.Entries().size() + 1);
	for (const auto& entry : m_model.Entries()) m_tooltipLabels.push_back(entry.Label());
	m_tooltipLabels.push_back(m_model.OverflowLabel());
	::SendMessageW(m_tooltip, TTM_SETMAXTIPWIDTH, 0, ActivityBarModel::ScaleDip(240, m_model.GetDpi()));
	for (std::size_t index = 0; index < m_tooltipLabels.size(); ++index) {
		TOOLINFOW tool{};
		tool.cbSize = sizeof(tool);
		tool.uFlags = TTF_SUBCLASS;
		tool.hwnd = m_window;
		tool.uId = static_cast<UINT_PTR>(index + 1);
		tool.lpszText = m_tooltipLabels[index].data();
		::SendMessageW(m_tooltip, TTM_ADDTOOLW, 0, cxx::WindowMessage::ToLong(&tool));
	}
	UpdateTooltipRects();
}

void CActivityBar::UpdateTooltipRects() noexcept
{
	if (m_tooltip == nullptr || !::IsWindow(m_tooltip)) return;
	::SendMessageW(m_tooltip, TTM_SETMAXTIPWIDTH, 0, ActivityBarModel::ScaleDip(240, m_model.GetDpi()));
	for (std::size_t index = 0; index < m_tooltipLabels.size(); ++index) {
		const auto bounds = m_model.GetButton(index).bounds;
		TOOLINFOW tool{};
		tool.cbSize = sizeof(tool);
		tool.hwnd = m_window;
		tool.uId = static_cast<UINT_PTR>(index + 1);
		tool.rect = { bounds.Left(), bounds.Top(), bounds.Right(), bounds.Bottom() };
		::SendMessageW(m_tooltip, TTM_NEWTOOLRECTW, 0, cxx::WindowMessage::ToLong(&tool));
	}
}

void CActivityBar::EnsureIconFont() noexcept
{
	const int pixels = m_model.GetIconSizePixels();
	if (m_iconFont && m_iconFontPixels == pixels) return;
	m_iconFont.reset(nullptr);
	const auto faceName = icons::CCodiconFont::Instance().FaceName();
	if (faceName.empty() || faceName.size() >= LF_FACESIZE) return;
	LOGFONTW font{};
	font.lfHeight = -pixels;
	font.lfWeight = FW_NORMAL;
	font.lfCharSet = DEFAULT_CHARSET;
	font.lfOutPrecision = OUT_TT_PRECIS;
	font.lfClipPrecision = CLIP_DEFAULT_PRECIS;
	font.lfQuality = CLEARTYPE_QUALITY;
	font.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
	std::copy(faceName.begin(), faceName.end(), font.lfFaceName);
	font.lfFaceName[faceName.size()] = L'\0';
	m_iconFont.reset(::CreateFontIndirectW(&font));
	m_iconFontPixels = pixels;
}

//! paneCompositePart.css (compact) and activityaction.css (vertical).
void CActivityBar::PaintBadge(HDC dc, const RECT& bounds, int number) noexcept
{
	if (!dc || !activity::ActivityBarNumberBadge(number).IsDisplayed() || ::IsRectEmpty(&bounds)) return;
	const auto& palette = GetPalette();
	const auto text = activity::FormatActivityBarBadge(number);
	const int length = static_cast<int>(text.size());
	const auto dpi = m_model.GetDpi();
	const bool compact = m_model.GetOrientation() == ActivityBarOrientation::Horizontal;
	const bool smallText = compact && length >= 3;
	const int height = ActivityBarModel::ScaleDip(compact ? 13 : 16, dpi);
	const int padding = ActivityBarModel::ScaleDip(compact ? (smallText ? 3 : 2) : 4, dpi);

	// At 96 DPI a compact pill is only 13 pixels high. Rasterize just the badge
	// at 4x so GDI rounds neither the corners nor each digit to whole pixels.
	constexpr int scale = 4;
	const HFONT font = ::CreateFontW(-ActivityBarModel::ScaleDip((smallText ? 8 : 9) * scale, dpi), 0, 0, 0,
		FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
	const HDC layer = ::CreateCompatibleDC(dc);
	if (font && layer) {
		const auto oldFont = ::SelectObject(layer, font);
		SIZE size{};
		::GetTextExtentPoint32W(layer, text.data(), length, &size);
		const int width = std::max(height, ::MulDiv(size.cx, 1, scale) + 2 * padding);
		// The compact action is inset 1 DIP from the strip. The vertical
		// action uses the same centre-relative offsets as VS Code's 48 DIP slot.
		const LONG top = bounds.top + (compact ? ActivityBarModel::ScaleDip(18, dpi) : (bounds.bottom - bounds.top) / 2);
		const LONG right = compact ? bounds.right : (bounds.left + bounds.right) / 2 + ActivityBarModel::ScaleDip(16, dpi);
		const LONG left = std::max(bounds.left, right - width);
		const int w = width * scale;
		const int h = height * scale;
		const HBITMAP bitmap = ::CreateCompatibleBitmap(dc, w, h);
		if (bitmap) {
			const auto oldBitmap = ::SelectObject(layer, bitmap);
			// Preserve the icon and hover/selection colour under the rounded corners.
			::StretchBlt(layer, 0, 0, w, h, dc, left, top, right - left, height, SRCCOPY);
			::SelectObject(layer, ::GetStockObject(NULL_PEN));
			::SelectObject(layer, ::GetStockObject(DC_BRUSH));
			::SetDCBrushColor(layer, palette.badgeBackground);
			::RoundRect(layer, 0, 0, w + 1, h + 1, h, h);
			::SetBkMode(layer, TRANSPARENT);
			::SetTextColor(layer, palette.badgeForeground);
			// Centre the digits on the pixel grid. Segoe UI's line box leaves
			// the ink half a pixel low, and GDI rounds odd advances to the right.
			RECT label{ 0, 0, w - 1, h - scale };
			::DrawTextW(layer, text.data(), length, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			const int saved = ::SaveDC(dc);
			if (saved) {
				::SetStretchBltMode(dc, HALFTONE);
				::SetBrushOrgEx(dc, 0, 0, nullptr);
				::StretchBlt(dc, left, top, right - left, height, layer, 0, 0, w, h, SRCCOPY);
				::RestoreDC(dc, saved);
			}
			::SelectObject(layer, oldBitmap);
			::DeleteObject(bitmap);
		}
		::SelectObject(layer, oldFont);
	}
	if (layer) ::DeleteDC(layer);
	if (font) ::DeleteObject(font);
}

void CActivityBar::Paint() noexcept
{
	const auto& palette = GetPalette();
	PAINTSTRUCT paint{};
	const HDC target = ::BeginPaint(m_window, &paint);
	if (target == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	const int width = std::max(0L, client.right - client.left);
	const int height = std::max(0L, client.bottom - client.top);
	if (width == 0 || height == 0) {
		::EndPaint(m_window, &paint);
		return;
	}

	const HDC buffer = ::CreateCompatibleDC(target);
	const HBITMAP bitmap = buffer == nullptr ? nullptr : ::CreateCompatibleBitmap(target, width, height);
	if (buffer == nullptr || bitmap == nullptr) {
		if (bitmap != nullptr) ::DeleteObject(bitmap);
		if (buffer != nullptr) ::DeleteDC(buffer);
		const HBRUSH fallbackBrush = ::CreateSolidBrush(palette.background);
		::FillRect(target, &client, fallbackBrush);
		::DeleteObject(fallbackBrush);
		::EndPaint(m_window, &paint);
		return;
	}
	const auto previousBitmap = static_cast<HBITMAP>(::SelectObject(buffer, bitmap));
	const HBRUSH background = ::CreateSolidBrush(palette.background);
	::FillRect(buffer, &client, background);
	::DeleteObject(background);

	::SetBkMode(buffer, TRANSPARENT);
	EnsureIconFont();
	for (const auto index : m_model.RenderedIndices()) {
		const auto button = m_model.GetButton(index);
		if (button.bounds.Empty()) continue;
		RECT bounds{ button.bounds.Left(), button.bounds.Top(), button.bounds.Right(), button.bounds.Bottom() };
		const COLORREF buttonColour = button.pressed ? palette.pressedBackground
			: button.hovered ? palette.hoverBackground
			: button.selected ? palette.selectedBackground : palette.background;
		if (buttonColour != palette.background) {
			const HBRUSH brush = ::CreateSolidBrush(buttonColour);
			::FillRect(buffer, &bounds, brush);
			::DeleteObject(brush);
		}
		if (button.selected) {
			RECT indicator = bounds;
			const int indicatorExtent = std::max(1, ActivityBarModel::ScaleDip(kIndicatorWidthDip, m_model.GetDpi()));
			if (m_model.GetOrientation() == ActivityBarOrientation::Horizontal) {
				indicator.top = std::max(indicator.top, indicator.bottom - indicatorExtent);
			} else {
				indicator.right = std::min(indicator.right, indicator.left + indicatorExtent);
			}
			const HBRUSH brush = ::CreateSolidBrush(palette.activeIndicator);
			::FillRect(buffer, &indicator, brush);
			::DeleteObject(brush);
		}
		const COLORREF iconColor = !button.enabled ? palette.disabledIcon
			: button.selected ? palette.activeIcon : palette.icon;
		const auto iconBounds = icons::CenteredIconBounds(
			{ bounds.left, bounds.top, bounds.right, bounds.bottom }, m_model.GetIconSizeDip(), m_model.GetDpi());
		// VS Code renders all built-in Activity Bar glyphs from codicon.ttf. Mixing
		// a GDI path for some entries with a font glyph for others makes their
		// anti-aliasing and optical weight visibly inconsistent. The orientation's
		// 20/16-DIP bounds and normal font weight stay unchanged; vector paths remain
		// the explicit fallback when the embedded font could not be registered.
		// An extension may name its container icon by the image path its manifest
		// carries, as upstream packages do. Only a path in the compiled-in
		// vocabulary draws, as the same single-colour mask VS Code paints; any
		// other path takes the initial-tile fallback of an unknown codicon.
		const bool painted = icons::github_actions::IsIconPath(button.codicon)
			? icons::github_actions::DrawContainerIcon(buffer, iconBounds, button.codicon, iconColor)
			: PaintFontGlyph(buffer, iconBounds, m_iconFont.get(), CodiconGlyph(button.codicon), iconColor)
				|| PaintBuiltinGlyph(buffer, iconBounds, button.id, iconColor);
		if (!painted) {
			static_cast<void>(PaintInitialTile(buffer, iconBounds, button.label, iconColor, m_model.GetDpi()));
		}
		// The badge sits over the glyph, as upstream's absolutely-positioned
		// `.badge-content` does, and under the focus ring drawn next.
		if (button.badge) PaintBadge(buffer, bounds, button.badge->Number());
		if (button.focused) {
			const HPEN pen = ::CreatePen(PS_SOLID, 1, palette.focusBorder);
			const HGDIOBJ previousPen = ::SelectObject(buffer, pen);
			const HGDIOBJ previousBrush = ::SelectObject(buffer, ::GetStockObject(HOLLOW_BRUSH));
			RECT focus = bounds;
			::InflateRect(&focus, -2, -2);
			::Rectangle(buffer, focus.left, focus.top, focus.right, focus.bottom);
			::SelectObject(buffer, previousBrush);
			::SelectObject(buffer, previousPen);
			::DeleteObject(pen);
		}
	}
	if (m_dragging && m_dropInsertionIndex) {
		if (const auto marker = m_model.ContainerInsertionMarker(*m_dropInsertionIndex)) {
			RECT bounds{ marker->Left(), marker->Top(), marker->Right(), marker->Bottom() };
			const HBRUSH brush = ::CreateSolidBrush(palette.activeIndicator);
			::FillRect(buffer, &bounds, brush);
			::DeleteObject(brush);
		}
	}
	// Match VS Code's `activityBar.border`: a one-DIP Part edge against the
	// Primary Side Bar (or the editor when that Side Bar is hidden).
	const int borderWidth = std::max(1, ActivityBarModel::ScaleDip(1, m_model.GetDpi()));
	RECT borderRect{};
	if (m_location == ActivityBarLocation::Top) {
		borderRect = { client.left, std::max(client.top, client.bottom - borderWidth),
			client.right, client.bottom };
	} else if (m_location == ActivityBarLocation::Bottom) {
		borderRect = { client.left, client.top, client.right,
			std::min(client.bottom, client.top + borderWidth) };
	} else {
		borderRect = { std::max(client.left, client.right - borderWidth), client.top,
			client.right, client.bottom };
	}
	// An empty pane keeps its horizontal drop target but has no tab divider.
	const bool showBorder = m_location == ActivityBarLocation::Default || !m_model.Entries().empty();
	if (showBorder && borderRect.right > borderRect.left && borderRect.bottom > borderRect.top) {
		const HBRUSH borderBrush = ::CreateSolidBrush(palette.border);
		::FillRect(buffer, &borderRect, borderBrush);
		::DeleteObject(borderBrush);
	}
	::BitBlt(target, 0, 0, width, height, buffer, 0, 0, SRCCOPY);
	::SelectObject(buffer, previousBitmap);
	::DeleteObject(bitmap);
	::DeleteDC(buffer);
	::EndPaint(m_window, &paint);
}

void CActivityBar::Invalidate() const noexcept
{
	if (m_window != nullptr && ::IsWindow(m_window)) ::InvalidateRect(m_window, nullptr, FALSE);
}

bool CActivityBar::InvokeGlobalAction(std::string_view actionId) noexcept
{
	if (actionId.empty() || !m_onGlobalAction || m_window == nullptr) return false;
	const auto index = m_model.IndexOf(actionId);
	if (index == ActivityBarModel::kNoIndex) return false;
	const auto bounds = m_model.GetButton(index).bounds;
	// Open to the right of the Activity Bar icon (vertical bar) and align the menu's
	// bottom edge with the action's bottom edge, matching GlobalCompositeBar placement.
	POINT screen{ bounds.Right(), bounds.Bottom() };
	if (::ClientToScreen(m_window, &screen) == FALSE) return false;
	const auto action = m_onGlobalAction;
	return action && action->Invoke(actionId, screen);
}

bool CActivityBar::ShowOverflowMenu() noexcept
try {
	if (!m_window || !m_model.HasOverflow()) return false;
	const auto bounds = m_model.GetButton(m_model.Entries().size()).bounds;
	const bool above = m_location == ActivityBarLocation::Bottom;
	POINT anchor{ bounds.Left(), above ? bounds.Top() : bounds.Bottom() };
	if (!::ClientToScreen(m_window, &anchor)) return false;

	// The menu pumps messages. Preserve IDs rather than positions, and reject a
	// selection if the owner or its entry disappeared while the menu was open.
	const auto lifetime = m_accessibilityLifetime;
	std::vector<std::string> ids;
	const std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&::DestroyMenu)> menu(::CreatePopupMenu(), ::DestroyMenu);
	if (!menu) return false;
	for (std::size_t i = 0; i < m_model.Entries().size(); ++i) {
		if (!m_model.IsOverflowed(i)) continue;
		const auto button = m_model.GetButton(i);
		ids.emplace_back(button.id);
		std::wstring title;
		for (const auto ch : button.label) {
			if (ch == L'&') title += L'&';
			title += ch;
		}
		if (button.badge) title += L" (" + activity::FormatActivityBarBadge(button.badge->Number()) + L")";
		const UINT flags = MF_STRING | (button.enabled ? MF_ENABLED : MF_GRAYED) | (button.selected ? MF_CHECKED : 0);
		if (!::AppendMenuW(menu.get(), flags, ids.size(), title.c_str())) return false;
	}
	if (ids.empty()) return false;
	const auto command = ::TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN
		| (above ? TPM_BOTTOMALIGN : TPM_TOPALIGN), anchor.x, anchor.y, m_window, nullptr);
	if (!lifetime->IsAlive() || command <= 0 || static_cast<std::size_t>(command) > ids.size()) return false;
	return Invoke(ids[command - 1]);
} catch (const std::exception&) {
	return false;
}

bool CActivityBar::ShowLocationContextMenu(POINT screenPoint) noexcept
{
	const auto select = m_onLocationRequest;
	const auto lifetime = m_accessibilityLifetime;
	const auto window = m_window;
	if (!select || !window) return false;
	using Menu = std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&::DestroyMenu)>;
	const Menu root(::CreatePopupMenu(), ::DestroyMenu);
	Menu location(::CreatePopupMenu(), ::DestroyMenu);
	if (!root || !location) return false;
	const auto checked = [this](ActivityBarLocation candidate) noexcept {
		return candidate == m_location ? MF_CHECKED : MF_UNCHECKED;
	};
	if (!::AppendMenuW(location.get(), MF_STRING | checked(ActivityBarLocation::Default),
			kLocationDefaultCommand, m_locationMenuLabels.DefaultLocation().c_str())
		|| !::AppendMenuW(location.get(), MF_STRING | checked(ActivityBarLocation::Top),
			kLocationTopCommand, m_locationMenuLabels.Top().c_str())
		|| !::AppendMenuW(location.get(), MF_STRING | checked(ActivityBarLocation::Bottom),
			kLocationBottomCommand, m_locationMenuLabels.Bottom().c_str())
		|| !::AppendMenuW(root.get(), MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(location.get()),
			m_locationMenuLabels.Submenu().c_str())) return false;
	(void)location.release(); // root now owns the submenu.
	::SetForegroundWindow(::GetAncestor(window, GA_ROOT));
	if (!lifetime->IsAlive() || m_onLocationRequest != select) return false;
	const UINT command = ::TrackPopupMenuEx(root.get(),
		TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
		screenPoint.x, screenPoint.y, window, nullptr);
	if (!lifetime->IsAlive() || m_onLocationRequest != select) return true;
	if (command == 0) return true;
	ActivityBarLocation requested = ActivityBarLocation::Default;
	switch (command) {
	case kLocationDefaultCommand: requested = ActivityBarLocation::Default; break;
	case kLocationTopCommand: requested = ActivityBarLocation::Top; break;
	case kLocationBottomCommand: requested = ActivityBarLocation::Bottom; break;
	default: return true;
	}
	// The menu consumed the gesture. Only an owner projection can change the location.
	(void)select->Invoke(requested);
	return true;
}

bool CActivityBar::BeginDragIfPastThreshold(POINT point) noexcept
{
	if (m_dragging) return true;
	if (m_captureItem.empty() || !m_onContainerDrag || !m_model.IsDraggable(m_captureItem)) return false;
	const int dragX = std::max(1, ::GetSystemMetrics(SM_CXDRAG));
	const int dragY = std::max(1, ::GetSystemMetrics(SM_CYDRAG));
	if (std::abs(point.x - m_dragOrigin.x) < dragX && std::abs(point.y - m_dragOrigin.y) < dragY) return false;
	m_dragging = true;
	::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
	return true;
}

bool CActivityBar::FinishDrag(std::string_view containerId, POINT clientPoint) noexcept
{
	if (containerId.empty() || !m_onContainerDrag || m_window == nullptr) return false;
	POINT screenPoint = clientPoint;
	if (::ClientToScreen(m_window, &screenPoint) == FALSE) return false;
	// WM_LBUTTONUP owns the captured ID until this synchronous call returns.
	const auto drop = m_onContainerDrag;
	return drop && drop->Invoke(containerId, screenPoint);
}

std::optional<std::size_t> CActivityBar::ContainerInsertionIndexAtScreenPoint(
	POINT screenPoint) const noexcept
{
	if (m_window == nullptr || !::IsWindow(m_window)) return std::nullopt;
	RECT client{};
	if (::GetClientRect(m_window, &client) == FALSE
		|| ::ScreenToClient(m_window, &screenPoint) == FALSE
		|| ::PtInRect(&client, screenPoint) == FALSE) return std::nullopt;
	return m_model.ContainerInsertionIndexAt(screenPoint.x, screenPoint.y);
}

bool CActivityBar::HandleNavigationKey(cxx::WindowMessage::Word key) noexcept
{
	std::string invoked;
	bool focusChanged = false;
	switch (key) {
	case VK_TAB:
		static_cast<void>(m_model.MoveFocus((::GetKeyState(VK_SHIFT) & 0x8000) != 0 ? -1 : 1));
		focusChanged = true;
		break;
	case VK_UP:
	case VK_LEFT:
		static_cast<void>(m_model.MoveFocus(-1));
		focusChanged = true;
		break;
	case VK_DOWN:
	case VK_RIGHT:
		static_cast<void>(m_model.MoveFocus(1));
		focusChanged = true;
		break;
	case VK_HOME:
		// Home and End mean first and last rendered entry, not a particular container.
		static_cast<void>(m_model.FocusEdge(1));
		focusChanged = true;
		break;
	case VK_END:
		static_cast<void>(m_model.FocusEdge(-1));
		focusChanged = true;
		break;
	case VK_RETURN:
	case VK_SPACE:
		invoked = m_model.InvokeFocused();
		break;
	default:
		return false;
	}
	Invalidate();
	if (focusChanged) {
		const auto focused = m_model.GetFocusedItem();
		if (!focused.empty()) accessibility::RaiseFocusChanged(*this, static_cast<int>(m_model.IndexOf(focused)));
	}
	if (!invoked.empty()) static_cast<void>(Invoke(invoked));
	return true;
}

int CActivityBar::AccessibilityChildCount(int parentId) const noexcept
{
	return parentId == -1 ? static_cast<int>(m_model.RenderedIndices().size()) : 0;
}

int CActivityBar::AccessibilityChildAt(int parentId, int index) const noexcept
{
	const auto& rendered = m_model.RenderedIndices();
	return parentId == -1 && index >= 0 && index < static_cast<int>(rendered.size())
		? static_cast<int>(rendered[index]) : -1;
}

int CActivityBar::AccessibilityParent(int nodeId) const noexcept
{
	return nodeId >= 0 && nodeId < static_cast<int>(m_model.GetButtonCount())
		&& m_model.GetButton(nodeId).visible ? -1 : -2;
}

accessibility::CustomUiAutomationNode CActivityBar::AccessibilityNode(int nodeId) const
{
	if (AccessibilityParent(nodeId) != -1) return {};
	const auto button = m_model.GetButton(static_cast<std::size_t>(nodeId));
	return {
		nodeId,
		std::wstring(button.label),
		// The automation id must stay keyed to the container id: a UI test that targets
		// "Sakura.ActivityBar.workbench.view.explorer" must not start matching a different
		// button because an extension inserted itself above Explorer.
		std::wstring(L"Sakura.ActivityBar.") + u8stowcs(button.id),
		UIA_ButtonControlTypeId,
		{ button.bounds.Left(), button.bounds.Top(), button.bounds.Right(), button.bounds.Bottom() },
		button.enabled,
		button.focused,
		true,
	};
}

int CActivityBar::AccessibilityFocusedNode() const noexcept
{
	const auto index = m_model.IndexOf(m_model.GetFocusedItem());
	return index == ActivityBarModel::kNoIndex ? -1 : static_cast<int>(index);
}

bool CActivityBar::AccessibilityInvoke(int nodeId) noexcept
{
	if (AccessibilityParent(nodeId) != -1) return false;
	return Invoke(m_model.IdAt(static_cast<std::size_t>(nodeId)));
}

void CActivityBar::AccessibilitySetFocus(int nodeId) noexcept
{
	if (AccessibilityParent(nodeId) != -1) return;
	m_model.SetFocusedItem(m_model.IdAt(static_cast<std::size_t>(nodeId)));
	Invalidate();
}

void CActivityBar::SetHoverFromPoint(POINT point) noexcept
{
	m_model.SetHoveredItem(m_model.HitTest(point.x, point.y));
}

} // namespace workbench
