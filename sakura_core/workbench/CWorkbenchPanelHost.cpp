/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/CWorkbenchPanelHost.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/LabelRunPainter.h"
#include "workbench/layout/WorkbenchLayoutStateTypes.h"
#include "CSelectLang.h"

#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <type_traits>

namespace workbench {
namespace {

using platform::foundation::CallbackBoundary;

constexpr wchar_t kPanelHostClass[] = L"SakuraWorkbenchPanelHost";
constexpr wchar_t kPanelSashClass[] = L"SakuraWorkbenchPanelSash";
constexpr int kDefaultDpi = 96;
constexpr int kHeaderHeightDip = 30;
constexpr int kSashHitTargetDip = 4;
constexpr int kHeaderActionSideDip = 26;
constexpr int kHeaderActionTrailingDip = 4;
constexpr int kHeaderMenuControlId = 0x7f01;
constexpr UINT_PTR kHeaderMenuSubclassId = 1;

[[nodiscard]] bool IsHostWindow(cxx::WindowMessage::Handle window, const CWorkbenchPanelHost* owner) noexcept
{
	return window && ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(owner);
}

[[nodiscard]] bool ContainsFocus(cxx::WindowMessage::Handle panel, cxx::WindowMessage::Handle focus) noexcept
{
	return focus == panel || (focus && ::IsChild(panel, focus));
}

BOOL CALLBACK ApplyChromeFont(cxx::WindowMessage::Handle window, cxx::WindowMessage::Long parameter)
{
	const auto font = reinterpret_cast<HFONT>(parameter);
	if (GetWindowFont(window) != font) {
		SetWindowFont(window, font, TRUE);
	}
	return TRUE;
}

[[nodiscard]] int ScaleDip(int dip, unsigned int dpi) noexcept
{
	return std::max(0, (dip * static_cast<int>(dpi == 0 ? kDefaultDpi : dpi) + kDefaultDpi / 2) / kDefaultDpi);
}

[[nodiscard]] bool EnsureWindowClass(HINSTANCE instance)
{
	static ATOM atom = 0;
	if (atom != 0) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
	windowClass.lpfnWndProc = CWorkbenchPanelHost::WindowProc;
	windowClass.lpszClassName = kPanelHostClass;
	atom = ::RegisterClassExW(&windowClass);
	if (atom != 0) return true;
	if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		atom = 1;
		return true;
	}
	return false;
}

[[nodiscard]] bool EnsureSashWindowClass(HINSTANCE instance)
{
	static ATOM atom = 0;
	if (atom != 0) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursor(nullptr, IDC_SIZEWE);
	windowClass.lpfnWndProc = CWorkbenchPanelHost::SashWindowProc;
	windowClass.lpszClassName = kPanelSashClass;
	atom = ::RegisterClassExW(&windowClass);
	if (atom != 0) return true;
	if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		atom = 1;
		return true;
	}
	return false;
}

} // namespace

CWorkbenchPanelHost::CWorkbenchPanelHost(WorkbenchEdge edge, int extentDip, CommitExtentCallback commitExtent)
	: m_edge(edge)
	, m_extentDip(ClampExtent(extentDip))
	, m_pendingExtentDip(m_extentDip)
	, m_commitExtent(commitExtent ? std::make_shared<const CommitExtentCallback>(std::move(commitExtent)) : nullptr)
{
}

CWorkbenchPanelHost::~CWorkbenchPanelHost()
{
	Close();
}

bool CWorkbenchPanelHost::Create(cxx::WindowMessage::Handle parent, HINSTANCE instance, std::unique_ptr<IWorkbenchTool> tool)
{
	if (m_closed || m_window || m_sashWindow || m_tool || !parent || !instance || !tool) return false;
	if (!EnsureWindowClass(instance) || !EnsureSashWindowClass(instance)) return false;

	// The side bar title, title actions and page HWNDs share one presentation
	// boundary. Buffering individual pages can still expose the previous title
	// or a partially moved stack. The bottom panel owns its own presentation.
	const DWORD extendedStyle = m_edge == WorkbenchEdge::Bottom ? 0 : WS_EX_COMPOSITED;
	const auto window = ::CreateWindowExW(extendedStyle, kPanelHostClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
		0, 0, 0, 0, parent, nullptr, instance, this);
	if (!IsHostWindow(window, this)) return false;
	const auto button = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_MORE_ACTIONS),
		WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, m_window,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(kHeaderMenuControlId)), instance, nullptr);
	if (!IsHostWindow(window, this)) return false;
	if (!button || !::SetWindowSubclass(button, HeaderMenuButtonSubclassProc,
			kHeaderMenuSubclassId, reinterpret_cast<DWORD_PTR>(this))) {
		::DestroyWindow(window);
		return false;
	}
	m_headerMenuButton = button;
	// Do not publish a partially constructed tool. Create can synchronously
	// close the frame, throw, or return false after creating native children.
	std::shared_ptr<IWorkbenchTool> pending;
	const bool ready = CallbackBoundary::Invoke([&] {
		pending = std::move(tool);
		return pending->Create(window);
	}, []() noexcept { return false; });
	if (ready && IsHostWindow(window, this)) {
		const auto sash = ::CreateWindowExW(WS_EX_TRANSPARENT | WS_EX_NOPARENTNOTIFY,
			kPanelSashClass, L"", WS_CHILD | WS_CLIPSIBLINGS,
			0, 0, 0, 0, parent, nullptr, instance, this);
		if (IsHostWindow(sash, this) && IsHostWindow(window, this)) {
			m_tool = std::move(pending);
			return true;
		}
		if (IsHostWindow(sash, this)) ::DestroyWindow(sash);
	}
	if (pending) (void)CallbackBoundary::Try([&] { pending->Close(); });
	if (IsHostWindow(window, this)) ::DestroyWindow(window);
	return false;
}

void CWorkbenchPanelHost::Layout(const RECT& bounds, unsigned int dpi)
{
	if (m_closed) return;
	m_bounds = bounds;
	m_dpi = dpi == 0 ? kDefaultDpi : dpi;
	if (m_font.Dpi() != m_dpi) {
		(void)m_font.Recreate(theme::ThemeFontKind::Chrome, m_dpi);
	}
	if (m_window != nullptr) {
		// SWP_NOCOPYBITS: the default bit-copy smears the old client content
		// across the moved rectangle before WM_PAINT arrives, which reads as
		// ghost pixels whenever a sash commit or toggle relocates this host.
		::SetWindowPos(m_window, nullptr, bounds.left, bounds.top,
			std::max(0L, bounds.right - bounds.left), std::max(0L, bounds.bottom - bounds.top),
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
	}
	LayoutTool();
}

void CWorkbenchPanelHost::Show()
{
	if (m_closed || !m_tool || !m_window || m_state != WorkbenchPanelState::Hidden) return;
	m_state = WorkbenchPanelState::Visible;
	const auto window = m_window;
	::ShowWindow(window, SW_SHOWNA);
	if (IsHostWindow(window, this)) LayoutTool();
}

void CWorkbenchPanelHost::Hide()
{
	if (m_closed || m_window == nullptr || m_state == WorkbenchPanelState::Hidden) return;
	m_state = WorkbenchPanelState::Hidden;
	m_pendingExtentDip = m_extentDip;
	const auto window = m_window;
	const auto tool = m_tool;
	tool->Deactivate();
	if (!IsHostWindow(window, this) || m_state != WorkbenchPanelState::Hidden) return;
	::ShowWindow(window, SW_HIDE);
	if (IsHostWindow(window, this) && m_state == WorkbenchPanelState::Hidden && m_sashWindow) {
		::ShowWindow(m_sashWindow, SW_HIDE);
	}
}

void CWorkbenchPanelHost::ActivateTool()
{
	if (m_closed || m_window == nullptr || m_tool == nullptr || m_state == WorkbenchPanelState::Hidden) return;
	const auto window = m_window;
	const auto tool = m_tool;
	if (ContainsFocus(window, ::GetFocus())) {
		tool->Activate();
		return;
	}
	::SetFocus(window);
	// WM_SETFOCUS synchronously owns normal activation. Only retry when a
	// live, visible host could not transfer focus into the tool's subtree.
	if (IsHostWindow(window, this) && m_state != WorkbenchPanelState::Hidden
		&& !ContainsFocus(window, ::GetFocus())) tool->Activate();
}

void CWorkbenchPanelHost::SetPalette(const theme::ThemePalette& palette)
{
	m_palette = palette;
	if (m_window != nullptr) ::InvalidateRect(m_window, nullptr, FALSE);
	if (m_headerMenuButton != nullptr) ::InvalidateRect(m_headerMenuButton, nullptr, FALSE);
}

void CWorkbenchPanelHost::SetTitle(std::wstring title)
{
	m_title = std::move(title);
	if (m_window != nullptr) ::InvalidateRect(m_window, nullptr, FALSE);
}

void CWorkbenchPanelHost::SetHeaderMenu(std::vector<HeaderMenuItem> items)
{
	if (m_closed) return;
	m_headerMenu = items.empty() ? nullptr : std::make_shared<const HeaderMenu>(std::move(items));
	LayoutHeaderMenuButton();
	if (m_window != nullptr) ::InvalidateRect(m_window, nullptr, FALSE);
}

void CWorkbenchPanelHost::RefreshLocalizedText() noexcept
{
	if (m_headerMenuButton == nullptr || !::IsWindow(m_headerMenuButton)) return;
	(void)::SetWindowTextW(m_headerMenuButton, LS(STR_WORKBENCH_PANEL_MORE_ACTIONS));
	(void)::InvalidateRect(m_headerMenuButton, nullptr, FALSE);
}

void CWorkbenchPanelHost::ApplyExtentDip(int extentDip)
{
	if (m_closed || m_state == WorkbenchPanelState::DragResizing) return;
	m_extentDip = ClampExtent(extentDip);
	m_pendingExtentDip = m_extentDip;
}

void CWorkbenchPanelHost::LayoutSash(const RECT& visibleBoundary)
{
	if (m_closed || m_sashWindow == nullptr) return;
	RECT hit = visibleBoundary;
	const bool vertical = m_edge != WorkbenchEdge::Bottom;
	const int visibleExtent = vertical
		? static_cast<int>(hit.right - hit.left)
		: static_cast<int>(hit.bottom - hit.top);
	if (m_state == WorkbenchPanelState::Hidden || visibleExtent <= 0
		|| hit.right <= hit.left || hit.bottom <= hit.top) {
		::ShowWindow(m_sashWindow, SW_HIDE);
		return;
	}

	const int targetExtent = std::max(1, ScaleDip(kSashHitTargetDip, m_dpi));
	const int extra = std::max(0, targetExtent - visibleExtent);
	if (vertical) {
		hit.left -= extra / 2;
		hit.right += extra - extra / 2;
	} else {
		hit.top -= extra / 2;
		hit.bottom += extra - extra / 2;
	}
	RECT parentClient{};
	const cxx::WindowMessage::Handle parent = ::GetParent(m_sashWindow);
	if (parent == nullptr || !::GetClientRect(parent, &parentClient)) {
		::ShowWindow(m_sashWindow, SW_HIDE);
		return;
	}
	hit.left = std::clamp(hit.left, parentClient.left, parentClient.right);
	hit.right = std::clamp(hit.right, hit.left, parentClient.right);
	hit.top = std::clamp(hit.top, parentClient.top, parentClient.bottom);
	hit.bottom = std::clamp(hit.bottom, hit.top, parentClient.bottom);
	if (hit.right <= hit.left || hit.bottom <= hit.top) {
		::ShowWindow(m_sashWindow, SW_HIDE);
		return;
	}
	::SetWindowPos(m_sashWindow, HWND_TOP, hit.left, hit.top,
		hit.right - hit.left, hit.bottom - hit.top,
		SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOCOPYBITS | SWP_NOREDRAW);
}

void CWorkbenchPanelHost::BeginResize()
{
	if (!m_closed && !m_committingExtent && m_state == WorkbenchPanelState::Visible) {
		m_pendingExtentDip = m_extentDip;
		m_state = WorkbenchPanelState::DragResizing;
	}
}

void CWorkbenchPanelHost::UpdateResize(int extentDip)
{
	if (m_state == WorkbenchPanelState::DragResizing) m_pendingExtentDip = ClampExtent(extentDip);
}

bool CWorkbenchPanelHost::CommitResize()
{
	if (m_state != WorkbenchPanelState::DragResizing) return false;
	m_state = WorkbenchPanelState::Visible;
	if (m_extentDip == m_pendingExtentDip) return true;

	const int requestedExtentDip = m_pendingExtentDip;
	const int previousExtentDip = m_extentDip;
	const auto commit = m_commitExtent;
	bool accepted = true;
	if (commit) {
		const auto window = m_window;
		const auto edge = m_edge;
		m_committingExtent = true;
		accepted = CallbackBoundary::Invoke([&] { return (*commit)(edge, requestedExtentDip); },
			[]() noexcept { return false; });
		// The owner may have destroyed the host or projected a newer extent.
		// Do not touch a dead host or overwrite that authoritative projection.
		if (!IsHostWindow(window, this)) return false;
		m_committingExtent = false;
		if (m_extentDip != previousExtentDip) return accepted && m_extentDip == requestedExtentDip;
	}
	if (!accepted) {
		m_pendingExtentDip = m_extentDip;
		return false;
	}
	m_extentDip = requestedExtentDip;
	m_pendingExtentDip = m_extentDip;
	return true;
}

void CWorkbenchPanelHost::CancelResize()
{
	if (m_state == WorkbenchPanelState::DragResizing) {
		m_pendingExtentDip = m_extentDip;
		m_state = WorkbenchPanelState::Visible;
	}
}

bool CWorkbenchPanelHost::PreTranslateMessage(MSG& message)
{
	const auto tool = m_tool;
	return !m_closed && tool && m_state != WorkbenchPanelState::Hidden && tool->PreTranslateMessage(message);
}

void CWorkbenchPanelHost::Close()
{
	if (m_closed) return;
	m_closed = true;
	m_committingExtent = false;
	m_pendingExtentDip = m_extentDip;
	m_state = WorkbenchPanelState::Hidden;
	m_headerPressed = false;
	m_headerDragging = false;
	if (m_sashWindow != nullptr) {
		::DestroyWindow(m_sashWindow);
		m_sashWindow = nullptr;
	}
	if (auto tool = std::move(m_tool)) {
		// A fault in the hosted tool cannot transfer ownership of the native
		// children back to a now-closed host or skip their teardown.
		(void)CallbackBoundary::Try([&] { tool->Close(); });
	}
	if (m_headerMenuButton != nullptr && ::IsWindow(m_headerMenuButton)) {
		::DestroyWindow(m_headerMenuButton);
	}
	m_headerMenuButton = nullptr;
	if (m_window != nullptr) {
		::DestroyWindow(m_window);
		m_window = nullptr;
	}
	m_headerMenu.reset();
	m_headerDrag.reset();
	m_commitExtent.reset();
	m_headerMenuHovered = false;
	m_headerMenuTrackingMouse = false;
	ReleaseCodiconFont();
	m_backBuffer.Reset();
}

LRESULT CWorkbenchPanelHost::HandleSashMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	switch (message) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		::BeginPaint(m_sashWindow, &paint);
		::EndPaint(m_sashWindow, &paint);
		return 0;
	}
	case WM_SETCURSOR:
		::SetCursor(::LoadCursor(nullptr, m_edge == WorkbenchEdge::Bottom ? IDC_SIZENS : IDC_SIZEWE));
		return TRUE;
	case WM_LBUTTONDOWN: {
		POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const cxx::WindowMessage::Handle parent = ::GetParent(m_sashWindow);
		if (parent != nullptr) {
			(void)::MapWindowPoints(m_sashWindow, parent, &point, 1);
			return cxx::WindowMessage::Send(parent, WM_LBUTTONDOWN, wParam, MAKELPARAM(point.x, point.y));
		}
		return 0;
	}
	default:
		return ::DefWindowProcW(m_sashWindow, message, wParam, lParam);
	}
}

LRESULT CALLBACK CWorkbenchPanelHost::SashWindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	return DispatchChild(Child::Sash, window, message, wParam, lParam);
}

LRESULT CALLBACK CWorkbenchPanelHost::HeaderMenuButtonSubclassProc(cxx::WindowMessage::Handle window,
	UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data)
{
	auto* self = reinterpret_cast<CWorkbenchPanelHost*>(data);
	if (message == WM_NCDESTROY) {
		(void)::RemoveWindowSubclass(window, HeaderMenuButtonSubclassProc, id);
		if (self != nullptr && self->m_headerMenuButton == window) self->m_headerMenuButton = nullptr;
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	if (self == nullptr) return ::DefSubclassProc(window, message, wParam, lParam);
	const auto paintButton = [self, window](HDC dc) {
		RECT bounds{};
		::GetClientRect(window, &bounds);
		const LRESULT buttonState = ::SendMessageW(window, BM_GETSTATE, 0, 0);
		UINT state = 0;
		if ((buttonState & BST_PUSHED) != 0) state |= ODS_SELECTED;
		if ((buttonState & BST_FOCUS) != 0) state |= ODS_FOCUS;
		if (::IsWindowEnabled(window) == FALSE) state |= ODS_DISABLED;
		if ((::SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) != 0) {
			state |= ODS_NOFOCUSRECT;
		}
		const DRAWITEMSTRUCT draw{ ODT_BUTTON, kHeaderMenuControlId, 0, ODA_DRAWENTIRE,
			state, window, dc, bounds, 0 };
		self->PaintHeaderMenuButton(draw);
	};
	if (message == WM_ERASEBKGND) return 1;
	if (message == WM_PAINT) {
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(window, &paint);
		if (dc != nullptr) paintButton(dc);
		::EndPaint(window, &paint);
		return 0;
	}
	if (message == WM_PRINTCLIENT) {
		paintButton(reinterpret_cast<HDC>(wParam));
		return 0;
	}
	if (message == WM_MOUSEMOVE) {
		if (!self->m_headerMenuHovered) {
			self->m_headerMenuHovered = true;
			::InvalidateRect(window, nullptr, FALSE);
		}
		if (!self->m_headerMenuTrackingMouse) {
			TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window, 0 };
			self->m_headerMenuTrackingMouse = ::TrackMouseEvent(&track) != FALSE;
		}
	} else if (message == WM_MOUSELEAVE) {
		self->m_headerMenuHovered = false;
		self->m_headerMenuTrackingMouse = false;
		::InvalidateRect(window, nullptr, FALSE);
	}
	const LRESULT result = ::DefSubclassProc(window, message, wParam, lParam);
	if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE) {
		::InvalidateRect(window, nullptr, FALSE);
	}
	return result;
}

int CWorkbenchPanelHost::GetHeaderHeightPixels() const noexcept
{
	if (m_edge == WorkbenchEdge::Bottom) return 0;
	return ScaleDip(kHeaderHeightDip, m_dpi);
}

LRESULT CALLBACK CWorkbenchPanelHost::WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	return DispatchChild(Child::Panel, window, message, wParam, lParam);
}

LRESULT CWorkbenchPanelHost::DispatchChild(Child child, cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	auto* host = reinterpret_cast<CWorkbenchPanelHost*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		host = create ? static_cast<CWorkbenchPanelHost*>(create->lpCreateParams) : nullptr;
		if (!host || host->m_closed) return FALSE;
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host));
		if (!IsHostWindow(window, host)) return FALSE;
		(child == Child::Panel ? host->m_window : host->m_sashWindow) = window;
	}
	if (!host) return ::DefWindowProcW(window, message, wParam, lParam);
	if (message == WM_NCDESTROY) {
		auto& slot = child == Child::Panel ? host->m_window : host->m_sashWindow;
		if (slot == window) slot = nullptr;
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		return ::DefWindowProcW(window, message, wParam, lParam);
	}
	return child == Child::Panel
		? host->HandleMessage(message, wParam, lParam)
		: host->HandleSashMessage(message, wParam, lParam);
}

LRESULT CWorkbenchPanelHost::HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	switch (message) {
	case WM_DRAWITEM: {
		const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
		if (draw != nullptr && draw->CtlID == kHeaderMenuControlId
			&& draw->hwndItem == m_headerMenuButton) {
			PaintHeaderMenuButton(*draw);
			return TRUE;
		}
		break;
	}
	case WM_COMMAND:
		if (LOWORD(wParam) == kHeaderMenuControlId && HIWORD(wParam) == BN_CLICKED) {
			ShowHeaderMenu();
			return 0;
		}
		break;
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT:
		Paint();
		return 0;
	case WM_DPICHANGED: {
		const auto window = m_window;
		m_dpi = HIWORD(wParam);
		LayoutTool();
		if (IsHostWindow(window, this)) ::InvalidateRect(window, nullptr, FALSE);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (!m_headerDrag || !IsHeaderPoint(point)) break;
		m_headerPressed = true;
		m_headerDragging = false;
		m_headerDragOrigin = point;
		::SetCapture(m_window);
		return 0;
	}
	case WM_MOUSEMOVE: {
		if (!m_headerPressed) break;
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (!m_headerDragging) {
			const int dragX = std::max(1, ::GetSystemMetrics(SM_CXDRAG));
			const int dragY = std::max(1, ::GetSystemMetrics(SM_CYDRAG));
			if (std::abs(point.x - m_headerDragOrigin.x) < dragX
				&& std::abs(point.y - m_headerDragOrigin.y) < dragY) {
				return 0;
			}
			m_headerDragging = true;
		}
		::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
		return 0;
	}
	case WM_LBUTTONUP: {
		if (!m_headerPressed) break;
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		EndHeaderDrag(m_headerDragging, point);
		return 0;
	}
	case WM_CAPTURECHANGED:
		EndHeaderDrag(false, POINT{});
		return 0;
	case WM_SETCURSOR:
		if (m_headerDragging) {
			::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
			return TRUE;
		}
		break;
	case WM_SETFOCUS:
	case WM_KILLFOCUS: {
		const auto tool = m_tool;
		if (!m_closed && tool && m_state != WorkbenchPanelState::Hidden) {
			if (message == WM_SETFOCUS) tool->Activate();
			else if (!ContainsFocus(m_window, cxx::WindowMessage::Sender(wParam))) tool->Deactivate();
		}
		return 0;
	}
	default:
		break;
	}
	return ::DefWindowProcW(m_window, message, wParam, lParam);
}

bool CWorkbenchPanelHost::IsHeaderPoint(POINT clientPoint) const noexcept
{
	const int headerHeight = GetHeaderHeightPixels();
	if (headerHeight <= 0 || m_window == nullptr) return false;
	if (m_headerMenuButton != nullptr && ::IsWindowVisible(m_headerMenuButton)) {
		RECT action{};
		if (::GetWindowRect(m_headerMenuButton, &action)) {
			::MapWindowPoints(nullptr, m_window, reinterpret_cast<POINT*>(&action), 2);
			if (::PtInRect(&action, clientPoint)) return false;
		}
	}
	RECT client{};
	::GetClientRect(m_window, &client);
	return clientPoint.y >= client.top && clientPoint.y < client.top + headerHeight
		&& clientPoint.x >= client.left && clientPoint.x < client.right;
}

void CWorkbenchPanelHost::EndHeaderDrag(bool deliver, POINT clientPoint)
{
	if (!m_headerPressed) return;
	m_headerPressed = false;
	m_headerDragging = false;
	const auto window = m_window;
	const auto edge = m_edge;
	const auto drag = m_headerDrag;
	if (::GetCapture() == window) ::ReleaseCapture();
	if (!deliver || !drag || !window || ::GetWindowLongPtrW(window, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)
		|| m_headerDrag != drag || m_closed) return;
	POINT screenPoint = clientPoint;
	if (!::ClientToScreen(window, &screenPoint)) return;
	// The gesture has already surrendered capture. A rejected move has no
	// local state to publish, even if it replaced its own callback.
	(void)CallbackBoundary::Try([&] { (*drag)(edge, screenPoint); });
}

void CWorkbenchPanelHost::LayoutTool()
{
	if (m_closed || m_tool == nullptr || m_window == nullptr) return;
	const auto window = m_window;
	const auto tool = m_tool;
	RECT client{};
	if (!::GetClientRect(window, &client)) return;
	LayoutHeaderMenuButton();
	if (!IsHostWindow(window, this)) return;
	client.top = std::min(client.bottom, client.top + GetHeaderHeightPixels());
	// Font metrics are layout input. Applying WM_SETFONT after a tool has laid out
	// its children lets native controls reset geometry such as EDIT's formatting
	// rectangle after the tool established it.
	if (m_font.Get() != nullptr) {
		::EnumChildWindows(window, ApplyChromeFont, cxx::WindowMessage::ToLong(m_font.Get()));
	}
	if (IsHostWindow(window, this)) tool->Layout(client, m_dpi);
}

void CWorkbenchPanelHost::LayoutHeaderMenuButton()
{
	if (m_headerMenuButton == nullptr || m_window == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	const int headerHeight = GetHeaderHeightPixels();
	const bool visible = headerHeight > 0 && m_headerMenu != nullptr;
	if (!visible) {
		::ShowWindow(m_headerMenuButton, SW_HIDE);
		return;
	}
	const int side = std::min(headerHeight, ScaleDip(kHeaderActionSideDip, m_dpi));
	const int trailing = ScaleDip(kHeaderActionTrailingDip, m_dpi);
	const int left = std::max<LONG>(client.left, client.right - trailing - side);
	const int top = client.top + std::max(0, (headerHeight - side) / 2);
	::SetWindowPos(m_headerMenuButton, HWND_TOP, left, top, side, side,
		SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOCOPYBITS | SWP_NOREDRAW);
	::InvalidateRect(m_headerMenuButton, nullptr, FALSE);
}

HFONT CWorkbenchPanelHost::AcquireCodiconFont(int height) noexcept
{
	if (height <= 0) return nullptr;
	if (m_codiconFont != nullptr && m_codiconFontHeight == height) return m_codiconFont;
	ReleaseCodiconFont();
	const auto faceName = workbench::icons::CCodiconFont::Instance().FaceName();
	if (faceName.empty()) return nullptr;
	m_codiconFont = workbench::icons::CreateLabelRunGlyphFont(faceName, height);
	if (m_codiconFont != nullptr) m_codiconFontHeight = height;
	return m_codiconFont;
}

void CWorkbenchPanelHost::ReleaseCodiconFont() noexcept
{
	if (m_codiconFont != nullptr) ::DeleteObject(m_codiconFont);
	m_codiconFont = nullptr;
	m_codiconFontHeight = 0;
}

void CWorkbenchPanelHost::Paint()
{
	PAINTSTRUCT paint{};
	const HDC target = ::BeginPaint(m_window, &paint);
	if (target == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	const int width = std::max(0L, client.right - client.left);
	const int height = std::max(0L, client.bottom - client.top);
	const bool buffered = width > 0 && height > 0 && m_backBuffer.Ensure(target, width, height);
	const HDC dc = buffered ? m_backBuffer.Dc() : target;
	RECT header = client;
	const int headerHeight = GetHeaderHeightPixels();
	header.bottom = std::min(header.bottom, header.top + headerHeight);
	const theme::ThemeColor surface = m_edge == WorkbenchEdge::Bottom
		? m_palette.Color(theme::ColorRole::BottomPanel)
		: m_edge == WorkbenchEdge::Left ? m_palette.Color(theme::ColorRole::SideBar) : m_palette.Color(theme::ColorRole::Panel);
	const HBRUSH background = ::CreateSolidBrush(surface.ToColorRef());
	::FillRect(dc, &client, background);
	::DeleteObject(background);
	if (headerHeight > 0) {
		const HBRUSH headerBrush = ::CreateSolidBrush(m_palette.Color(theme::ColorRole::Raised).ToColorRef());
		::FillRect(dc, &header, headerBrush);
		::DeleteObject(headerBrush);
		::SetBkMode(dc, TRANSPARENT);
		::SetTextColor(dc, m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		const HGDIOBJ previousFont = m_font.Get() == nullptr ? nullptr : ::SelectObject(dc, m_font.Get());
		const wchar_t* title = !m_title.empty() ? m_title.c_str()
			: m_edge == WorkbenchEdge::Left ? L"EXPLORER" : L"OUTLINE";
		::InflateRect(&header, -ScaleDip(8, m_dpi), 0);
		if (m_headerMenuButton != nullptr && ::IsWindowVisible(m_headerMenuButton)) {
			RECT action{};
			if (::GetWindowRect(m_headerMenuButton, &action)) {
				::MapWindowPoints(nullptr, m_window, reinterpret_cast<POINT*>(&action), 2);
				header.right = std::max(header.left, action.left - ScaleDip(4, m_dpi));
			}
		}
		::DrawTextW(dc, title, -1, &header, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
	}
	if (buffered) (void)m_backBuffer.Present(target, client);
	::EndPaint(m_window, &paint);
}

void CWorkbenchPanelHost::PaintHeaderMenuButton(const DRAWITEMSTRUCT& draw)
{
	if (draw.hDC == nullptr) return;
	const bool enabled = (draw.itemState & ODS_DISABLED) == 0;
	const bool pressed = (draw.itemState & ODS_SELECTED) != 0;
	const bool focused = (draw.itemState & ODS_FOCUS) != 0
		&& (draw.itemState & ODS_NOFOCUSRECT) == 0;
	const COLORREF background = enabled && (pressed || m_headerMenuHovered)
		? m_palette.Color(theme::ColorRole::ListHoverBackground).ToColorRef() : m_palette.Color(theme::ColorRole::Raised).ToColorRef();
	const COLORREF foreground = enabled
		? m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef() : m_palette.Color(theme::ColorRole::DisabledText).ToColorRef();
	const HBRUSH fill = ::CreateSolidBrush(background);
	if (fill != nullptr) {
		::FillRect(draw.hDC, &draw.rcItem, fill);
		::DeleteObject(fill);
	}
	RECT glyphBounds = draw.rcItem;
	if (pressed) ::OffsetRect(&glyphBounds, 0, 1);
	const auto glyph = workbench::icons::FindCodiconGlyph(L"ellipsis");
	const HFONT font = AcquireCodiconFont(ScaleDip(16, m_dpi));
	if (glyph.has_value() && font != nullptr) {
		const wchar_t text[] = { *glyph, L'\0' };
		const HGDIOBJ previousFont = ::SelectObject(draw.hDC, font);
		const int previousMode = ::SetBkMode(draw.hDC, TRANSPARENT);
		const COLORREF previousColor = ::SetTextColor(draw.hDC, foreground);
		::DrawTextW(draw.hDC, text, 1, &glyphBounds,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		::SetTextColor(draw.hDC, previousColor);
		::SetBkMode(draw.hDC, previousMode);
		if (previousFont != nullptr) ::SelectObject(draw.hDC, previousFont);
	}
	if (!focused) return;
	RECT focus = draw.rcItem;
	::InflateRect(&focus, -ScaleDip(2, m_dpi), -ScaleDip(2, m_dpi));
	const HBRUSH border = ::CreateSolidBrush(m_palette.Color(theme::ColorRole::ListFocusAndSelectionOutline).ToColorRef());
	if (border != nullptr) {
		::FrameRect(draw.hDC, &focus, border);
		::DeleteObject(border);
	}
}

void CWorkbenchPanelHost::ShowHeaderMenu()
{
	const auto items = m_headerMenu;
	const auto window = m_window;
	if (m_headerMenuButton == nullptr || !items || !window) return;
	const std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&::DestroyMenu)> menu(::CreatePopupMenu(), ::DestroyMenu);
	if (!menu) return;
	for (std::size_t index = 0; index < items->size(); ++index) {
		const auto& item = (*items)[index];
		const UINT flags = MF_STRING | (item.enabled ? MF_ENABLED : MF_GRAYED);
		if (!::AppendMenuW(menu.get(), flags, static_cast<UINT_PTR>(index + 1), item.title.c_str())) return;
	}
	RECT anchor{};
	if (!::GetWindowRect(m_headerMenuButton, &anchor)) return;
	const UINT chosen = ::TrackPopupMenuEx(menu.get(),
		TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_TOPALIGN | TPM_RIGHTALIGN,
		anchor.right, anchor.bottom, window, nullptr);
	// The popup pumps messages. Only the exact menu that supplied the command
	// may dispatch it, even when the replacement has the same titles and size.
	if (chosen == 0 || static_cast<std::size_t>(chosen) > items->size()
		|| ::GetWindowLongPtrW(window, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)
		|| m_headerMenu != items || m_closed) return;
	const auto& item = (*items)[static_cast<std::size_t>(chosen) - 1];
	if (item.enabled && item.invoke) (void)CallbackBoundary::Try(item.invoke);
}

int CWorkbenchPanelHost::ClampExtent(int extentDip) noexcept
{
	return std::clamp(extentDip, 0,
		static_cast<int>(layout::kMaximumWorkbenchLayoutCommittedExtentDip));
}

} // namespace workbench
