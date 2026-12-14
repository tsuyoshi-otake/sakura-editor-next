/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/viewcontainer/CViewContainerPages.h"
#include "debug/window/DebugWorkbenchTool.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "CSelectLang.h"

#include <algorithm>
#include <utility>

namespace workbench::viewcontainer {

namespace {

constexpr wchar_t kPageWindowClass[] = L"SakuraEditorNext.ViewContainerPage";
constexpr COLORREF kDefaultPageBackground = RGB(0x25, 0x25, 0x26);

void PaintPageBackground(HWND window, HDC dc, const RECT& bounds) noexcept
{
	const LONG_PTR encoded = ::GetWindowLongPtrW(window, GWLP_USERDATA);
	const COLORREF color = encoded == 0 ? kDefaultPageBackground
		: static_cast<COLORREF>(encoded - 1);
	const HBRUSH brush = ::CreateSolidBrush(color);
	if (brush != nullptr) {
		::FillRect(dc, &bounds, brush);
		::DeleteObject(brush);
	}
}

void ShowPageWindow(HWND window, bool visible)
{
	if (window == nullptr || !::IsWindow(window)) return;
	if (::IsWindowVisible(window) == (visible != FALSE)) return;
	::ShowWindow(window, visible ? SW_SHOW : SW_HIDE);
	if (!visible) return;
	// A page can refresh while another ViewContainer is active.  Showing that
	// already-updated child must paint its whole subtree before the workbench
	// presents it, otherwise stale rows or a stale scrollbar can survive until a
	// later unrelated paint message.
	::RedrawWindow(window, nullptr, nullptr,
		RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | RDW_NOERASE);
}

void RedrawVisiblePage(HWND window)
{
	if (window == nullptr || !::IsWindow(window) || !::IsWindowVisible(window)) return;
	::RedrawWindow(window, nullptr, nullptr,
		RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | RDW_NOERASE);
}

[[nodiscard]] bool ReparentWindow(HWND window, HWND parent) noexcept
{
	if (window == nullptr || !::IsWindow(window) || parent == nullptr || !::IsWindow(parent)) {
		return false;
	}
	if (::GetParent(window) == parent) return true;
	::SetLastError(ERROR_SUCCESS);
	const HWND previous = ::SetParent(window, parent);
	return (previous != nullptr || ::GetLastError() == ERROR_SUCCESS)
		&& ::GetParent(window) == parent;
}

LRESULT CALLBACK PageWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(window, &paint);
		PaintPageBackground(window, dc, paint.rcPaint);
		::EndPaint(window, &paint);
		return 0;
	}
	case WM_PRINTCLIENT: {
		RECT client{};
		::GetClientRect(window, &client);
		PaintPageBackground(window, reinterpret_cast<HDC>(wParam), client);
		return 0;
	}
	case WM_NCHITTEST:
		return HTTRANSPARENT;
	}
	return ::DefWindowProcW(window, message, wParam, lParam);
}

[[nodiscard]] bool EnsurePageWindowClass(HINSTANCE instance) noexcept
{
	static ATOM atom = 0;
	if (atom != 0) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.lpfnWndProc = PageWindowProc;
	windowClass.lpszClassName = kPageWindowClass;
	atom = ::RegisterClassExW(&windowClass);
	if (atom != 0) return true;
	if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		atom = 1;
		return true;
	}
	return false;
}

} // namespace

class CViewContainerPages::PageAdapter final : public IViewContainerPage {
public:
	PageAdapter(CViewContainerPages& owner, const PageKind kind)
		: m_owner(owner)
		, m_kind(kind)
		, m_frameSurface(static_cast<rendering::FrameSurfaceId>(kind) + 1)
	{
	}

	~PageAdapter() override
	{
		Cleanup();
	}

	[[nodiscard]] bool CreateNative(HWND parkingParent) noexcept
	{
		if (m_created || m_closeInvoked || parkingParent == nullptr || !::IsWindow(parkingParent)) {
			return false;
		}
		m_parkingParent = parkingParent;
		HINSTANCE instance = reinterpret_cast<HINSTANCE>(
			::GetWindowLongPtrW(parkingParent, GWLP_HINSTANCE));
		if (instance == nullptr) instance = ::GetModuleHandleW(nullptr);
		if (!EnsurePageWindowClass(instance)) return false;
		// One page-owned wrapper is the only HWND the pool reparents. All native roots,
		// including Explorer's nested Outline View, remain children of this wrapper, so
		// a native reparent has no partially-moved multi-window failure state.
		// The wrapper paints uncovered space, including an empty Outline, with the
		// side-bar color. Native child views still paint their own content.
		m_window = ::CreateWindowExW(0, kPageWindowClass, L"",
			WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0,
			parkingParent, nullptr, instance, nullptr);
		if (m_window == nullptr) return false;
		::SetWindowLongPtrW(m_window, GWLP_USERDATA,
			static_cast<LONG_PTR>(m_owner.m_pageBackground) + 1);
		try {
			switch (m_kind) {
			case PageKind::Explorer:
				m_explorer = std::make_unique<explorer::CExplorerTool>();
				m_outline = std::make_unique<outline::COutlineWorkbenchTool>(m_owner.m_dialog);
				if (!m_explorer->Create(m_window) || !m_outline->Create(m_window)) {
					Cleanup();
					return false;
				}
				break;
			case PageKind::SourceControl:
				m_scm = std::make_unique<scm::CScmWorkbenchTool>();
				if (!m_scm->Create(m_window)) {
					Cleanup();
					return false;
				}
				break;
			case PageKind::Search:
				m_search = std::make_unique<search::CSearchWorkbenchTool>();
				if (!m_search->Create(m_window)) {
					Cleanup();
					return false;
				}
				break;
			case PageKind::Extensions:
				m_extensions = std::make_unique<extensions::CExtensionsWorkbenchTool>();
				if (!m_extensions->Create(m_window)) {
					Cleanup();
					return false;
				}
				break;
			case PageKind::RunAndDebug:
				if (!m_owner.m_runAndDebug || m_owner.m_runAndDebug->GetHwnd()) {
					Cleanup();
					return false;
				}
				m_debug = m_owner.m_runAndDebug;
				if (!m_debug->Create(m_window)) {
					Cleanup();
					return false;
				}
				break;
			}
		} catch (...) {
			Cleanup();
			return false;
		}
		ApplyVisible(false);
		if (!m_frameSurface.Open("workbench.window.detached", false).Accepted()) {
			Cleanup();
			return false;
		}
		m_created = true;
		m_owner.Bind(m_kind, this);
		return true;
	}

	[[nodiscard]] std::string_view ContainerId() const noexcept override
	{
		switch (m_kind) {
		case PageKind::Explorer: return pageIds::Explorer;
		case PageKind::SourceControl: return pageIds::SourceControl;
		case PageKind::Search: return pageIds::Search;
		case PageKind::Extensions: return pageIds::Extensions;
		case PageKind::RunAndDebug: return pageIds::RunAndDebug;
		}
		return {};
	}

	[[nodiscard]] ViewContainerFocusCaptureResult CaptureFocusToken() noexcept override
	{
		if (!m_attachedHost) return { EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
		const HWND focused = ::GetFocus();
		if (focused == nullptr || !OwnsWindow(focused)) {
			return { EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
		}
		return { EViewContainerFocusCaptureStatus::Captured,
			ViewContainerFocusToken{ reinterpret_cast<ViewContainerNativeHandle>(focused) } };
	}

	[[nodiscard]] EViewContainerPageDetachStatus Detach(
		const ViewContainerPageHost& host) noexcept override
	{
		if (!m_created || !m_attachedHost || *m_attachedHost != host) {
			return EViewContainerPageDetachStatus::Failed;
		}
		ApplyVisible(false);
		const HWND previousHost = reinterpret_cast<HWND>(host.nativeParent);
		if (previousHost != nullptr && ::IsWindow(previousHost)) {
			::InvalidateRect(previousHost, nullptr, FALSE);
		}
		m_attachedHost.reset();
		return EViewContainerPageDetachStatus::Detached;
	}

	[[nodiscard]] EViewContainerPageReparentStatus Reparent(
		const ViewContainerNativeHandle nativeParent) noexcept override
	{
		if (!m_created || m_attachedHost) return EViewContainerPageReparentStatus::Failed;
		if (nativeParent == m_nativeParent) return EViewContainerPageReparentStatus::Reparented;
		HWND target = nativeParent == 0 ? m_parkingParent
			: reinterpret_cast<HWND>(nativeParent);
		if (target == nullptr || !::IsWindow(target)) return EViewContainerPageReparentStatus::Failed;
		if (!ReparentWindow(m_window, target)) return EViewContainerPageReparentStatus::Failed;
		m_nativeParent = nativeParent;
		return EViewContainerPageReparentStatus::Reparented;
	}

	[[nodiscard]] EViewContainerPageAttachStatus Attach(
		const ViewContainerPageHost& host) noexcept override
	{
		if (!m_created || m_attachedHost || host.nativeParent == 0
			|| host.nativeParent != m_nativeParent) {
			return EViewContainerPageAttachStatus::Failed;
		}
		std::optional<ViewContainerPageHost> staged;
		try {
			staged.emplace(host);
		} catch (...) {
			return EViewContainerPageAttachStatus::Failed;
		}
		m_attachedHost = std::move(staged);
		ApplyVisible(m_visible && m_layoutValid);
		return EViewContainerPageAttachStatus::Attached;
	}

	[[nodiscard]] EViewContainerFocusRestoreStatus RestoreFocusToken(
		const ViewContainerFocusToken token) noexcept override
	{
		const HWND target = reinterpret_cast<HWND>(token.value);
		if (!m_attachedHost || target == nullptr || !::IsWindow(target) || !OwnsWindow(target)) {
			return EViewContainerFocusRestoreStatus::Failed;
		}
		(void)::SetFocus(target);
		return ::GetFocus() == target ? EViewContainerFocusRestoreStatus::Restored
			: EViewContainerFocusRestoreStatus::Failed;
	}

	[[nodiscard]] EViewContainerPageCloseStatus Close() noexcept override
	{
		if (m_closeInvoked) return EViewContainerPageCloseStatus::Closed;
		m_closeInvoked = true;
		const bool frameClosed = !m_frameSurface.IsOpen() || m_frameSurface.Close().Accepted();
		Cleanup();
		return frameClosed ? EViewContainerPageCloseStatus::Closed
			: EViewContainerPageCloseStatus::Failed;
	}

	void SetVisible(const bool visible) noexcept
	{
		const bool effectiveVisible = visible && m_layoutValid;
		if (!m_frameSurface.SetVisible(
			m_attachedHost.has_value() && effectiveVisible).Accepted()) return;
		m_visible = visible;
		if (m_attachedHost) ApplyVisible(effectiveVisible);
	}

	void SynchronizeFrame(const std::optional<ViewContainerPageState>& state) noexcept
	{
		if (!state || state->state != EViewContainerPageStableState::Attached || !state->host) {
			(void)m_frameSurface.SetVisible(false);
			(void)m_frameSurface.SetHost("workbench.window.detached");
			return;
		}
		(void)m_frameSurface.SetHost(state->host->id);
		(void)m_frameSurface.SetVisible(m_visible && m_layoutValid);
	}

	void Layout(const RECT& bounds, const RECT* excludedHostChrome) noexcept
	{
		if (m_window == nullptr || !::IsWindow(m_window)) return;
		const LONG width = std::max(0L, bounds.right - bounds.left);
		const LONG height = std::max(0L, bounds.bottom - bounds.top);
		if (!::SetWindowPos(m_window, nullptr, bounds.left, bounds.top, width, height,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW)) {
			m_layoutValid = false;
			ApplyVisible(false);
			return;
		}
		if (excludedHostChrome == nullptr || ::IsRectEmpty(excludedHostChrome)) {
			m_layoutValid = ::SetWindowRgn(m_window, nullptr, TRUE) != 0;
			if (!m_layoutValid) ApplyVisible(false);
			return;
		}
		const LONG excludedTop = std::clamp(
			excludedHostChrome->top - bounds.top, 0L, height);
		const LONG excludedBottom = std::clamp(
			excludedHostChrome->bottom - bounds.top, excludedTop, height);
		HRGN contentRegion = ::CreateRectRgn(0, 0, width, excludedTop);
		HRGN lowerRegion = ::CreateRectRgn(0, excludedBottom, width, height);
		if (contentRegion == nullptr || lowerRegion == nullptr) {
			if (contentRegion != nullptr) ::DeleteObject(contentRegion);
			if (lowerRegion != nullptr) ::DeleteObject(lowerRegion);
			m_layoutValid = false;
			ApplyVisible(false);
			return;
		}
		(void)::CombineRgn(contentRegion, contentRegion, lowerRegion, RGN_OR);
		::DeleteObject(lowerRegion);
		// SetWindowRgn owns the region only on success. The hole is host-owned chrome,
		// so WS_CLIPCHILDREN excludes content roots but not the Outline header.
		if (::SetWindowRgn(m_window, contentRegion, TRUE) == 0) {
			::DeleteObject(contentRegion);
			m_layoutValid = false;
			ApplyVisible(false);
			return;
		}
		m_layoutValid = true;
	}

	[[nodiscard]] bool OwnsWindow(HWND target) const noexcept
	{
		if (target == nullptr || !::IsWindow(target)) return false;
		const auto owns = [target](HWND root) noexcept {
			return root != nullptr && ::IsWindow(root)
				&& (target == root || ::IsChild(root, target));
		};
		return owns(m_window);
	}

	[[nodiscard]] HWND PrimaryWindow() const noexcept
	{
		return m_window;
	}

	[[nodiscard]] HWND ContentWindow() const noexcept
	{
		switch (m_kind) {
		case PageKind::Explorer: return m_explorer ? m_explorer->GetHwnd() : nullptr;
		case PageKind::SourceControl: return m_scm ? m_scm->GetHwnd() : nullptr;
		case PageKind::Search: return m_search ? m_search->GetHwnd() : nullptr;
		case PageKind::Extensions: return m_extensions ? m_extensions->GetHwnd() : nullptr;
		case PageKind::RunAndDebug: return m_debug ? m_debug->GetHwnd() : nullptr;
		}
		return nullptr;
	}

	[[nodiscard]] rendering::FrameSurfaceCommitState& FrameSurface() noexcept
	{
		return m_frameSurface;
	}
	[[nodiscard]] const rendering::FrameSurfaceCommitState& FrameSurface() const noexcept
	{
		return m_frameSurface;
	}

	[[nodiscard]] explorer::CExplorerTool* Explorer() const noexcept { return m_explorer.get(); }
	[[nodiscard]] outline::COutlineWorkbenchTool* Outline() const noexcept { return m_outline.get(); }
	[[nodiscard]] scm::CScmWorkbenchTool* SourceControl() const noexcept { return m_scm.get(); }
	[[nodiscard]] search::CSearchWorkbenchTool* Search() const noexcept { return m_search.get(); }
	[[nodiscard]] extensions::CExtensionsWorkbenchTool* Extensions() const noexcept
	{
		return m_extensions.get();
	}

private:
	void ApplyVisible(const bool visible) noexcept
	{
		if (!visible) ShowPageWindow(m_window, false);
		if (m_debug) m_debug->SetVisible(visible);
		else ShowPageWindow(ContentWindow(), visible);
		if (m_kind == PageKind::Explorer && m_outline) {
			m_outline->SetVisible(visible && m_owner.m_outlineExpanded);
		}
		if (visible) ShowPageWindow(m_window, true);
	}

	void Cleanup() noexcept
	{
		m_owner.Unbind(m_kind, this);
		m_attachedHost.reset();
		m_nativeParent = 0;
		if (m_outline) m_outline->Close();
		if (m_search) m_search->Close();
		if (m_extensions) m_extensions->Close();
		if (auto* debug = std::exchange(m_debug, nullptr)) debug->Close();
		if (m_scm) m_scm->Close();
		if (m_explorer) m_explorer->Close();
		m_outline.reset();
		m_search.reset();
		m_extensions.reset();
		m_scm.reset();
		m_explorer.reset();
		if (m_window != nullptr && ::IsWindow(m_window)) ::DestroyWindow(m_window);
		m_window = nullptr;
		m_created = false;
	}

	CViewContainerPages& m_owner;
	PageKind m_kind;
	rendering::FrameSurfaceCommitState m_frameSurface;
	std::unique_ptr<explorer::CExplorerTool> m_explorer;
	std::unique_ptr<outline::COutlineWorkbenchTool> m_outline;
	std::unique_ptr<scm::CScmWorkbenchTool> m_scm;
	std::unique_ptr<search::CSearchWorkbenchTool> m_search;
	std::unique_ptr<extensions::CExtensionsWorkbenchTool> m_extensions;
	::debug::window::DebugWorkbenchTool* m_debug = nullptr;
	std::optional<ViewContainerPageHost> m_attachedHost;
	HWND m_window = nullptr;
	HWND m_parkingParent = nullptr;
	ViewContainerNativeHandle m_nativeParent{};
	bool m_visible = false;
	bool m_layoutValid = true;
	bool m_created = false;
	bool m_closeInvoked = false;
};

ContributedViewContainerPageHost::ContributedViewContainerPageHost(
	ViewContainerPagePool& pool) noexcept
	: m_pool(pool)
{
}

bool ContributedViewContainerPageHost::Initialize(
	const std::span<const std::string> containerIds) noexcept
{
	if (m_usable) return false;
	for (const auto& containerId : containerIds) {
		const auto acquired = m_pool.Acquire(containerId);
		if (!acquired.Succeeded()
			|| dynamic_cast<IViewContainerPageProjection*>(acquired.page) == nullptr) {
			// No physical host may advertise a contribution that cannot project a
			// native root. Retire every retained product before reporting failure.
			(void)m_pool.Shutdown();
			return false;
		}
	}
	m_usable = true;
	return true;
}

void ContributedViewContainerPageHost::Close() noexcept
{
	m_usable = false;
}

IViewContainerPageProjection* ContributedViewContainerPageHost::Projection(
	const std::string_view containerId) noexcept
{
	if (!m_usable) return nullptr;
	const auto acquired = m_pool.Acquire(containerId);
	return acquired.Succeeded()
		? dynamic_cast<IViewContainerPageProjection*>(acquired.page) : nullptr;
}

void ContributedViewContainerPageHost::Activate(
	const std::string_view containerId) noexcept
{
	if (auto* projection = Projection(containerId)) projection->ActivateProjection();
}

void ContributedViewContainerPageHost::Deactivate(
	const std::string_view containerId) noexcept
{
	if (auto* projection = Projection(containerId)) projection->DeactivateProjection();
}

bool ContributedViewContainerPageHost::PreTranslate(
	const std::string_view containerId, MSG& message) noexcept
{
	auto* projection = Projection(containerId);
	return projection != nullptr && projection->PreTranslateProjection(message);
}

void ContributedViewContainerPageHost::Layout(const std::string_view containerId,
	const RECT& hostBounds, const RECT& contentBounds, const unsigned int dpi) noexcept
{
	if (auto* projection = Projection(containerId)) {
		projection->LayoutProjection(hostBounds, contentBounds, dpi);
	}
}

void ContributedViewContainerPageHost::SetVisible(
	const std::string_view containerId, const bool visible) noexcept
{
	if (auto* projection = Projection(containerId)) {
		projection->SetProjectionVisible(visible);
	}
}

void ContributedViewContainerPageHost::SetPalette(
	const std::string_view containerId, const theme::ThemePalette& palette) noexcept
{
	if (auto* projection = Projection(containerId)) {
		projection->SetProjectionPalette(palette);
	}
}

void ContributedViewContainerPageHost::RefreshStrings(
	const std::string_view containerId) noexcept
{
	if (auto* projection = Projection(containerId)) {
		projection->RefreshProjectionStrings();
	}
}

void ContributedViewContainerPageHost::RefreshContent(
	const std::string_view containerId) noexcept
{
	if (auto* projection = Projection(containerId)) {
		projection->RefreshProjectionContent();
	}
}

CViewContainerPages::CViewContainerPages(CDlgFuncList& dialog, ::debug::window::DebugWorkbenchTool* runAndDebug)
	: m_dialog(dialog)
	, m_runAndDebug(runAndDebug)
	, m_pool(m_registry)
	, m_contributedPages(m_pool)
{
	m_pages.push_back({ std::string(pageIds::Explorer), STR_WORKBENCH_EXPLORER_TITLE,
		PageKind::Explorer, nullptr });
	m_pages.push_back({ std::string(pageIds::SourceControl), STR_WORKBENCH_SOURCE_CONTROL_TITLE,
		PageKind::SourceControl, nullptr });
	m_pages.push_back({ std::string(pageIds::Search), STR_WORKBENCH_SEARCH_TITLE,
		PageKind::Search, nullptr });
	if (m_runAndDebug) {
		m_pages.push_back({ std::string(pageIds::RunAndDebug), STR_WORKBENCH_DEBUG_TITLE,
			PageKind::RunAndDebug, nullptr });
	}
	m_pages.push_back({ std::string(pageIds::Extensions), STR_WORKBENCH_EXTENSIONS_TITLE,
		PageKind::Extensions, nullptr });
}

CViewContainerPages::~CViewContainerPages()
{
	Close();
}

CViewContainerPages::PreparedContributedPages::PreparedContributedPages(
	CViewContainerPages* const owner, const std::uint64_t baseRevision,
	const bool preparedAfterCreate, const EViewContainerPageRegistrationStatus status,
	const std::size_t preparedCount,
	std::vector<ViewContainerPageDescriptor> pendingContributions,
	std::vector<std::string> contributedPageIds,
	std::vector<std::string> registeredPageIds,
	std::optional<ViewContainerPageRegistry::PreparedBatch> registryBatch) noexcept
	: m_owner(owner)
	, m_baseRevision(baseRevision)
	, m_preparedAfterCreate(preparedAfterCreate)
	, m_status(status)
	, m_preparedCount(preparedCount)
	, m_pendingContributions(std::move(pendingContributions))
	, m_contributedPageIds(std::move(contributedPageIds))
	, m_registeredPageIds(std::move(registeredPageIds))
	, m_registryBatch(std::move(registryBatch))
{
}

CViewContainerPages::PreparedContributedPages::PreparedContributedPages(
	PreparedContributedPages&& other) noexcept
	: m_owner(std::exchange(other.m_owner, nullptr))
	, m_baseRevision(other.m_baseRevision)
	, m_preparedAfterCreate(other.m_preparedAfterCreate)
	, m_status(other.m_status)
	, m_preparedCount(other.m_preparedCount)
	, m_pendingContributions(std::move(other.m_pendingContributions))
	, m_contributedPageIds(std::move(other.m_contributedPageIds))
	, m_registeredPageIds(std::move(other.m_registeredPageIds))
	, m_registryBatch(std::move(other.m_registryBatch))
	, m_consumed(other.m_consumed)
{
	other.m_consumed = true;
}

CViewContainerPages::PreparedContributedPages&
CViewContainerPages::PreparedContributedPages::operator=(
	PreparedContributedPages&& other) noexcept
{
	if (this == &other) return *this;
	m_owner = std::exchange(other.m_owner, nullptr);
	m_baseRevision = other.m_baseRevision;
	m_preparedAfterCreate = other.m_preparedAfterCreate;
	m_status = other.m_status;
	m_preparedCount = other.m_preparedCount;
	m_pendingContributions = std::move(other.m_pendingContributions);
	m_contributedPageIds = std::move(other.m_contributedPageIds);
	m_registeredPageIds = std::move(other.m_registeredPageIds);
	m_registryBatch = std::move(other.m_registryBatch);
	m_consumed = other.m_consumed;
	other.m_consumed = true;
	return *this;
}

CViewContainerPages::PreparedContributedPages CViewContainerPages::PrepareContributedPages(
	std::vector<ViewContainerPageDescriptor> descriptors) noexcept
{
	if (descriptors.empty()) {
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::NotApplicable, 0, {}, {}, {}, std::nullopt };
	}
	if (m_closed || m_removingContributions) {
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::Failed, 0, {}, {}, {}, std::nullopt };
	}
	try {
		for (const auto& descriptor : descriptors) {
			if (Find(descriptor.containerId) != nullptr) {
				return { this, m_contributionRevision, m_created,
					EViewContainerPageRegistrationStatus::DuplicateContainerId,
					0, {}, {}, {}, std::nullopt };
			}
		}
		auto pendingContributions = m_pendingContributions;
		pendingContributions.insert(pendingContributions.end(),
			descriptors.begin(), descriptors.end());
		auto contributedPageIds = m_contributedPageIds;
		auto registeredPageIds = m_registeredPageIds;
		if (m_created) {
			contributedPageIds.reserve(contributedPageIds.size() + descriptors.size());
			registeredPageIds.reserve(registeredPageIds.size() + descriptors.size());
			for (const auto& descriptor : descriptors) {
				contributedPageIds.push_back(descriptor.containerId);
				registeredPageIds.push_back(descriptor.containerId);
			}
		}

		std::optional<ViewContainerPageRegistry::PreparedBatch> registryBatch;
		const auto added = descriptors.size();
		if (m_created) {
			registryBatch.emplace(m_registry.PrepareBatch(std::move(descriptors)));
			if (!registryBatch->Succeeded()) {
				return { this, m_contributionRevision, true, registryBatch->Status(),
					0, {}, {}, {}, std::nullopt };
			}
		} else {
			ViewContainerPageRegistry validation;
			auto validated = validation.PrepareBatch(pendingContributions);
			if (!validated.Succeeded()) {
				return { this, m_contributionRevision, false, validated.Status(),
					0, {}, {}, {}, std::nullopt };
			}
		}
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::Registered, added,
			std::move(pendingContributions), std::move(contributedPageIds),
			std::move(registeredPageIds), std::move(registryBatch) };
	} catch (...) {
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::Failed, 0, {}, {}, {}, std::nullopt };
	}
}

bool CViewContainerPages::CanCommit(const PreparedContributedPages& prepared) const noexcept
{
	if (prepared.m_owner != this || prepared.m_consumed
		|| prepared.m_baseRevision != m_contributionRevision || !prepared.Succeeded()
		|| m_closed || m_removingContributions || prepared.m_preparedAfterCreate != m_created) {
		return false;
	}
	return prepared.m_status == EViewContainerPageRegistrationStatus::NotApplicable
		|| !m_created || (prepared.m_registryBatch
		&& m_registry.CanCommit(*prepared.m_registryBatch));
}

ViewContainerPageRegistrationResult CViewContainerPages::Commit(
	PreparedContributedPages&& prepared) noexcept
{
	if (!CanCommit(prepared)) {
		return { EViewContainerPageRegistrationStatus::Failed, 0 };
	}
	prepared.m_consumed = true;
	if (prepared.m_status == EViewContainerPageRegistrationStatus::NotApplicable) {
		return { EViewContainerPageRegistrationStatus::NotApplicable, 0 };
	}
	if (m_created) {
		const auto registered = m_registry.Commit(std::move(*prepared.m_registryBatch));
		if (!registered.Succeeded()) {
			return { EViewContainerPageRegistrationStatus::Failed, 0 };
		}
	}
	m_pendingContributions.swap(prepared.m_pendingContributions);
	m_contributedPageIds.swap(prepared.m_contributedPageIds);
	m_registeredPageIds.swap(prepared.m_registeredPageIds);
	++m_contributionRevision;
	return { EViewContainerPageRegistrationStatus::Registered, prepared.m_preparedCount };
}

ViewContainerPageRegistrationResult CViewContainerPages::RegisterContributedPages(
	std::vector<ViewContainerPageDescriptor> descriptors) noexcept
{
	auto prepared = PrepareContributedPages(std::move(descriptors));
	if (!prepared.Succeeded()) return { prepared.Status(), 0 };
	return Commit(std::move(prepared));
}

bool CViewContainerPages::RemoveContributedPages(
	const std::span<const std::string> containerIds) noexcept
{
	if (m_removingContributions) return false;
	for (const auto& id : containerIds) {
		if (std::ranges::find(m_pendingContributions, id,
			&ViewContainerPageDescriptor::containerId) == m_pendingContributions.end()) return false;
	}
	if (containerIds.empty()) return true;
	m_removingContributions = true;
	++m_contributionRevision;
	// Revoke all registration authority before invoking native page callbacks.
	for (const auto& id : containerIds) {
		(void)m_registry.Remove(id);
		std::erase(m_contributedPageIds, id);
		std::erase(m_registeredPageIds, id);
		std::erase_if(m_pendingContributions, [&](const auto& entry) { return entry.containerId == id; });
	}
	for (const auto& id : containerIds) (void)m_pool.Release(id);
	m_removingContributions = false;
	return true;
}

bool CViewContainerPages::Create(HWND owner)
{
	if (m_closed || m_created || owner == nullptr) return false;
	m_owner = owner;
	const layout::SupportedViewContainerLocations sideBars{
		layout::EViewContainerLocation::Sidebar,
		layout::EViewContainerLocation::AuxiliaryBar,
	};
	std::vector<ViewContainerPageDescriptor> descriptors;
	descriptors.reserve(m_pages.size() + m_pendingContributions.size());
	for (const auto& page : m_pages) {
		descriptors.push_back({ page.id, sideBars,
			[this, kind = page.kind]() { return CreatePage(kind); } });
	}
	m_contributedPageIds.clear();
	m_contributedPageIds.reserve(m_pendingContributions.size());
	for (const auto& descriptor : m_pendingContributions) {
		descriptors.push_back(descriptor);
		m_contributedPageIds.push_back(descriptor.containerId);
	}
	std::vector<std::string> registeredPageIds;
	registeredPageIds.reserve(descriptors.size());
	for (const auto& descriptor : descriptors) registeredPageIds.push_back(descriptor.containerId);
	if (!m_registry.RegisterBatch(std::move(descriptors)).Succeeded()) {
		Close();
		return false;
	}
	m_registeredPageIds = std::move(registeredPageIds);
	for (const auto& page : m_pages) {
		if (!m_pool.Acquire(page.id).Succeeded()) {
			Close();
			return false;
		}
	}
	if (!m_contributedPages.Initialize(m_contributedPageIds)) {
		Close();
		return false;
	}
	ApplySearchTexts();
	m_created = true;
	++m_contributionRevision;
	return true;
}

void CViewContainerPages::Close()
{
	if (m_closed) return;
	m_closed = true;
	m_contributedPages.Close();
	(void)m_pool.Shutdown();
	m_created = false;
	m_owner = nullptr;
}

CViewContainerPages::Page* CViewContainerPages::Find(std::string_view containerId) noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[containerId](const Page& page) { return page.id == containerId; });
	return found == m_pages.end() ? nullptr : &*found;
}

const CViewContainerPages::Page* CViewContainerPages::Find(std::string_view containerId) const noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[containerId](const Page& page) { return page.id == containerId; });
	return found == m_pages.end() ? nullptr : &*found;
}

HWND CViewContainerPages::PageWindow(const Page& page) const noexcept
{
	return page.adapter ? page.adapter->PrimaryWindow() : nullptr;
}

std::unique_ptr<IViewContainerPage> CViewContainerPages::CreatePage(const PageKind kind) noexcept
{
	try {
		auto page = std::make_unique<PageAdapter>(*this, kind);
		if (!page->CreateNative(m_owner)) return {};
		return page;
	} catch (...) {
		return {};
	}
}

void CViewContainerPages::Bind(const PageKind kind, PageAdapter* adapter) noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[kind](const Page& page) { return page.kind == kind; });
	if (found != m_pages.end()) found->adapter = adapter;
}

void CViewContainerPages::Unbind(const PageKind kind, const PageAdapter* adapter) noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[kind](const Page& page) { return page.kind == kind; });
	if (found != m_pages.end() && found->adapter == adapter) found->adapter = nullptr;
}

ViewContainerPagePoolAttachResult CViewContainerPages::Attach(
	const std::string_view containerId, const ViewContainerPageHost& host) noexcept
{
	if (!IsUsable()) {
		return { EViewContainerPagePoolAttachStatus::PageUnavailable,
			EViewContainerPageTransitionStage::None, EViewContainerPageTransitionStage::None,
			std::nullopt, EViewContainerPageCleanupOwner::None };
	}
	auto result = m_pool.Attach(containerId, host);
	if (Page* page = Find(containerId); page != nullptr && page->adapter != nullptr
		&& result.finalState) {
		// Rendering metadata follows the pool's terminal state; it never participates in
		// the allocation-safe native compensation transaction above.
		page->adapter->SynchronizeFrame(result.finalState);
	}
	return result;
}

ViewContainerPagePoolDetachResult CViewContainerPages::Detach(
	const std::string_view containerId) noexcept
{
	if (!IsUsable()) {
		return { EViewContainerPagePoolDetachStatus::NotAcquired,
			EViewContainerPageTransitionStage::None, EViewContainerPageTransitionStage::None,
			std::nullopt, EViewContainerPageCleanupOwner::None };
	}
	auto result = m_pool.Detach(containerId);
	if (Page* page = Find(containerId); page != nullptr && page->adapter != nullptr
		&& result.finalState) {
		page->adapter->SynchronizeFrame(result.finalState);
	}
	return result;
}

void CViewContainerPages::SetPageVisible(std::string_view containerId, bool visible)
{
	if (!IsUsable()) return;
	Page* page = Find(containerId);
	if (page != nullptr && page->adapter != nullptr) {
		page->adapter->SetVisible(visible);
	} else {
		m_contributedPages.SetVisible(containerId, visible);
	}
}

void CViewContainerPages::NotifyPageLayout(std::string_view containerId)
{
	if (!IsUsable()) return;
	Page* page = Find(containerId);
	if (page == nullptr || page->adapter == nullptr
		|| !page->adapter->FrameSurface().IsOpen()) return;
	(void)page->adapter->FrameSurface().NotifyLayout();
}

std::vector<CViewContainerPages::FrameSurfaceProjection>
CViewContainerPages::FrameSurfaceProjections() const
{
	std::vector<FrameSurfaceProjection> projections;
	projections.reserve(m_pages.size());
	for (const auto& page : m_pages) {
		if (page.adapter == nullptr || !page.adapter->FrameSurface().IsOpen()) continue;
		RECT client{ 0, 0, 1, 1 };
		const HWND window = PageWindow(page);
		if (window != nullptr && ::IsWindow(window)) {
			RECT measured{};
			if (::GetClientRect(window, &measured)) client = measured;
		}
		projections.push_back(FrameSurfaceProjection{
			.surface = page.adapter->FrameSurface().Snapshot(),
			.width = static_cast<std::uint32_t>(std::max<LONG>(1, client.right - client.left)),
			.height = static_cast<std::uint32_t>(std::max<LONG>(1, client.bottom - client.top)),
		});
	}
	return projections;
}

std::vector<CViewContainerPages::FrameSurfaceProjection>
CViewContainerPages::CommitGdiFrame()
{
	std::vector<FrameSurfaceProjection> committed;
	for (auto& page : m_pages) {
		if (page.adapter == nullptr) continue;
		const auto snapshot = page.adapter->FrameSurface().CommitGdiFrame();
		if (!snapshot.has_value()) continue;
		RECT client{ 0, 0, 1, 1 };
		const HWND window = PageWindow(page);
		if (window != nullptr && ::IsWindow(window)) {
			RECT measured{};
			if (::GetClientRect(window, &measured)) client = measured;
		}
		committed.push_back(FrameSurfaceProjection{
			.surface = *snapshot,
			.width = static_cast<std::uint32_t>(std::max<LONG>(1, client.right - client.left)),
			.height = static_cast<std::uint32_t>(std::max<LONG>(1, client.bottom - client.top)),
		});
	}
	return committed;
}

bool CViewContainerPages::Contains(std::string_view containerId) const noexcept
{
	return m_registry.Find(containerId) != nullptr;
}

bool CViewContainerPages::SupportsLocation(const std::string_view containerId,
	const layout::EViewContainerLocation location) const noexcept
{
	const auto* descriptor = m_registry.Find(containerId);
	return descriptor != nullptr && descriptor->supportedLocations.Contains(location);
}

std::vector<std::string> CViewContainerPages::PageIds() const
{
	return m_registeredPageIds;
}

HWND CViewContainerPages::AttachedHost(std::string_view containerId) const noexcept
{
	const auto state = m_pool.State(containerId);
	if (state.status != EViewContainerPageStateStatus::Found || !state.state
		|| state.state->state != EViewContainerPageStableState::Attached
		|| !state.state->host) {
		return nullptr;
	}
	return reinterpret_cast<HWND>(state.state->host->nativeParent);
}

bool CViewContainerPages::IsMessageTarget(
	const std::string_view containerId, HWND target) const noexcept
{
	const Page* page = Find(containerId);
	return page != nullptr && page->adapter != nullptr && AttachedHost(containerId) != nullptr
		&& page->adapter->OwnsWindow(target);
}

void CViewContainerPages::ActivatePage(const std::string_view containerId) noexcept
{
	if (!IsUsable() || AttachedHost(containerId) == nullptr) return;
	if (containerId == pageIds::SourceControl) {
		if (auto* page = SourceControl()) page->Activate();
	} else if (containerId == pageIds::Search) {
		if (auto* page = Search()) page->Activate();
	} else if (containerId == pageIds::Extensions) {
		if (auto* page = Extensions()) page->Activate();
	} else if (containerId == pageIds::RunAndDebug) {
		if (auto* page = RunAndDebug()) page->Activate();
	} else if (containerId == pageIds::Explorer) {
		if (auto* page = Explorer()) page->Activate();
	} else {
		m_contributedPages.Activate(containerId);
	}
}

void CViewContainerPages::DeactivatePage(const std::string_view containerId) noexcept
{
	if (!IsUsable() || AttachedHost(containerId) == nullptr) return;
	if (containerId == pageIds::SourceControl) {
		if (auto* page = SourceControl()) page->Deactivate();
	} else if (containerId == pageIds::Search) {
		if (auto* page = Search()) page->Deactivate();
	} else if (containerId == pageIds::Extensions) {
		if (auto* page = Extensions()) page->Deactivate();
	} else if (containerId == pageIds::RunAndDebug) {
		if (auto* page = RunAndDebug()) page->Deactivate();
	} else if (containerId == pageIds::Explorer) {
		if (auto* page = Explorer()) page->Deactivate();
		if (auto* outline = Outline()) outline->Deactivate();
	} else {
		m_contributedPages.Deactivate(containerId);
	}
}

bool CViewContainerPages::PreTranslatePage(
	const std::string_view containerId, MSG& message) noexcept
{
	if (!IsUsable() || AttachedHost(containerId) == nullptr) return false;
	if (Find(containerId) == nullptr) {
		return m_contributedPages.PreTranslate(containerId, message);
	}
	if (!IsMessageTarget(containerId, message.hwnd)) return false;
	if (containerId == pageIds::SourceControl) {
		auto* page = SourceControl();
		return page != nullptr && page->PreTranslateMessage(message);
	}
	if (containerId == pageIds::Search) {
		auto* page = Search();
		return page != nullptr && page->PreTranslateMessage(message);
	}
	if (containerId == pageIds::Extensions) {
		auto* page = Extensions();
		return page != nullptr && page->PreTranslateMessage(message);
	}
	if (containerId == pageIds::RunAndDebug) {
		auto* page = RunAndDebug();
		return page != nullptr && page->PreTranslateMessage(message);
	}
	if (containerId != pageIds::Explorer) return false;
	const auto belongsTo = [&message](HWND root) noexcept {
		return root != nullptr && (message.hwnd == root || ::IsChild(root, message.hwnd));
	};
	if (IsOutlineExpanded()) {
		if (auto* outline = Outline(); outline != nullptr && belongsTo(outline->GetHwnd())) {
			return outline->PreTranslateMessage(message);
		}
	}
	auto* explorer = Explorer();
	return explorer != nullptr && belongsTo(explorer->GetHwnd())
		&& explorer->PreTranslateMessage(message);
}

void CViewContainerPages::LayoutPageContent(const std::string_view containerId,
	const RECT& bounds, const unsigned int dpi) noexcept
{
	if (!IsUsable() || AttachedHost(containerId) == nullptr) return;
	if (containerId == pageIds::SourceControl) {
		if (auto* page = SourceControl()) page->Layout(bounds, dpi);
	} else if (containerId == pageIds::Search) {
		if (auto* page = Search()) page->Layout(bounds, dpi);
	} else if (containerId == pageIds::Extensions) {
		if (auto* page = Extensions()) page->Layout(bounds, dpi);
	} else if (containerId == pageIds::RunAndDebug) {
		if (auto* page = RunAndDebug()) page->Layout(bounds, dpi);
	} else if (containerId == pageIds::Explorer) {
		auto* explorer = Explorer();
		auto* outline = Outline();
		if (explorer == nullptr || outline == nullptr) return;
		const LONG height = std::max(0L, bounds.bottom - bounds.top);
		const LONG outlineHeight = IsOutlineExpanded() ? height / 3 : 0;
		const RECT explorerBounds{ bounds.left, bounds.top, bounds.right,
			bounds.bottom - outlineHeight };
		const RECT outlineBounds{ bounds.left, explorerBounds.bottom,
			bounds.right, bounds.bottom };
		explorer->Layout(explorerBounds, dpi);
		outline->Layout(outlineBounds, dpi);
	}
}

void CViewContainerPages::LayoutPageProjection(const std::string_view containerId,
	const RECT& hostBounds, const RECT& contentBounds, const unsigned int dpi) noexcept
{
	if (!IsUsable() || AttachedHost(containerId) == nullptr
		|| Find(containerId) != nullptr) return;
	m_contributedPages.Layout(containerId, hostBounds, contentBounds, dpi);
}

void CViewContainerPages::LayoutPage(
	const std::string_view containerId, const RECT& bounds,
	const RECT* excludedHostChrome) noexcept
{
	Page* page = Find(containerId);
	if (page != nullptr && page->adapter != nullptr) {
		page->adapter->Layout(bounds, excludedHostChrome);
	}
}

void CViewContainerPages::SetPalette(const theme::ThemePalette& palette)
{
	const COLORREF background = palette.sideBar.ToColorRef();
	if (m_pageBackground != background) {
		m_pageBackground = background;
		for (const auto& page : m_pages) {
			if (const HWND window = PageWindow(page); window != nullptr) {
				::SetWindowLongPtrW(window, GWLP_USERDATA,
					static_cast<LONG_PTR>(background) + 1);
				RedrawVisiblePage(window);
			}
		}
	}
	if (auto* explorer = Explorer()) {
		explorer::ExplorerPalette explorerPalette;
		explorerPalette.background = palette.sideBar.ToColorRef();
		explorerPalette.text = palette.primaryText.ToColorRef();
		explorerPalette.secondaryText = palette.secondaryText.ToColorRef();
		explorerPalette.border = palette.border.ToColorRef();
		if (theme::CThemeService::IsHighContrastActive()) {
			explorerPalette.focus = palette.accent.ToColorRef();
			explorerPalette.inactiveSelection = explorerPalette.background;
			explorerPalette.hover = palette.raised.ToColorRef();
			explorerPalette.selectionText = palette.highlightText.ToColorRef();
			explorerPalette.selectionOutline = explorerPalette.selectionText;
			explorerPalette.inactiveSelectionOutline = explorerPalette.text;
		} else {
			explorerPalette.focus = palette.listActiveSelectionBackground.ToColorRef();
			// list.inactiveSelectionBackground is not projected by ThemePalette yet.
			// Use the registered default for the active kind until it is projected.
			explorerPalette.inactiveSelection = theme::CThemeService::IsActiveColorThemeLightKind()
				? RGB(0xE4, 0xE6, 0xF1) : RGB(0x37, 0x37, 0x3D);
			explorerPalette.hover = theme::CompositeThemeColor(palette.listHoverBackground, palette.sideBar).ToColorRef();
			explorerPalette.selectionText = palette.listActiveSelectionForeground.ToColorRef();
			explorerPalette.selectionOutline = palette.listFocusAndSelectionOutline.ToColorRef();
		}
		explorerPalette.button = palette.buttonBackground.ToColorRef();
		explorerPalette.buttonHover = palette.buttonHoverBackground.ToColorRef();
		explorerPalette.buttonText = palette.buttonForeground.ToColorRef();
		const auto scrollbarColors = controls::ResolveOverlayScrollbarColors(palette, palette.sideBar);
		explorerPalette.scrollbarThumb = scrollbarColors.thumb;
		explorerPalette.scrollbarThumbHover = scrollbarColors.thumbHover;
		explorerPalette.scrollbarThumbActive = scrollbarColors.thumbActive;
		explorerPalette.scrollbarTrackHover = scrollbarColors.trackHover;
		// Indexed by `decorations::EFileDecorationColor`; index 0 is `None` and is
		// never drawn, so it is filled with the row's own text color rather than a
		// color that would silently become visible if it ever were.
		explorerPalette.decorationColors = {
			palette.primaryText.ToColorRef(),
			palette.gitAddedResourceForeground.ToColorRef(),
			palette.gitModifiedResourceForeground.ToColorRef(),
			palette.gitDeletedResourceForeground.ToColorRef(),
			palette.gitRenamedResourceForeground.ToColorRef(),
			palette.gitStageModifiedResourceForeground.ToColorRef(),
			palette.gitStageDeletedResourceForeground.ToColorRef(),
			palette.gitUntrackedResourceForeground.ToColorRef(),
			palette.gitIgnoredResourceForeground.ToColorRef(),
			palette.gitConflictingResourceForeground.ToColorRef(),
			palette.gitSubmoduleResourceForeground.ToColorRef(),
		};
		explorer->SetPalette(explorerPalette);
	}
	if (auto* outline = Outline()) outline->SetPalette(palette);
	if (auto* scm = SourceControl()) scm->SetPalette(palette);
	if (auto* search = Search()) search->SetPalette(palette);
	if (auto* extensions = Extensions()) extensions->SetPalette(palette);
	if (auto* debug = RunAndDebug()) debug->SetPalette(palette);
	for (const auto& containerId : m_contributedPageIds) {
		m_contributedPages.SetPalette(containerId, palette);
	}
}

std::wstring CViewContainerPages::PageTitle(std::string_view containerId) const
{
	const Page* page = Find(containerId);
	if (page == nullptr) return {};
	return std::wstring(LS(page->titleResourceId));
}

void CViewContainerPages::RefreshStrings()
{
	if (auto* explorer = Explorer()) explorer->RefreshStrings();
	if (auto* scm = SourceControl()) scm->RefreshStrings();
	if (auto* extensions = Extensions()) extensions->RefreshStrings();
	if (auto* debug = RunAndDebug()) debug->RefreshStrings();
	ApplySearchTexts();
	for (const auto& containerId : m_contributedPageIds) {
		m_contributedPages.RefreshStrings(containerId);
	}
	for (const auto& page : m_pages) {
		if (AttachedHost(page.id) != nullptr) RedrawVisiblePage(PageWindow(page));
	}
}

void CViewContainerPages::RefreshPageContent(const std::string_view containerId) noexcept
{
	if (!IsUsable() || !Contains(containerId)) return;
	if (containerId == pageIds::RunAndDebug) {
		if (auto* debug = RunAndDebug()) debug->Refresh();
	}
	if (Find(containerId) == nullptr) m_contributedPages.RefreshContent(containerId);
}

//! The view owns no resource ids, so the composition layer resolves every
//! localized string and hands it over as one value.
void CViewContainerPages::ApplySearchTexts()
{
	auto* search = Search();
	if (!search) return;
	search->SetTexts({
		.searchPlaceholder = LS(STR_WORKBENCH_SEARCH_PLACEHOLDER),
		.replacePlaceholder = LS(STR_WORKBENCH_SEARCH_REPLACE_PLACEHOLDER),
		.toggleReplace = LS(STR_WORKBENCH_SEARCH_TOGGLE_REPLACE),
		.matchCase = LS(STR_WORKBENCH_SEARCH_MATCH_CASE),
		.wholeWord = LS(STR_WORKBENCH_SEARCH_WHOLE_WORD),
		.useRegex = LS(STR_WORKBENCH_SEARCH_USE_REGEX),
		.preserveCase = LS(STR_WORKBENCH_SEARCH_PRESERVE_CASE),
		.replaceAll = LS(STR_WORKBENCH_SEARCH_REPLACE_ALL),
		.replaceOne = LS(STR_WORKBENCH_SEARCH_REPLACE_ONE),
		.replaceInFile = LS(STR_WORKBENCH_SEARCH_REPLACE_IN_FILE),
		.dismiss = LS(STR_WORKBENCH_SEARCH_DISMISS),
		.noResults = LS(STR_WORKBENCH_SEARCH_NO_RESULTS),
		.resultSummary = LS(STR_WORKBENCH_SEARCH_RESULT_SUMMARY),
		.searching = LS(STR_WORKBENCH_SEARCH_SEARCHING),
		.limitHit = LS(STR_WORKBENCH_SEARCH_LIMIT_HIT),
		.regexUnavailable = LS(STR_WORKBENCH_SEARCH_REGEX_UNAVAILABLE),
		.invalidPattern = LS(STR_WORKBENCH_SEARCH_INVALID_PATTERN),
		.noWorkspace = LS(STR_WORKBENCH_SEARCH_NO_WORKSPACE),
		.replaceFailed = LS(STR_WORKBENCH_SEARCH_REPLACE_FAILED),
		.remoteUnavailable = LS(STR_WORKBENCH_SEARCH_REMOTE_UNAVAILABLE),
		.remoteUnsupported = LS(STR_WORKBENCH_SEARCH_REMOTE_UNSUPPORTED),
		.remoteSkipped = LS(STR_WORKBENCH_SEARCH_REMOTE_SKIPPED),
		.remoteConfirm = LS(STR_WORKBENCH_SEARCH_REMOTE_CONFIRM),
		.remoteReplacing = LS(STR_WORKBENCH_SEARCH_REMOTE_REPLACING),
		.remoteReplaced = LS(STR_WORKBENCH_SEARCH_REMOTE_REPLACED),
		.remoteReplaceFailed = LS(STR_WORKBENCH_SEARCH_REMOTE_REPLACE_FAILED),
		.remoteActiveFile = LS(STR_WORKBENCH_SEARCH_REMOTE_ACTIVE_FILE),
		.remoteUnknown = LS(STR_WORKBENCH_SEARCH_REMOTE_UNKNOWN),
		.remoteConfirmAll = LS(STR_WORKBENCH_SEARCH_REMOTE_CONFIRM_ALL),
		.remoteProgress = LS(STR_WORKBENCH_SEARCH_REMOTE_PROGRESS),
		.remoteDone = LS(STR_WORKBENCH_SEARCH_REMOTE_DONE),
		.remotePartial = LS(STR_WORKBENCH_SEARCH_REMOTE_PARTIAL),
		.remoteCancelling = LS(STR_WORKBENCH_SEARCH_REMOTE_CANCELLING),
		.remoteCancelled = LS(STR_WORKBENCH_SEARCH_REMOTE_CANCELLED),
		.remoteNoChange = LS(STR_WORKBENCH_SEARCH_REMOTE_NO_CHANGE),
		.remoteReplaceInvalid = LS(STR_WORKBENCH_SEARCH_REMOTE_REPLACE_INVALID),
		.remoteConflict = LS(STR_WORKBENCH_SEARCH_REMOTE_CONFLICT),
		.remoteReplaceUnavailable = LS(STR_WORKBENCH_SEARCH_REMOTE_REPLACE_UNAVAILABLE),
	});
}

explorer::CExplorerTool* CViewContainerPages::Explorer() const noexcept
{
	const Page* page = Find(pageIds::Explorer);
	return page && page->adapter ? page->adapter->Explorer() : nullptr;
}

outline::COutlineWorkbenchTool* CViewContainerPages::Outline() const noexcept
{
	const Page* page = Find(pageIds::Explorer);
	return page && page->adapter ? page->adapter->Outline() : nullptr;
}

scm::CScmWorkbenchTool* CViewContainerPages::SourceControl() const noexcept
{
	const Page* page = Find(pageIds::SourceControl);
	return page && page->adapter ? page->adapter->SourceControl() : nullptr;
}

search::CSearchWorkbenchTool* CViewContainerPages::Search() const noexcept
{
	const Page* page = Find(pageIds::Search);
	return page && page->adapter ? page->adapter->Search() : nullptr;
}

extensions::CExtensionsWorkbenchTool* CViewContainerPages::Extensions() const noexcept
{
	const Page* page = Find(pageIds::Extensions);
	return page && page->adapter ? page->adapter->Extensions() : nullptr;
}

::debug::window::DebugWorkbenchTool* CViewContainerPages::RunAndDebug() const noexcept
{
	const Page* page = Find(pageIds::RunAndDebug);
	return page && page->adapter ? m_runAndDebug : nullptr;
}

} // namespace workbench::viewcontainer
