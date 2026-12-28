/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "debug/runtime/LocalDebugService.h"
#include "debug/presentation/DebugWorkbenchTool.h"
#include "env/ShareDataTestSuite.hpp"
#include "outline/CDlgFuncList.h"
#include "workbench/viewcontainer/CViewContainerHost.h"
#include "workbench/viewcontainer/CViewContainerPages.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace workbench::viewcontainer {
namespace {

class ContributedPageTransaction : public testing::Test, public env::ShareDataTestSuite {
protected:
	static void SetUpTestSuite() { SetUpShareData(); }
	static void TearDownTestSuite() { TearDownShareData(); }
};

[[nodiscard]] ViewContainerPageDescriptor Descriptor(std::string id,
	ViewContainerPageFactory factory = [] { return std::unique_ptr<IViewContainerPage>{}; })
{
	return { std::move(id), { layout::EViewContainerLocation::Sidebar }, std::move(factory) };
}

// Simulate a native registration whose captured state runs owner code on copy.
class FactoryWithCopyHook final {
public:
	explicit FactoryWithCopyHook(std::function<void()>& hook) : m_hook(hook) {}
	FactoryWithCopyHook(const FactoryWithCopyHook& other) : m_hook(other.m_hook)
	{
		if (auto run = std::exchange(m_hook, {})) run();
	}
	FactoryWithCopyHook(FactoryWithCopyHook&&) noexcept = default;
	std::unique_ptr<IViewContainerPage> operator()() const { return {}; }

private:
	std::function<void()>& m_hook;
};

TEST_F(ContributedPageTransaction, FailedFactoryCopyCannotReenterAndInvalidateTheSourceCatalog)
{
	std::function<void()> hook;
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	const auto first = Descriptor("sample.first", FactoryWithCopyHook(hook));
	using Status = EViewContainerPageRegistrationStatus;
	ASSERT_EQ(Status::Registered, pages.RegisterContributedPages({ first }).status);
	auto pending = pages.PrepareContributedPages({ Descriptor("sample.pending") });
	ASSERT_TRUE(pages.CanCommit(pending));
	const std::array<std::string, 1> ids{ "sample.first" };
	int calls = 0;
	hook = [&] {
		++calls;
		EXPECT_FALSE(pages.RemoveContributedPages(ids));
		EXPECT_EQ(Status::Failed, pages.RegisterContributedPages({ Descriptor("sample.nested") }).status);
		EXPECT_FALSE(pages.CanCommit(pending));
		throw 73;
	};
	auto failed = pages.PrepareContributedPages({ Descriptor("sample.outer") });
	EXPECT_EQ(Status::Failed, failed.Status());
	EXPECT_FALSE(pages.CanCommit(failed));
	EXPECT_EQ(1, calls);
	EXPECT_EQ(Status::Registered, pages.Commit(pending).status);
	EXPECT_EQ(Status::DuplicateContainerId, pages.RegisterContributedPages({ first }).status);
	EXPECT_EQ(Status::Registered, pages.RegisterContributedPages({ Descriptor("sample.nested"),
		Descriptor("sample.outer") }).status);
	EXPECT_TRUE(pages.RemoveContributedPages(ids));
}

TEST_F(ContributedPageTransaction, CloseDuringFactoryCopyRetiresPreparedAndLiveRegistrations)
{
	std::function<void()> hook;
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	const auto first = Descriptor("sample.first", FactoryWithCopyHook(hook));
	using Status = EViewContainerPageRegistrationStatus;
	ASSERT_EQ(Status::Registered, pages.RegisterContributedPages({ first }).status);
	auto pending = pages.PrepareContributedPages({ Descriptor("sample.pending") });
	ASSERT_TRUE(pages.CanCommit(pending));
	hook = [&] { pages.Close(); };
	auto interrupted = pages.PrepareContributedPages({ Descriptor("sample.other") });
	EXPECT_EQ(Status::Failed, interrupted.Status());
	EXPECT_FALSE(pages.CanCommit(pending));
	EXPECT_FALSE(pages.IsUsable());
	EXPECT_TRUE(pages.PageIds().empty());
	EXPECT_EQ(Status::Failed, pages.RegisterContributedPages({ Descriptor("sample.late") }).status);
	pages.Close();
}

TEST_F(ContributedPageTransaction, CommitsOnePreparedStartupBatch)
{
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	auto prepared = pages.PrepareContributedPages({ Descriptor("sample.first"),
		Descriptor("sample.second") });

	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered, prepared.Status());
	ASSERT_EQ(2U, prepared.PreparedCount());
	ASSERT_TRUE(pages.CanCommit(prepared));
	EXPECT_TRUE(pages.PageIds().empty());
	const auto first = pages.Commit(prepared);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered, first.status);
	EXPECT_EQ(2U, first.registeredCount);
	EXPECT_TRUE(pages.PageIds().empty());
	EXPECT_FALSE(pages.CanCommit(prepared));
	const auto replay = pages.Commit(prepared);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed, replay.status);
	EXPECT_EQ(0U, replay.registeredCount);
	EXPECT_TRUE(pages.PageIds().empty());

	auto duplicate = pages.PrepareContributedPages({ Descriptor("sample.first") });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId, duplicate.Status());
}

TEST_F(ContributedPageTransaction, RejectsStalePreparedStartupBatch)
{
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	auto stale = pages.PrepareContributedPages({ Descriptor("sample.stale") });
	auto current = pages.PrepareContributedPages({ Descriptor("sample.current") });
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		pages.Commit(current).status);

	EXPECT_FALSE(pages.CanCommit(stale));
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed,
		pages.Commit(stale).status);
	auto staleId = pages.PrepareContributedPages({ Descriptor("sample.stale") });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered, staleId.Status());
}

TEST_F(ContributedPageTransaction, KeepsRegisterApiAsTransactionalConvenience)
{
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered,
		pages.RegisterContributedPages({ Descriptor("sample.current") }).status);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId,
		pages.RegisterContributedPages({ Descriptor("sample.current") }).status);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::NotApplicable,
		pages.RegisterContributedPages({}).status);
}

TEST_F(ContributedPageTransaction, PublishesBatchIntoCreatedRegistry)
{
	const auto ownerHandle = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 320, 240, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	using WindowOwner = std::unique_ptr<std::remove_pointer_t<decltype(ownerHandle)>,
		decltype(&::DestroyWindow)>;
	WindowOwner owner(ownerHandle, &::DestroyWindow);
	ASSERT_NE(nullptr, owner.get());
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	auto startupStale = pages.PrepareContributedPages({ Descriptor("sample.stale") });
	ASSERT_TRUE(pages.Create(owner.get()));
	EXPECT_FALSE(pages.Contains(pageIds::RunAndDebug));
	EXPECT_EQ(nullptr, pages.RunAndDebug());
	EXPECT_FALSE(pages.CanCommit(startupStale));
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed,
		pages.Commit(startupStale).status);
	EXPECT_FALSE(pages.Contains("sample.stale"));
	auto prepared = pages.PrepareContributedPages({ Descriptor("sample.dynamic") });

	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered, prepared.Status());
	ASSERT_TRUE(pages.CanCommit(prepared));
	EXPECT_FALSE(pages.Contains("sample.dynamic"));
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered,
		pages.Commit(prepared).status);
	EXPECT_TRUE(pages.Contains("sample.dynamic"));
	const auto pageIds = pages.PageIds();
	EXPECT_NE(pageIds.end(), std::ranges::find(pageIds, "sample.dynamic"));
	pages.Close();
}

TEST_F(ContributedPageTransaction, RunAndDebugRetainsOneBorrowedPageAcrossBothSideBars)
{
	const auto handle = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 640, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	using WindowOwner = std::unique_ptr<std::remove_pointer_t<decltype(handle)>, decltype(&::DestroyWindow)>;
	WindowOwner owner(handle, &::DestroyWindow);
	ASSERT_NE(nullptr, owner.get());
	CDlgFuncList dialog;
	::debug::runtime::LocalDebugService service;
	::debug::window::DebugWorkbenchTool tool(service, ::debug::window::DebugSurface::RunAndDebug);
	auto pages = std::make_shared<CViewContainerPages>(dialog, &tool);
	EXPECT_EQ(nullptr, pages->RunAndDebug());
	ASSERT_TRUE(pages->Create(owner.get()));
	ASSERT_EQ(&tool, pages->RunAndDebug());
	constexpr std::string_view id = "workbench.view.debug";
	EXPECT_TRUE(pages->SupportsLocation(id, layout::EViewContainerLocation::Sidebar));
	EXPECT_TRUE(pages->SupportsLocation(id, layout::EViewContainerLocation::AuxiliaryBar));
	EXPECT_FALSE(pages->SupportsLocation(id, layout::EViewContainerLocation::Panel));
	EXPECT_FALSE(pages->Contains(layout::ids::viewContainer::DebugConsole));
	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId,
		pages->PrepareContributedPages({ Descriptor(std::string(id)) }).Status());
	const auto child = tool.GetHwnd();
	ASSERT_TRUE(::IsWindow(child));
	EXPECT_EQ(0L, ::GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE);
	CViewContainerHost primary(pages, std::string(layout::ids::part::Sidebar));
	CViewContainerHost secondary(pages, std::string(layout::ids::part::Auxiliarybar));
	ASSERT_TRUE(primary.Create(owner.get()));
	ASSERT_TRUE(secondary.Create(owner.get()));
	primary.Layout(RECT{ 0, 0, 320, 480 }, 96);
	secondary.Layout(RECT{ 320, 0, 640, 480 }, 144);
	ASSERT_EQ(EViewContainerHostPageStatus::Applied, primary.ShowPage(id));
	EXPECT_TRUE(::IsChild(primary.GetHwnd(), child));
	EXPECT_NE(0L, ::GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE);
	const auto variables = tool.GetViewHwnd(layout::ids::view::DebugVariables);
	ASSERT_TRUE(::IsChild(child, variables));
	EXPECT_TRUE(pages->IsMessageTarget(id, variables));
	RECT bounds{};
	ASSERT_TRUE(::GetClientRect(child, &bounds));
	EXPECT_EQ(320L, bounds.right);
	EXPECT_EQ(480L, bounds.bottom);
	ASSERT_EQ(EViewContainerHostPageStatus::Cleared, primary.ShowPage({}));
	EXPECT_FALSE(pages->IsMessageTarget(id, variables));
	EXPECT_EQ(0L, ::GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE);
	ASSERT_EQ(EViewContainerHostPageStatus::Applied, secondary.ShowPage(id));
	EXPECT_EQ(child, tool.GetHwnd());
	EXPECT_TRUE(::IsChild(secondary.GetHwnd(), child));
	EXPECT_EQ(variables, tool.GetViewHwnd(layout::ids::view::DebugVariables));
	pages->RefreshStrings();
	pages->RefreshPageContent(id);
	pages->Close();
	EXPECT_FALSE(::IsWindow(child));
	EXPECT_EQ(nullptr, pages->RunAndDebug());
	EXPECT_EQ(nullptr, tool.GetHwnd());
}

TEST_F(ContributedPageTransaction, OutlineRequestsRejectReentryAndKeepTheCommittedPageAfterPreviewFailure)
{
	const cxx::ResourceHolder<&::DestroyWindow> owner{ ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 640, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, owner.get());
	CDlgFuncList dialog;
	auto pages = std::make_shared<CViewContainerPages>(dialog);
	ASSERT_TRUE(pages->Create(owner.get()));
	pages->SetOutlineExpanded(false);
	enum class Action { Reject, Throw, Accept, Close };
	Action action = Action::Reject;
	int requests = 0;
	int reveals = 0;
	CViewContainerHost primary(pages, std::string(layout::ids::part::Sidebar),
		[&](bool expanded) {
			++requests;
			if (action == Action::Throw) throw Action::Throw;
			if (action == Action::Reject) return false;
			if (action == Action::Close) primary.Close();
			else if (requests < 5) EXPECT_FALSE(primary.RequestOutlineExpanded(expanded));
			return true;
		},
		[&] {
			++reveals;
			throw Action::Throw;
		});
	ASSERT_TRUE(primary.Create(owner.get()));
	primary.Layout(RECT{ 0, 0, 320, 480 }, 96);
	ASSERT_EQ(EViewContainerHostPageStatus::Applied, primary.ShowPage(pageIds::Explorer));
	EXPECT_FALSE(primary.RequestOutlineExpanded(true));
	action = Action::Throw;
	EXPECT_FALSE(primary.RequestOutlineExpanded(true));
	EXPECT_FALSE(primary.IsOutlineExpanded());
	EXPECT_EQ(0, reveals);

	action = Action::Accept;
	EXPECT_TRUE(primary.RequestOutlineExpanded(true));
	EXPECT_TRUE(primary.IsOutlineExpanded());
	EXPECT_EQ(3, requests);
	EXPECT_EQ(1, reveals);
	EXPECT_EQ(primary.GetHwnd(), pages->AttachedHost(pageIds::Explorer));
	EXPECT_EQ(EViewContainerHostPageStatus::AlreadyApplied, primary.ShowPage(primary.ActivePage()));
	EXPECT_EQ(EViewContainerHostPageStatus::UnknownContainer, primary.ShowPage("unknown.view"));
	EXPECT_EQ(pageIds::Explorer, primary.ActivePage());

	action = Action::Close;
	EXPECT_FALSE(primary.RequestOutlineExpanded(false));
	EXPECT_EQ(4, requests);
	EXPECT_TRUE(pages->IsOutlineExpanded());
	EXPECT_EQ(EViewContainerHostCloseStatus::Closed, primary.CloseStatus());
	EXPECT_TRUE(primary.ActivePage().empty());
	EXPECT_EQ(nullptr, pages->AttachedHost(pageIds::Explorer));
	EXPECT_FALSE(primary.RequestOutlineExpanded(false));
	EXPECT_EQ(4, requests);
	pages->Close();
}

TEST_F(ContributedPageTransaction, EmptyOutlinePagePaintsTheSelectedSideBarColor)
{
	const auto ownerHandle = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 320, 240, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	using WindowOwner = std::unique_ptr<std::remove_pointer_t<decltype(ownerHandle)>,
		decltype(&::DestroyWindow)>;
	WindowOwner owner(ownerHandle, &::DestroyWindow);
	ASSERT_NE(nullptr, owner.get());
	CDlgFuncList dialog;
	CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(owner.get()));

	cxx::WindowMessage::Handle explorerPage = nullptr;
	for (cxx::WindowMessage::Handle window = ::FindWindowExW(owner.get(), nullptr,
		L"SakuraEditorNext.ViewContainerPage", nullptr); window != nullptr;
		window = ::FindWindowExW(owner.get(), window,
			L"SakuraEditorNext.ViewContainerPage", nullptr)) {
		if (::FindWindowExW(window, nullptr, L"SakuraNativeExplorerTool", nullptr)) {
			explorerPage = window;
			break;
		}
	}
	ASSERT_NE(nullptr, explorerPage);
	ASSERT_EQ(owner.get(), ::GetParent(explorerPage));
	pages.LayoutPage(pageIds::Explorer, RECT{ 0, 0, 16, 16 });
	ASSERT_EQ(nullptr, ::FindWindowExW(explorerPage, nullptr, L"#32770", nullptr));

	struct PaintBuffer final {
		HDC dc{ ::CreateCompatibleDC(nullptr) };
		HBITMAP bitmap{};
		HGDIOBJ previous{};
		PaintBuffer(const PaintBuffer&) = delete;
		PaintBuffer& operator=(const PaintBuffer&) = delete;
		PaintBuffer() {
			BITMAPINFO info{};
			info.bmiHeader.biSize = sizeof(info.bmiHeader);
			info.bmiHeader.biWidth = 16;
			info.bmiHeader.biHeight = -16;
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			void* bits = nullptr;
			bitmap = ::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (dc && bitmap) previous = ::SelectObject(dc, bitmap);
		}
		~PaintBuffer() {
			if (previous && previous != HGDI_ERROR) ::SelectObject(dc, previous);
			if (bitmap) ::DeleteObject(bitmap);
			if (dc) ::DeleteDC(dc);
		}
	} buffer;
	ASSERT_NE(nullptr, buffer.dc);
	ASSERT_NE(nullptr, buffer.bitmap);
	ASSERT_NE(nullptr, buffer.previous);
	ASSERT_NE(HGDI_ERROR, buffer.previous);
	for (const theme::ThemeColor color : { theme::ThemeColor{ 0x29, 0x31, 0x34 },
		theme::ThemeColor{ 0xF8, 0xF8, 0xF8 } }) {
		theme::ThemePalette palette;
		palette = palette.WithColors({ { theme::ColorRole::SideBar, color } });
		pages.SetPalette(palette);
		ASSERT_TRUE(::PatBlt(buffer.dc, 0, 0, 16, 16, WHITENESS));
		::SendMessageW(explorerPage, WM_PRINTCLIENT,
			cxx::WindowMessage::ToWord(buffer.dc), 0);
		EXPECT_EQ(color.ToColorRef(), ::GetPixel(buffer.dc, 8, 8));
	}
	pages.Close();
}

} // namespace
} // namespace workbench::viewcontainer
