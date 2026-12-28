/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/viewcontainer/CViewContainerHost.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "CSelectLang.h"
#include "sakura_rc.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <string_view>
#include <windowsx.h>

namespace workbench::viewcontainer {
namespace {

using platform::foundation::CallbackBoundary;

constexpr wchar_t kWindowClass[] = L"SakuraViewContainerHost";
constexpr int kDefaultDpi = 96;
constexpr int kOutlinePreferredHeightDip = 180;
constexpr int kOutlineMinimumHeightDip = 96;
constexpr int kEmptyTextInsetDip = 12;

int ScaleDip(int dip, unsigned int dpi) noexcept
{
	return ::MulDiv(dip, static_cast<int>(dpi == 0 ? kDefaultDpi : dpi), kDefaultDpi);
}

[[nodiscard]] std::wstring LocalizedString(UINT resourceId, const wchar_t* fallback)
{
	const auto localized = CSelectLang::LoadStringW(resourceId);
	if (!localized.empty()) return std::wstring(localized);
	return fallback != nullptr ? std::wstring(fallback) : std::wstring();
}

bool EnsureWindowClass(HINSTANCE instance)
{
	static ATOM atom = 0;
	if (atom != 0) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
	windowClass.lpfnWndProc = CViewContainerHost::WindowProc;
	windowClass.lpszClassName = kWindowClass;
	atom = ::RegisterClassExW(&windowClass);
	if (atom != 0) return true;
	if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		atom = 1;
		return true;
	}
	return false;
}

} // namespace

CViewContainerHost::CViewContainerHost(std::shared_ptr<CViewContainerPages> pages,
	std::string logicalHostId, OutlineExpandedCallback outlineExpanded,
	OutlineRevealCallback outlineRevealed)
	: m_pages(std::move(pages))
	, m_logicalHostId(std::move(logicalHostId))
	, m_outlineExpandedCallback(std::move(outlineExpanded))
	, m_outlineRevealCallback(std::move(outlineRevealed))
{
}

CViewContainerHost::~CViewContainerHost()
{
	Close();
}

bool CViewContainerHost::Create(cxx::WindowMessage::Handle parent)
{
	if (m_closed || m_window != nullptr || parent == nullptr) return false;
	m_instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (m_instance == nullptr) m_instance = ::GetModuleHandleW(nullptr);
	if (!EnsureWindowClass(m_instance)) return false;
	m_window = ::CreateWindowExW(0, kWindowClass, L"",
		WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr,
		m_instance, this);
	return m_window != nullptr;
}

void CViewContainerHost::Layout(const RECT& contentRect, unsigned int dpi)
{
	if (m_closed || m_window == nullptr) return;
	m_bounds = contentRect;
	m_dpi = dpi == 0 ? kDefaultDpi : dpi;
	if (m_font.Dpi() != m_dpi) (void)m_font.Recreate(theme::ThemeFontKind::Chrome, m_dpi);
	::SetWindowPos(m_window, nullptr, contentRect.left, contentRect.top,
		std::max(0L, contentRect.right - contentRect.left),
		std::max(0L, contentRect.bottom - contentRect.top),
		SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
	LayoutChildren();
}

void CViewContainerHost::Activate()
{
	if (m_page.empty() || !m_pages || !m_pages->IsUsable()) return;
	if (!OwnsPage(m_page)) return;
	m_pages->ActivatePage(m_page);
}

void CViewContainerHost::Deactivate()
{
	if (!m_pages || !m_pages->IsUsable() || m_page.empty() || !OwnsPage(m_page)) return;
	m_pages->DeactivatePage(m_page);
}

bool CViewContainerHost::PreTranslateMessage(MSG& message)
{
	return m_pages && m_pages->IsUsable() && !m_page.empty() && OwnsPage(m_page)
		&& m_pages->PreTranslatePage(m_page, message);
}

void CViewContainerHost::Close()
{
	if (m_closed) return;
	if (m_changingPage) {
		m_closePending = true;
		return;
	}
	m_closed = true;
	m_page.clear();
	// The pages are shared with the other side bar and are owned elsewhere. Detaching
	// them before this window dies keeps their HWNDs valid for the surviving host.
	bool attachedPagePreserved = false;
	if (m_window && m_pages && m_pages->IsUsable()) {
		const bool enumerated = CallbackBoundary::Try([&] {
			for (const auto& id : m_pages->PageIds()) {
				if (!OwnsPage(id)) continue;
				const auto detached = m_pages->Detach(id);
				const bool stillAttached = detached.FinalState()
					? FinalStateOwnsHost(detached.FinalState()) : OwnsPage(id);
				if (stillAttached) attachedPagePreserved = true;
			}
		});
		// If enumeration itself failed, destroying this host cannot be proven safe.
		if (!enumerated) attachedPagePreserved = true;
	}
	if (attachedPagePreserved) {
		// Destroying this HWND would recursively destroy the pool-owned wrapper. Leave
		// an inert child for the page owner to detach or close. Park it outside the
		// enclosing Panel host so that parent's teardown cannot destroy the wrapper.
		bool preservedOutsideOwner = false;
		if (m_window != nullptr && ::IsWindow(m_window)) {
			const auto parkingParent = m_pages ? m_pages->ParkingParent() : nullptr;
			if (parkingParent != nullptr && ::IsWindow(parkingParent)) {
				if (::GetParent(m_window) == parkingParent) {
					preservedOutsideOwner = true;
				} else {
					::SetLastError(ERROR_SUCCESS);
					const cxx::WindowMessage::Handle previousParent = ::SetParent(m_window, parkingParent);
					preservedOutsideOwner = (previousParent != nullptr
						|| ::GetLastError() == ERROR_SUCCESS)
						&& ::GetParent(m_window) == parkingParent;
				}
			}
			::ShowWindow(m_window, SW_HIDE);
			::SetWindowLongPtrW(m_window, GWLP_USERDATA, 0);
		}
		m_closeStatus = preservedOutsideOwner
			? EViewContainerHostCloseStatus::DetachedPagePreserved
			: EViewContainerHostCloseStatus::DetachedPagePreservationFailed;
		m_window = nullptr;
		m_backBuffer.Reset();
		return;
	}
	if (m_window != nullptr && ::IsWindow(m_window)) ::DestroyWindow(m_window);
	m_window = nullptr;
	m_backBuffer.Reset();
	m_closeStatus = EViewContainerHostCloseStatus::Closed;
}

void CViewContainerHost::SetPalette(const theme::ThemePalette& palette)
{
	m_palette = palette;
	if (m_pages) m_pages->SetPalette(palette);
	if (m_window) ::InvalidateRect(m_window, nullptr, FALSE);
}

bool CViewContainerHost::IsOutlineExpanded() const noexcept
{
	return m_pages && m_pages->IsOutlineExpanded();
}

void CViewContainerHost::SetOutlineExpanded(bool expanded)
{
	(void)ApplyOutlineExpansion(expanded);
}

bool CViewContainerHost::ApplyOutlineExpansion(const bool expanded) noexcept
{
	if (m_closed || !m_pages) return false;
	if (m_pages->IsOutlineExpanded() == expanded) return true;
	m_pages->SetOutlineExpanded(expanded);

	// Retain the child/model across collapse.  On reopen, keep both the host and the
	// cached child non-painting until the child has its final bounds and visibility; this
	// prevents the old/zero rectangle from producing an intermediate empty frame.
	auto* outline = m_pages->Outline();
	const cxx::WindowMessage::Handle outlineWindow = outline != nullptr ? outline->GetHwnd() : nullptr;
	if (m_window != nullptr) ::SendMessageW(m_window, WM_SETREDRAW, FALSE, 0);
	if (outlineWindow != nullptr) ::SendMessageW(outlineWindow, WM_SETREDRAW, FALSE, 0);
	const bool laidOut = CallbackBoundary::Try([this] { LayoutChildren(); });
	if (outlineWindow != nullptr && ::IsWindow(outlineWindow)) {
		::SendMessageW(outlineWindow, WM_SETREDRAW, TRUE, 0);
	}
	if (m_window != nullptr) {
		::SendMessageW(m_window, WM_SETREDRAW, TRUE, 0);
		::RedrawWindow(m_window, nullptr, nullptr,
			RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE | RDW_NOINTERNALPAINT);
	}
	if (!laidOut || m_closed) return false;
	if (expanded) NotifyOutlineRevealed();
	return !m_closed && IsOutlineExpanded() == expanded;
}

void CViewContainerHost::NotifyOutlineRevealed() noexcept
{
	if (m_closed || !m_outlineRevealCallback || !m_pages || !m_pages->IsUsable()
		|| !m_pages->IsOutlineExpanded() || m_page != pageIds::Explorer
		|| !OwnsPage(pageIds::Explorer)) {
		return;
	}
	// A refresh failure leaves the already projected cached outline visible.
	(void)CallbackBoundary::Try(m_outlineRevealCallback);
}

bool CViewContainerHost::RequestOutlineExpanded(bool expanded) noexcept
{
	if (m_closed || !m_pages || m_requestingOutline) return false;
	if (m_pages->IsOutlineExpanded() == expanded) return true;
	const bool ownedExplorer = OwnsPage(pageIds::Explorer);
	m_requestingOutline = true;
	const bool accepted = !m_outlineExpandedCallback || CallbackBoundary::Invoke(
		[&] { return m_outlineExpandedCallback(expanded); }, []() noexcept { return false; });
	const bool applied = accepted && !m_closed && (!ownedExplorer || OwnsPage(pageIds::Explorer))
		&& ApplyOutlineExpansion(expanded);
	m_requestingOutline = false;
	if (!applied) return false;
	// The header click owns this frame. Publish the final host and child geometry
	// before returning to the input loop; a queued paint leaves the old Outline
	// rows visible in the space vacated by the collapsed child.
	if (m_window != nullptr) {
		::RedrawWindow(m_window, nullptr, nullptr,
			RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE | RDW_UPDATENOW);
	}
	return true;
}

void CViewContainerHost::FocusOutline()
{
	// Outline is a View nested in the Explorer ViewContainer, so focusing it also
	// selects that container. This mirrors VS Code's `outline.focus`.
	const auto shown = ShowPage(pageIds::Explorer);
	if (shown != EViewContainerHostPageStatus::Applied
		&& shown != EViewContainerHostPageStatus::AlreadyApplied) {
		return;
	}
	// Focus is a projection/activation operation, not a user expansion request.
	SetOutlineExpanded(true);
	if (m_pages) {
		if (auto* outline = m_pages->Outline()) outline->Activate();
	}
}

EViewContainerHostPageStatus CViewContainerHost::ShowPage(
	const std::string_view containerId)
{
	if (m_closed || m_changingPage || !m_pages || !m_pages->IsUsable()) {
		return EViewContainerHostPageStatus::InvalidHost;
	}
	m_changingPage = true;
	const auto status = ChangePage(containerId);
	m_changingPage = false;
	if (m_closePending) {
		m_closePending = false;
		Close();
		return EViewContainerHostPageStatus::InvalidHost;
	}
	return status;
}

EViewContainerHostPageStatus CViewContainerHost::ChangePage(
	const std::string_view containerId) noexcept
{
	using Status = EViewContainerHostPageStatus;
	if (!containerId.empty() && !m_pages->Contains(containerId)) return Status::UnknownContainer;
	if (!containerId.empty() && m_page == containerId && OwnsPage(containerId)) {
		return RefreshPageProjection() ? Status::AlreadyApplied : Status::AttachFailed;
	}
	const auto host = PageHost();
	if (!containerId.empty() && !host) return Status::InvalidHost;

	// The caller can pass a view of ActivePage(). Own the requested id before
	// the first callback and keep the previous one available for rollback.
	std::string desired;
	try {
		desired.assign(containerId);
	} catch (const std::bad_alloc&) {
		return Status::AttachFailed;
	} catch (const std::length_error&) {
		return Status::AttachFailed;
	}
	const bool ownedPrevious = OwnsPage(m_page);
	if (ownedPrevious) {
		const auto detached = m_pages->Detach(m_page);
		if (!detached.Succeeded()) {
			const bool stillAttached = detached.FinalState()
				? FinalStateOwnsHost(detached.FinalState()) : OwnsPage(m_page);
			if (!stillAttached) m_page.clear();
			return RefreshPageProjection() ? Status::DetachFailed : Status::CompensationFailed;
		}
	}

	bool desiredAttached = false;
	if (desired.empty()) {
		m_page.swap(desired);
		if (RefreshPageProjection()) return Status::Cleared;
		m_page.swap(desired);
	} else {
		const auto attached = m_pages->Attach(desired, *host);
		desiredAttached = attached.FinalState()
			? FinalStateOwnsHost(attached.FinalState()) : OwnsPage(desired);
		if (attached.Succeeded() && desiredAttached) {
			m_page.swap(desired);
			if (RefreshPageProjection()) return Status::Applied;
			m_page.swap(desired);
		}
	}

	// Even a failed attach can leave the destination physically attached.
	// Remove it before compensating so two pages never share this host.
	if (desiredAttached) {
		const auto detached = m_pages->Detach(desired);
		const bool retained = detached.FinalState()
			? FinalStateOwnsHost(detached.FinalState()) : OwnsPage(desired);
		if (retained) {
			m_page.swap(desired);
			(void)RefreshPageProjection();
			return Status::CompensationFailed;
		}
	}
	bool restored = !ownedPrevious;
	if (ownedPrevious && host) {
		const auto compensation = m_pages->Attach(m_page, *host);
		const bool previousAttached = compensation.FinalState()
			? FinalStateOwnsHost(compensation.FinalState()) : OwnsPage(m_page);
		restored = compensation.Succeeded() && previousAttached;
		if (!previousAttached) m_page.clear();
	} else {
		m_page.clear();
	}
	if (!RefreshPageProjection() || !restored) return Status::CompensationFailed;
	return desired.empty() ? Status::DetachFailed : Status::AttachFailed;
}

bool CViewContainerHost::FinalStateOwnsHost(
	const std::optional<ViewContainerPageState>& state) const noexcept
{
	return state && state->IsAttachedTo(reinterpret_cast<ViewContainerNativeHandle>(m_window));
}

bool CViewContainerHost::RefreshPageProjection() noexcept
{
	const bool laidOut = CallbackBoundary::Try([this] { LayoutChildren(); });
	if (m_window) ::InvalidateRect(m_window, nullptr, FALSE);
	return laidOut;
}

bool CViewContainerHost::OwnsPage(const std::string_view containerId) const noexcept
{
	return m_pages != nullptr && m_window != nullptr && !containerId.empty()
		&& m_pages->AttachedHost(containerId) == m_window;
}

std::optional<ViewContainerPageHost> CViewContainerHost::PageHost() const noexcept
{
	if (m_window == nullptr || !::IsWindow(m_window)) return std::nullopt;
	layout::EViewContainerLocation location;
	if (m_logicalHostId == layout::ids::part::Sidebar) {
		location = layout::EViewContainerLocation::Sidebar;
	} else if (m_logicalHostId == layout::ids::part::Auxiliarybar) {
		location = layout::EViewContainerLocation::AuxiliaryBar;
	} else {
		return std::nullopt;
	}
	try {
		return ViewContainerPageHost{ m_logicalHostId, location,
			reinterpret_cast<ViewContainerNativeHandle>(m_window) };
	} catch (const std::bad_alloc&) {
		return std::nullopt;
	}
}

int CViewContainerHost::OutlineHeaderHeightPixels(unsigned int dpi) noexcept
{
	return ScaleDip(kViewPaneHeaderDip, dpi);
}

LRESULT CALLBACK CViewContainerHost::WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		auto* self = static_cast<CViewContainerHost*>(
			reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		if (self) self->m_window = window;
	}
	auto* self = reinterpret_cast<CViewContainerHost*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!self) return ::DefWindowProcW(window, message, wParam, lParam);
	if (message == WM_NCDESTROY) {
		self->m_window = nullptr;
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		return ::DefWindowProcW(window, message, wParam, lParam);
	}
	return self->HandleMessage(message, wParam, lParam);
}

LRESULT CViewContainerHost::HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	switch (message) {
	case WM_PAINT:
		Paint();
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		// The class has no CS_HREDRAW/CS_VREDRAW, so a resize invalidates only the
		// newly exposed strip. The OUTLINE header is anchored to the bottom edge and
		// would otherwise leave its previous label painted at the old height.
		::InvalidateRect(m_window, nullptr, FALSE);
		return 0;
	case WM_LBUTTONUP: {
		if (m_page != pageIds::Explorer) break;
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (IsOutlineHeaderPoint(point)) {
			(void)RequestOutlineExpanded(!IsOutlineExpanded());
			return 0;
		}
		break;
	}
	case WM_SETCURSOR: {
		POINT point{};
		::GetCursorPos(&point);
		::ScreenToClient(m_window, &point);
		if (IsOutlineHeaderPoint(point)) {
			::SetCursor(::LoadCursor(nullptr, IDC_HAND));
			return TRUE;
		}
		break;
	}
	}
	return ::DefWindowProcW(m_window, message, wParam, lParam);
}

void CViewContainerHost::LayoutChildren()
{
	if (m_window == nullptr || !m_pages || !m_pages->IsUsable()) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	// The header strip is repositioned by every relayout, so the region it used to
	// occupy must be repainted as well. Invalidating only the new rectangle left the
	// previous "OUTLINE" label on screen once per layout change.
	const RECT previousHeader = m_outlineHeader;
	const auto invalidateHeaderChange = [this, &previousHeader]() noexcept {
		if (!::IsRectEmpty(&previousHeader)) ::InvalidateRect(m_window, &previousHeader, FALSE);
		if (!::IsRectEmpty(&m_outlineHeader)) ::InvalidateRect(m_window, &m_outlineHeader, FALSE);
	};

	// Never touch a page the other side bar now renders; only pages still parented here
	// are this host's to hide.
	for (const auto& id : m_pages->PageIds()) {
		if (!OwnsPage(id)) continue;
		if (m_page == id) continue;
		m_pages->SetPageVisible(id, false);
	}

	if (m_page.empty() || !OwnsPage(m_page)) {
		m_outlineHeader = {};
		invalidateHeaderChange();
		return;
	}
	if (m_page == pageIds::SourceControl) {
		m_pages->LayoutPage(m_page, client);
		if (auto* scm = m_pages->SourceControl()) scm->Layout(client, m_dpi);
		m_pages->SetPageVisible(pageIds::SourceControl, true);
		m_pages->NotifyPageLayout(pageIds::SourceControl);
		m_outlineHeader = {};
		invalidateHeaderChange();
		return;
	}
	if (m_page == pageIds::Search) {
		m_pages->LayoutPage(m_page, client);
		if (auto* view = m_pages->Search()) view->Layout(client, m_dpi);
		m_pages->SetPageVisible(pageIds::Search, true);
		m_pages->NotifyPageLayout(pageIds::Search);
		m_outlineHeader = {};
		invalidateHeaderChange();
		return;
	}
	if (m_page == pageIds::Extensions || m_page == pageIds::RunAndDebug) {
		m_pages->LayoutPage(m_page, client);
		m_pages->LayoutPageContent(m_page, client, m_dpi);
		m_pages->SetPageVisible(m_page, true);
		m_pages->NotifyPageLayout(m_page);
		m_outlineHeader = {};
		invalidateHeaderChange();
		return;
	}
	if (m_page != pageIds::Explorer) {
		// Side-bar client and contributed wrapper coordinates are equivalent:
		// both start at the host origin and occupy the complete client.
		m_pages->LayoutPageProjection(m_page, client, client, m_dpi);
		m_pages->SetPageVisible(m_page, true);
		m_outlineHeader = {};
		invalidateHeaderChange();
		return;
	}

	auto* explorer = m_pages->Explorer();
	auto* outline = m_pages->Outline();
	if (explorer == nullptr || outline == nullptr) return;
	const bool outlineExpanded = m_pages->IsOutlineExpanded();
	const int headerHeight = OutlineHeaderHeightPixels(m_dpi);
	const int available = std::max(0L, client.bottom - client.top);
	int outlineHeight = 0;
	if (outlineExpanded) {
		const int minimum = ScaleDip(kOutlineMinimumHeightDip, m_dpi);
		outlineHeight = std::clamp(ScaleDip(kOutlinePreferredHeightDip, m_dpi), minimum,
			std::max(minimum, available / 2));
		outlineHeight = std::min(outlineHeight, std::max(0, available - headerHeight));
	}
	m_outlineHeader = { client.left, client.bottom - outlineHeight - headerHeight, client.right,
		client.bottom - outlineHeight };
	const RECT explorerBounds{ client.left, client.top, client.right, m_outlineHeader.top };
	const RECT outlineBounds{ client.left, m_outlineHeader.bottom, client.right, client.bottom };
	m_pages->LayoutPage(m_page, client, &m_outlineHeader);
	explorer->Layout(explorerBounds, m_dpi);
	outline->Layout(outlineBounds, m_dpi);
	m_pages->SetPageVisible(pageIds::Explorer, true);
	m_pages->NotifyPageLayout(pageIds::Explorer);
	invalidateHeaderChange();
}

void CViewContainerHost::Paint()
{
	PAINTSTRUCT paint{};
	const HDC target = ::BeginPaint(m_window, &paint);
	RECT client{};
	::GetClientRect(m_window, &client);
	const int width = std::max(0L, client.right - client.left);
	const int height = std::max(0L, client.bottom - client.top);
	const bool buffered = width > 0 && height > 0 && m_backBuffer.Ensure(target, width, height);
	const HDC dc = buffered ? m_backBuffer.Dc() : target;
	const HBRUSH background = ::CreateSolidBrush(m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
	::FillRect(dc, &client, background);
	::DeleteObject(background);
	if (m_font.Get()) ::SelectObject(dc, m_font.Get());
	::SetBkMode(dc, TRANSPARENT);
	// A container that the other side bar has taken over is no longer rendered here, so
	// this Part is empty even though its owner has not applied the new selection yet.
	if (m_page.empty() || !OwnsPage(m_page)) {
		const auto message = LocalizedString(STR_WORKBENCH_VIEWCONTAINER_EMPTY,
			L"Drag a view here to display it.");
		DrawCenteredMessage(dc, message);
		if (buffered) (void)m_backBuffer.Present(target, client);
		::EndPaint(m_window, &paint);
		return;
	}
	if (!::IsRectEmpty(&m_outlineHeader)) {
		const auto label = LocalizedString(STR_WORKBENCH_VIEWCONTAINER_OUTLINE, L"OUTLINE");
		PaintViewPaneHeader(dc, m_outlineHeader, label, !IsOutlineExpanded(), true, m_dpi, m_palette);
	}
	if (buffered) (void)m_backBuffer.Present(target, client);
	::EndPaint(m_window, &paint);
}

bool CViewContainerHost::IsOutlineHeaderPoint(POINT point) const noexcept
{
	return ::PtInRect(&m_outlineHeader, point) != FALSE;
}

void CViewContainerHost::DrawCenteredMessage(HDC dc, std::wstring_view message) const
{
	RECT client{};
	::GetClientRect(m_window, &client);
	const int inset = ScaleDip(kEmptyTextInsetDip, m_dpi);
	RECT text{ client.left + inset, client.top + inset, client.right - inset, client.bottom - inset };
	if (::IsRectEmpty(&text)) return;
	::SetTextColor(dc, m_palette.Color(theme::ColorRole::SecondaryText).ToColorRef());
	RECT measured = text;
	::DrawTextW(dc, message.data(), static_cast<int>(message.size()), &measured,
		DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
	const int height = measured.bottom - measured.top;
	const int room = std::max(0L, text.bottom - text.top);
	if (height < room) text.top += (room - height) / 2;
	::DrawTextW(dc, message.data(), static_cast<int>(message.size()), &text, DT_WORDBREAK | DT_CENTER | DT_NOPREFIX);
}

} // namespace workbench::viewcontainer
