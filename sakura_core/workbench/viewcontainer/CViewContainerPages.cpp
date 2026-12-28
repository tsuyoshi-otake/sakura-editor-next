/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/viewcontainer/CViewContainerPages.h"
#include "debug/presentation/DebugWorkbenchTool.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "CSelectLang.h"

#include <algorithm>
#include <exception>
#include <utility>

namespace workbench::viewcontainer {

using platform::foundation::CallbackBoundary;

namespace {

constexpr wchar_t kPageWindowClass[] = L"SakuraEditorNext.ViewContainerPage";
constexpr COLORREF kDefaultPageBackground = RGB(0x25, 0x25, 0x26);

void PaintPageBackground(cxx::WindowMessage::Handle window, HDC dc, const RECT& bounds) noexcept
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

void ShowPageWindow(cxx::WindowMessage::Handle window, bool visible)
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

void RedrawVisiblePage(cxx::WindowMessage::Handle window)
{
	if (window == nullptr || !::IsWindow(window) || !::IsWindowVisible(window)) return;
	::RedrawWindow(window, nullptr, nullptr,
		RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | RDW_NOERASE);
}

[[nodiscard]] bool ReparentWindow(cxx::WindowMessage::Handle window, cxx::WindowMessage::Handle parent) noexcept
{
	if (window == nullptr || !::IsWindow(window) || parent == nullptr || !::IsWindow(parent)) {
		return false;
	}
	if (::GetParent(window) == parent) return true;
	::SetLastError(ERROR_SUCCESS);
	const auto previous = ::SetParent(window, parent);
	return (previous != nullptr || ::GetLastError() == ERROR_SUCCESS)
		&& ::GetParent(window) == parent;
}

LRESULT CALLBACK PageWindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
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
		(void)Retire();
	}

	// The factory keeps sole ownership until creation and binding both
	// succeed. A partial native page follows the same terminal path as a
	// fully initialized one, including a callback throwing during Create.
	[[nodiscard]] bool CreateNative(cxx::WindowMessage::Handle parkingParent)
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
		switch (m_kind) {
		case PageKind::Explorer:
			m_explorer = std::make_unique<explorer::CExplorerTool>();
			m_outline = std::make_unique<outline::COutlineWorkbenchTool>(m_owner.m_dialog);
			if (!m_explorer->Create(m_window) || !m_outline->Create(m_window)) {
				return false;
			}
			break;
		case PageKind::SourceControl:
			m_scm = std::make_unique<scm::CScmWorkbenchTool>();
			if (!m_scm->Create(m_window)) {
				return false;
			}
			break;
		case PageKind::Search:
			m_search = std::make_unique<search::CSearchWorkbenchTool>();
			if (!m_search->Create(m_window)) {
				return false;
			}
			break;
		case PageKind::Extensions:
			m_extensions = std::make_unique<extensions::CExtensionsWorkbenchTool>();
			if (!m_extensions->Create(m_window)) {
				return false;
			}
			break;
		case PageKind::RunAndDebug:
			if (!m_owner.m_runAndDebug || m_owner.m_runAndDebug->GetHwnd()) {
				return false;
			}
			m_debug = m_owner.m_runAndDebug;
			if (!m_debug->Create(m_window)) {
				return false;
			}
			break;
		}
		ApplyVisible(false);
		if (m_owner.m_closed || !::IsWindow(m_window) || ::GetParent(m_window) != parkingParent
			|| !m_frameSurface.Open("workbench.window.detached", false).Accepted()) return false;
		if (!m_owner.Bind(m_kind, *this)) return false;
		m_created = true;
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
		const cxx::WindowMessage::Handle focused = ::GetFocus();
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
		const cxx::WindowMessage::Handle previousHost = reinterpret_cast<cxx::WindowMessage::Handle>(host.NativeParent());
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
		cxx::WindowMessage::Handle target = nativeParent == 0 ? m_parkingParent
			: reinterpret_cast<cxx::WindowMessage::Handle>(nativeParent);
		if (target == nullptr || !::IsWindow(target)) return EViewContainerPageReparentStatus::Failed;
		if (!ReparentWindow(m_window, target)) return EViewContainerPageReparentStatus::Failed;
		m_nativeParent = nativeParent;
		return EViewContainerPageReparentStatus::Reparented;
	}

	[[nodiscard]] EViewContainerPageAttachStatus Attach(
		const ViewContainerPageHost& host) noexcept override
	{
		if (!m_created || m_attachedHost || host.NativeParent() == 0
			|| host.NativeParent() != m_nativeParent || !::IsWindow(m_window)
			|| ::GetParent(m_window) != reinterpret_cast<cxx::WindowMessage::Handle>(host.NativeParent())) {
			return EViewContainerPageAttachStatus::Failed;
		}
		// The host contains only owned value data. A failed string copy leaves
		// the optional empty and the pool can still restore its previous host.
		try {
			m_attachedHost.emplace(host);
		} catch (const std::exception&) {
			return EViewContainerPageAttachStatus::Failed;
		}
		ApplyVisible(m_visible && m_layoutValid);
		return EViewContainerPageAttachStatus::Attached;
	}

	[[nodiscard]] EViewContainerFocusRestoreStatus RestoreFocusToken(
		const ViewContainerFocusToken token) noexcept override
	{
		const cxx::WindowMessage::Handle target = reinterpret_cast<cxx::WindowMessage::Handle>(token.Value());
		if (!m_attachedHost || target == nullptr || !::IsWindow(target) || !OwnsWindow(target)) {
			return EViewContainerFocusRestoreStatus::Failed;
		}
		(void)::SetFocus(target);
		return ::GetFocus() == target ? EViewContainerFocusRestoreStatus::Restored
			: EViewContainerFocusRestoreStatus::Failed;
	}

	[[nodiscard]] EViewContainerPageCloseStatus Close() noexcept override
	{
		return Retire();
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
		if (!state || state->State() != EViewContainerPageStableState::Attached || !state->Host()) {
			(void)m_frameSurface.SetVisible(false);
			(void)m_frameSurface.SetHost("workbench.window.detached");
			return;
		}
		(void)m_frameSurface.SetHost(state->Host()->Id());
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

	[[nodiscard]] bool OwnsWindow(cxx::WindowMessage::Handle target) const noexcept
	{
		if (target == nullptr || !::IsWindow(target)) return false;
		const auto owns = [target](cxx::WindowMessage::Handle root) noexcept {
			return root != nullptr && ::IsWindow(root)
				&& (target == root || ::IsChild(root, target));
		};
		return owns(m_window);
	}

	[[nodiscard]] cxx::WindowMessage::Handle PrimaryWindow() const noexcept
	{
		return m_window;
	}

	[[nodiscard]] cxx::WindowMessage::Handle ContentWindow() const noexcept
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
	[[nodiscard]] EViewContainerPageCloseStatus Retire() noexcept
	{
		if (m_closeInvoked) return EViewContainerPageCloseStatus::Closed;
		m_closeInvoked = true;
		m_created = false;
		m_owner.Unbind(m_kind, *this);
		m_attachedHost.reset();
		m_nativeParent = 0;
		bool closed = !m_frameSurface.IsOpen() || m_frameSurface.Close().Accepted();
		const auto retire = [&closed](auto& owned) {
			if (auto child = std::move(owned)) {
				if (!CallbackBoundary::Try([&] { child->Close(); })) closed = false;
			}
		};
		retire(m_outline);
		retire(m_search);
		retire(m_extensions);
		// The parent owns Debug. Revoke the borrow before asking it to close
		// its native child, but never destroy the parent's service object.
		if (auto* debug = std::exchange(m_debug, nullptr)) {
			if (!CallbackBoundary::Try([&] { debug->Close(); })) closed = false;
		}
		retire(m_scm);
		retire(m_explorer);
		const auto window = std::exchange(m_window, nullptr);
		if (window && ::IsWindow(window) && !::DestroyWindow(window)) closed = false;
		return closed ? EViewContainerPageCloseStatus::Closed
			: EViewContainerPageCloseStatus::Failed;
	}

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
	cxx::WindowMessage::Handle m_window = nullptr;
	cxx::WindowMessage::Handle m_parkingParent = nullptr;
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
	const bool ready = std::accumulate(containerIds.begin(), containerIds.end(), true,
		[&](bool previousReady, const auto& containerId) {
			if (!previousReady) return false;
			const auto acquired = m_pool.Acquire(containerId);
			return acquired.Succeeded() && dynamic_cast<IViewContainerPageProjection*>(acquired.page) != nullptr;
		});
	if (!ready) {
		// No physical host may advertise a contribution that cannot project a
		// native root. Retire every retained product before reporting failure.
		(void)m_pool.Shutdown();
		return false;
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
	m_pages.emplace_back(std::string(pageIds::Explorer), STR_WORKBENCH_EXPLORER_TITLE,
		PageKind::Explorer);
	m_pages.emplace_back(std::string(pageIds::SourceControl), STR_WORKBENCH_SOURCE_CONTROL_TITLE,
		PageKind::SourceControl);
	m_pages.emplace_back(std::string(pageIds::Search), STR_WORKBENCH_SEARCH_TITLE,
		PageKind::Search);
	if (m_runAndDebug) {
		m_pages.emplace_back(std::string(pageIds::RunAndDebug), STR_WORKBENCH_DEBUG_TITLE,
			PageKind::RunAndDebug);
	}
	m_pages.emplace_back(std::string(pageIds::Extensions), STR_WORKBENCH_EXTENSIONS_TITLE,
		PageKind::Extensions);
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

// A factory copy, native creation, transfer or destruction may reenter the
// catalog. The outermost operation owns its iterators and native pages until
// it returns. Close revokes admission immediately and drains on scope exit.
class CViewContainerPages::Transition final {
public:
	explicit Transition(CViewContainerPages& pages) noexcept : m_pages(pages) { m_pages.m_transition = this; }
	Transition(const Transition&) = delete;
	Transition& operator=(const Transition&) = delete;
	~Transition()
	{
		if (m_pages.m_closed) m_pages.FinishClose();
		m_pages.m_transition = nullptr;
	}
private:
	CViewContainerPages& m_pages;
};

CViewContainerPages::PreparedContributedPages CViewContainerPages::PrepareContributedPages(
	std::vector<ViewContainerPageDescriptor> descriptors) noexcept
{
	if (descriptors.empty()) {
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::NotApplicable, 0, {}, {}, {}, std::nullopt };
	}
	const auto failed = [this]() noexcept -> PreparedContributedPages {
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::Failed, 0, {}, {}, {}, std::nullopt };
	};
	if (m_closed || m_transition) return failed();
	const Transition transition(*this);
	return CallbackBoundary::Invoke([&]() -> PreparedContributedPages {
		for (const auto& descriptor : descriptors) {
			if (Find(descriptor.ContainerId()) != nullptr) {
				return { this, m_contributionRevision, m_created,
					EViewContainerPageRegistrationStatus::DuplicateContainerId,
					0, {}, {}, {}, std::nullopt };
			}
		}
		auto pendingContributions = m_pendingContributions;
		pendingContributions.insert(pendingContributions.end(),
			descriptors.begin(), descriptors.end());
		if (m_closed) return failed();
		auto contributedPageIds = m_contributedPageIds;
		auto registeredPageIds = m_registeredPageIds;
		if (m_created) {
			contributedPageIds.reserve(contributedPageIds.size() + descriptors.size());
			registeredPageIds.reserve(registeredPageIds.size() + descriptors.size());
			for (const auto& descriptor : descriptors) {
				contributedPageIds.push_back(descriptor.ContainerId());
				registeredPageIds.push_back(descriptor.ContainerId());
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
		if (m_closed) return failed();
		return { this, m_contributionRevision, m_created,
			EViewContainerPageRegistrationStatus::Registered, added,
			std::move(pendingContributions), std::move(contributedPageIds),
			std::move(registeredPageIds), std::move(registryBatch) };
	}, failed);
}

bool CViewContainerPages::CanCommit(const PreparedContributedPages& prepared) const noexcept
{
	if (prepared.m_owner != this || prepared.m_consumed
		|| prepared.m_baseRevision != m_contributionRevision || !prepared.Succeeded()
		|| m_closed || m_transition || prepared.m_preparedAfterCreate != m_created) {
		return false;
	}
	return prepared.m_status == EViewContainerPageRegistrationStatus::NotApplicable
		|| !m_created || (prepared.m_registryBatch
		&& m_registry.CanCommit(*prepared.m_registryBatch));
}

ViewContainerPageRegistrationResult CViewContainerPages::Commit(
	PreparedContributedPages& prepared) noexcept
{
	if (!CanCommit(prepared)) {
		return { EViewContainerPageRegistrationStatus::Failed, 0 };
	}
	prepared.m_consumed = true;
	if (prepared.m_status == EViewContainerPageRegistrationStatus::NotApplicable) {
		return { EViewContainerPageRegistrationStatus::NotApplicable, 0 };
	}
	if (m_created) {
		const auto registered = m_registry.Commit(*prepared.m_registryBatch);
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
	return Commit(prepared);
}

bool CViewContainerPages::RemoveContributedPages(
	const std::span<const std::string> containerIds) noexcept
{
	if (m_closed || m_transition) return false;
	if (!std::ranges::all_of(containerIds, [&](const auto& id) {
		return std::ranges::find(m_pendingContributions, id,
			&ViewContainerPageDescriptor::ContainerId) != m_pendingContributions.end();
	})) return false;
	if (containerIds.empty()) return true;
	const Transition transition(*this);
	++m_contributionRevision;
	// Revoke all registration authority before invoking native page callbacks.
	for (const auto& id : containerIds) {
		(void)m_registry.Remove(id);
		std::erase(m_contributedPageIds, id);
		std::erase(m_registeredPageIds, id);
		std::erase_if(m_pendingContributions, [&](const auto& entry) { return entry.ContainerId() == id; });
	}
	for (const auto& id : containerIds) (void)m_pool.Release(id);
	return true;
}

bool CViewContainerPages::Create(cxx::WindowMessage::Handle owner)
{
	if (m_closed || m_created || m_transition || !owner || !::IsWindow(owner)) return false;
	const Transition transition(*this);
	m_owner = owner;
	const bool initialized = CallbackBoundary::Invoke([&] { return InitializePages(); },
		[]() noexcept { return false; });
	if (!initialized || m_closed || !::IsWindow(owner)) {
		Close();
		return false;
	}
	m_created = true;
	++m_contributionRevision;
	return true;
}

bool CViewContainerPages::InitializePages()
{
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
		m_contributedPageIds.push_back(descriptor.ContainerId());
	}
	std::vector<std::string> registeredPageIds;
	registeredPageIds.reserve(descriptors.size());
	for (const auto& descriptor : descriptors) registeredPageIds.push_back(descriptor.ContainerId());
	if (m_closed || !m_registry.RegisterBatch(std::move(descriptors)).Succeeded()) return false;
	m_registeredPageIds = std::move(registeredPageIds);
	for (const auto& page : m_pages) {
		if (!m_pool.Acquire(page.id).Succeeded() || m_closed) return false;
	}
	if (!m_contributedPages.Initialize(m_contributedPageIds) || m_closed) return false;
	ApplySearchTexts();
	return !m_closed;
}

void CViewContainerPages::Close()
{
	if (m_closed) return;
	m_closed = true;
	m_created = false;
	if (!m_transition) FinishClose();
}

void CViewContainerPages::FinishClose() noexcept
{
	m_contributedPages.Close();
	for (const auto& id : m_registeredPageIds) (void)m_registry.Remove(id);
	m_registeredPageIds.clear();
	m_contributedPageIds.clear();
	m_pendingContributions.clear();
	(void)m_pool.Shutdown();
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

cxx::WindowMessage::Handle CViewContainerPages::PageWindow(const Page& page) const noexcept
{
	return page.Adapter() ? page.Adapter()->PrimaryWindow() : nullptr;
}

std::unique_ptr<IViewContainerPage> CViewContainerPages::CreatePage(const PageKind kind) noexcept
{
	return CallbackBoundary::Invoke([&]() -> std::unique_ptr<IViewContainerPage> {
		auto page = std::make_unique<PageAdapter>(*this, kind);
		if (!page->CreateNative(m_owner)) return {};
		return page;
	}, []() noexcept { return std::unique_ptr<IViewContainerPage>{}; });
}

bool CViewContainerPages::Bind(const PageKind kind, PageAdapter& adapter) noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[kind](const Page& page) { return page.kind == kind; });
	return found != m_pages.end() && found->Bind(adapter);
}

void CViewContainerPages::Unbind(const PageKind kind, const PageAdapter& adapter) noexcept
{
	const auto found = std::find_if(m_pages.begin(), m_pages.end(),
		[kind](const Page& page) { return page.kind == kind; });
	if (found != m_pages.end()) found->Unbind(adapter);
}

ViewContainerPagePoolAttachResult CViewContainerPages::Attach(
	const std::string_view containerId, const ViewContainerPageHost& host) noexcept
{
	if (!IsUsable()) {
		return { EViewContainerPagePoolAttachStatus::PageUnavailable,
			EViewContainerPageTransitionStage::None, EViewContainerPageTransitionStage::None,
			std::nullopt, EViewContainerPageCleanupOwner::None };
	}
	if (m_transition) return { EViewContainerPagePoolAttachStatus::InternalFailure };
	const Transition transition(*this);
	auto result = m_pool.Attach(containerId, host);
	if (m_closed) return { EViewContainerPagePoolAttachStatus::PoolClosed };
	if (Page* page = Find(containerId); page != nullptr && page->Adapter() != nullptr
		&& result.FinalState()) {
		// Rendering metadata follows the pool's terminal state; it never participates in
		// the allocation-safe native compensation transaction above.
		page->Adapter()->SynchronizeFrame(result.FinalState());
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
	if (m_transition) return { EViewContainerPagePoolDetachStatus::InternalFailure };
	const Transition transition(*this);
	auto result = m_pool.Detach(containerId);
	if (m_closed) return { EViewContainerPagePoolDetachStatus::PoolClosed };
	if (Page* page = Find(containerId); page != nullptr && page->Adapter() != nullptr
		&& result.FinalState()) {
		page->Adapter()->SynchronizeFrame(result.FinalState());
	}
	return result;
}

void CViewContainerPages::SetPageVisible(std::string_view containerId, bool visible)
{
	if (!IsUsable()) return;
	Page* page = Find(containerId);
	if (page != nullptr && page->Adapter() != nullptr) {
		page->Adapter()->SetVisible(visible);
	} else {
		m_contributedPages.SetVisible(containerId, visible);
	}
}

void CViewContainerPages::NotifyPageLayout(std::string_view containerId)
{
	if (!IsUsable()) return;
	Page* page = Find(containerId);
	if (page == nullptr || page->Adapter() == nullptr
		|| !page->Adapter()->FrameSurface().IsOpen()) return;
	(void)page->Adapter()->FrameSurface().NotifyLayout();
}

CViewContainerPages::FrameSurfaceProjection CViewContainerPages::ProjectFrame(
	const Page& page, rendering::FrameSurfaceAdapterSnapshot snapshot) const
{
	RECT client{ 0, 0, 1, 1 };
	const auto window = PageWindow(page);
	if (window && ::IsWindow(window)) {
		RECT measured{};
		if (::GetClientRect(window, &measured)) client = measured;
	}
	return {
		snapshot,
		static_cast<std::uint32_t>(std::max<LONG>(1, client.right - client.left)),
		static_cast<std::uint32_t>(std::max<LONG>(1, client.bottom - client.top)),
	};
}

std::vector<CViewContainerPages::FrameSurfaceProjection>
CViewContainerPages::FrameSurfaceProjections() const
{
	std::vector<FrameSurfaceProjection> projections;
	projections.reserve(m_pages.size());
	for (const auto& page : m_pages) {
		if (page.Adapter() == nullptr || !page.Adapter()->FrameSurface().IsOpen()) continue;
		projections.push_back(ProjectFrame(page, page.Adapter()->FrameSurface().Snapshot()));
	}
	return projections;
}

std::vector<CViewContainerPages::FrameSurfaceProjection>
CViewContainerPages::CommitGdiFrame()
{
	std::vector<FrameSurfaceProjection> committed;
	committed.reserve(m_pages.size());
	for (auto& page : m_pages) {
		if (page.Adapter() == nullptr) continue;
		const auto snapshot = page.Adapter()->FrameSurface().CommitGdiFrame();
		if (!snapshot.has_value()) continue;
		committed.push_back(ProjectFrame(page, *snapshot));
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
	return descriptor != nullptr && descriptor->Supports(location);
}

std::vector<std::string> CViewContainerPages::PageIds() const
{
	return m_registeredPageIds;
}

cxx::WindowMessage::Handle CViewContainerPages::AttachedHost(std::string_view containerId) const noexcept
{
	const auto state = m_pool.State(containerId);
	if (state.status != EViewContainerPageStateStatus::Found || !state.Snapshot()
		|| state.Snapshot()->State() != EViewContainerPageStableState::Attached
		|| !state.Snapshot()->Host()) {
		return nullptr;
	}
	return reinterpret_cast<cxx::WindowMessage::Handle>(state.Snapshot()->Host()->NativeParent());
}

bool CViewContainerPages::IsMessageTarget(
	const std::string_view containerId, cxx::WindowMessage::Handle target) const noexcept
{
	const Page* page = Find(containerId);
	return page != nullptr && page->Adapter() != nullptr && AttachedHost(containerId) != nullptr
		&& page->Adapter()->OwnsWindow(target);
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
	const auto belongsTo = [&message](cxx::WindowMessage::Handle root) noexcept {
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
	if (page != nullptr && page->Adapter() != nullptr) {
		page->Adapter()->Layout(bounds, excludedHostChrome);
	}
}

void CViewContainerPages::SetPalette(const theme::ThemePalette& palette)
{
	const COLORREF background = palette.Color(theme::ColorRole::SideBar).ToColorRef();
	if (m_pageBackground != background) {
		m_pageBackground = background;
		for (const auto& page : m_pages) {
			if (const cxx::WindowMessage::Handle window = PageWindow(page); window != nullptr) {
				::SetWindowLongPtrW(window, GWLP_USERDATA,
					static_cast<LONG_PTR>(background) + 1);
				RedrawVisiblePage(window);
			}
		}
	}
	if (auto* explorer = Explorer()) {
		const bool highContrast = theme::CThemeService::IsHighContrastActive();
		const auto scrollbarColors = controls::ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::SideBar));
		const explorer::ExplorerPalette explorerPalette{
			.background = palette.Color(theme::ColorRole::SideBar).ToColorRef(),
			.text = palette.Color(theme::ColorRole::PrimaryText).ToColorRef(),
			.secondaryText = palette.Color(theme::ColorRole::SecondaryText).ToColorRef(),
			.border = palette.Color(theme::ColorRole::Border).ToColorRef(),
			.focus = highContrast ? palette.Color(theme::ColorRole::Accent).ToColorRef() : palette.Color(theme::ColorRole::ListActiveSelectionBackground).ToColorRef(),
			// list.inactiveSelectionBackground is not projected by ThemePalette yet.
			// Use the registered default for the active kind until it is projected.
			.inactiveSelection = highContrast ? palette.Color(theme::ColorRole::SideBar).ToColorRef()
				: theme::CThemeService::IsActiveColorThemeLightKind() ? RGB(0xE4, 0xE6, 0xF1) : RGB(0x37, 0x37, 0x3D),
			.hover = highContrast ? palette.Color(theme::ColorRole::Raised).ToColorRef()
				: theme::CompositeThemeColor(palette.Color(theme::ColorRole::ListHoverBackground), palette.Color(theme::ColorRole::SideBar)).ToColorRef(),
			.selectionText = highContrast ? palette.Color(theme::ColorRole::HighlightText).ToColorRef()
				: palette.Color(theme::ColorRole::ListActiveSelectionForeground).ToColorRef(),
			.selectionOutline = highContrast ? palette.Color(theme::ColorRole::HighlightText).ToColorRef()
				: palette.Color(theme::ColorRole::ListFocusAndSelectionOutline).ToColorRef(),
			.inactiveSelectionOutline = highContrast ? std::optional(palette.Color(theme::ColorRole::PrimaryText).ToColorRef()) : std::nullopt,
			.button = palette.Color(theme::ColorRole::ButtonBackground).ToColorRef(),
			.buttonHover = palette.Color(theme::ColorRole::ButtonHoverBackground).ToColorRef(),
			.buttonText = palette.Color(theme::ColorRole::ButtonForeground).ToColorRef(),
			.scrollbarThumb = scrollbarColors.Thumb(false, false),
			.scrollbarThumbHover = scrollbarColors.Thumb(true, false),
			.scrollbarThumbActive = scrollbarColors.Thumb(false, true),
			.scrollbarTrackHover = scrollbarColors.Track(true),
			// Indexed by `decorations::EFileDecorationColor`; index 0 is `None` and is
			// never drawn, so it is filled with the row's own text color rather than a
			// color that would silently become visible if it ever were.
			.decorationColors = {
				palette.Color(theme::ColorRole::PrimaryText).ToColorRef(),
				palette.Color(theme::ColorRole::GitAddedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitModifiedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitDeletedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitRenamedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitStageModifiedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitStageDeletedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitUntrackedResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitIgnoredResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitConflictingResourceForeground).ToColorRef(),
				palette.Color(theme::ColorRole::GitSubmoduleResourceForeground).ToColorRef(),
			},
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
	return page && page->Adapter() ? page->Adapter()->Explorer() : nullptr;
}

outline::COutlineWorkbenchTool* CViewContainerPages::Outline() const noexcept
{
	const Page* page = Find(pageIds::Explorer);
	return page && page->Adapter() ? page->Adapter()->Outline() : nullptr;
}

scm::CScmWorkbenchTool* CViewContainerPages::SourceControl() const noexcept
{
	const Page* page = Find(pageIds::SourceControl);
	return page && page->Adapter() ? page->Adapter()->SourceControl() : nullptr;
}

search::CSearchWorkbenchTool* CViewContainerPages::Search() const noexcept
{
	const Page* page = Find(pageIds::Search);
	return page && page->Adapter() ? page->Adapter()->Search() : nullptr;
}

extensions::CExtensionsWorkbenchTool* CViewContainerPages::Extensions() const noexcept
{
	const Page* page = Find(pageIds::Extensions);
	return page && page->Adapter() ? page->Adapter()->Extensions() : nullptr;
}

::debug::window::DebugWorkbenchTool* CViewContainerPages::RunAndDebug() const noexcept
{
	const Page* page = Find(pageIds::RunAndDebug);
	return page && page->Adapter() ? m_runAndDebug : nullptr;
}

} // namespace workbench::viewcontainer
