/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "theme/CThemeService.h"
#include "workbench/explorer/CExplorerTool.h"
#include "workbench/extensions/CExtensionsWorkbenchTool.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/outline/COutlineWorkbenchTool.h"
#include "workbench/scm/CScmWorkbenchTool.h"
#include "workbench/search/CSearchWorkbenchTool.h"
#include "workbench/rendering/FrameSurfaceCommitState.h"
#include "workbench/viewcontainer/ViewContainerPagePool.h"
#include "workbench/viewcontainer/IViewContainerPageProjection.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class CDlgFuncList;
namespace debug::window { class DebugWorkbenchTool; }

namespace workbench::viewcontainer {

namespace pageIds {
inline constexpr std::string_view Explorer = layout::ids::viewContainer::Explorer;
inline constexpr std::string_view SourceControl = layout::ids::viewContainer::SourceControl;
inline constexpr std::string_view Search = layout::ids::viewContainer::Search;
inline constexpr std::string_view RunAndDebug = layout::ids::viewContainer::RunAndDebug;
inline constexpr std::string_view Extensions = layout::ids::viewContainer::Extensions;
} // namespace pageIds

//! Independently testable production router for contributed native products.
//! It borrows the retained pool, validates every contribution before publication,
//! and owns the fail-closed shutdown when a factory omits the required companion.
class ContributedViewContainerPageHost final {
public:
	explicit ContributedViewContainerPageHost(ViewContainerPagePool& pool) noexcept;
	[[nodiscard]] bool Initialize(std::span<const std::string> containerIds) noexcept;
	void Close() noexcept;
	[[nodiscard]] bool IsUsable() const noexcept { return m_usable; }
	void Activate(std::string_view containerId) noexcept;
	void Deactivate(std::string_view containerId) noexcept;
	[[nodiscard]] bool PreTranslate(std::string_view containerId, MSG& message) noexcept;
	void Layout(std::string_view containerId, const RECT& hostBounds,
		const RECT& contentBounds, unsigned int dpi) noexcept;
	void SetVisible(std::string_view containerId, bool visible) noexcept;
	void SetPalette(std::string_view containerId,
		const theme::ThemePalette& palette) noexcept;
	void RefreshStrings(std::string_view containerId) noexcept;
	void RefreshContent(std::string_view containerId) noexcept;

private:
	[[nodiscard]] IViewContainerPageProjection* Projection(
		std::string_view containerId) noexcept;

	ViewContainerPagePool& m_pool;
	bool m_usable = false;
};

//! Host-facing retained-page capability used by all three physical Pane Composite
//! adapters. It is additive to the frozen page/pool contracts.
class IViewContainerPageHostService {
public:
	virtual ~IViewContainerPageHostService() = default;
	[[nodiscard]] virtual bool IsUsable() const noexcept = 0;
	[[nodiscard]] virtual ViewContainerPagePoolAttachResult Attach(std::string_view containerId,
		const ViewContainerPageHost& host) noexcept = 0;
	[[nodiscard]] virtual ViewContainerPagePoolDetachResult Detach(
		std::string_view containerId) noexcept = 0;
	[[nodiscard]] virtual cxx::WindowMessage::Handle AttachedHost(std::string_view containerId) const noexcept = 0;
	[[nodiscard]] virtual bool SupportsLocation(std::string_view containerId,
		layout::EViewContainerLocation location) const noexcept = 0;
	[[nodiscard]] virtual std::vector<std::string> PageIds() const = 0;
	virtual void ActivatePage(std::string_view containerId) noexcept = 0;
	virtual void DeactivatePage(std::string_view containerId) noexcept = 0;
	[[nodiscard]] virtual bool PreTranslatePage(
		std::string_view containerId, MSG& message) noexcept = 0;
	virtual void LayoutPageProjection(std::string_view containerId,
		const RECT& hostBounds, const RECT& contentBounds, unsigned int dpi) noexcept = 0;
	virtual void SetPageVisible(std::string_view containerId, bool visible) = 0;
	virtual void NotifyPageLayout(std::string_view containerId) = 0;
};

class CViewContainerPages final : public IViewContainerPageHostService {
public:
	struct FrameSurfaceProjection final {
		FrameSurfaceProjection(const rendering::FrameSurfaceAdapterSnapshot& current,
			std::uint32_t clientWidth, std::uint32_t clientHeight) noexcept
			: surface(current), width(clientWidth), height(clientHeight) {}

		const rendering::FrameSurfaceAdapterSnapshot surface;
		const std::uint32_t width;
		const std::uint32_t height;
	};
	//! The window owns the optional debug tool and service through Close().
	//! The page controls only the tool's native child and its visibility.
	explicit CViewContainerPages(CDlgFuncList& dialog, ::debug::window::DebugWorkbenchTool* runAndDebug = nullptr);
	~CViewContainerPages();
	CViewContainerPages(const CViewContainerPages&) = delete;
	CViewContainerPages& operator=(const CViewContainerPages&) = delete;

	class PreparedContributedPages final {
	public:
		PreparedContributedPages(PreparedContributedPages&& other) noexcept;
		PreparedContributedPages& operator=(PreparedContributedPages&& other) noexcept;
		PreparedContributedPages(const PreparedContributedPages&) = delete;
		PreparedContributedPages& operator=(const PreparedContributedPages&) = delete;

		[[nodiscard]] EViewContainerPageRegistrationStatus Status() const noexcept
		{
			return m_status;
		}
		[[nodiscard]] std::size_t PreparedCount() const noexcept { return m_preparedCount; }
		[[nodiscard]] bool Succeeded() const noexcept
		{
			return m_status == EViewContainerPageRegistrationStatus::Registered
				|| m_status == EViewContainerPageRegistrationStatus::NotApplicable;
		}

	private:
		friend class CViewContainerPages;
		PreparedContributedPages(CViewContainerPages* owner, std::uint64_t baseRevision,
			bool preparedAfterCreate, EViewContainerPageRegistrationStatus status,
			std::size_t preparedCount,
			std::vector<ViewContainerPageDescriptor> pendingContributions,
			std::vector<std::string> contributedPageIds,
			std::vector<std::string> registeredPageIds,
			std::optional<ViewContainerPageRegistry::PreparedBatch> registryBatch) noexcept;

		CViewContainerPages* m_owner{};
		std::uint64_t m_baseRevision{};
		bool m_preparedAfterCreate{};
		EViewContainerPageRegistrationStatus m_status{
			EViewContainerPageRegistrationStatus::Failed };
		std::size_t m_preparedCount{};
		std::vector<ViewContainerPageDescriptor> m_pendingContributions;
		std::vector<std::string> m_contributedPageIds;
		std::vector<std::string> m_registeredPageIds;
		std::optional<ViewContainerPageRegistry::PreparedBatch> m_registryBatch;
		bool m_consumed{};
	};

	//! Prepares either the startup contribution set or a live registry append.
	//! The returned candidate owns all allocations required by Commit.
	[[nodiscard]] PreparedContributedPages PrepareContributedPages(
		std::vector<ViewContainerPageDescriptor> descriptors) noexcept;
	[[nodiscard]] bool CanCommit(const PreparedContributedPages& prepared) const noexcept;
	//! The caller retains the candidate. A failed CanCommit leaves it intact.
	//! An accepted commit marks it consumed in place, including an empty batch.
	[[nodiscard]] ViewContainerPageRegistrationResult Commit(
		PreparedContributedPages& prepared) noexcept;

	//! Adds native companion page factories through the transactional API.
	//! Removes only contributed pages; validates the entire batch before revoking.
	[[nodiscard]] bool RemoveContributedPages(std::span<const std::string> containerIds) noexcept;
	[[nodiscard]] ViewContainerPageRegistrationResult RegisterContributedPages(
		std::vector<ViewContainerPageDescriptor> descriptors) noexcept;
	[[nodiscard]] bool Create(cxx::WindowMessage::Handle owner);
	void Close();
	[[nodiscard]] bool IsUsable() const noexcept override { return m_created && !m_closed; }
	[[nodiscard]] cxx::WindowMessage::Handle ParkingParent() const noexcept { return m_owner; }

	[[nodiscard]] ViewContainerPagePoolAttachResult Attach(std::string_view containerId,
		const ViewContainerPageHost& host) noexcept override;
	[[nodiscard]] ViewContainerPagePoolDetachResult Detach(
		std::string_view containerId) noexcept override;
	[[nodiscard]] cxx::WindowMessage::Handle AttachedHost(std::string_view containerId) const noexcept override;
	[[nodiscard]] bool IsMessageTarget(std::string_view containerId, cxx::WindowMessage::Handle target) const noexcept;
	//! Routes host-independent page behavior through the retained page instance.
	//! Physical hosts keep their own chrome and only delegate page content here.
	void ActivatePage(std::string_view containerId) noexcept override;
	void DeactivatePage(std::string_view containerId) noexcept override;
	[[nodiscard]] bool PreTranslatePage(std::string_view containerId, MSG& message) noexcept override;
	void LayoutPageProjection(std::string_view containerId, const RECT& hostBounds,
		const RECT& contentBounds, unsigned int dpi) noexcept override;
	void LayoutPageContent(std::string_view containerId, const RECT& bounds,
		unsigned int dpi) noexcept;
	void LayoutPage(std::string_view containerId, const RECT& bounds,
		const RECT* excludedHostChrome = nullptr) noexcept;
	void SetPageVisible(std::string_view containerId, bool visible) override;
	//! Records the completed native layout as the newest publishable frame.
	void NotifyPageLayout(std::string_view containerId) override;
	//! Commits adapter tickets only after the enclosing GDI frame reached its
	//! flush boundary, returning the surfaces that became publishable.
	[[nodiscard]] std::vector<FrameSurfaceProjection> CommitGdiFrame();
	[[nodiscard]] std::vector<FrameSurfaceProjection> FrameSurfaceProjections() const;
	[[nodiscard]] bool Contains(std::string_view containerId) const noexcept;
	[[nodiscard]] bool SupportsLocation(std::string_view containerId,
		layout::EViewContainerLocation location) const noexcept override;
	[[nodiscard]] std::vector<std::string> PageIds() const override;
	void SetPalette(const theme::ThemePalette& palette);
	//! Refreshes localized page chrome and child projections without reloading state.
	void RefreshStrings();
	void RefreshPageContent(std::string_view containerId) noexcept;

	void SetOutlineExpanded(bool expanded) noexcept { m_outlineExpanded = expanded; }
	[[nodiscard]] bool IsOutlineExpanded() const noexcept { return m_outlineExpanded; }
	[[nodiscard]] explorer::CExplorerTool* Explorer() const noexcept;
	[[nodiscard]] outline::COutlineWorkbenchTool* Outline() const noexcept;
	[[nodiscard]] scm::CScmWorkbenchTool* SourceControl() const noexcept;
	[[nodiscard]] search::CSearchWorkbenchTool* Search() const noexcept;
	[[nodiscard]] extensions::CExtensionsWorkbenchTool* Extensions() const noexcept;
	[[nodiscard]] ::debug::window::DebugWorkbenchTool* RunAndDebug() const noexcept;
	[[nodiscard]] bool IsWebviewOnly(std::string_view) const noexcept { return false; }
	[[nodiscard]] std::wstring PageTitle(std::string_view containerId) const;

private:
	class PageAdapter;
	class Transition;
	[[nodiscard]] bool InitializePages();
	void FinishClose() noexcept;
	enum class PageKind : std::uint8_t {
		Explorer,
		SourceControl,
		Search,
		Extensions,
		RunAndDebug,
	};

	class Page final {
	public:
		Page(std::string containerId, UINT title, PageKind type)
			: id(std::move(containerId)), titleResourceId(title), kind(type) {}

		const std::string id;
		const UINT titleResourceId;
		const PageKind kind;

		[[nodiscard]] PageAdapter* Adapter() const noexcept { return m_adapter; }
		[[nodiscard]] bool Bind(PageAdapter& adapter) noexcept
		{
			if (m_adapter) return false;
			m_adapter = &adapter;
			return true;
		}
		void Unbind(const PageAdapter& adapter) noexcept
		{
			if (m_adapter == &adapter) m_adapter = nullptr;
		}

	private:
		// The pool owns the page. A failing candidate cannot unbind an older page.
		PageAdapter* m_adapter = nullptr;
	};

	[[nodiscard]] FrameSurfaceProjection ProjectFrame(const Page& page,
		rendering::FrameSurfaceAdapterSnapshot snapshot) const;
	[[nodiscard]] Page* Find(std::string_view containerId) noexcept;
	[[nodiscard]] const Page* Find(std::string_view containerId) const noexcept;
	[[nodiscard]] cxx::WindowMessage::Handle PageWindow(const Page& page) const noexcept;
	[[nodiscard]] std::unique_ptr<IViewContainerPage> CreatePage(PageKind kind) noexcept;
	[[nodiscard]] bool Bind(PageKind kind, PageAdapter& adapter) noexcept;
	void Unbind(PageKind kind, const PageAdapter& adapter) noexcept;
	void ApplySearchTexts();

	CDlgFuncList& m_dialog;
	::debug::window::DebugWorkbenchTool* const m_runAndDebug;
	ViewContainerPageRegistry m_registry;
	ViewContainerPagePool m_pool;
	ContributedViewContainerPageHost m_contributedPages;
	std::vector<Page> m_pages;
	std::vector<ViewContainerPageDescriptor> m_pendingContributions;
	std::vector<std::string> m_contributedPageIds;
	std::vector<std::string> m_registeredPageIds;
	std::uint64_t m_contributionRevision{};
	cxx::WindowMessage::Handle m_owner = nullptr;
	COLORREF m_pageBackground = RGB(0x25, 0x25, 0x26);
	bool m_outlineExpanded = true;
	bool m_created = false;
	bool m_closed = false;
	const Transition* m_transition = nullptr;
};

} // namespace workbench::viewcontainer
