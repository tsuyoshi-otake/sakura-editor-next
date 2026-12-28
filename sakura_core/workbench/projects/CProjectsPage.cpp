/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "util/WindowTimer.h"

#include "workbench/projects/CProjectsPage.h"

#include "CSelectLang.h"
#include "sakura_rc.h"
#include "workbench/icons/CodiconGlyphPainter.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/projects/AgentSessionManagement.h"
#include "workbench/projects/ProjectsListPane.h"
#include "workbench/projects/ProjectsModel.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"
#include "workbench/worktree/GitWorktreeDiscoverySource.h"

#include <CommCtrl.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <deque>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench::projects {
namespace {

constexpr wchar_t kWindowClass[] = L"SakuraProjectsPage";
constexpr UINT_PTR kRefreshTimer = 0x7072;
constexpr UINT kRefreshPollMilliseconds = 50;
constexpr UINT kAgentsChangedMessage = WM_APP + 0x72;
//! Polls the one in-flight session-history discovery (#406); runs only while
//! a discovery is in flight, like kRefreshTimer for Git.
constexpr UINT_PTR kSessionsTimer = 0x7073;
constexpr UINT kSessionsPollMilliseconds = 50;
//! #410: an agent CLI writes its session file only after the first message,
//! so its row appears first. While a present agent still has no session of its
//! own, discovery reruns after 5 s, doubling to 60 s, at most 12 times per
//! activation or agent-set change (about 9 minutes). F5 still refreshes.
constexpr UINT_PTR kSessionsCatchUpTimer = 0x7074;
constexpr UINT kSessionsCatchUpFirstDelayMilliseconds = 5000;
constexpr UINT kSessionsCatchUpMaximumDelayMilliseconds = 60000;
constexpr std::size_t kSessionsCatchUpMaximumAttempts = 12;
//! #408: polls the one rename or delete running in an agent's store.
constexpr UINT_PTR kSessionOperationTimer = 0x7075;
constexpr UINT kSessionOperationPollMilliseconds = 50;
//! Sessions context menu: command id = this + the index in the built menu.
constexpr UINT kSessionMenuFirstId = 0x5200;
constexpr int kSessionPinIconDip = 16;
constexpr int kRowHeightDip = 24;
constexpr int kRowInsetDip = 10;
//! One nesting level: the Explorer TreeView's own indent (#409).
constexpr int kChildIndentDip = 12;
constexpr int kColumnGapDip = 8;
constexpr int kTooltipMaxWidthDip = 480;
//! #411: the Projects View's list and the Sessions View's list.
constexpr int kProjectsListControlId = 1;
constexpr int kSessionsListControlId = 2;
//! The Sessions View's share of the two expanded bodies until a sash drag.
constexpr double kDefaultSessionsShare = 0.5;
constexpr UINT kRemoveProjectMenuId = 1;
constexpr UINT kMoveProjectUpMenuId = 0x5103;
constexpr UINT kMoveProjectDownMenuId = 0x5104;
constexpr std::size_t kMaximumBranchRepositoriesPerProject = 8;
constexpr std::size_t kMaximumBranchRequestsPerRefresh = 64;

ProjectsTexts LoadProjectsTexts()
{
	ProjectsTexts texts;
	const auto load = [](std::wstring& target, const UINT id) {
		const auto value = CSelectLang::LoadStringW(id);
		if (!value.empty()) target.assign(value);
	};
	load(texts.currentFolder, STR_WORKBENCH_PROJECTS_CURRENT_FOLDER);
	load(texts.currentWorkspace, STR_WORKBENCH_PROJECTS_CURRENT_WORKSPACE);
	load(texts.folder, STR_WORKBENCH_PROJECTS_FOLDER);
	load(texts.workspace, STR_WORKBENCH_PROJECTS_WORKSPACE);
	load(texts.detached, STR_WORKBENCH_PROJECTS_DETACHED);
	load(texts.bare, STR_WORKBENCH_PROJECTS_BARE);
	load(texts.locked, STR_WORKBENCH_PROJECTS_LOCKED);
	load(texts.prunable, STR_WORKBENCH_PROJECTS_PRUNABLE);
	load(texts.linkedWorktreesFormat, STR_WORKBENCH_PROJECTS_LINKED_COUNT);
	load(texts.primary, STR_WORKBENCH_PROJECTS_PRIMARY);
	load(texts.thisWindow, STR_WORKBENCH_PROJECTS_THIS_WINDOW);
	load(texts.unavailable, STR_WORKBENCH_PROJECTS_UNAVAILABLE);
	load(texts.loadingGit, STR_WORKBENCH_PROJECTS_LOADING_GIT);
	load(texts.noGit, STR_WORKBENCH_PROJECTS_NO_GIT);
	load(texts.gitUnavailable, STR_WORKBENCH_PROJECTS_GIT_UNAVAILABLE);
	load(texts.disconnected, STR_WORKBENCH_PROJECTS_DISCONNECTED);
	load(texts.repositoriesFormat, STR_WORKBENCH_PROJECTS_REPOSITORIES_COUNT);
	load(texts.branchesFormat, STR_WORKBENCH_PROJECTS_BRANCHES_COUNT);
	load(texts.hideLinkedWorktrees, STR_WORKBENCH_PROJECTS_HIDE_LINKED);
	load(texts.showLinkedWorktrees, STR_WORKBENCH_PROJECTS_SHOW_LINKED);
	load(texts.catalog, STR_WORKBENCH_PROJECTS_CATALOG);
	load(texts.sessions, STR_WORKBENCH_PROJECTS_SESSIONS);
	load(texts.loadingSessions, STR_WORKBENCH_PROJECTS_SESSIONS_LOADING);
	load(texts.noSessions, STR_WORKBENCH_PROJECTS_SESSIONS_EMPTY);
	load(texts.untitledSession, STR_WORKBENCH_PROJECTS_SESSION_UNTITLED);
	load(texts.resumeSessionHint, STR_WORKBENCH_PROJECTS_SESSION_RESUME_HINT);
	load(texts.pinnedSession, STR_WORKBENCH_PROJECTS_SESSION_PINNED);
	load(texts.archivedSessionsFormat, STR_WORKBENCH_PROJECTS_SESSIONS_ARCHIVED);
	load(texts.sessionAge.now, STR_WORKBENCH_PROJECTS_SESSION_AGE_NOW);
	load(texts.sessionAge.minutesFormat, STR_WORKBENCH_PROJECTS_SESSION_AGE_MINUTES);
	load(texts.sessionAge.hoursFormat, STR_WORKBENCH_PROJECTS_SESSION_AGE_HOURS);
	load(texts.sessionAge.daysFormat, STR_WORKBENCH_PROJECTS_SESSION_AGE_DAYS);
	return texts;
}

int ScaleDip(const int value, const unsigned int dpi) noexcept
{
	return ::MulDiv(value, static_cast<int>(dpi == 0 ? 96 : dpi), 96);
}

enum class EPageState : std::uint8_t {
	Empty,
	Loaded,
	Unavailable,
};

//! #411: the two Views of the Projects ViewContainer, as pane headers name them.
enum class EPane : std::uint8_t {
	None,
	Projects,
	Sessions,
};

//! A repository slot is settled once. Translations may replace the labels,
//! but cannot advance discovery or discard the projections that produced them.
class ProjectBranchCacheEntry final {
public:
	using Projection = std::shared_ptr<const agent::AgentWorkspacesProjectionResult>;
	using Labels = std::pair<std::vector<ProjectRepositoryBranchObservation>, ProjectBranchSummary>;

	ProjectBranchCacheEntry(bool available, const ProjectsTexts& texts)
		: m_available(available), m_summary(SummaryFor({}, texts)) {}

	[[nodiscard]] const ProjectBranchSummary& Summary() const noexcept { return m_summary; }

	void Schedule(std::size_t repository)
	{
		if (m_observations.size() <= repository) {
			m_observations.resize(repository + 1);
			m_projections.resize(repository + 1);
		}
	}

	void Start(bool truncated, const ProjectsTexts& texts)
	{
		m_truncated = truncated;
		m_summary = SummaryFor(m_observations, texts);
	}

	[[nodiscard]] bool Complete(std::size_t repository, const Projection& projection, const ProjectsTexts& texts) noexcept
	{
		if (repository >= m_observations.size() || !m_observations[repository].IsPending()) return false;
		auto& observation = m_observations[repository];
		observation = ProjectRepositoryBranchObservation::Unavailable();
		const auto* row = projection ? projection->CurrentRow() : nullptr;
		if (row && platform::foundation::CallbackBoundary::Try([&] {
			observation = ProjectRepositoryBranchObservation(ProjectWorktreeBranchLabel(*row, texts));
		})) {
			m_projections[repository] = projection;
		}
		++m_completed;
		if (!platform::foundation::CallbackBoundary::Try([&] { m_summary = SummaryFor(m_observations, texts); })) {
			m_summary = { EProjectBranchSummaryStatus::Unavailable, {}, m_observations.size() };
		}
		return m_projections[repository] != nullptr;
	}

	[[nodiscard]] Labels PrepareLabels(const ProjectsTexts& texts) const
	{
		auto labels = m_observations;
		for (std::size_t index = 0; index < m_projections.size(); ++index) {
			if (const auto& projection = m_projections[index]) {
				labels[index] = ProjectRepositoryBranchObservation(
					ProjectWorktreeBranchLabel(*projection->CurrentRow(), texts));
			}
		}
		auto summary = SummaryFor(labels, texts);
		return { std::move(labels), std::move(summary) };
	}

	void ApplyLabels(Labels labels) noexcept
	{
		m_observations = std::move(labels.first);
		m_summary = std::move(labels.second);
	}

private:
	[[nodiscard]] ProjectBranchSummary SummaryFor(
		std::span<const ProjectRepositoryBranchObservation> observations, const ProjectsTexts& texts) const
	{
		if (!m_available) return { EProjectBranchSummaryStatus::Unavailable, texts.gitUnavailable, 0 };
		return SummarizeProjectBranches(observations, m_completed == observations.size(), m_truncated, texts);
	}

	const bool m_available;
	bool m_truncated = false;
	std::size_t m_completed = 0;
	std::vector<ProjectRepositoryBranchObservation> m_observations;
	std::vector<Projection> m_projections;
	ProjectBranchSummary m_summary;
};

//! A registrar may already have copied the listener when the page closes.
//! Retire the posting target under the same lock as PostMessage before
//! unregistering. A retained callback never borrows the page or its lists.
class AgentChangeNotifications final {
public:
	explicit AgentChangeNotifications(cxx::WindowMessage::Handle window) noexcept : m_window(window) {}

	void Post() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (m_window && !m_pending) m_pending = ::PostMessageW(m_window, kAgentsChangedMessage, 0, 0) != FALSE;
	}

	[[nodiscard]] bool Take() noexcept
	{
		std::lock_guard lock(m_mutex);
		return std::exchange(m_pending, false);
	}

	void Retire() noexcept
	{
		std::lock_guard lock(m_mutex);
		m_window = nullptr;
		m_pending = false;
	}

private:
	std::mutex m_mutex;
	cxx::WindowMessage::Handle m_window;
	bool m_pending{};
};

//! The frame lends its parking window. While the page is hosted elsewhere,
//! the frame can be destroyed and its numeric handle reused. A subclass
//! marker belongs to the original window only. Its procedure never dereferences
//! the page, and releasing the marker never destroys the borrowed parent.
class ProjectParkingParent final {
public:
	explicit ProjectParkingParent(cxx::WindowMessage::Handle parent) noexcept
	{
		if (parent && ::IsWindow(parent) && ::SetWindowSubclass(parent, &Marker, Id(), 0)) m_parent = parent;
	}
	ProjectParkingParent(const ProjectParkingParent&) = delete;
	ProjectParkingParent& operator=(const ProjectParkingParent&) = delete;
	~ProjectParkingParent() { Release(); }

	[[nodiscard]] cxx::WindowMessage::Handle Get() const noexcept
	{
		DWORD_PTR data{};
		return m_parent && ::GetWindowSubclass(m_parent, &Marker, Id(), &data) ? m_parent : nullptr;
	}

	void Release() noexcept
	{
		if (const auto parent = std::exchange(m_parent, nullptr)) {
			(void)::RemoveWindowSubclass(parent, &Marker, Id());
		}
	}

private:
	[[nodiscard]] UINT_PTR Id() const noexcept { return reinterpret_cast<UINT_PTR>(this); }

	static LRESULT CALLBACK Marker(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR id, DWORD_PTR)
	{
		if (message == WM_NCDESTROY) (void)::RemoveWindowSubclass(window, &Marker, id);
		return ::DefSubclassProc(window, message, word, value);
	}

	cxx::WindowMessage::Handle m_parent{};
};

class CProjectsPage final : public viewcontainer::IViewContainerPage,
	public viewcontainer::IViewContainerPageProjection {
public:
	CProjectsPage(cxx::WindowMessage::Handle parkingParent, const ProjectsPageOptions& options) :
		m_parkingParent(parkingParent), m_options(options), m_texts(LoadProjectsTexts())
	{
		if (!m_parkingParent.Get()) return;
		if (m_options.gitDiscoveryFactory) {
			m_discovery = m_options.gitDiscoveryFactory();
		} else {
			const worktree::GitWorktreeDiscoveryLimits limits{
				.commandTimeoutMilliseconds = 3000, .retry = { .maximumAttempts = 1 },
			};
			m_discovery = std::make_unique<worktree::GitWorktreeDiscoverySource>(
				std::make_shared<worktree::GitWorktreeListRunner>(),
				std::make_shared<worktree::SystemGitWorktreeRetryJitterSource>(), limits);
		}
	}

	~CProjectsPage() override
	{
		Cleanup();
	}

	[[nodiscard]] bool Create()
	{
		const auto parkingParent = m_parkingParent.Get();
		if (m_created || m_closeInvoked || !parkingParent || !m_options.CanCreate() || !m_discovery) return false;
		HINSTANCE instance = reinterpret_cast<HINSTANCE>(
			::GetWindowLongPtrW(parkingParent, GWLP_HINSTANCE));
		if (instance == nullptr) instance = ::GetModuleHandleW(nullptr);
		if (!EnsureClass(instance)) return false;
		const auto* const created = ::CreateWindowExW(0, kWindowClass, L"",
			WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
			0, 0, 0, 0, parkingParent, nullptr, instance, this);
		if (!created || created != m_window) return false;
		// Hover text is optional: without the tooltip the rows still work.
		CreateRowTooltip(instance);
		if (!m_projectsList.Create(m_window, kProjectsListControlId, instance, m_tooltip,
				ProjectsListCallbacks())
			// #411: the Sessions View exists only when session history does.
			// Without it the container has one View, whose header VS Code
			// merges into the container title.
			|| (m_options.agentSessions && !m_sessionsList.Create(m_window,
				kSessionsListControlId, instance, m_tooltip, SessionsListCallbacks()))) {
			Cleanup();
			return false;
		}
		m_created = true;
		if (m_options.agentsChanged) {
			const auto changes = std::make_shared<AgentChangeNotifications>(m_window);
			m_agentChanges = changes;
			m_options.agentsChanged([changes] { changes->Post(); });
			// Synchronous close retires this registration, including callbacks
			// already copied by the owner.
			if (m_agentChanges != changes) return false;
		}
		ApplyDpi(96);
		ApplyVisibility();
		return true;
	}

	[[nodiscard]] std::string_view ContainerId() const noexcept override
	{
		return layout::ids::viewContainer::Projects;
	}

	[[nodiscard]] viewcontainer::ViewContainerFocusCaptureResult CaptureFocusToken() noexcept override
	{
		if (!m_attachedHost) {
			return { viewcontainer::EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
		}
		const auto focused = ::GetFocus();
		if (!OwnsWindow(focused)) {
			return { viewcontainer::EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
		}
		return { viewcontainer::EViewContainerFocusCaptureStatus::Captured,
			viewcontainer::ViewContainerFocusToken{
				cxx::WindowMessage::ToWord(focused) } };
	}

	[[nodiscard]] viewcontainer::EViewContainerPageDetachStatus Detach(
		const viewcontainer::ViewContainerPageHost& host) noexcept override
	{
		if (!m_created || !m_attachedHost || *m_attachedHost != host) {
			return viewcontainer::EViewContainerPageDetachStatus::Failed;
		}
		Show(false);
		m_attachedHost.reset();
		return viewcontainer::EViewContainerPageDetachStatus::Detached;
	}

	[[nodiscard]] viewcontainer::EViewContainerPageReparentStatus Reparent(
		const viewcontainer::ViewContainerNativeHandle nativeParent) noexcept override
	{
		using Status = viewcontainer::EViewContainerPageReparentStatus;
		if (!m_created || !m_window || m_attachedHost) return Status::Failed;
		const auto target = nativeParent == 0 ? m_parkingParent.Get()
			: reinterpret_cast<cxx::WindowMessage::Handle>(nativeParent);
		if (!target || !::IsWindow(target) || OwnsWindow(target)) return Status::Failed;
		// A real host can also be the parking window. Compare the actual
		// parent separately from the logical zero used by the page pool.
		if (::GetParent(m_window) != target) {
			::SetLastError(ERROR_SUCCESS);
			const auto previous = ::SetParent(m_window, target);
			if (!previous && ::GetLastError() != ERROR_SUCCESS) return Status::Failed;
			if (!m_window || ::GetParent(m_window) != target) return Status::Failed;
		}
		m_nativeParent = nativeParent;
		return viewcontainer::EViewContainerPageReparentStatus::Reparented;
	}

	[[nodiscard]] viewcontainer::EViewContainerPageAttachStatus Attach(
		const viewcontainer::ViewContainerPageHost& host) noexcept override
	{
		if (!m_created || !m_window || m_attachedHost || host.NativeParent() == 0
			|| host.NativeParent() != m_nativeParent
			|| ::GetParent(m_window) != reinterpret_cast<cxx::WindowMessage::Handle>(host.NativeParent())) {
			return viewcontainer::EViewContainerPageAttachStatus::Failed;
		}
		if (!platform::foundation::CallbackBoundary::Try([&] { m_attachedHost.emplace(host); })) {
			return viewcontainer::EViewContainerPageAttachStatus::Failed;
		}
		ApplyVisibility();
		return viewcontainer::EViewContainerPageAttachStatus::Attached;
	}

	[[nodiscard]] viewcontainer::EViewContainerFocusRestoreStatus RestoreFocusToken(
		const viewcontainer::ViewContainerFocusToken token) noexcept override
	{
		const auto target = cxx::WindowMessage::Sender(token.Value());
		if (!m_attachedHost || !OwnsWindow(target)) {
			return viewcontainer::EViewContainerFocusRestoreStatus::Failed;
		}
		(void)::SetFocus(target);
		// Focus notifications can synchronously detach or close the page.
		const auto restored = CaptureFocusToken();
		return restored.status == viewcontainer::EViewContainerFocusCaptureStatus::Captured
			&& restored.token == token
			? viewcontainer::EViewContainerFocusRestoreStatus::Restored
			: viewcontainer::EViewContainerFocusRestoreStatus::Failed;
	}

	[[nodiscard]] viewcontainer::EViewContainerPageCloseStatus Close() noexcept override
	{
		if (m_closeInvoked) return viewcontainer::EViewContainerPageCloseStatus::Closed;
		m_closeInvoked = true;
		Cleanup();
		return viewcontainer::EViewContainerPageCloseStatus::Closed;
	}

	void ActivateProjection() noexcept override
	{
		if (m_active) {
			(void)FocusFirstList();
			return;
		}
		m_active = true;
		m_sessionCatchUpAttempts = 0;
		Refresh();
		(void)FocusFirstList();
	}

	void DeactivateProjection() noexcept override
	{
		m_active = false;
		m_catchUpTimer.Stop();
	}

	[[nodiscard]] bool PreTranslateProjection(MSG& message) noexcept override
	{
		if (!m_active || message.hwnd == nullptr) return false;
		// #416: a drag owns the list's keys; the list itself handles Esc.
		if (message.hwnd == m_projectsList.Handle() && m_projectsList.IsDragging()) return false;
		if (message.message == WM_SYSKEYDOWN && message.hwnd == m_projectsList.Handle()
			&& (message.wParam == VK_UP || message.wParam == VK_DOWN)
			&& (::GetKeyState(VK_CONTROL) & 0x8000) == 0 && (::GetKeyState(VK_SHIFT) & 0x8000) == 0) {
			// Alt+Up / Alt+Down move the selected Project. They reach the page
			// before the frame's accelerators (F_UP_BOX / F_DOWN_BOX), and only
			// while the Catalog list has focus.
			if (!CanMoveSelection()) return false;
			MoveSelectedProject(message.wParam == VK_UP ? -1 : 1);
			return true;
		}
		if (message.message != WM_KEYDOWN) return false;
		if (HasSessionsView() && message.hwnd == m_sessionsList.Handle()) {
			switch (message.wParam) {
			case VK_RETURN:
				ActivateSelectedSessionRow();
				return true;
			case VK_F5:
				Refresh();
				return true;
			default:
				return false;
			}
		}
		if (message.hwnd != m_projectsList.Handle()) return false;
		switch (message.wParam) {
		case VK_RETURN:
			ActivateSelection();
			return true;
		case VK_F5:
			Refresh();
			return true;
		case VK_DELETE:
			if (!CanRemoveSelection()) return false;
			RemoveSelectedProject();
			return true;
		case VK_LEFT:
			SetSelectedToggle(false);
			return true;
		case VK_RIGHT:
			SetSelectedToggle(true);
			return true;
		default:
			return false;
		}
	}

	void LayoutProjection(const RECT& hostBounds, const RECT& contentBounds,
		const unsigned int dpi) noexcept override
	{
		if (!m_created || m_window == nullptr) return;
		ApplyDpi(dpi == 0 ? 96 : dpi);
		const LONG width = std::max(0L, hostBounds.right - hostBounds.left);
		const LONG height = std::max(0L, hostBounds.bottom - hostBounds.top);
		if (!::SetWindowPos(m_window, nullptr, hostBounds.left, hostBounds.top, width, height,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW)) {
			m_layoutValid = false;
			ApplyVisibility();
			return;
		}
		const LONG left = std::clamp(contentBounds.left - hostBounds.left, 0L, width);
		const LONG top = std::clamp(contentBounds.top - hostBounds.top, 0L, height);
		const LONG right = std::clamp(contentBounds.right - hostBounds.left, left, width);
		const LONG bottom = std::clamp(contentBounds.bottom - hostBounds.top, top, height);
		m_contentBounds = { left, top, right, bottom };
		LayoutPanes();
		m_layoutValid = true;
		ApplyVisibility();
		// Contributed pages participate in the enclosing Workbench frame transaction.
		// Queue the final page and control pixels, but leave synchronous presentation
		// to CEditWnd's one RDW_ALLCHILDREN commit after every Part has moved. Painting
		// a LISTBOX early can publish its resized parent background as a separate
		// compositor frame before the parent's committed redraw reaches the child.
		m_projectsList.Invalidate();
		m_sessionsList.Invalidate();
		::RedrawWindow(m_window, nullptr, nullptr,
			RDW_INVALIDATE | RDW_NOERASE);
	}

	void SetProjectionVisible(const bool visible) noexcept override
	{
		m_visible = visible;
		ApplyVisibility();
	}

	void SetProjectionPalette(const theme::ThemePalette& palette) noexcept override
	{
		m_palette = palette;
		m_projectsList.SetPalette(palette);
		m_sessionsList.SetPalette(palette);
		if (m_window != nullptr) {
			::RedrawWindow(m_window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
		}
	}

	void RefreshProjectionStrings() noexcept override
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			// Stage only presentation data, keeping the Git results and all
			// previously accepted labels intact until every translation is ready.
			auto texts = LoadProjectsTexts();
			std::vector<ProjectBranchCacheEntry::Labels> labels;
			labels.reserve(m_branchCache.size());
			for (const auto& [identity, entry] : m_branchCache) {
				labels.push_back(entry.PrepareLabels(texts));
			}
			m_texts = std::move(texts);
			auto next = labels.begin();
			for (auto& [identity, entry] : m_branchCache) entry.ApplyLabels(std::move(*next++));
			const auto selected = m_projectsList.Selection();
			const auto top = TopIndex(m_projectsList);
			const auto sessionsTop = TopIndex(m_sessionsList);
			CaptureSessionSelection();
			RebuildProjection();
			if (selected && *selected < m_rows.size()) {
				m_selectedIndex = *selected;
				m_projectsList.Select(*selected);
			}
			if (top != LB_ERR) (void)::SendMessageW(m_projectsList.Handle(), LB_SETTOPINDEX, top, 0);
			RebuildSessions();
			if (sessionsTop != LB_ERR) {
				(void)::SendMessageW(m_sessionsList.Handle(), LB_SETTOPINDEX, sessionsTop, 0);
			}
			m_projectsList.UpdateScrollbar();
			m_sessionsList.UpdateScrollbar();
			InvalidateContent();
		})) {
			// Keep the accepted rows if allocating the new presentation failed.
			InvalidateContent();
		}
	}

	void RefreshProjectionContent() noexcept override
	{
		if (m_active) Refresh();
	}

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
	{
		if (message == WM_NCCREATE) {
			auto* page = static_cast<CProjectsPage*>(
				reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
			if (!page || page->m_window || page->m_closeInvoked) return FALSE;
			::SetLastError(ERROR_SUCCESS);
			if (!::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(page))
				&& ::GetLastError() != ERROR_SUCCESS) return FALSE;
			page->m_window = window;
		}
		auto* self = reinterpret_cast<CProjectsPage*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (!self || self->m_window != window) return ::DefWindowProcW(window, message, wParam, lParam);
		if (message == WM_NCDESTROY) {
			// A host may destroy its child before the pool calls Close. Revoke
			// message delivery first so cleanup cannot destroy a reused handle.
			::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
			self->m_window = nullptr;
			if (self->m_created) (void)self->Close();
			return ::DefWindowProcW(window, message, wParam, lParam);
		}
		switch (message) {
		case WM_ERASEBKGND:
			return 1;
		case WM_PAINT:
			self->Paint();
			return 0;
		case WM_DRAWITEM: {
			const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
			if (item.CtlID == kProjectsListControlId ? self->DrawItem(item)
				: item.CtlID == kSessionsListControlId && self->DrawSessionItem(item)) return TRUE;
			break;
		}
		case WM_CTLCOLORLISTBOX: {
			const HDC dc = reinterpret_cast<HDC>(wParam);
			::SetTextColor(dc, self->m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			::SetBkColor(dc, self->m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
			::SetDCBrushColor(dc, self->m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
			return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
		}
		case WM_TIMER:
			if (self->m_refreshTimer.Matches(wParam)) { self->PollRefresh(); return 0; }
			if (wParam == kSessionsTimer) { self->PollSessionDiscovery(); return 0; }
			if (wParam == kSessionsCatchUpTimer) { self->OnSessionCatchUpTimer(); return 0; }
			if (wParam == kSessionOperationTimer) { self->PollSessionOperation(); return 0; }
			break;
		case kAgentsChangedMessage:
			self->OnAgentsChangedMessage();
			return 0;
		case WM_COMMAND:
			if (LOWORD(wParam) == kProjectsListControlId && HIWORD(wParam) == LBN_SELCHANGE) {
				self->CaptureSelection();
				return 0;
			}
			if (LOWORD(wParam) == kProjectsListControlId && HIWORD(wParam) == LBN_DBLCLK) {
				// The first click already toggled a group row; VS Code's
				// singleClick expand mode does not toggle it again (#412).
				if (!self->SelectedRowIsGroup()) self->ActivateSelection();
				return 0;
			}
			if (LOWORD(wParam) == kSessionsListControlId && HIWORD(wParam) == LBN_SELCHANGE) {
				self->CaptureSessionSelection();
				return 0;
			}
			if (LOWORD(wParam) == kSessionsListControlId && HIWORD(wParam) == LBN_DBLCLK) {
				// The first click already toggled the Archived group (#412).
				if (!self->SelectedSessionRowIsGroup()) self->ResumeSelectedSession();
				return 0;
			}
			break;
		case WM_SETFOCUS:
			if (self->FocusFirstList()) return 0;
			break;
		case WM_LBUTTONDOWN: {
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			if (self->BeginSashDrag(point)) return 0;
			self->m_pressedHeader = self->HeaderAt(point);
			return 0;
		}
		case WM_LBUTTONUP: {
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			if (self->m_draggingSash) {
				self->EndSashDrag();
				return 0;
			}
			// A pane header toggles when the press and the release both land on it.
			const auto pressed = std::exchange(self->m_pressedHeader, EPane::None);
			if (pressed != EPane::None && pressed == self->HeaderAt(point)) self->TogglePane(pressed);
			return 0;
		}
		case WM_MOUSEMOVE:
			if (self->m_draggingSash) {
				self->UpdateSashDrag({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
				return 0;
			}
			break;
		case WM_CAPTURECHANGED:
			// Capture can be taken away; a drag that believed it was still
			// running would move the boundary on the next unrelated move.
			self->m_draggingSash = false;
			return 0;
		case WM_SETCURSOR: {
			if (cxx::WindowMessage::Sender(wParam) != window) break;
			POINT point{};
			if (::GetCursorPos(&point) == FALSE || ::ScreenToClient(window, &point) == FALSE) break;
			if (self->m_draggingSash || self->PointInSash(point)) {
				::SetCursor(::LoadCursorW(nullptr, IDC_SIZENS));
				return TRUE;
			}
			if (self->HeaderAt(point) != EPane::None) {
				::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
				return TRUE;
			}
			break;
		}
		}
		return ::DefWindowProcW(window, message, wParam, lParam);
	}

private:
	[[nodiscard]] static bool EnsureClass(HINSTANCE instance) noexcept
	{
		static ATOM atom = 0;
		if (atom != 0) return true;
		WNDCLASSEXW windowClass{};
		windowClass.cbSize = sizeof(windowClass);
		windowClass.hInstance = instance;
		windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
		windowClass.lpfnWndProc = &CProjectsPage::WindowProc;
		windowClass.lpszClassName = kWindowClass;
		atom = ::RegisterClassExW(&windowClass);
		if (atom != 0) return true;
		if (::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) { atom = 1; return true; }
		return false;
	}

	[[nodiscard]] bool OwnsWindow(cxx::WindowMessage::Handle target) const noexcept
	{
		return target != nullptr && ::IsWindow(target) && m_window != nullptr
			&& (target == m_window || ::IsChild(m_window, target));
	}

	void ApplyDpi(const unsigned int dpi) noexcept
	{
		if (m_dpi == dpi && m_font.Get() != nullptr) return;
		m_dpi = dpi;
		(void)m_font.Recreate(theme::ThemeFontKind::Chrome, m_dpi);
		const int rowHeight = ScaleDip(kRowHeightDip, m_dpi);
		m_projectsList.ApplyDpi(m_dpi, m_font.Get(), rowHeight);
		m_sessionsList.ApplyDpi(m_dpi, m_font.Get(), rowHeight);
		if (m_tooltip != nullptr) {
			(void)::SendMessageW(m_tooltip, TTM_SETMAXTIPWIDTH, 0, ScaleDip(kTooltipMaxWidthDip, m_dpi));
		}
	}

	//! One tooltip for the page; each list adds one tool whose text follows
	//! its hovered row.
	void CreateRowTooltip(HINSTANCE instance) noexcept
	{
		m_tooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
			WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
			CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
			m_window, nullptr, instance, nullptr);
	}

	[[nodiscard]] ProjectsListPaneCallbacks ProjectsListCallbacks()
	{
		ProjectsListPaneCallbacks callbacks;
		callbacks.tooltip = [this](const std::size_t row) {
			return row < m_rows.size() ? m_rows[row].tooltip : std::wstring{};
		};
		callbacks.opensOnSingleClick = [this](const std::size_t row) {
			return row < m_rows.size() && OpensOnSingleClick(m_rows[row].kind);
		};
		callbacks.clicked = [this](std::size_t) { ActivateSelection(); };
		callbacks.contextMenu = [this](const cxx::WindowMessage::Long position) { ShowProjectContextMenu(position); };
		callbacks.keyDown = [this](const cxx::WindowMessage::Word key) {
			if (key != VK_DELETE || !CanRemoveSelection()) return false;
			RemoveSelectedProject();
			return true;
		};
		// #416: only Project rows are drag sources, and the gaps lie between
		// a Project and its child rows' block.
		callbacks.canDrag = [this](const std::size_t row) {
			return m_options.moveProject && m_state == EPageState::Loaded && row < m_rows.size()
				&& m_rows[row].kind == EProjectsRowKind::Project
				&& m_rows[row].projectIndex < m_projects.size();
		};
		callbacks.dropRowAt = [this](const int firstRowTop, const int rowHeight, const int pointY)
			-> std::optional<std::size_t> {
			const auto gap = HitTestProjectDropGap(m_rows, firstRowTop, rowHeight, pointY);
			if (!gap) return std::nullopt;
			return gap->insertionRow;
		};
		callbacks.dragStarted = [this](const std::size_t row) {
			m_dragSource.reset();
			if (row < m_rows.size() && m_rows[row].projectIndex < m_projects.size()) {
				m_dragSource = m_projects[m_rows[row].projectIndex];
			}
		};
		callbacks.dragEnded = [this](const std::optional<std::size_t> insertionRow) {
			auto source = std::exchange(m_dragSource, std::nullopt);
			if (!source || !insertionRow) return;
			std::optional<ProjectEntry> before;
			if (*insertionRow < m_rows.size()) {
				const auto& target = m_rows[*insertionRow];
				if (target.kind != EProjectsRowKind::Project || target.projectIndex >= m_projects.size()) return;
				before = m_projects[target.projectIndex];
			} else if (*insertionRow != m_rows.size()) {
				return;
			}
			MoveProject(*source, before);
		};
		return callbacks;
	}

	[[nodiscard]] ProjectsListPaneCallbacks SessionsListCallbacks()
	{
		ProjectsListPaneCallbacks callbacks;
		callbacks.tooltip = [this](const std::size_t row) {
			return row < m_sessionRows.size() ? m_sessionRows[row].tooltip : std::wstring{};
		};
		// A session row starts a process, so it keeps Enter/double-click. The
		// Archived group row toggles on a single click, like the worktrees one.
		callbacks.opensOnSingleClick = [this](const std::size_t row) {
			return row < m_sessionRows.size()
				&& m_sessionRows[row].kind == EAgentSessionsRowKind::ArchivedToggle;
		};
		callbacks.clicked = [this](std::size_t) { ActivateSelectedSessionRow(); };
		callbacks.contextMenu = [this](const cxx::WindowMessage::Long position) { ShowSessionContextMenu(position); };
		return callbacks;
	}

	[[nodiscard]] bool SelectedSessionRowIsGroup() const noexcept
	{
		const auto selected = m_sessionsList.Selection();
		return selected && *selected < m_sessionRows.size()
			&& m_sessionRows[*selected].kind == EAgentSessionsRowKind::ArchivedToggle;
	}

	//! Rows a single click opens: an agent focuses its terminal and a group
	//! row toggles. A Project or worktree click would switch the workspace, so
	//! those keep Enter/double-click.
	[[nodiscard]] static constexpr bool OpensOnSingleClick(const EProjectsRowKind kind) noexcept
	{
		return kind == EProjectsRowKind::Agent || IsGroupRow(kind);
	}

	[[nodiscard]] static constexpr bool IsGroupRow(const EProjectsRowKind kind) noexcept
	{
		return kind == EProjectsRowKind::WorktreesToggle;
	}

	[[nodiscard]] bool SelectedRowIsGroup() const noexcept
	{
		const auto selected = m_projectsList.Selection();
		return selected && *selected < m_rows.size() && IsGroupRow(m_rows[*selected].kind);
	}

	[[nodiscard]] static LRESULT TopIndex(const CProjectsListPane& pane) noexcept
	{
		return pane.Handle() != nullptr ? ::SendMessageW(pane.Handle(), LB_GETTOPINDEX, 0, 0) : LB_ERR;
	}

	[[nodiscard]] bool HasSessionsView() const noexcept
	{
		return m_sessionsList.Handle() != nullptr;
	}

	//! The Projects list shows rows only once the catalog loaded; otherwise its
	//! body paints the empty or unavailable message.
	[[nodiscard]] bool ProjectsListUsable() const noexcept
	{
		return m_state == EPageState::Loaded && !(HasSessionsView() && m_projectsCollapsed);
	}

	[[nodiscard]] bool SessionsListUsable() const noexcept
	{
		return HasSessionsView() && !m_sessionsCollapsed;
	}

	//! Focuses the first list that can take input, Projects before Sessions.
	bool FocusFirstList() noexcept
	{
		const auto target = ProjectsListUsable() ? m_projectsList.Handle()
			: SessionsListUsable() ? m_sessionsList.Handle() : nullptr;
		if (target == nullptr) return false;
		(void)::SetFocus(target);
		return true;
	}

	void Show(const bool visible) noexcept
	{
		m_projectsList.SetVisible(visible && ProjectsListUsable());
		if (HasSessionsView()) m_sessionsList.SetVisible(visible && SessionsListUsable());
		if (m_window != nullptr) ::ShowWindow(m_window, visible ? SW_SHOW : SW_HIDE);
	}

	void ApplyVisibility() noexcept
	{
		Show(m_visible && m_layoutValid && m_attachedHost.has_value());
	}

	//! The two expanded bodies' combined height, and the smallest body either
	//! may be squeezed to: VS Code's 120-DIP pane minimum, or half the space
	//! when two minimums do not fit.
	[[nodiscard]] std::pair<int, int> PaneBodySpace() const noexcept
	{
		const int header = ScaleDip(viewcontainer::kViewPaneHeaderDip, m_dpi);
		const int height = std::max(0, static_cast<int>(m_contentBounds.bottom - m_contentBounds.top));
		const int body = std::max(0, height - 2 * header);
		return { body, std::min(ScaleDip(viewcontainer::kViewPaneMinimumBodyDip, m_dpi), body / 2) };
	}

	//! #411: the Projects ViewContainer's View stack. With the Sessions View it
	//! is VS Code's paneview: two 22-DIP headers, collapsible bodies, and one
	//! sash between two expanded bodies. Without it the single View's header
	//! merges into the container title, as mergeViewWithContainerWhenSingleView
	//! does, and the Projects list fills the content area.
	void LayoutPanes() noexcept
	{
		const RECT content = m_contentBounds;
		m_projectsHeader = m_sessionsHeader = m_sash = m_sessionsBody = RECT{};
		if (!HasSessionsView()) {
			m_projectsBody = content;
			m_projectsList.SetBounds(m_projectsBody);
			return;
		}
		const int header = ScaleDip(viewcontainer::kViewPaneHeaderDip, m_dpi);
		const int height = std::max(0, static_cast<int>(content.bottom - content.top));
		const auto [body, minimum] = PaneBodySpace();
		const int sessions = std::clamp(static_cast<int>(std::lround(body * m_sessionsShare)),
			minimum, body - minimum);
		const std::array<viewcontainer::ViewPaneSize, 2> sizes{ {
			{ m_projectsCollapsed, body - sessions, minimum },
			{ m_sessionsCollapsed, sessions, minimum },
		} };
		const auto stack = viewcontainer::BuildViewPaneStackLayout(sizes, height, header);
		if (!stack.Valid()) {
			m_projectsBody = RECT{};
		} else {
			// A viewport shorter than both headers clips the stack at its bottom.
			const auto band = [&content](const int top, const int bottom) {
				return RECT{ content.left, std::min(content.top + top, content.bottom),
					content.right, std::min(content.top + bottom, content.bottom) };
			};
			m_projectsHeader = band(stack.Panes()[0].Top(), stack.Panes()[0].HeaderBottom());
			m_projectsBody = band(stack.Panes()[0].HeaderBottom(), stack.Panes()[0].Bottom());
			m_sessionsHeader = band(stack.Panes()[1].Top(), stack.Panes()[1].HeaderBottom());
			m_sessionsBody = band(stack.Panes()[1].HeaderBottom(), stack.Panes()[1].Bottom());
		}
		RECT projectsList = m_projectsBody;
		if (stack.Valid() && !m_projectsCollapsed && !m_sessionsCollapsed) {
			// VS Code's 4-DIP sash straddles the boundary. The Projects list
			// stops at its top half so the page, not the list, receives the drag.
			const int sash = ScaleDip(viewcontainer::kViewPaneSashDip, m_dpi);
			m_sash = { content.left, m_sessionsHeader.top - sash / 2,
				content.right, m_sessionsHeader.top - sash / 2 + sash };
			projectsList.bottom = std::max(projectsList.top, m_sash.top);
		}
		m_projectsList.SetBounds(projectsList);
		m_sessionsList.SetBounds(m_sessionsBody);
	}

	//! A gesture inside the container owns its frame and publishes it.
	void RelayoutPanes() noexcept
	{
		LayoutPanes();
		ApplyVisibility();
		if (m_window != nullptr) {
			::RedrawWindow(m_window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
		}
	}

	[[nodiscard]] EPane HeaderAt(const POINT point) const noexcept
	{
		if (!HasSessionsView() || PointInSash(point)) return EPane::None;
		if (::PtInRect(&m_projectsHeader, point) != FALSE) return EPane::Projects;
		if (::PtInRect(&m_sessionsHeader, point) != FALSE) return EPane::Sessions;
		return EPane::None;
	}

	void TogglePane(const EPane pane) noexcept
	{
		const bool projects = pane == EPane::Projects;
		bool& collapsed = projects ? m_projectsCollapsed : m_sessionsCollapsed;
		const auto list = projects ? m_projectsList.Handle() : m_sessionsList.Handle();
		const bool hadFocus = list != nullptr && ::GetFocus() == list;
		collapsed = !collapsed;
		RelayoutPanes();
		// A collapsed body cannot keep the keyboard focus it hides.
		if (collapsed && hadFocus && !FocusFirstList() && m_window != nullptr) (void)::SetFocus(m_window);
	}

	[[nodiscard]] bool PointInSash(const POINT point) const noexcept
	{
		return m_sash.bottom > m_sash.top && ::PtInRect(&m_sash, point) != FALSE;
	}

	bool BeginSashDrag(const POINT point) noexcept
	{
		if (m_window == nullptr || !PointInSash(point)) return false;
		m_draggingSash = true;
		m_sashDragOriginY = point.y;
		m_sashDragOriginBody = static_cast<int>(m_sessionsBody.bottom - m_sessionsBody.top);
		::SetCapture(m_window);
		return true;
	}

	void UpdateSashDrag(const POINT point) noexcept
	{
		if (!m_draggingSash) return;
		// Dragging upwards grows the Sessions body, because the boundary is
		// its top edge. The delta is measured against the drag's own origin,
		// so repeated rounding cannot accumulate.
		const auto [body, minimum] = PaneBodySpace();
		if (body <= 0) return;
		const int next = std::clamp(
			m_sashDragOriginBody - (static_cast<int>(point.y) - m_sashDragOriginY),
			minimum, body - minimum);
		const double share = static_cast<double>(next) / body;
		if (share == m_sessionsShare) return;
		m_sessionsShare = share;
		RelayoutPanes();
	}

	void EndSashDrag() noexcept
	{
		if (!m_draggingSash) return;
		m_draggingSash = false;
		::ReleaseCapture();
	}

	void SetState(const EPageState state) noexcept
	{
		m_state = state;
		ApplyVisibility();
		if (m_window != nullptr) {
			::RedrawWindow(m_window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE | RDW_UPDATENOW);
			(void)::GdiFlush();
		}
	}

	void Refresh() noexcept
	{
		if (!m_created || !m_discovery) return;
		if (m_currentBranchRequest) {
			// The current rows stay on screen until the cancelled request
			// restarts, so they are reprojected against the new agent list
			// instead of indexing it with stale agentIndex values.
			ReloadAgents(true);
			RebuildProjection();
			m_restartPending = true;
			(void)m_discovery->CancelCurrent();
			ReloadSessionView(true);
			BeginSessionDiscovery();
			return;
		}
		ReloadAgents(true);
		BeginBranchRefresh();
		ReloadSessionView(true);
		BeginSessionDiscovery();
	}

	//! #408: the profile's Sessions view state, or null without one.
	[[nodiscard]] IAgentSessionViewStateService* SessionViewService() const noexcept
	{
		if (!m_options.sessionManagement.viewState) return nullptr;
		return platform::foundation::CallbackBoundary::Invoke([&]() -> IAgentSessionViewStateService* { return m_options.sessionManagement.viewState(); }, [&]() -> IAgentSessionViewStateService* { return nullptr; });
	}

	//! Copies the service's state into the page. `load` re-reads storage
	//! first, because another window of the profile may have changed it.
	void ReloadSessionView(const bool load) noexcept
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (const auto service = SessionViewService(); service != nullptr) {
				if (load) service->Load();
				m_sessionView = service->Snapshot();
			} else {
				m_sessionView = {};
			}
		})) {
			m_sessionView = {};
		}
	}

	[[nodiscard]] std::int64_t NowUnixSeconds() const noexcept
	{
		if (m_options.nowUnixSeconds) {
			std::int64_t now{};
			if (platform::foundation::CallbackBoundary::Try([&] { now = m_options.nowUnixSeconds(); })) return now;
		}
		return std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
	}

	//! Single-flight: while one discovery runs, a request only marks one rerun
	//! (and cancels the running one when the folder changed). The sessions
	//! last accepted for the same folder stay on screen while it reloads.
	void BeginSessionDiscovery() noexcept
	{
		if (!m_created || !m_options.agentSessions) return;
		std::wstring folder;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!m_options.connectedRemote || !m_options.connectedRemote()) folder = m_options.workspaceRoot();
		})) { folder.clear(); }
		if (m_sessionDiscovery.valid()) {
			m_sessionRerunPending = true;
			if (!IsSameAgentSessionFolder(folder, m_sessionDiscoveryFolder) && m_sessionStop) {
				(void)::SetEvent(m_sessionStop.get());
			}
			return;
		}
		if (folder.empty()) {
			m_sessions.clear();
			m_sessionsFolder.clear();
			m_sessionsState = EProjectSessionsState::Unavailable;
			RebuildSessions();
			return;
		}
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!IsSameAgentSessionFolder(folder, m_sessionsFolder)) {
				m_sessions.clear();
				m_sessionsFolder = folder;
			}
			m_sessionStop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if (!m_sessionStop) return;
			m_sessionDiscoveryFolder = folder;
			ProjectAgentSessionsQuery query{ .folder = folder, .displayCount = m_sessionView.displayCount };
			query.markedIdentities = m_sessionView.pinned;
			query.markedIdentities.insert(query.markedIdentities.end(),
				m_sessionView.archived.begin(), m_sessionView.archived.end());
			m_sessionDiscovery = std::async(std::launch::async, m_options.agentSessions,
				std::move(query), m_sessionStop.get());
		}) || !m_sessionDiscovery.valid()) {
			ReleaseSessionDiscovery();
			m_sessionsState = EProjectSessionsState::Unavailable;
			RebuildSessions();
			return;
		}
		if (!m_discoveryTimer.Arm(m_window, kSessionsTimer, kSessionsPollMilliseconds)) {
			// Nothing could observe the completion: cancel and fail closed.
			CancelSessionDiscovery();
			m_sessionsState = EProjectSessionsState::Unavailable;
			RebuildSessions();
			return;
		}
		m_sessionsState = EProjectSessionsState::Loading;
		RebuildSessions();
	}

	void PollSessionDiscovery() noexcept
	{
		if (!m_sessionDiscovery.valid()) {
			m_discoveryTimer.Stop();
			return;
		}
		if (m_sessionDiscovery.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
		std::optional<std::vector<AgentSessionRecord>> result;
		if (!platform::foundation::CallbackBoundary::Try([&] { result = m_sessionDiscovery.get(); })) { result.reset(); }
		const auto folder = std::move(m_sessionDiscoveryFolder);
		ReleaseSessionDiscovery();
		CaptureSessionSelection();
		if (IsSameAgentSessionFolder(folder, m_sessionsFolder)) {
			if (result) {
				m_sessions = std::move(*result);
				m_sessionsState = EProjectSessionsState::Ready;
			} else {
				// Cancelled or failed: keep the last accepted list, if any.
				m_sessionsState = m_sessions.empty()
					? EProjectSessionsState::Unavailable : EProjectSessionsState::Ready;
			}
		}
		RebuildSessions();
		if (m_sessionRerunPending) {
			m_sessionRerunPending = false;
			BeginSessionDiscovery();
		} else {
			UpdateSessionCatchUp();
		}
	}

	//! #410: arms one catch-up rerun while a present agent still has no
	//! session of its own. Single-flight: it waits for a running discovery,
	//! whose completion calls this again.
	void UpdateSessionCatchUp() noexcept
	{
		if (!m_active || m_window == nullptr || m_sessionDiscovery.valid()
			|| m_catchUpTimer.Matches(kSessionsCatchUpTimer)) return;
		std::size_t waiting = 0;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::vector<ProjectAgentSighting> sightings;
			sightings.reserve(m_agents.size());
			for (const auto& agent : m_agents) {
				const auto found = m_agentFirstSeen.find(agent.identity);
				if (found != m_agentFirstSeen.end()) sightings.push_back({ agent.name, found->second });
			}
			waiting = CountAgentsAwaitingSessionHistory(sightings, m_sessions);
		})) {
			waiting = 0;
		}
		if (waiting == 0 || m_sessionCatchUpAttempts >= kSessionsCatchUpMaximumAttempts) return;
		const auto doublings = static_cast<unsigned int>(std::min<std::size_t>(m_sessionCatchUpAttempts, 4));
		const UINT delay = std::min(kSessionsCatchUpMaximumDelayMilliseconds,
			kSessionsCatchUpFirstDelayMilliseconds << doublings);
		(void)m_catchUpTimer.Arm(m_window, kSessionsCatchUpTimer, delay);
	}

	void OnSessionCatchUpTimer() noexcept
	{
		// A stray tick after cancellation is not an attempt.
		if (!m_catchUpTimer.Matches(kSessionsCatchUpTimer)) return;
		m_catchUpTimer.Stop();
		if (!m_active) return;
		++m_sessionCatchUpAttempts;
		BeginSessionDiscovery();
	}

	//! Closes the finished job's handles; the future must be ready or empty.
	void ReleaseSessionDiscovery() noexcept
	{
		m_discoveryTimer.Stop();
		m_sessionDiscovery = {};
		m_sessionStop.reset(nullptr);
		m_sessionDiscoveryFolder.clear();
	}

	//! Signals the in-flight job and waits for it. The provider contract bounds
	//! that wait: it returns once `stop` is set.
	void CancelSessionDiscovery() noexcept
	{
		m_sessionRerunPending = false;
		if (m_sessionDiscovery.valid()) {
			if (m_sessionStop) (void)::SetEvent(m_sessionStop.get());
			(void)platform::foundation::CallbackBoundary::Try([&] { m_sessionDiscovery.wait(); });
		}
		ReleaseSessionDiscovery();
	}

	//! Replaces m_agents. Callers that keep the current selection capture it
	//! before this call, while the rows still index the old list; callers then
	//! reproject so no row keeps a stale agentIndex.
	void ReloadAgents(const bool refresh) noexcept
	{
		m_agents.clear();
		if (m_options.agents) {
			if (!platform::foundation::CallbackBoundary::Try([&] { m_agents = m_options.agents(refresh); })) { m_agents.clear(); }
		}
		// #410: remember when each agent row first appeared; a session counts
		// as that agent's once its activity is at least that recent.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			// Carry only current identities across a refresh. Reuse existing
			// map nodes so duplicate rows cannot reset a first-seen timestamp.
			const auto now = NowUnixSeconds();
			decltype(m_agentFirstSeen) current;
			for (const auto& agent : m_agents) {
				auto previous = m_agentFirstSeen.extract(agent.identity);
				if (previous.empty()) current.try_emplace(agent.identity, now);
				else current.insert(std::move(previous));
			}
			m_agentFirstSeen.swap(current);
		})) {
			m_agentFirstSeen.clear();
		}
	}

	void ResetBranchRefresh() noexcept
	{
		m_refreshTimer.Stop();
		m_branchQueue.clear();
		m_currentBranchRequest.reset();
		m_refresh = {};
		m_restartPending = false;
		m_projectBranchKeys.clear();
		m_branchCache.clear();
		m_worktrees.reset();
		m_currentProjectIndex.reset();
		m_currentWorkspaceRoot.clear();
		m_connectedRemote.reset();
	}

	void UnavailableProjects() noexcept
	{
		ResetBranchRefresh();
		m_projects.clear();
		m_rows.clear();
		m_selectedIndex.reset();
		RebuildList();
		SetState(EPageState::Unavailable);
	}

	void BeginBranchRefresh() noexcept
	{
		ResetBranchRefresh();
		if (!platform::foundation::CallbackBoundary::Try([&] {
			auto projects = m_options.projects();
			if (!projects) {
				UnavailableProjects();
				return;
			}
			m_projects = std::move(*projects);
			m_workspace = m_options.workspace();
			if (m_options.connectedRemote) m_connectedRemote = m_options.connectedRemote();
			if (!m_connectedRemote) m_currentWorkspaceRoot = m_options.workspaceRoot();
			if (m_projects.empty()) {
				RebuildProjection();
				SetState(EPageState::Empty);
				return;
			}
			SetState(EPageState::Loaded);

			m_currentProjectIndex = CurrentProjectIndex(m_projects, m_workspace, m_connectedRemote);
			std::vector<ProjectBranchDiscoveryTarget> targets;
			targets.reserve(m_projects.size());
			m_projectBranchKeys.reserve(m_projects.size());
			for (std::size_t index = 0; index < m_projects.size(); ++index) {
				const auto identity = ProjectComparisonKey(m_projects[index]);
				m_projectBranchKeys.push_back(identity);
				std::optional<std::vector<std::wstring>> roots;
				// This provider resolves Windows paths and may inspect a
				// workspace file. Listing a remote Project must not probe it.
				if (!m_projects[index].RemoteIdentity() && m_projects[index].Uri().Scheme() != L"vscode-remote") {
					if (!platform::foundation::CallbackBoundary::Try([&] { roots = m_options.repositoryRoots(m_projects[index]); })) { roots.reset(); }
				}
				m_branchCache.try_emplace(identity, roots.has_value(), m_texts);
				targets.emplace_back(identity, roots ? std::move(*roots) : std::vector<std::wstring>{},
					m_currentProjectIndex && *m_currentProjectIndex == index);
			}
			const auto plan = PlanProjectBranchDiscovery(targets,
				kMaximumBranchRepositoriesPerProject, kMaximumBranchRequestsPerRefresh);
			for (const auto& request : plan.requests) {
				auto found = m_branchCache.find(request.Identity());
				if (found == m_branchCache.end()) continue;
				found->second.Schedule(request.RepositoryIndex());
				m_branchQueue.push_back(request);
			}
			for (std::size_t index = 0; index < m_projectBranchKeys.size(); ++index) {
				auto found = m_branchCache.find(m_projectBranchKeys[index]);
				if (found == m_branchCache.end()) continue;
				found->second.Start(plan.truncatedProjects.at(index), m_texts);
			}
			if (!m_branchQueue.empty()
				&& !m_refreshTimer.Arm(m_window, kRefreshTimer, kRefreshPollMilliseconds)) {
				m_refreshTimer.Stop();
				while (!m_branchQueue.empty()) {
					CompleteBranchRequest(m_branchQueue.front());
					m_branchQueue.pop_front();
				}
				RebuildProjection();
				InvalidateContent();
				return;
			}
			RebuildProjection();
			StartNextBranchRequest();
		})) {
			UnavailableProjects();
		}
	}

	// Admission failure, an exceptional future, invalid output and success
	// all retire exactly one request. Summary formatting cannot retire it twice.
	void CompleteBranchRequest(const ProjectBranchDiscoveryRequest& request,
		const worktree::GitWorktreeDiscoveryResult* result = nullptr) noexcept
	{
		const auto found = m_branchCache.find(request.Identity());
		if (found == m_branchCache.end()) return;
		ProjectBranchCacheEntry::Projection projected;
		if (result && result->Succeeded()) {
			(void)platform::foundation::CallbackBoundary::Try([&] {
				projected = std::make_shared<const agent::AgentWorkspacesProjectionResult>(
					agent::ProjectAgentWorkspaces(result->Records(), request.RepositoryRoot(), m_selectedWorktreeIdentity));
			});
		}
		if (!found->second.Complete(request.RepositoryIndex(), projected, m_texts)) return;
		// An intervening catalog move changes positions, never the owner of this response.
		if (m_currentProjectIndex && *m_currentProjectIndex < m_projectBranchKeys.size()
			&& m_projectBranchKeys[*m_currentProjectIndex] == request.Identity() && !m_currentWorkspaceRoot.empty()
			&& _wcsicmp(m_currentWorkspaceRoot.c_str(), request.RepositoryRoot().c_str()) == 0) {
			m_worktrees = std::move(projected);
		}
	}

	void StartNextBranchRequest() noexcept
	{
		while (!m_branchQueue.empty()) {
			auto request = std::move(m_branchQueue.front());
			m_branchQueue.pop_front();
			worktree::GitWorktreeRefresh refresh;
			const bool admitted = platform::foundation::CallbackBoundary::Try([&] {
				refresh = m_discovery->Refresh(request.RepositoryRoot());
			});
			if (!admitted || !refresh.Accepted()) {
				CompleteBranchRequest(request);
				continue;
			}
			m_currentBranchRequest = std::move(request);
			m_refresh = std::move(refresh);
			RebuildProjection();
			InvalidateContent();
			return;
		}
		m_currentBranchRequest.reset();
		m_refresh = {};
		m_refreshTimer.Stop();
		RebuildProjection();
		InvalidateContent();
	}

	void PollRefresh() noexcept
	{
		if (!m_refresh.Completion().valid()
			|| m_refresh.Completion().wait_for(std::chrono::milliseconds(0))
				!= std::future_status::ready) return;
		if (!m_currentBranchRequest) {
			m_refresh = {};
			return;
		}
		auto request = std::move(*m_currentBranchRequest);
		m_currentBranchRequest.reset();
		const bool superseded = m_restartPending;
		if (!superseded) {
			const auto* result = platform::foundation::CallbackBoundary::Invoke(
				[&] { return &m_refresh.Completion().get(); },
				[]() noexcept -> const worktree::GitWorktreeDiscoveryResult* { return nullptr; });
			CompleteBranchRequest(request, result);
		}
		m_refresh = {};
		if (superseded) {
			m_restartPending = false;
			BeginBranchRefresh();
			return;
		}
		RebuildProjection();
		StartNextBranchRequest();
	}

	void OnAgentsChangedMessage() noexcept
	{
		if (!m_created || !m_agentChanges || !m_agentChanges->Take()) return;
		CaptureSelection();
		const auto before = AgentIdentities();
		ReloadAgents(false);
		// Agent presence changed: reproject rows only; Git discovery state,
		// the catalog, and the workspace snapshot all stay untouched.
		RebuildProjection();
		// An agent that started or exited is the moment its session history
		// changes; a session-title change alone is not (#406). A new agent set
		// also gets a fresh catch-up schedule (#410).
		if (m_active && AgentIdentities() != before) {
			m_sessionCatchUpAttempts = 0;
			BeginSessionDiscovery();
		}
	}

	[[nodiscard]] std::vector<std::wstring> AgentIdentities() const
	{
		std::vector<std::wstring> identities;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			identities.reserve(m_agents.size());
			std::ranges::transform(m_agents, std::back_inserter(identities), &ProjectAgentEntry::identity);
			std::ranges::sort(identities);
		})) {
			identities.clear();
		}
		return identities;
	}

	//! Rebuilds the Projects View's rows. The Sessions View rebuilds on its own
	//! (RebuildSessions), so session discovery never resets this list.
	void RebuildProjection() noexcept
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::vector<ProjectBranchSummary> summaries;
			summaries.reserve(m_projectBranchKeys.size());
			for (const auto& identity : m_projectBranchKeys) {
				const auto found = m_branchCache.find(identity);
				summaries.push_back(found == m_branchCache.end()
					? SummarizeProjectBranches({}, false, false, m_texts) : found->second.Summary());
			}
			std::optional<std::size_t> preferredProject;
			if (!m_selectedProjectIdentity.empty()) {
				for (std::size_t index = 0; index < m_projects.size(); ++index) {
					if (ProjectComparisonKey(m_projects[index])
						== m_selectedProjectIdentity) {
						preferredProject = index;
						break;
					}
				}
			}
			auto projection = ProjectProjects(m_projects, m_workspace,
				m_worktrees.get(), m_worktreesExpanded,
				summaries, m_selectedKind, m_selectedWorktreeIdentity, m_texts,
				m_agents, m_selectedAgentIdentity, preferredProject, m_connectedRemote);
			m_selectedIndex = projection.selectedRowIndex;
			m_rows = std::move(projection).TakeRows();
		})) {
			m_rows.clear();
			m_selectedIndex.reset();
		}
		RebuildList();
	}

	void RebuildList() noexcept
	{
		if (m_selectedIndex && *m_selectedIndex >= m_rows.size()) m_selectedIndex.reset();
		std::vector<std::wstring> labels;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			labels.reserve(m_rows.size());
			std::ranges::transform(m_rows, std::back_inserter(labels),
				[this](const auto& row) { return ProjectsAccessibleLabel(row, m_texts); });
		})) {
			// Without the accessible labels the list cannot name its rows; show none.
			m_rows.clear();
			m_selectedIndex.reset();
			labels.clear();
		}
		m_projectsList.SetRows(labels, m_selectedIndex);
		// #416: a drag survives a rebuild until its Project leaves the catalog.
		if (m_projectsList.IsDragging() && m_dragSource
			&& std::ranges::none_of(m_projects, [this](const ProjectEntry& project) {
				if (project.RemoteIdentity() || m_dragSource->RemoteIdentity()) {
					return project.RemoteIdentity() == m_dragSource->RemoteIdentity();
				}
				return platform::uri::UriIdentityService::IsEqual(project.Uri(), m_dragSource->Uri());
			})) {
			m_projectsList.CancelDrag();
		}
	}

	//! #411: rebuilds the Sessions View's rows from the accepted sessions.
	void RebuildSessions() noexcept
	{
		if (!HasSessionsView()) return;
		std::vector<std::wstring> labels;
		std::optional<std::size_t> selected;
		std::wstring emptyMessage;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			const ProjectSessionsInput input{
				.state = m_sessionsState,
				.sessions = m_sessions,
				.nowUnixSeconds = NowUnixSeconds(),
				.preferredIdentity = m_selectedSessionIdentity,
				.view = &m_sessionView,
				.archivedExpanded = m_archivedExpanded,
			};
			auto projection = ProjectAgentSessions(input, m_texts);
			labels.reserve(projection.rows.size());
			std::ranges::transform(projection.rows, std::back_inserter(labels),
				[this](const auto& row) { return AgentSessionsAccessibleLabel(row, m_texts); });
			m_sessionRows = std::move(projection.rows);
			selected = projection.selectedRowIndex;
			emptyMessage = std::move(projection.emptyMessage);
		})) {
			m_sessionRows.clear();
			labels.clear();
			selected.reset();
			emptyMessage.clear();
		}
		m_sessionsList.SetEmptyMessage(std::move(emptyMessage));
		m_sessionsList.SetRows(labels, selected);
	}

	void CaptureSessionSelection() noexcept
	{
		const auto selected = m_sessionsList.Selection();
		if (!selected || *selected >= m_sessionRows.size()) return;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (m_sessionRows[*selected].kind == EAgentSessionsRowKind::ArchivedToggle) {
				m_selectedSessionIdentity = kArchivedAgentSessionsRowIdentity;
				return;
			}
			const auto index = m_sessionRows[*selected].sessionIndex;
			if (index >= m_sessions.size()) return;
			m_selectedSessionIdentity = AgentSessionIdentity(m_sessions[index]);
		})) {
			m_selectedSessionIdentity.clear();
		}
	}

	//! The selected Sessions row as a session; nullopt for the group row.
	[[nodiscard]] std::optional<std::size_t> SelectedSessionIndex() const noexcept
	{
		const auto selected = m_sessionsList.Selection();
		if (!selected || *selected >= m_sessionRows.size()
			|| m_sessionRows[*selected].kind != EAgentSessionsRowKind::Session) return std::nullopt;
		const auto index = m_sessionRows[*selected].sessionIndex;
		return index < m_sessions.size() ? std::optional<std::size_t>(index) : std::nullopt;
	}

	//! Enter or a single click: the Archived group toggles, a session resumes.
	void ActivateSelectedSessionRow() noexcept
	{
		if (!SelectedSessionRowIsGroup()) {
			ResumeSelectedSession();
			return;
		}
		CaptureSessionSelection();
		m_archivedExpanded = !m_archivedExpanded;
		const auto top = TopIndex(m_sessionsList);
		RebuildSessions();
		if (top != LB_ERR) (void)::SendMessageW(m_sessionsList.Handle(), LB_SETTOPINDEX, top, 0);
		m_sessionsList.UpdateScrollbar();
	}

	//! Whether the page can run `command`: its seam exists.
	[[nodiscard]] bool SessionCommandAvailable(const EAgentSessionCommand command) const noexcept
	{
		const auto& seams = m_options.sessionManagement;
		switch (command) {
		case EAgentSessionCommand::Resume: return static_cast<bool>(m_options.resumeAgentSession);
		case EAgentSessionCommand::Rename: return seams.promptTitle && seams.rename;
		case EAgentSessionCommand::Delete: return seams.confirmDelete && seams.remove;
		case EAgentSessionCommand::CopyId:
		case EAgentSessionCommand::CopyResumeCommand: return static_cast<bool>(seams.copyText);
		case EAgentSessionCommand::Pin:
		case EAgentSessionCommand::Unpin:
		case EAgentSessionCommand::Archive:
		case EAgentSessionCommand::Unarchive:
		case EAgentSessionCommand::ShowCount: return SessionViewService() != nullptr;
		}
		return false;
	}

	[[nodiscard]] static std::wstring SessionMenuLabel(const AgentSessionMenuItem& item)
	{
		const auto text = [](const UINT id) { return std::wstring(LS(id)); };
		switch (item.command) {
		case EAgentSessionCommand::Resume: return text(STR_WORKBENCH_PROJECTS_SESSION_RESUME);
		case EAgentSessionCommand::Rename: return text(STR_WORKBENCH_PROJECTS_SESSION_RENAME);
		case EAgentSessionCommand::Pin: return text(STR_WORKBENCH_PROJECTS_SESSION_PIN);
		case EAgentSessionCommand::Unpin: return text(STR_WORKBENCH_PROJECTS_SESSION_UNPIN);
		case EAgentSessionCommand::Archive: return text(STR_WORKBENCH_PROJECTS_SESSION_ARCHIVE);
		case EAgentSessionCommand::Unarchive: return text(STR_WORKBENCH_PROJECTS_SESSION_UNARCHIVE);
		case EAgentSessionCommand::CopyId: return text(STR_WORKBENCH_PROJECTS_SESSION_COPY_ID);
		case EAgentSessionCommand::CopyResumeCommand:
			return text(STR_WORKBENCH_PROJECTS_SESSION_COPY_RESUME_COMMAND);
		case EAgentSessionCommand::Delete: return text(STR_WORKBENCH_PROJECTS_SESSION_DELETE);
		case EAgentSessionCommand::ShowCount: {
			auto label = text(STR_WORKBENCH_PROJECTS_SESSIONS_SHOW_COUNT);
			const auto marker = label.find(L"{0}");
			if (marker != std::wstring::npos) label.replace(marker, 3, std::to_wstring(item.displayCount));
			return label;
		}
		}
		return {};
	}

	//! #408: a right click selects the row under it and opens that row's
	//! menu; Shift+F10 (position -1) opens the focused row's. Off a session
	//! row, the menu holds the display counts only.
	void ShowSessionContextMenu(const cxx::WindowMessage::Long position) noexcept
	{
		const auto list = m_sessionsList.Handle();
		if (list == nullptr) return;
		POINT popup{};
		if (position == cxx::WindowMessage::ToLong(-1)) {
			RECT bounds{};
			const auto selected = m_sessionsList.Selection();
			if (selected && ::SendMessageW(list, LB_GETITEMRECT, *selected,
				cxx::WindowMessage::ToLong(&bounds)) != LB_ERR) {
				popup = { bounds.left + ScaleDip(kRowInsetDip, m_dpi), bounds.bottom };
			}
			if (::ClientToScreen(list, &popup) == FALSE) return;
		} else {
			popup = {
				static_cast<int>(static_cast<short>(LOWORD(position))),
				static_cast<int>(static_cast<short>(HIWORD(position))),
			};
			POINT client = popup;
			if (::ScreenToClient(list, &client) == FALSE) return;
			const DWORD hit = static_cast<DWORD>(::SendMessageW(list,
				LB_ITEMFROMPOINT, 0, MAKELPARAM(client.x, client.y)));
			if (HIWORD(hit) == 0 && LOWORD(hit) < m_sessionRows.size()) {
				(void)::SendMessageW(list, LB_SETCURSEL, LOWORD(hit), 0);
			} else {
				(void)::SendMessageW(list, LB_SETCURSEL, cxx::WindowMessage::ToWord(-1), 0);
			}
		}
		CaptureSessionSelection();

		// The menu acts on the session it was opened for, even when the list
		// is rebuilt while the menu is up.
		std::optional<AgentSessionRecord> target;
		std::wstring targetFolder;
		std::vector<AgentSessionMenuItem> items;
		std::vector<AgentSessionMenuItem> offered;	//! the entries the menu shows, in order
		HMENU menu = nullptr;
		bool menuReady = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (const auto index = SelectedSessionIndex()) {
				target = m_sessions[*index];
				targetFolder = m_sessionsFolder;
				const auto identity = AgentSessionIdentity(*target);
				items = BuildAgentSessionMenu(target->provider, IsAgentSessionPinned(m_sessionView, identity),
					IsAgentSessionArchived(m_sessionView, identity), m_sessionView.displayCount);
			} else {
				items = BuildAgentSessionsGroupMenu(m_sessionView.displayCount);
			}
			menu = ::CreatePopupMenu();
			if (menu == nullptr) return;
			bool separator = false;
			bool any = false;
			offered.reserve(items.size());
			for (std::size_t index = 0; index < items.size(); ++index) {
				separator = separator || items[index].separatorBefore;
				if (!SessionCommandAvailable(items[index].command)) continue;
				if (separator && any) (void)::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
				separator = false;
				const auto label = SessionMenuLabel(items[index]);
				UINT flags = MF_STRING;
				if (items[index].checked) flags |= MF_CHECKED;
				if (::AppendMenuW(menu, flags, kSessionMenuFirstId + static_cast<UINT>(index),
					label.c_str()) == FALSE) {
					::DestroyMenu(menu);
					return;
				}
				offered.push_back(items[index]);
				any = true;
			}
			if (!any) {
				::DestroyMenu(menu);
				return;
			}
			menuReady = true;
		})) {
			if (menu != nullptr) ::DestroyMenu(menu);
			return;
		}
		if (!menuReady) return;
		if (const auto& choose = m_options.sessionManagement.chooseMenuItem) {
			::DestroyMenu(menu);
			std::optional<std::size_t> chosen;
			if (!platform::foundation::CallbackBoundary::Try([&] { chosen = choose(offered); })) { chosen.reset(); }
			if (chosen && *chosen < offered.size()) RunSessionCommand(offered[*chosen], target, targetFolder);
			return;
		}
		const UINT command = ::TrackPopupMenuEx(menu,
			TPM_RETURNCMD | TPM_RIGHTBUTTON, popup.x, popup.y, list, nullptr);
		::DestroyMenu(menu);
		if (command < kSessionMenuFirstId || command - kSessionMenuFirstId >= items.size()) return;
		RunSessionCommand(items[command - kSessionMenuFirstId], target, targetFolder);
	}

	//! Applies one view-state change and reprojects. A changed display count
	//! or mark set also changes what discovery must find.
	void UpdateSessionView(const std::function<bool(AgentSessionViewState&)>& change) noexcept
	{
		bool changed = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			const auto service = SessionViewService();
			changed = service != nullptr && service->Update(change);
		})) {
			changed = false;
		}
		if (!changed) {
			(void)::MessageBeep(MB_ICONWARNING);
			return;
		}
		ReloadSessionView(false);
		const auto top = TopIndex(m_sessionsList);
		RebuildSessions();
		if (top != LB_ERR) (void)::SendMessageW(m_sessionsList.Handle(), LB_SETTOPINDEX, top, 0);
		m_sessionsList.UpdateScrollbar();
		BeginSessionDiscovery();
	}

	void RunSessionCommand(const AgentSessionMenuItem& item,
		const std::optional<AgentSessionRecord>& target, const std::wstring& folder) noexcept
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (item.command == EAgentSessionCommand::ShowCount) {
				UpdateSessionView([count = item.displayCount](AgentSessionViewState& state) {
					return SetAgentSessionDisplayCount(state, count);
				});
				return;
			}
			if (!target) return;
			const auto identity = AgentSessionIdentity(*target);
			const auto& seams = m_options.sessionManagement;
			switch (item.command) {
			case EAgentSessionCommand::Resume:
				if (!m_options.resumeAgentSession || m_options.resumeAgentSession(*target, folder)
					== EProjectsActivationStatus::Failed) (void)::MessageBeep(MB_ICONWARNING);
				return;
			case EAgentSessionCommand::Pin:
				UpdateSessionView([&](AgentSessionViewState& state) { return PinAgentSession(state, identity); });
				return;
			case EAgentSessionCommand::Unpin:
				UpdateSessionView([&](AgentSessionViewState& state) { return UnpinAgentSession(state, identity); });
				return;
			case EAgentSessionCommand::Archive:
				UpdateSessionView([&](AgentSessionViewState& state) { return ArchiveAgentSession(state, identity); });
				return;
			case EAgentSessionCommand::Unarchive:
				UpdateSessionView([&](AgentSessionViewState& state) { return UnarchiveAgentSession(state, identity); });
				return;
			case EAgentSessionCommand::CopyId:
				if (!seams.copyText(target->id)) (void)::MessageBeep(MB_ICONWARNING);
				return;
			case EAgentSessionCommand::CopyResumeCommand: {
				const auto command = BuildAgentSessionResumeCommand(target->provider, target->id);
				if (!command || !seams.copyText(*command)) (void)::MessageBeep(MB_ICONWARNING);
				return;
			}
			case EAgentSessionCommand::Rename: {
				if (m_sessionOperation.valid()) {
					(void)::MessageBeep(MB_ICONWARNING);
					return;
				}
				const auto entered = seams.promptTitle(*target);
				if (!entered) return;
				const auto title = PrepareAgentSessionRenameTitle(*entered);
				if (!title) {
					ReportSessionFailure(EAgentSessionCommand::Rename, EAgentSessionOperationStatus::Failed);
					return;
				}
				BeginSessionOperation(EAgentSessionCommand::Rename, identity,
					[rename = seams.rename, session = *target, folder, title = *title](
						const HANDLE stop) { return rename(session, folder, title, stop); });
				return;
			}
			case EAgentSessionCommand::Delete:
				if (m_sessionOperation.valid()) {
					(void)::MessageBeep(MB_ICONWARNING);
					return;
				}
				if (!seams.confirmDelete(*target, DeletesAgentSessionPermanently(target->provider))) return;
				BeginSessionOperation(EAgentSessionCommand::Delete, identity,
					[remove = seams.remove, session = *target, folder](
						const HANDLE stop) { return remove(session, folder, stop); });
				return;
			case EAgentSessionCommand::ShowCount:
				return;
			}
		})) {
			// A failed prompt or confirmation has not launched a worker.
			if (item.command == EAgentSessionCommand::Rename || item.command == EAgentSessionCommand::Delete) {
				ReportSessionFailure(item.command, EAgentSessionOperationStatus::Failed);
			} else {
				(void)::MessageBeep(MB_ICONWARNING);
			}
		}
	}

	void ReportSessionFailure(const EAgentSessionCommand command,
		const EAgentSessionOperationStatus status) noexcept
	{
		if (m_options.sessionManagement.reportFailure && platform::foundation::CallbackBoundary::Try([&] {
			m_options.sessionManagement.reportFailure(command, status);
		})) return;
		(void)::MessageBeep(MB_ICONWARNING);
	}

	//! Single-flight: one rename or delete at a time, on a worker thread. The
	//! timer observes its end; Cleanup signals `stop` and waits for it.
	void BeginSessionOperation(const EAgentSessionCommand command, std::wstring identity,
		std::function<EAgentSessionOperationStatus(HANDLE)> work) noexcept
	{
		// A modal prompt can pump another command or close the page.
		if (m_sessionOperation.valid() || m_window == nullptr || m_closeInvoked) {
			ReportSessionFailure(command, EAgentSessionOperationStatus::Failed);
			return;
		}
		if (!platform::foundation::CallbackBoundary::Try([&] {
			m_sessionOperationStop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if (!m_sessionOperationStop) return;
			m_sessionOperationCommand = command;
			m_sessionOperationIdentity = std::move(identity);
			// The future preserves both a returned status and a worker exception.
			m_sessionOperation = std::async(std::launch::async, std::move(work), m_sessionOperationStop.get());
		}) || !m_sessionOperation.valid()) {
			ReleaseSessionOperation();
			ReportSessionFailure(command, EAgentSessionOperationStatus::Failed);
			return;
		}
		if (!m_operationTimer.Arm(m_window, kSessionOperationTimer, kSessionOperationPollMilliseconds)) {
			// Nothing could observe the end: wait for it here instead.
			FinishSessionOperation();
		}
	}

	void PollSessionOperation() noexcept
	{
		if (!m_sessionOperation.valid()) {
			m_operationTimer.Stop();
			return;
		}
		if (m_sessionOperation.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
		FinishSessionOperation();
	}

	void FinishSessionOperation(const bool closing = false) noexcept
	{
		const auto status = platform::foundation::CallbackBoundary::Invoke(
			[&] { return m_sessionOperation.get(); },
			[]() noexcept { return EAgentSessionOperationStatus::Failed; });
		const auto command = m_sessionOperationCommand;
		const auto identity = std::move(m_sessionOperationIdentity);
		ReleaseSessionOperation();
		// NotFound: the session is already gone, so its row is stale either way.
		if (status == EAgentSessionOperationStatus::Succeeded
			|| status == EAgentSessionOperationStatus::NotFound) {
			if (command == EAgentSessionCommand::Delete) {
				// A deleted session keeps no pin or archive mark.
				(void)platform::foundation::CallbackBoundary::Try([&] {
					if (const auto service = SessionViewService(); service != nullptr) {
						(void)service->Update([&identity](AgentSessionViewState& state) {
							return ForgetAgentSession(state, identity);
						});
					}
				});
				if (!closing) ReloadSessionView(false);
			}
			// A completed mutation still owns its result during close, but
			// cannot start a new read after discovery has been cancelled.
			if (!closing) BeginSessionDiscovery();
		}
		if (status != EAgentSessionOperationStatus::Succeeded
			&& status != EAgentSessionOperationStatus::Cancelled) {
			ReportSessionFailure(command, status);
		}
	}

	//! Closes the finished operation's handles; the future is ready or empty.
	void ReleaseSessionOperation() noexcept
	{
		m_operationTimer.Stop();
		m_sessionOperation = {};
		m_sessionOperationStop.reset(nullptr);
		m_sessionOperationIdentity.clear();
	}

	void CancelSessionOperation() noexcept
	{
		if (m_sessionOperation.valid()) {
			if (m_sessionOperationStop) (void)::SetEvent(m_sessionOperationStop.get());
			FinishSessionOperation(true);
		} else {
			ReleaseSessionOperation();
		}
	}

	// Copy any state borrowed by a host callback before it can pump messages
	// and rebuild the corresponding list. Failure has one visible UI outcome.
	template<class Activate>
	static void RequestActivation(Activate activate) noexcept
	{
		const auto status = platform::foundation::CallbackBoundary::Invoke(
			activate, []() noexcept { return EProjectsActivationStatus::Failed; });
		if (status == EProjectsActivationStatus::Failed) (void)::MessageBeep(MB_ICONWARNING);
	}

	void ResumeSelectedSession() noexcept
	{
		CaptureSessionSelection();
		const auto selected = m_sessionsList.Selection();
		if (!selected || *selected >= m_sessionRows.size()
			|| m_sessionRows[*selected].kind != EAgentSessionsRowKind::Session) return;
		const auto index = m_sessionRows[*selected].sessionIndex;
		RequestActivation([&] {
			if (index >= m_sessions.size() || !m_options.resumeAgentSession) return EProjectsActivationStatus::Failed;
			const auto session = m_sessions[index];
			const auto folder = m_sessionsFolder;
			return m_options.resumeAgentSession(session, folder);
		});
	}

	void CaptureSelection() noexcept
	{
		const auto selected = m_projectsList.Selection();
		if (!selected || *selected >= m_rows.size()) return;
		m_selectedIndex = *selected;
		const auto& row = m_rows[*m_selectedIndex];
		m_selectedKind = row.kind;
		m_selectedProjectIdentity.clear();
		m_selectedWorktreeIdentity.clear();
		m_selectedAgentIdentity.clear();
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (row.kind == EProjectsRowKind::Project && row.projectIndex < m_projects.size()) {
				m_selectedProjectIdentity = ProjectComparisonKey(m_projects[row.projectIndex]);
			}
			if (row.worktreeIndex && m_worktrees && *row.worktreeIndex < m_worktrees->Rows().size()) {
				m_selectedWorktreeIdentity = m_worktrees->Rows()[*row.worktreeIndex].identity;
			}
			if (row.kind == EProjectsRowKind::Agent && row.agentIndex && *row.agentIndex < m_agents.size()) {
				m_selectedAgentIdentity = m_agents[*row.agentIndex].identity;
			}
		})) {
			m_selectedProjectIdentity.clear();
			m_selectedWorktreeIdentity.clear();
			m_selectedAgentIdentity.clear();
		}
	}

	void SetSelectedToggle(const bool expanded) noexcept
	{
		CaptureSelection();
		if (!m_selectedIndex || *m_selectedIndex >= m_rows.size()) return;
		const auto kind = m_rows[*m_selectedIndex].kind;
		if (kind != EProjectsRowKind::WorktreesToggle || m_worktreesExpanded == expanded) return;
		m_worktreesExpanded = expanded;
		m_selectedKind = kind;
		RebuildProjection();
	}

	void ActivateSelection() noexcept
	{
		CaptureSelection();
		if (!m_selectedIndex || *m_selectedIndex >= m_rows.size()) return;
		const auto& row = m_rows[*m_selectedIndex];
		if (row.kind == EProjectsRowKind::WorktreesToggle) {
			m_worktreesExpanded = !m_worktreesExpanded;
			m_selectedKind = EProjectsRowKind::WorktreesToggle;
			RebuildProjection();
			return;
		}
		if (!row.enabled) { (void)::MessageBeep(MB_ICONWARNING); return; }
		RequestActivation([&] {
			if (row.kind == EProjectsRowKind::Project && row.projectIndex < m_projects.size()) {
				const auto project = m_projects[row.projectIndex];
				return m_options.activateProject(project, row.currentProject);
			}
			if (row.kind == EProjectsRowKind::Agent && row.agentIndex
				&& *row.agentIndex < m_agents.size() && m_options.activateAgent) {
				return m_options.activateAgent(m_agents[*row.agentIndex].terminalId);
			}
			if (row.worktreeIndex && m_worktrees && *row.worktreeIndex < m_worktrees->Rows().size()) {
				const auto& worktree = m_worktrees->Rows()[*row.worktreeIndex];
				const auto path = worktree.path;
				return m_options.activateWorktree(path, worktree.windowState == agent::EAgentWorktreeWindowState::ThisWindow);
			}
			return EProjectsActivationStatus::Failed;
		});
	}

	[[nodiscard]] bool CanRemoveSelection() const noexcept
	{
		const auto selected = m_projectsList.Selection();
		if (!selected || *selected >= m_rows.size()) return false;
		const auto& row = m_rows[*selected];
		return row.kind == EProjectsRowKind::Project && row.projectIndex < m_projects.size();
	}

	void RemoveSelectedProject() noexcept
	{
		CaptureSelection();
		if (!CanRemoveSelection() || !m_selectedIndex) return;
		const auto status = platform::foundation::CallbackBoundary::Invoke([&] {
			const auto project = m_projects[m_rows[*m_selectedIndex].projectIndex];
			return m_options.removeProject(project);
		}, []() noexcept { return EProjectsRemovalStatus::Failed; });
		if (status != EProjectsRemovalStatus::Removed) {
			(void)::MessageBeep(MB_ICONWARNING);
			return;
		}
		m_selectedIndex.reset();
		m_selectedKind.reset();
		m_selectedWorktreeIdentity.clear();
		m_selectedAgentIdentity.clear();
		m_selectedProjectIdentity.clear();
		Refresh();
	}

	//! #416 Phase 2: the selected row is a Project and the catalog can move it.
	[[nodiscard]] bool CanMoveSelection() const noexcept
	{
		return m_options.moveProject && m_state == EPageState::Loaded && CanRemoveSelection();
	}

	//! Moves the selected Project one place up (-1) or down (+1). The first
	//! Project cannot move up and the last cannot move down; both do nothing.
	void MoveSelectedProject(const int direction) noexcept
	{
		CaptureSelection();
		if (!CanMoveSelection() || !m_selectedIndex) return;
		const auto index = m_rows[*m_selectedIndex].projectIndex;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::optional<ProjectEntry> before;
			if (direction < 0) {
				if (index == 0) return;
				before = m_projects[index - 1U];
			} else {
				if (index + 1U >= m_projects.size()) return;
				if (index + 2U < m_projects.size()) before = m_projects[index + 2U];
			}
			MoveProject(m_projects[index], before);
		})) {
			(void)::MessageBeep(MB_ICONWARNING);
		}
	}

	//! #416: one reorder through the catalog. A move that changes nothing does
	//! not reach the catalog; a failed one beeps and leaves the list as it was.
	void MoveProject(const ProjectEntry& project, const std::optional<ProjectEntry>& before) noexcept
	{
		if (!m_options.moveProject) return;
		bool moved = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (MoveProjectEntry(m_projects, project, before).status != EProjectMoveStatus::Moved) return;
			// The host can reload the catalog during the call. Keep the source
			// and its selection identity independent of that vector.
			const auto source = project;
			auto identity = ProjectComparisonKey(source);
			if (m_options.moveProject(source, before) != EProjectsMoveStatus::Moved) {
				(void)::MessageBeep(MB_ICONWARNING);
				return;
			}
			m_selectedProjectIdentity = std::move(identity);
			moved = true;
		})) {
			(void)::MessageBeep(MB_ICONWARNING);
			return;
		}
		if (!moved) return;
		m_selectedKind = EProjectsRowKind::Project;
		m_selectedWorktreeIdentity.clear();
		m_selectedAgentIdentity.clear();
		const auto top = TopIndex(m_projectsList);
		ApplyCatalogOrder();
		if (top != LB_ERR && m_projectsList.Handle() != nullptr) {
			(void)::SendMessageW(m_projectsList.Handle(), LB_SETTOPINDEX, top, 0);
			m_projectsList.UpdateScrollbar();
		}
	}

	//! #416: re-reads the catalog after a reorder. When it holds the same
	//! Projects, only their order changed: the branch cache is keyed by
	//! identity. Reproject rows without restarting discovery or rewriting
	//! active requests. Anything else refreshes.
	void ApplyCatalogOrder() noexcept
	{
		bool applied = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			auto projects = m_options.projects();
			if (!projects || projects->size() != m_projects.size()
				|| m_projectBranchKeys.size() != m_projects.size()) {
				Refresh();
				return;
			}
			std::vector<std::wstring> keys;
			keys.reserve(projects->size());
			std::ranges::transform(*projects, std::back_inserter(keys), ProjectComparisonKey);
			auto sortedNew = keys;
			auto sortedOld = m_projectBranchKeys;
			std::ranges::sort(sortedNew);
			std::ranges::sort(sortedOld);
			if (sortedNew != sortedOld) {
				Refresh();
				return;
			}
			m_projects = std::move(*projects);
			m_projectBranchKeys = std::move(keys);
			m_currentProjectIndex = CurrentProjectIndex(m_projects, m_workspace, m_connectedRemote);
			applied = true;
		})) {
			Refresh();
			return;
		}
		if (!applied) return;
		RebuildProjection();
	}

	void ShowProjectContextMenu(const cxx::WindowMessage::Long position) noexcept
	{
		const auto list = m_projectsList.Handle();
		if (list == nullptr || m_state != EPageState::Loaded) return;
		POINT popup{};
		if (position == cxx::WindowMessage::ToLong(-1)) {
			CaptureSelection();
			if (!CanRemoveSelection() || !m_selectedIndex) return;
			RECT rowBounds{};
			if (cxx::WindowMessage::Send(list, LB_GETITEMRECT, *m_selectedIndex, &rowBounds) == LB_ERR) return;
			popup = { rowBounds.left + ScaleDip(kRowInsetDip, m_dpi), rowBounds.bottom };
			if (::ClientToScreen(list, &popup) == FALSE) return;
		} else {
			popup = {
				static_cast<int>(static_cast<short>(LOWORD(position))),
				static_cast<int>(static_cast<short>(HIWORD(position))),
			};
			POINT client = popup;
			if (::ScreenToClient(list, &client) == FALSE) return;
			const DWORD hit = static_cast<DWORD>(::SendMessageW(list,
				LB_ITEMFROMPOINT, 0, MAKELPARAM(client.x, client.y)));
			if (HIWORD(hit) != 0 || LOWORD(hit) >= m_rows.size()) return;
			(void)::SendMessageW(list, LB_SETCURSEL, LOWORD(hit), 0);
			CaptureSelection();
			if (!CanRemoveSelection()) return;
		}

		const HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return;
		constexpr UINT kOpenProjectInNewWindowMenuId = 0x5102;
		if (::AppendMenuW(menu, MF_STRING, kOpenProjectInNewWindowMenuId,
			LS(STR_WORKBENCH_PROJECTS_OPEN_NEW_WINDOW)) == FALSE) {
			::DestroyMenu(menu);
			return;
		}
		if (m_options.moveProject && m_selectedIndex && *m_selectedIndex < m_rows.size()) {
			// #416 Phase 2. The boundary entry stays visible but disabled.
			const auto index = m_rows[*m_selectedIndex].projectIndex;
			std::wstring up;
			std::wstring down;
			if (!platform::foundation::CallbackBoundary::Try([&] {
				up = std::wstring(LS(STR_WORKBENCH_PROJECTS_MOVE_UP)) + L"\tAlt+Up";
				down = std::wstring(LS(STR_WORKBENCH_PROJECTS_MOVE_DOWN)) + L"\tAlt+Down";
			})) {
				::DestroyMenu(menu);
				return;
			}
			if (::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) == FALSE
				|| ::AppendMenuW(menu, MF_STRING | (index == 0 ? MF_GRAYED : 0U),
					kMoveProjectUpMenuId, up.c_str()) == FALSE
				|| ::AppendMenuW(menu, MF_STRING | (index + 1U >= m_projects.size() ? MF_GRAYED : 0U),
					kMoveProjectDownMenuId, down.c_str()) == FALSE
				|| ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) == FALSE) {
				::DestroyMenu(menu);
				return;
			}
		}
		if (::AppendMenuW(menu, MF_STRING, kRemoveProjectMenuId,
			LS(STR_WORKBENCH_PROJECTS_REMOVE)) == FALSE) {
			::DestroyMenu(menu);
			return;
		}
		const UINT command = ::TrackPopupMenuEx(menu,
			TPM_RETURNCMD | TPM_RIGHTBUTTON, popup.x, popup.y, list, nullptr);
		::DestroyMenu(menu);
		if (command == kOpenProjectInNewWindowMenuId) {
			if (!m_selectedIndex || *m_selectedIndex >= m_rows.size()) return;
			const auto& row = m_rows[*m_selectedIndex];
			if (row.kind != EProjectsRowKind::Project || row.projectIndex >= m_projects.size()
				|| !m_options.activateProjectInNewWindow) return;
			RequestActivation([&] {
				const auto project = m_projects[row.projectIndex];
				return m_options.activateProjectInNewWindow(project);
			});
		} else if (command == kMoveProjectUpMenuId) {
			MoveSelectedProject(-1);
		} else if (command == kMoveProjectDownMenuId) {
			MoveSelectedProject(1);
		} else if (command == kRemoveProjectMenuId) RemoveSelectedProject();
	}

	void InvalidateContent() noexcept
	{
		m_projectsList.Invalidate();
		m_sessionsList.Invalidate();
		if (m_window != nullptr) ::InvalidateRect(m_window, &m_contentBounds, FALSE);
	}

	void Paint() noexcept
	{
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(m_window, &paint);
		if (dc == nullptr) return;
		RECT client{};
		::GetClientRect(m_window, &client);
		::SetDCBrushColor(dc, m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
		::FillRect(dc, &client, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		const HGDIOBJ previousFont = m_font.Get() != nullptr ? ::SelectObject(dc, m_font.Get()) : nullptr;
		const int previousMode = ::SetBkMode(dc, TRANSPARENT);
		const COLORREF previousColor = ::SetTextColor(dc, m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		if (HasSessionsView()) {
			// The first header sits under the container title, which already
			// separates it; every later header draws the section line.
			viewcontainer::PaintViewPaneHeader(dc, m_projectsHeader, m_texts.catalog,
				m_projectsCollapsed, m_projectsHeader.top > m_contentBounds.top, m_dpi, m_palette);
			viewcontainer::PaintViewPaneHeader(dc, m_sessionsHeader, m_texts.sessions,
				m_sessionsCollapsed, m_sessionsHeader.top > m_contentBounds.top, m_dpi, m_palette);
		}
		if (m_state != EPageState::Loaded && !(HasSessionsView() && m_projectsCollapsed)) {
			const wchar_t* message = m_state == EPageState::Empty
				? LS(STR_WORKBENCH_PROJECTS_EMPTY)
				: LS(STR_WORKBENCH_PROJECTS_PROFILE_UNAVAILABLE);
			RECT body = m_projectsBody;
			const int inset = ScaleDip(20, m_dpi);
			body.left += inset;
			body.right -= inset;
			(void)::SetTextColor(dc, m_palette.Color(theme::ColorRole::DescriptionText).ToColorRef());
			::DrawTextW(dc, message, -1, &body,
				DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
		}
		::SetTextColor(dc, previousColor);
		::SetBkMode(dc, previousMode);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		::EndPaint(m_window, &paint);
	}

	struct RowColors final {
		COLORREF primary{};
		COLORREF secondary{};
	};

	//! Fills one owner-drawn row of either list and selects the row font.
	[[nodiscard]] RowColors BeginRow(const DRAWITEMSTRUCT& item, const bool enabled) noexcept
	{
		const bool selected = (item.itemState & ODS_SELECTED) != 0;
		::SetDCBrushColor(item.hDC, selected
			? m_palette.Color(theme::ColorRole::ListActiveSelectionBackground).ToColorRef()
			: m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
		::FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		if (m_font.Get() != nullptr) ::SelectObject(item.hDC, m_font.Get());
		(void)::SetBkMode(item.hDC, TRANSPARENT);
		const COLORREF primary = selected
			? m_palette.Color(theme::ColorRole::ListActiveSelectionForeground).ToColorRef()
			: (enabled ? m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef() : m_palette.Color(theme::ColorRole::DescriptionText).ToColorRef());
		return { primary, selected ? primary : m_palette.Color(theme::ColorRole::DescriptionText).ToColorRef() };
	}

	//! Draws the label and the right-aligned trailing text in the widths
	//! SplitProjectsRowText gives them, then the focus outline.
	void EndRow(const DRAWITEMSTRUCT& item, RECT labelRect, const std::wstring_view label,
		const std::wstring& trailing, const RowColors colors) noexcept
	{
		if (!trailing.empty()) {
			SIZE trailingSize{}, labelSize{};
			(void)::GetTextExtentPoint32W(item.hDC, trailing.c_str(),
				static_cast<int>(trailing.size()), &trailingSize);
			(void)::GetTextExtentPoint32W(item.hDC, label.data(),
				static_cast<int>(label.size()), &labelSize);
			const auto split = SplitProjectsRowText(labelRect.right - labelRect.left,
				labelSize.cx, trailingSize.cx, ScaleDip(kColumnGapDip, m_dpi));
			if (split.trailingWidth > 0) {
				RECT trailingRect = labelRect;
				trailingRect.left = trailingRect.right - split.trailingWidth;
				(void)::SetTextColor(item.hDC, colors.secondary);
				::DrawTextW(item.hDC, trailing.c_str(), static_cast<int>(trailing.size()),
					&trailingRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
			}
			labelRect.right = labelRect.left + split.labelWidth;
		}
		(void)::SetTextColor(item.hDC, colors.primary);
		::DrawTextW(item.hDC, label.data(), static_cast<int>(label.size()), &labelRect,
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
		if ((item.itemState & ODS_FOCUS) != 0) {
			::SetDCBrushColor(item.hDC, m_palette.Color(theme::ColorRole::ListFocusAndSelectionOutline).ToColorRef());
			RECT border = item.rcItem;
			::FrameRect(item.hDC, &border, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		}
	}

	[[nodiscard]] bool DrawItem(const DRAWITEMSTRUCT& item) noexcept
	{
		if (item.itemID == static_cast<UINT>(-1)
			|| item.itemID >= m_rows.size() || item.hDC == nullptr) return false;
		const auto& row = m_rows[item.itemID];
		const int savedDc = ::SaveDC(item.hDC);
		const auto colors = BeginRow(item, row.enabled);
		const COLORREF secondary = colors.secondary;

		const int inset = ScaleDip(kRowInsetDip, m_dpi);
		const int childIndent = ScaleDip(kChildIndentDip, m_dpi);
		RECT labelRect = item.rcItem;
		labelRect.left += inset;
		labelRect.right -= inset;
		std::wstring trailing;
		// Agent rows nest under the CurrentWorktree row when that row exists
		// for the same Project, otherwise under the Project row.
		const bool underWorktree = std::ranges::any_of(m_rows, [&row](const auto& candidate) {
			return candidate.kind == EProjectsRowKind::CurrentWorktree
				&& candidate.projectIndex == row.projectIndex;
		});
		const int folderChildIndent = childIndent * (underWorktree ? 2 : 1);
		if (row.kind == EProjectsRowKind::Project) {
			trailing = row.trailing;
		} else if (row.kind == EProjectsRowKind::WorktreesToggle) {
			trailing = std::to_wstring(row.hiddenWorktreeCount);
			// The chevron takes the column just before the group label.
			(void)::SetTextColor(item.hDC, secondary);
			RECT chevron = labelRect;
			chevron.right = chevron.left + childIndent;
			::DrawTextW(item.hDC, row.expanded ? L"v" : L">", -1, &chevron,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			labelRect.left += childIndent;
		} else {
			const int rowIndent = row.kind == EProjectsRowKind::Agent ? folderChildIndent : childIndent;
			labelRect.left += rowIndent;
			if (row.primaryWorktree) trailing = m_texts.primary;
			if (row.kind == EProjectsRowKind::CurrentWorktree) {
				if (!trailing.empty()) trailing += L"  ";
				trailing += m_texts.thisWindow;
			}
			const int dot = ScaleDip(6, m_dpi);
			RECT dotRect = item.rcItem;
			dotRect.left = item.rcItem.left + inset + ScaleDip(2, m_dpi)
				+ (rowIndent - childIndent);
			dotRect.right = dotRect.left + dot;
			dotRect.top += (item.rcItem.bottom - item.rcItem.top - dot) / 2;
			dotRect.bottom = dotRect.top + dot;
			if (row.kind == EProjectsRowKind::Agent) {
				// Phase A presence marker: a filled rounded square in the
				// secondary color, distinct from the worktree dot.
				::SetDCBrushColor(item.hDC, secondary);
				const int corner = ScaleDip(2, m_dpi);
				::RoundRect(item.hDC, dotRect.left, dotRect.top,
					dotRect.right, dotRect.bottom, corner, corner);
			} else {
				::SetDCBrushColor(item.hDC, row.kind == EProjectsRowKind::CurrentWorktree
					? m_palette.Color(theme::ColorRole::ActivityBarBadgeBackground).ToColorRef() : secondary);
				::Ellipse(item.hDC, dotRect.left, dotRect.top, dotRect.right, dotRect.bottom);
			}
		}
		std::wstring label = row.label;
		if (row.kind != EProjectsRowKind::Project
			&& row.kind != EProjectsRowKind::WorktreesToggle && !row.description.empty()) {
			label += L"  " + row.description;
		}
		EndRow(item, labelRect, label, trailing, colors);
		if (savedDc != 0) ::RestoreDC(item.hDC, savedDc);
		return true;
	}

	//! #411: a Sessions View row is top level. The provider name and the age
	//! stay visible in the trailing column; a long title takes the ellipsis.
	[[nodiscard]] bool DrawSessionItem(const DRAWITEMSTRUCT& item) noexcept
	{
		if (item.itemID == static_cast<UINT>(-1)
			|| item.itemID >= m_sessionRows.size() || item.hDC == nullptr) return false;
		const auto& row = m_sessionRows[item.itemID];
		const int savedDc = ::SaveDC(item.hDC);
		const auto colors = BeginRow(item, true);
		RECT labelRect = item.rcItem;
		const int inset = ScaleDip(kRowInsetDip, m_dpi);
		const int childIndent = ScaleDip(kChildIndentDip, m_dpi);
		labelRect.left += inset;
		labelRect.right -= inset;
		std::wstring trailing;
		if (row.kind == EAgentSessionsRowKind::ArchivedToggle) {
			// The same chevron column as the Projects View's group row.
			(void)::SetTextColor(item.hDC, colors.secondary);
			RECT chevron = labelRect;
			chevron.right = chevron.left + childIndent;
			::DrawTextW(item.hDC, row.expanded ? L"v" : L">", -1, &chevron,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			labelRect.left += childIndent;
			EndRow(item, labelRect, row.label, trailing, colors);
			if (savedDc != 0) ::RestoreDC(item.hDC, savedDc);
			return true;
		}
		if (row.archived) labelRect.left += childIndent;
		if (row.pinned) {
			// VS Code's `pinned` codicon at the row's trailing edge.
			const int size = ScaleDip(kSessionPinIconDip, m_dpi);
			const int top = item.rcItem.top + (item.rcItem.bottom - item.rcItem.top - size) / 2;
			const icons::IconRect box{ labelRect.right - size, top, labelRect.right, top + size };
			if (icons::PaintCodiconByName(item.hDC, box, L"pinned", colors.secondary, m_codiconFont)) {
				labelRect.right = box.left - ScaleDip(kColumnGapDip, m_dpi);
				if (m_font.Get() != nullptr) ::SelectObject(item.hDC, m_font.Get());
			}
		}
		if (!platform::foundation::CallbackBoundary::Try([&] {
			trailing = row.description;
			if (!row.trailing.empty()) trailing += L"  " + row.trailing;
		})) {
			trailing.clear();
		}
		EndRow(item, labelRect, SessionTitleForDisplay(row.label, m_sessionsFolder), trailing, colors);
		if (savedDc != 0) ::RestoreDC(item.hDC, savedDc);
		return true;
	}

	void Cleanup() noexcept
	{
		m_created = false;
		m_active = false;
		if (auto changes = std::move(m_agentChanges)) {
			changes->Retire();
			(void)platform::foundation::CallbackBoundary::Try([&] { m_options.agentsChanged({}); });
		}
		m_refreshTimer.Stop();
		m_catchUpTimer.Stop();
		CancelSessionDiscovery();
		CancelSessionOperation();
		m_codiconFont.Release();
		m_sessions.clear();
		m_agentFirstSeen.clear();
		m_sessionsFolder.clear();
		m_sessionsState = EProjectSessionsState::Unavailable;
		m_attachedHost.reset();
		m_nativeParent = 0;
		if (m_discovery) (void)m_discovery->Stop();
		m_discovery.reset();
		ResetBranchRefresh();
		m_rows.clear();
		m_projects.clear();
		m_agents.clear();
		if (m_draggingSash) EndSashDrag();
		// Each list takes its tooltip tool back while the tooltip still exists.
		m_projectsList.Destroy();
		m_sessionsList.Destroy();
		m_sessionRows.clear();
		// The tooltip is a top-level popup, owned by the frame rather than by
		// m_window, so destroying m_window would not take it along.
		if (m_tooltip != nullptr && ::IsWindow(m_tooltip)) ::DestroyWindow(m_tooltip);
		m_tooltip = nullptr;
		if (m_window != nullptr && ::IsWindow(m_window)) ::DestroyWindow(m_window);
		m_window = nullptr;
		m_parkingParent.Release();
	}

	ProjectParkingParent m_parkingParent;
	const ProjectsPageOptions m_options;
	ProjectsTexts m_texts;
	std::unique_ptr<worktree::GitWorktreeDiscoverySource> m_discovery;
	worktree::GitWorktreeRefresh m_refresh;
	std::vector<ProjectEntry> m_projects;
	config::WorkspaceContextSnapshot m_workspace;
	std::optional<remote::RemoteProjectIdentity> m_connectedRemote;
	std::shared_ptr<const agent::AgentWorkspacesProjectionResult> m_worktrees;
	std::map<std::wstring, ProjectBranchCacheEntry> m_branchCache;
	std::vector<std::wstring> m_projectBranchKeys;
	std::deque<ProjectBranchDiscoveryRequest> m_branchQueue;
	std::optional<ProjectBranchDiscoveryRequest> m_currentBranchRequest;
	std::vector<ProjectsRow> m_rows;
	std::vector<ProjectAgentEntry> m_agents;
	std::optional<std::size_t> m_selectedIndex;
	std::optional<std::size_t> m_currentProjectIndex;
	std::optional<EProjectsRowKind> m_selectedKind;
	std::wstring m_selectedWorktreeIdentity;
	std::wstring m_selectedAgentIdentity;
	//! #416: the selected Project row by comparison key, so a reorder or a
	//! rebuild keeps that Project selected rather than the first Project row.
	std::wstring m_selectedProjectIdentity;
	//! #416: the Project a drag in progress carries, by value, so a rebuild of
	//! the rows during the drag cannot change what is dropped.
	std::optional<ProjectEntry> m_dragSource;
	std::shared_ptr<AgentChangeNotifications> m_agentChanges;
	std::vector<AgentSessionRecord> m_sessions;
	std::wstring m_sessionsFolder;	//! the folder m_sessions belongs to
	EProjectSessionsState m_sessionsState{ EProjectSessionsState::Unavailable };
	std::wstring m_selectedSessionIdentity;
	//! The Sessions View's rows; each names an index into m_sessions.
	std::vector<AgentSessionsRow> m_sessionRows;
	// A worker borrows its event, so the future must be released first.
	cxx::ResourceHolder<&::CloseHandle> m_sessionStop;
	std::future<std::optional<std::vector<AgentSessionRecord>>> m_sessionDiscovery;
	std::wstring m_sessionDiscoveryFolder;
	bool m_sessionRerunPending = false;
	//! #408: the view state the rows were projected with, and the one rename
	//! or delete running in an agent's store.
	AgentSessionViewState m_sessionView;
	bool m_archivedExpanded = false;
	cxx::ResourceHolder<&::CloseHandle> m_sessionOperationStop;
	std::future<EAgentSessionOperationStatus> m_sessionOperation;
	EAgentSessionCommand m_sessionOperationCommand{ EAgentSessionCommand::Rename };
	std::wstring m_sessionOperationIdentity;
	icons::CCodiconGlyphFont m_codiconFont;
	//! #410 catch-up: when each present agent row first appeared, and the
	//! backoff state of the rerun that waits for its session.
	std::map<std::wstring, std::int64_t> m_agentFirstSeen;
	std::size_t m_sessionCatchUpAttempts{};
	sakura::win32::WindowTimer m_refreshTimer;
	sakura::win32::WindowTimer m_discoveryTimer;
	sakura::win32::WindowTimer m_catchUpTimer;
	sakura::win32::WindowTimer m_operationTimer;
	std::wstring m_currentWorkspaceRoot;
	std::optional<viewcontainer::ViewContainerPageHost> m_attachedHost;
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont m_font;
	//! #411: the Projects View's list and, with session history, the Sessions
	//! View's list. Both are children of m_window and share m_tooltip.
	CProjectsListPane m_projectsList;
	CProjectsListPane m_sessionsList;
	RECT m_contentBounds{};
	//! The View stack inside m_contentBounds, rebuilt by LayoutPanes. The
	//! headers and the sash stay empty while the container has one View.
	RECT m_projectsHeader{};
	RECT m_projectsBody{};
	RECT m_sessionsHeader{};
	RECT m_sessionsBody{};
	RECT m_sash{};
	//! Collapse state and the sash position live with the page only; VS Code
	//! keeps them in its view-state memento, which this container lacks.
	double m_sessionsShare = kDefaultSessionsShare;
	int m_sashDragOriginY{};
	int m_sashDragOriginBody{};
	EPane m_pressedHeader{ EPane::None };
	bool m_projectsCollapsed = false;
	bool m_sessionsCollapsed = false;
	bool m_draggingSash = false;
	cxx::WindowMessage::Handle m_window = nullptr;
	cxx::WindowMessage::Handle m_tooltip = nullptr;
	viewcontainer::ViewContainerNativeHandle m_nativeParent{};
	unsigned int m_dpi = 96;
	EPageState m_state{ EPageState::Empty };
	bool m_worktreesExpanded = false;
	bool m_restartPending = false;
	bool m_active = false;
	bool m_visible = false;
	bool m_layoutValid = true;
	bool m_created = false;
	bool m_closeInvoked = false;
};

} // namespace

std::wstring_view SessionTitleForDisplay(const std::wstring_view title, std::wstring_view folder) noexcept
{
	const auto folderEnd = folder.find_last_not_of(L"/\\");
	if (folderEnd == std::wstring_view::npos) return title;
	folder = folder.substr(0, folderEnd + 1);
	const auto separator = folder.find_last_of(L"/\\");
	if (separator != std::wstring_view::npos) folder.remove_prefix(separator + 1);
	if (folder.ends_with(L':') || title.size() <= folder.size() + 3 || title.front() != L'['
		|| title.substr(1, folder.size()) != folder || title[folder.size() + 1] != L']'
		|| title[folder.size() + 2] != L' ') return title;
	const auto suffix = title.substr(folder.size() + 3);
	const auto first = suffix.find_first_not_of(L" \t");
	return first == std::wstring_view::npos ? title : suffix.substr(first);
}

std::unique_ptr<viewcontainer::IViewContainerPage> CreateProjectsPage(
	cxx::WindowMessage::Handle parkingParent, const ProjectsPageOptions& options) noexcept
{
	// Creation and callback registration share one owner. A registration
	// failure unwinds the page before the factory reports refusal.
	using Page = std::unique_ptr<viewcontainer::IViewContainerPage>;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> Page {
		auto page = std::make_unique<CProjectsPage>(parkingParent, options);
		if (!page->Create()) return {};
		return page;
	}, []() noexcept { return Page{}; });
}

} // namespace workbench::projects
