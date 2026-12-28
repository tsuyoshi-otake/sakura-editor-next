/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "MessageDeadline.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "CSelectLang.h"
#include "ScopedLanguageSelection.h"
#include "sakura_rc.h"
#include <numeric>
#include <gtest/gtest.h>
#include "workbench/tree/SenpTreeView.h"
#include "workbench/SenpDeclaredTreeViews.h"
#include "workbench/SenpExtensionActivation.h"
#include "workbench/viewcontainer/ViewContainerPagePool.h"
#include "workbench/layout/WorkbenchLayoutStateService.h"
#include "workbench/rendering/CGdiBackBuffer.h"
#include <CommCtrl.h>
#include <oleacc.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <filesystem>

namespace workbench::tree {
namespace {
using namespace viewcontainer;
using namespace layout;
using Microsoft::WRL::ComPtr;
void DispatchTreeMessages()
{
	MSG message{};
	for (int i = 0; i < 1000 && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
		::TranslateMessage(&message); ::DispatchMessageW(&message);
	}
}
class NativeTreeRuntime final : public ISenpTreeRuntime {
public:
	struct Call { senp::effect::TreeRequest request; senp::effect::OperationContext context; };
	[[nodiscard]] const std::vector<Call>& Calls() const noexcept { return m_calls; }
	[[nodiscard]] const std::vector<senp::effect::OperationContext>& Cancelled() const noexcept { return m_cancelled; }
	[[nodiscard]] const std::vector<senp::effect::CommandInvoked>& Commands() const noexcept { return m_commands; }
	bool IsCurrent() const noexcept override { return true; }
	bool CanSubmit() const noexcept override { return true; }
	SenpTreeAdmission Submit(senp::effect::TreeRequest request, SenpTreeProvider::Time) noexcept override
	{
		const auto sequence = static_cast<std::int64_t>(m_calls.size() + 1);
		senp::effect::OperationContext context{ L"s1:o" + std::to_wstring(sequence), 1, 2, 3, sequence };
		m_calls.push_back({ std::move(request), context }); return { senp::AdmissionStatus::Accepted, context };
	}
	void Cancel(const senp::effect::OperationContext& context) noexcept override { m_cancelled.push_back(context); }
	bool Execute(senp::effect::CommandInvoked command) noexcept override { m_commands.push_back(std::move(command)); return true; }
private:
	std::vector<Call> m_calls;
	std::vector<senp::effect::OperationContext> m_cancelled;
	std::vector<senp::effect::CommandInvoked> m_commands;
};
senp::effect::TreeItem NativeItem(std::wstring id, bool branch = false, bool command = false)
{
	senp::effect::TreeItem item; item.id = std::move(id); item.label = item.id; item.description = L"Description";
	item.icon = branch ? L"folder" : L"issues"; item.tooltip = L"Full tooltip for " + item.id;
	item.collapsibleState = branch ? senp::effect::CollapsibleState::Collapsed : senp::effect::CollapsibleState::Leaf;
	if (command) { item.commandId = L"test.open"; item.arguments = { item.id }; }
	return item;
}
class SenpTreeView : public testing::Test {
protected:
	HRESULT com{ ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) };
	cxx::ResourceHolder<&::DestroyWindow> window;
	cxx::WindowMessage::Handle left{}, right{}, tree{};
	std::shared_ptr<NativeTreeRuntime> runtime = std::make_shared<NativeTreeRuntime>();
	std::shared_ptr<SenpTreeProvider> provider = std::make_shared<SenpTreeProvider>(SenpTreeProviderOptions{ L"test.tree", { 1, 2, 3 }, { L"test.open" }, runtime });
	CSenpTreeView* body{};
	std::shared_ptr<CSenpViewContainers> owner;
	ViewContainerPageRegistry pages;
	std::unique_ptr<ViewContainerPagePool> pool;
	bool singleClick{ true };
	bool probeDone{};
	std::int64_t probeRevision{ 1 };
	std::vector<senp::effect::TreeItem> ProbeItems(bool changed = false)
	{
		std::vector<senp::effect::TreeItem> result{ NativeItem(L"group", true) };
		result[0].label = L"Assigned to me"; result[0].description = L"50";
		for (int i = 0; i < 50; ++i) {
			auto item = NativeItem(L"issue" + std::to_wstring(i), false, true);
			item.label = (changed ? L"Updated: " : L"") + std::wstring(i % 2 ? L"Preserve selection while a delayed tree page refreshes" : L"Native detail view with bounded loading and retry");
			item.description = L"#" + std::to_wstring(1200 + i) + L"  open"; result.push_back(std::move(item));
		}
		return result;
	}
	LRESULT NativeFingerprint()
	{
		std::uint64_t hash = 2166136261;
		const auto first = TreeView_GetFirstVisible(tree);
		for (auto item = first; item; item = TreeView_GetNextVisible(tree, item)) {
			const auto& itemText = Text(item);
			hash = std::accumulate(itemText.begin(), itemText.end(), hash,
				[](std::uint64_t current, wchar_t ch) { return (current ^ ch) * 16777619; });
			hash ^= TreeView_GetItemState(tree, item, TVIS_EXPANDED | TVIS_SELECTED) & (TVIS_EXPANDED | TVIS_SELECTED);
		}
		return static_cast<LRESULT>((hash & 0x7fffffffffffffff) | 1);
	}
	static LRESULT CALLBACK ProbeProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR data)
	{
		if (message != WM_APP + 0x296) return ::DefSubclassProc(window, message, wParam, lParam);
		auto& fixture = *reinterpret_cast<SenpTreeView*>(data);
		switch (wParam) {
		case 0: return fixture.owner->IsUsable() && fixture.body->IsUsable();
		case 1: {
			const int width = LOWORD(lParam); const unsigned int dpi = HIWORD(lParam) & 0x3ff, themeId = HIWORD(lParam) >> 10;
			if (width < 40 || width > 380 || dpi < 96 || dpi > 192 || themeId > 2) return 0;
			auto palette = theme::CThemeService::PaletteFor(themeId == 1 ? theme::ThemeMode::Light : theme::ThemeMode::Dark);
			if (themeId == 2) palette = theme::CThemeService::HighContrastPalette();
			auto* projection = fixture.Projection();
			if (!projection) {
				ADD_FAILURE() << "Tree projection was unavailable";
				return 0;
			}
			projection->SetProjectionPalette(palette);
			projection->LayoutProjection({ 0, 0, width, 620 }, { 0, 0, width, 620 }, dpi); DispatchTreeMessages(); return fixture.body->IsUsable();
		}
		case 2: {
			const auto before = fixture.runtime->Calls().size();
			TreeView_Expand(fixture.tree, TreeView_GetRoot(fixture.tree), lParam ? TVE_EXPAND : TVE_COLLAPSE); DispatchTreeMessages();
			if (fixture.runtime->Calls().size() > before) fixture.Complete({ NativeItem(L"nested1", false, true), NativeItem(L"nested2", false, true) });
			return fixture.body->IsUsable();
		}
		case 3: {
			auto item = TreeView_GetRoot(fixture.tree);
			if (lParam) for (int i = 0; i < 30 && item; ++i) item = TreeView_GetNextVisible(fixture.tree, item);
			if (!item) return 0;
			TreeView_SelectSetFirstVisible(fixture.tree, item); ::SendMessageW(fixture.tree, WM_VSCROLL, SB_ENDSCROLL, 0); DispatchTreeMessages(); return 1;
		}
		case 4: fixture.probeDone = true; return 1;
		case 5: return reinterpret_cast<LRESULT>(fixture.body->Window());
		case 7: {
			const auto snapshot = fixture.owner->Snapshot("test.tree");
			if (!snapshot) {
				ADD_FAILURE() << "Tree pane was unavailable";
				return 0;
			}
			return reinterpret_cast<LRESULT>(snapshot->header);
		}
		case 8: fixture.provider->Refresh(std::chrono::steady_clock::now()); fixture.Complete(fixture.ProbeItems(lParam != 0), L"", ++fixture.probeRevision); return fixture.body->IsUsable();
		case 9: DispatchTreeMessages(); return fixture.NativeFingerprint();
		default: return 0;
		}
	}
	void SetUp() override
	{
		ASSERT_TRUE(SUCCEEDED(com) || com == RPC_E_CHANGED_MODE);
		window = ::CreateWindowExW(0, L"STATIC", L"SENP native TreeView verification", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			100, 80, 820, 700, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, window.get());
		left = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 380, 620, window, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		right = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 400, 0, 380, 620, window, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, left);
		ASSERT_NE(nullptr, right);
	}
	IViewContainerPageProjection* Projection() { return dynamic_cast<IViewContainerPageProjection*>(pool->Acquire("test.container").page); }
	void Create(bool show = false)
	{
		std::vector<WorkbenchViewContainerDescriptor> containers{ { "test.container", "Tree",
			EViewContainerLocation::Sidebar, 0, "github", false,
			{ EViewContainerLocation::Sidebar, EViewContainerLocation::AuxiliaryBar, EViewContainerLocation::Panel } } };
		const std::array views{ WorkbenchViewDescriptor{
			"test.tree", "test.container", "Issues and pull requests", 0, true, true, "test.tree" } };
		WorkbenchContributionRegistry registry;
		ASSERT_TRUE(registry.RegisterExtensionContributions(containers, views));
		std::vector<SenpNativeViewDefinition> definitions;
		definitions.push_back({ views.front(), [this](SenpViewBodyHost host) {
			auto result = CSenpTreeView::Create({ std::move(host), provider, L"Issues and pull requests", singleClick });
			body = result.get();
			return result;
		}, { { "test.refresh", L"Refresh", L"refresh", true } } });
		SenpViewContainerOptions options{ window, { "test.extension", 1 }, std::move(containers), std::move(definitions),
			[](std::string_view) { return true; },
			[this](std::string_view, std::string_view) { provider->Refresh(std::chrono::steady_clock::now()); return true; } };
		WorkbenchLayoutStateService model(registry.Snapshot());
		owner = CSenpViewContainers::Create(std::move(options)); ASSERT_NE(nullptr, owner);
		ASSERT_TRUE(pages.RegisterBatch(owner->PageDescriptors()).Succeeded()); pool = std::make_unique<ViewContainerPagePool>(pages);
		ASSERT_TRUE(pool->Attach("test.container", { "initial", EViewContainerLocation::Sidebar, reinterpret_cast<ViewContainerNativeHandle>(left) }).Succeeded());
		auto* projection = Projection();
		ASSERT_NE(nullptr, projection);
		projection->LayoutProjection({ 0, 0, 380, 620 }, { 0, 0, 380, 620 }, 96);
		projection->ActivateProjection(); projection->SetProjectionVisible(true);
		ASSERT_EQ(ESenpViewProjectionStatus::Applied, owner->ApplyLayout(model.Snapshot()));
		ASSERT_NE(nullptr, body);
		tree = body->TreeWindow(); ASSERT_NE(nullptr, tree); DispatchTreeMessages();
		if (show) { ::ShowWindow(window, SW_SHOWNORMAL); ::ShowWindow(window, SW_SHOWNORMAL); ::SetForegroundWindow(window); DispatchTreeMessages(); }
	}
	void Complete(std::vector<senp::effect::TreeItem> items, std::wstring cursor = L"", std::int64_t revision = 1)
	{
		ASSERT_FALSE(runtime->Calls().empty()); const auto call = runtime->Calls().back();
		senp::effect::PublishTreePage page{ L"test.tree", call.request.parentId, std::move(items), std::move(cursor), revision, senp::effect::PageStatus::Complete, L"" };
		if (!page.nextCursor.empty()) page.status = senp::effect::PageStatus::Partial;
		ASSERT_EQ(TreeResult::Applied, provider->Apply(call.context, std::move(page), std::chrono::steady_clock::now())); DispatchTreeMessages();
	}
	std::wstring Text(HTREEITEM item)
	{
		wchar_t buffer[4096]{}; TVITEMW value{}; value.mask = TVIF_TEXT; value.hItem = item; value.pszText = buffer; value.cchTextMax = _countof(buffer);
		EXPECT_TRUE(TreeView_GetItem(tree, &value)); return buffer;
	}
	void Key(UINT key) { ::SendMessageW(tree, WM_KEYDOWN, key, 0); DispatchTreeMessages(); }
	void Click(HTREEITEM item, bool complete = true)
	{
		RECT rect{}; ASSERT_TRUE(TreeView_GetItemRect(tree, item, &rect, TRUE)); const auto point = MAKELPARAM(rect.left + 4, (rect.top + rect.bottom) / 2);
		// Native TreeView enters a drag-detection message loop on button down.
		// Queue the whole gesture before dispatch so its terminal is available.
		::PostMessageW(tree, WM_LBUTTONDOWN, MK_LBUTTON, point);
		if (!complete) ::PostMessageW(tree, WM_CANCELMODE, 0, 0);
		::PostMessageW(tree, WM_LBUTTONUP, 0, point);
		DispatchTreeMessages();
	}
	void TearDown() override
	{
		pool.reset(); if (owner) owner->Close(); owner.reset(); provider->Close();
		const auto previous = window.get();
		if (::IsWindow(previous)) window.reset(nullptr);
		else (void)window.release();
		DispatchTreeMessages();
		EXPECT_FALSE(::IsWindow(previous)); EXPECT_FALSE(::IsWindow(tree)); if (SUCCEEDED(com)) ::CoUninitialize();
	}
};
TEST_F(SenpTreeView, LazyNativeHierarchyKeepsLeafAndCommandSemantics)
{
	ASSERT_NO_FATAL_FAILURE(Create()); ASSERT_NE(nullptr, body);
	ASSERT_EQ(1, runtime->Calls().size()); EXPECT_EQ(L"Loading...", Text(TreeView_GetRoot(tree)));
	Complete({ NativeItem(L"folder", true), NativeItem(L"command", true, true), NativeItem(L"leaf", false, true) });
	const auto folder = TreeView_GetRoot(tree), command = TreeView_GetNextSibling(tree, folder), leaf = TreeView_GetNextSibling(tree, command);
	TreeView_SelectItem(tree, folder); Key(VK_RIGHT); ASSERT_EQ(2, runtime->Calls().size()); EXPECT_EQ(L"folder", runtime->Calls().back().request.parentId);
	EXPECT_EQ(L"Loading...", Text(TreeView_GetChild(tree, folder))); Complete({ NativeItem(L"child", false, true) });
	EXPECT_TRUE(TreeView_GetItemState(tree, folder, TVIS_EXPANDED) & TVIS_EXPANDED);
	TreeView_SelectItem(tree, leaf); EXPECT_EQ(L"leaf", provider->Model().Selection()); EXPECT_TRUE(runtime->Commands().empty());
	Key(VK_RETURN); ASSERT_EQ(1, runtime->Commands().size()); EXPECT_EQ(L"leaf", runtime->Commands().back().arguments[0]);
	Click(command); ASSERT_EQ(2, runtime->Commands().size()); EXPECT_FALSE(provider->Model().Node(L"command").value().Expanded()); EXPECT_EQ(2, runtime->Calls().size());
	Click(folder); EXPECT_FALSE(provider->Model().Node(L"folder").value().Expanded());
	const auto child = TreeView_GetChild(tree, folder);
	for (int repeat = 0; repeat < 4; ++repeat) {
		TreeView_Expand(tree, folder, TVE_EXPAND); DispatchTreeMessages(); EXPECT_TRUE(provider->Model().Node(L"folder").value().Expanded());
		EXPECT_TRUE(TreeView_GetItemState(tree, folder, TVIS_EXPANDED) & TVIS_EXPANDED);
		TreeView_Expand(tree, folder, TVE_COLLAPSE); DispatchTreeMessages(); EXPECT_FALSE(provider->Model().Node(L"folder").value().Expanded());
		EXPECT_FALSE(TreeView_GetItemState(tree, folder, TVIS_EXPANDED) & TVIS_EXPANDED); EXPECT_EQ(child, TreeView_GetChild(tree, folder));
	}
	EXPECT_EQ(2, runtime->Calls().size());
}
TEST_F(SenpTreeView, LongTitleKeepsItsPaintWidthWhenADescriptionIsPresent)
{
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_NE(nullptr, body);
	auto longTitle = NativeItem(L"long");
	longTitle.label = L"#470 " + std::wstring(84, L'W');
	longTitle.description = L"Open - @contributor";
	auto plainLong = longTitle;
	plainLong.id = L"plainLong";
	plainLong.description.clear();
	auto shortTitle = longTitle;
	shortTitle.id = L"short";
	shortTitle.label = L"#471 Fix paint";
	auto plainShort = shortTitle;
	plainShort.id = L"plainShort";
	plainShort.description.clear();
	Complete({ longTitle, plainLong, shortTitle, plainShort });

	rendering::CGdiBackBuffer buffer;
	const HDC reference = ::GetDC(nullptr);
	const bool ready = buffer.Ensure(reference, 400, 100);
	::ReleaseDC(nullptr, reference);
	ASSERT_TRUE(ready);
	for (const auto mode : { theme::ThemeMode::Dark, theme::ThemeMode::Light }) {
		auto* projection = Projection();
		ASSERT_NE(nullptr, projection);
		projection->SetProjectionPalette(theme::CThemeService::PaletteFor(mode));
		for (const int width : { 218, 280, 400 }) {
			SCOPED_TRACE(width);
			projection->LayoutProjection({ 0, 0, width, 620 }, { 0, 0, width, 620 }, 96);
			std::array<RECT, 4> bounds{};
			const auto first = TreeView_GetRoot(tree);
			EXPECT_EQ(longTitle.label + L" - " + longTitle.description, Text(first));
			auto item = first;
			for (auto& row : bounds) {
				ASSERT_NE(nullptr, item);
				ASSERT_TRUE(TreeView_GetItemRect(tree, item, &row, FALSE));
				NMTVCUSTOMDRAW draw{};
				draw.nmcd.hdr = { tree, 1, NM_CUSTOMDRAW };
				draw.nmcd.dwDrawStage = CDDS_ITEMPREPAINT;
				draw.nmcd.hdc = buffer.Dc();
				draw.nmcd.dwItemSpec = reinterpret_cast<DWORD_PTR>(item);
				ASSERT_EQ(CDRF_SKIPDEFAULT, ::SendMessageW(body->Window(), WM_NOTIFY, 1, cxx::WindowMessage::ToLong(&draw)));
				item = TreeView_GetNextSibling(tree, item);
			}
			RECT client{};
			ASSERT_TRUE(::GetClientRect(tree, &client));
			const auto differs = [&](std::size_t a, std::size_t b) {
				for (int y = 0; y < TreeView_GetItemHeight(tree); ++y) {
					for (int x = 0; x < client.right; ++x) {
						if (::GetPixel(buffer.Dc(), x, bounds[a].top + y)
							!= ::GetPixel(buffer.Dc(), x, bounds[b].top + y)) return true;
					}
				}
				return false;
			};
			EXPECT_FALSE(differs(0, 1));
			EXPECT_TRUE(differs(2, 3));
		}
	}
}

TEST_F(SenpTreeView, LocalizedHostRowsRefreshWithoutReloadingProviderState)
{
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(1, runtime->Calls().size());
	body->SetLocalizedStatusText(L"Loading translated", L"More translated", L"Retry translated",
		L"Empty translated", L"Not loaded translated", L"Unavailable translated");
	EXPECT_EQ(L"Loading translated", Text(TreeView_GetRoot(tree)));
	EXPECT_EQ(1, runtime->Calls().size());
	Complete({ NativeItem(L"branch", true) });
	const auto branch = TreeView_GetRoot(tree);
	TreeView_SelectItem(tree, branch); Key(VK_RIGHT);
	const auto loading = TreeView_GetChild(tree, branch);
	ASSERT_NE(nullptr, loading);
	body->SetLocalizedStatusText(L"Loading now", L"More now", L"Retry now",
		L"Empty now", L"Not loaded now", L"Unavailable now");
	EXPECT_EQ(L"Loading now", Text(loading));
	EXPECT_EQ(2, runtime->Calls().size());
}
TEST_F(SenpTreeView, FailedRowsLocalizeHostReasonsAndExactExecutorTokens)
{
	ASSERT_NO_FATAL_FAILURE(Create()); Complete({ NativeItem(L"root") }, L"", 5);
	const auto fail = [&](std::wstring_view message) {
		senp::effect::PublishTreePage page{ L"test.tree", L"", {}, L"", 5, senp::effect::PageStatus::Failed, std::wstring(message) };
		ASSERT_EQ(TreeResult::Applied, provider->Apply(runtime->Calls().back().context, std::move(page), std::chrono::steady_clock::now()));
		DispatchTreeMessages();
	};
	const auto retry = [&] { provider->Refresh(std::chrono::steady_clock::now()); DispatchTreeMessages(); };
	const auto text = [&] { return Text(TreeView_GetNextSibling(tree, TreeView_GetRoot(tree))); };
	// A raw executor token never reaches the row: the built-in English table
	// answers even before the owner installs a localized one.
	retry(); fail(L"tool-unavailable");
	EXPECT_EQ(L"Retry - The GitHub tool is unavailable. Check the account connection.", text());
	// An installed table replaces both reason and token text on existing rows.
	std::array<std::wstring, kTreeFailureReasonCount> reasons{};
	reasons[static_cast<std::size_t>(TreeFailureReason::StaleListing)] = L"REASON:stale";
	std::array<std::wstring, kTreeTokenTextCount> tokens{};
	tokens[static_cast<std::size_t>(TreeTokenText::ToolUnavailable)] = L"TOKEN:tool-unavailable";
	tokens[static_cast<std::size_t>(TreeTokenText::RateLimited)] = L"TOKEN:rate-limited";
	tokens[static_cast<std::size_t>(TreeTokenText::TooLarge)] = L"TOKEN:page-too-large";
	tokens[static_cast<std::size_t>(TreeTokenText::AccessDenied)] = L"TOKEN:denied";
	tokens[static_cast<std::size_t>(TreeTokenText::ControlUnavailable)] = L"TOKEN:broker-lost";
	body->SetLocalizedFailureText(reasons, tokens);
	EXPECT_EQ(L"Retry - TOKEN:tool-unavailable", text());
	for (const auto& [token, expected] : std::vector<std::pair<std::wstring_view, std::wstring>>{
		{ L"rate-limited", L"Retry - TOKEN:rate-limited" }, { L"page-too-large", L"Retry - TOKEN:page-too-large" },
		{ L"denied", L"Retry - TOKEN:denied" }, { L"the control connection was lost", L"Retry - TOKEN:broker-lost" } }) {
		retry(); fail(token);
		EXPECT_EQ(expected, text());
	}
	// Anything that is not an exact token stays the provider's own text.
	retry(); fail(L"Rate limited by proxy");
	EXPECT_EQ(L"Retry - Rate limited by proxy", text());
	// A host reason resolves through the reason table, not a stored literal.
	retry();
	senp::effect::PublishTreePage stale{ L"test.tree", L"", {}, L"", 4, senp::effect::PageStatus::Complete, L"" };
	ASSERT_EQ(TreeResult::Stale, provider->Apply(runtime->Calls().back().context, std::move(stale), std::chrono::steady_clock::now()));
	DispatchTreeMessages();
	EXPECT_EQ(L"Retry - REASON:stale", text());
}
TEST_F(SenpTreeView, PageAndRetryAreNativeActionsWithExplicitTerminals)
{
	ASSERT_NO_FATAL_FAILURE(Create()); Complete({ NativeItem(L"one") }, L"page2");
	auto more = TreeView_GetNextSibling(tree, TreeView_GetRoot(tree)); ASSERT_NE(nullptr, more); EXPECT_EQ(L"Load more...", Text(more));
	TreeView_SelectItem(tree, more); Key(VK_RETURN); ASSERT_EQ(2, runtime->Calls().size()); EXPECT_EQ(L"page2", runtime->Calls().back().request.cursor);
	ASSERT_EQ(TreeResult::Applied, provider->Failed(runtime->Calls().back().context, senp::InvocationStatus::TimedOut, std::chrono::steady_clock::now())); DispatchTreeMessages();
	auto retry = TreeView_GetNextSibling(tree, TreeView_GetRoot(tree)); ASSERT_NE(nullptr, retry); EXPECT_EQ(0, Text(retry).find(L"Retry"));
	TreeView_SelectItem(tree, retry); Key(VK_RETURN); ASSERT_EQ(3, runtime->Calls().size()); EXPECT_EQ(L"page2", runtime->Calls().back().request.cursor);
	Complete({ NativeItem(L"two") }); EXPECT_EQ(2, TreeView_GetCount(tree)); EXPECT_EQ(L"one - Description", Text(TreeView_GetRoot(tree)));
}
TEST_F(SenpTreeView, CollapseAndHideCancelSubscribersAndNeverAcceptTheirLatePage)
{
	ASSERT_NO_FATAL_FAILURE(Create()); Complete({ NativeItem(L"branch", true) }); TreeView_SelectItem(tree, TreeView_GetRoot(tree)); Key(VK_RIGHT); const auto pending = runtime->Calls().back();
	Key(VK_LEFT); EXPECT_EQ(1, runtime->Cancelled().size()); EXPECT_EQ(0, provider->Model().PendingCount());
	senp::effect::PublishTreePage late{ L"test.tree", L"branch", { NativeItem(L"late") }, L"", 1, senp::effect::PageStatus::Complete, L"" };
	EXPECT_EQ(TreeResult::Stale, provider->Apply(pending.context, late, std::chrono::steady_clock::now()));
	Key(VK_RIGHT); ASSERT_EQ(3, runtime->Calls().size()); ASSERT_TRUE(owner->SetCollapsed("test.tree", true)); DispatchTreeMessages();
	EXPECT_EQ(2, runtime->Cancelled().size()); EXPECT_FALSE(provider->IsVisible());
	ASSERT_TRUE(owner->SetCollapsed("test.tree", false)); DispatchTreeMessages(); EXPECT_EQ(4, runtime->Calls().size());
}
TEST_F(SenpTreeView, StableNativeSelectionFocusAndScrollSurviveRefreshAndContainerMove)
{
	ASSERT_NO_FATAL_FAILURE(Create());
	// Measure focus within this UI thread. Asking the foreground process to
	// yield activation makes the result depend on desktop activation messages.
	// The launcher's STARTUPINFO may override the first ShowWindow call.
	::ShowWindow(window, SW_SHOWNOACTIVATE);
	::ShowWindow(window, SW_SHOWNOACTIVATE);
	DispatchTreeMessages();
	ASSERT_TRUE(::IsWindowVisible(tree));
	std::vector<senp::effect::TreeItem> items;
	for (int i = 0; i < 70; ++i) items.push_back(NativeItem(L"item" + std::to_wstring(i), false, true));
	Complete(items); ASSERT_TRUE(body->Focus());
	auto selected = TreeView_GetRoot(tree); for (int i = 0; i < 40; ++i) selected = TreeView_GetNextSibling(tree, selected);
	TreeView_SelectItem(tree, selected); TreeView_SelectSetFirstVisible(tree, selected); DispatchTreeMessages();
	const auto anchor = TreeView_GetFirstVisible(tree); const auto originalTree = tree; const auto selectedId = provider->Model().Selection();
	provider->Refresh(std::chrono::steady_clock::now()); DispatchTreeMessages(); items[0].label = L"Updated"; Complete(items, L"", 2);
	EXPECT_EQ(selected, TreeView_GetSelection(tree)); EXPECT_EQ(anchor, TreeView_GetFirstVisible(tree)); EXPECT_EQ(selectedId, provider->Model().Selection()); EXPECT_EQ(tree, ::GetFocus());
	ASSERT_TRUE(pool->Attach("test.container", { "moved", EViewContainerLocation::AuxiliaryBar, reinterpret_cast<ViewContainerNativeHandle>(right) }).Succeeded());
	const auto checkFocus = [&](const char* stage) {
		EXPECT_EQ(tree, ::GetFocus()) << stage << " active=" << ::GetActiveWindow()
			<< " foreground=" << ::GetForegroundWindow() << " own=" << window.get();
	};
	checkFocus("attached");
	auto* projection = Projection();
	ASSERT_NE(nullptr, projection);
	projection->LayoutProjection({ 0, 0, 380, 620 }, { 0, 0, 380, 620 }, 144);
	checkFocus("laid out");
	DispatchTreeMessages();
	EXPECT_EQ(originalTree, body->TreeWindow()); EXPECT_EQ(selected, TreeView_GetSelection(tree)); checkFocus("dispatched"); EXPECT_EQ(33, TreeView_GetItemHeight(tree));
}
TEST_F(SenpTreeView, InterruptedPointerAndDoubleClickModeDoNotAccidentallyOpenOrExpand)
{
	singleClick = false;
	ASSERT_NO_FATAL_FAILURE(Create()); Complete({ NativeItem(L"branch", true), NativeItem(L"command", true, true) });
	const auto branch = TreeView_GetRoot(tree), command = TreeView_GetNextSibling(tree, branch);
	Click(command, false); EXPECT_TRUE(runtime->Commands().empty()); Click(branch); EXPECT_FALSE(provider->Model().Node(L"branch").value().Expanded()); EXPECT_EQ(1, runtime->Calls().size());
	TreeView_SelectItem(tree, branch); Key(VK_RETURN); EXPECT_TRUE(provider->Model().Node(L"branch").value().Expanded()); EXPECT_EQ(2, runtime->Calls().size());
}
TEST_F(SenpTreeView, FailedSecondBodyDoesNotRevokeTheExistingObserver)
{
	ASSERT_NO_FATAL_FAILURE(Create()); auto second = CSenpTreeView::Create({ { right, {} }, provider, L"Conflicting owner" });
	EXPECT_EQ(nullptr, second); EXPECT_FALSE(provider->Model().IsClosed()); EXPECT_TRUE(body->IsUsable());
	Complete({ NativeItem(L"still-current") }); EXPECT_EQ(L"still-current - Description", Text(TreeView_GetRoot(tree)));
	const auto oldWindow = body->Window(); body->Layout({ 0, 0, -1, 20 }, 96);
	EXPECT_FALSE(body->IsUsable()); EXPECT_FALSE(::IsWindow(oldWindow)); EXPECT_TRUE(provider->Model().IsClosed()); EXPECT_FALSE(owner->IsUsable());
}
LRESULT CALLBACK RefuseOneTreeDeletion(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
	cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR)
{
	if (message == TVM_DELETEITEM || message == WM_NCDESTROY) ::RemoveWindowSubclass(window, RefuseOneTreeDeletion, id);
	if (message == TVM_DELETEITEM) return FALSE;
	return ::DefSubclassProc(window, message, wParam, lParam);
}
TEST_F(SenpTreeView, RefusedStatusRemovalClosesAndCancelsExactlyOnce)
{
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_NO_FATAL_FAILURE(Complete({ NativeItem(L"first") }, L"page2"));
	const auto root = body->Window();
	ASSERT_EQ(2, TreeView_GetCount(tree));
	ASSERT_TRUE(::SetWindowSubclass(tree, RefuseOneTreeDeletion, 1, 0));
	ASSERT_EQ(TreeResult::Accepted, provider->LoadNext(L"", std::chrono::steady_clock::now()));
	ASSERT_EQ(2u, runtime->Calls().size());
	ASSERT_TRUE(runtime->Cancelled().empty());
	DispatchTreeMessages();
	EXPECT_FALSE(body->IsUsable());
	EXPECT_FALSE(owner->IsUsable());
	EXPECT_FALSE(::IsWindow(root));
	EXPECT_FALSE(::IsWindow(tree));
	EXPECT_TRUE(provider->Model().IsClosed());
	body->Close();
	owner->Close();
	ASSERT_EQ(1u, runtime->Cancelled().size());
	EXPECT_EQ(runtime->Calls().back().context.operationId, runtime->Cancelled().front().operationId);
}
TEST_F(SenpTreeView, NativeAccessibilityReportsRealNamesSelectionAndExpandCollapse)
{
	ASSERT_NO_FATAL_FAILURE(Create(true)); Complete({ NativeItem(L"branch", true), NativeItem(L"leaf") });
	ASSERT_TRUE(body->Focus());
	ComPtr<IAccessible> accessible; ASSERT_EQ(S_OK, ::AccessibleObjectFromWindow(tree, OBJID_CLIENT, IID_PPV_ARGS(&accessible)));
	long children{}; ASSERT_EQ(S_OK, accessible->get_accChildCount(&children)); EXPECT_GE(children, 2);
	ComPtr<IUIAutomation> automation; ASSERT_EQ(S_OK, ::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)));
	ComPtr<IUIAutomationElement> root; ASSERT_EQ(S_OK, automation->ElementFromHandle(tree, &root));
	ComPtr<IUIAutomationTreeWalker> walker; ASSERT_EQ(S_OK, automation->get_ControlViewWalker(&walker));
	ComPtr<IUIAutomationElement> row; ASSERT_EQ(S_OK, walker->GetFirstChildElement(root.Get(), &row)); ASSERT_NE(nullptr, row.Get());
	BSTR allocated{};
	const auto nameResult = row->get_CurrentName(&allocated);
	const cxx::ResourceHolder<&::SysFreeString> name(allocated);
	ASSERT_EQ(S_OK, nameResult);
	ASSERT_NE(nullptr, name.get());
	EXPECT_NE(std::wstring_view::npos, std::wstring_view(name.get(), ::SysStringLen(name)).find(L"branch"));
	ComPtr<IUIAutomationExpandCollapsePattern> expansion; ASSERT_EQ(S_OK, row->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&expansion)));
	ASSERT_EQ(S_OK, expansion->Expand()); DispatchTreeMessages(); EXPECT_TRUE(provider->Model().Node(L"branch").value().Expanded()); EXPECT_EQ(2, runtime->Calls().size());
	ExpandCollapseState state{}; ASSERT_EQ(S_OK, expansion->get_CurrentExpandCollapseState(&state)); EXPECT_EQ(ExpandCollapseState_Expanded, state);
	owner->Close(); EXPECT_TRUE(provider->Model().IsClosed()); EXPECT_FALSE(::IsWindow(tree));
}
TEST_F(SenpTreeView, DISABLED_VisualCaptureProbe)
{
	wchar_t enabled[2]{};
	if (::GetEnvironmentVariableW(L"SAKURA_SENP_VIEW_PROBE", enabled, 2) != 1 || enabled[0] != L'1') GTEST_SKIP() << "Use tools/verify-senp-view-rendering.ps1 -ProbeSet TreeViews";
	ASSERT_NO_FATAL_FAILURE(Create(true));
	ASSERT_NE(nullptr, owner);
	ASSERT_NE(nullptr, body);
	ASSERT_NO_FATAL_FAILURE(Complete(ProbeItems()));
	::tests1::MessageDeadline deadline(120000);
	ASSERT_TRUE(deadline.Valid());
	ASSERT_TRUE(::SetWindowSubclass(window, ProbeProcedure, 296, reinterpret_cast<DWORD_PTR>(this)));
	while (!probeDone && owner->IsUsable() && body->IsUsable() && deadline.Wait(50)) {
		DispatchTreeMessages();
	}
	EXPECT_TRUE(::RemoveWindowSubclass(window, ProbeProcedure, 296)); EXPECT_TRUE(probeDone); EXPECT_TRUE(owner->IsUsable()); EXPECT_TRUE(body->IsUsable());
}
class SenpDeclaredTreeViewsTest : public SenpTreeView {
protected:
	std::shared_ptr<CSenpDeclaredTreeViews> declarations;
	std::unique_ptr<ISenpViewBody> declaredBody;
	std::unique_ptr<ISenpDeclaredTreePublication> visualPublication;
	std::wstring declarationExtensionId{ L"test.extension" };
	std::int64_t visualGeneration{};
	SenpGitHubCliDiagnostic probeDiagnostic{ SenpGitHubCliDiagnostic::None };
	int activationRequests{}, retryRequests{};
	void CreateDeclaration(std::wstring extensionId = L"test.extension",
		SenpGitHubCliDiagnosticQuery githubCliDiagnostic = {})
	{
		declarationExtensionId = extensionId;
		declarations = CSenpDeclaredTreeViews::Create(std::move(extensionId),
			{ { "test.tree", "test.container", "Projects", 0, true, true, "senp.tree" } },
			[this](std::wstring_view viewId, bool retry) {
				EXPECT_EQ(L"test.tree", viewId); ++activationRequests; if (retry) ++retryRequests;
				return SenpExtensionActivationState::Preparing;
			}, std::move(githubCliDiagnostic));
		ASSERT_NE(nullptr, declarations);
		declaredBody = declarations->CreateBody(L"test.tree", { left, {}, {} });
		ASSERT_NE(nullptr, declaredBody);
		declaredBody->Layout({ 0, 0, 380, 420 }, 96);
	}
	void TearDown() override
	{
		if (visualPublication) visualPublication->Close();
		visualPublication.reset();
		if (declarations) declarations->Close();
		declaredBody.reset(); declarations.reset(); SenpTreeView::TearDown();
	}
	std::wstring Status() const
	{
		wchar_t text[512]{}; ::GetWindowTextW(::GetDlgItem(declaredBody->Window(), 1), text, _countof(text)); return text;
	}
	senp::ContributionOwnerIdentity Identity(std::int64_t generation) const
	{ return { declarationExtensionId, std::wstring(64, L'a'), generation, 2, 3 }; }
	void BindVisual()
	{
		runtime = std::make_shared<NativeTreeRuntime>();
		provider = std::make_shared<SenpTreeProvider>(SenpTreeProviderOptions{ L"test.tree", { 1, 2, 3 }, { L"test.open" }, runtime });
		auto replacement = declarations->PrepareBinding(Identity(++visualGeneration), { { L"test.tree", provider } });
		ASSERT_NE(nullptr, replacement); ASSERT_TRUE(replacement->Commit());
		if (visualPublication) visualPublication->Close();
		visualPublication = std::move(replacement);
		ASSERT_TRUE(visualPublication->Pump());
		ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Active));
		const auto root = ::FindWindowExW(declaredBody->Window(), nullptr, L"SakuraSenpTreeView", nullptr);
		tree = ::FindWindowExW(root, nullptr, WC_TREEVIEWW, nullptr);
		ASSERT_NE(nullptr, tree); Complete(ProbeItems());
	}
	void UnbindVisual(SenpExtensionActivationState state)
	{
		if (visualPublication) visualPublication->Close();
		visualPublication.reset(); ASSERT_TRUE(declarations->Pump(state)); tree = nullptr;
	}
	LRESULT DeclarationFingerprint() const
	{
		std::uint64_t hash = 2166136261;
		const auto& statusText = Status();
		hash = std::accumulate(statusText.begin(), statusText.end(), hash,
			[](std::uint64_t current, wchar_t ch) { return (current ^ ch) * 16777619; });
		hash ^= static_cast<std::uint64_t>(::IsWindowVisible(declaredBody->Window())) << 20;
		hash ^= static_cast<std::uint64_t>(::IsWindowVisible(::GetDlgItem(declaredBody->Window(), 3))) << 21;
		if (::IsWindow(tree)) hash ^= static_cast<std::uint64_t>(TreeView_GetCount(tree)) << 10;
		return static_cast<LRESULT>((hash & 0x7fffffffffffffff) | 1);
	}
	static LRESULT CALLBACK DeclarationProbe(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word w, cxx::WindowMessage::Long l, UINT_PTR, DWORD_PTR data)
	{
		if (message != WM_APP + 0x296) return ::DefSubclassProc(window, message, w, l);
		auto& self = *reinterpret_cast<SenpDeclaredTreeViewsTest*>(data);
		switch (w) {
		case 0: return self.declarations->IsUsable();
		case 1: {
			const int width = LOWORD(l); const unsigned int dpi = HIWORD(l) & 0x3ff, themeId = HIWORD(l) >> 10;
			if (width < 40 || width > 380 || dpi < 96 || dpi > 192 || themeId > 2) return 0;
			auto palette = themeId == 2 ? theme::CThemeService::HighContrastPalette()
				: theme::CThemeService::PaletteFor(themeId == 1 ? theme::ThemeMode::Light : theme::ThemeMode::Dark);
			self.UnbindVisual(SenpExtensionActivationState::Preparing);
			self.declaredBody->SetPalette(palette, EViewContainerLocation::Sidebar);
			self.declaredBody->Layout({ 0, 0, width, 620 }, dpi); DispatchTreeMessages(); return self.declarations->IsUsable();
		}
		case 2: self.UnbindVisual(l ? SenpExtensionActivationState::Failed : SenpExtensionActivationState::Preparing); DispatchTreeMessages(); return 1;
		case 3: if (l) self.BindVisual(); else self.UnbindVisual(SenpExtensionActivationState::Failed); DispatchTreeMessages(); return 1;
		case 4: self.probeDone = true; return 1;
		case 5: return reinterpret_cast<LRESULT>(self.declaredBody->Window());
		case 7: return reinterpret_cast<LRESULT>(::GetDlgItem(self.declaredBody->Window(), 2));
		case 8: self.declaredBody->SetVisible(!l); DispatchTreeMessages(); return 1;
		case 9: return self.DeclarationFingerprint();
		case 10: self.UnbindVisual(l ? SenpExtensionActivationState::Unsupported
			: SenpExtensionActivationState::Preparing); DispatchTreeMessages(); return 1;
		case 11:
		case 12:
			self.probeDiagnostic = !l ? SenpGitHubCliDiagnostic::None
				: w == 11 ? SenpGitHubCliDiagnostic::ExecutableMissing : SenpGitHubCliDiagnostic::VersionTooOld;
			self.UnbindVisual(SenpExtensionActivationState::Unsupported); DispatchTreeMessages(); return 1;
		}
		return 0;
	}
};

TEST_F(SenpDeclaredTreeViewsTest, ActivationIsPostedAndFailureRequiresExplicitRetry)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	ASSERT_NE(nullptr, declaredBody);
	EXPECT_EQ(0, activationRequests);
	declaredBody->SetVisible(true);
	EXPECT_EQ(0, activationRequests);
	DispatchTreeMessages();
	EXPECT_EQ(1, activationRequests);
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_ACTIVATING)), Status());
	for (int i = 0; i < 5; ++i) { declaredBody->SetVisible(false); declaredBody->SetVisible(true); DispatchTreeMessages(); }
	EXPECT_EQ(1, activationRequests);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	const auto retry = ::GetDlgItem(declaredBody->Window(), 2);
	EXPECT_TRUE(::GetWindowLongPtrW(retry, GWL_STYLE) & WS_VISIBLE);
	EXPECT_TRUE(::IsWindowEnabled(retry));
	::SendMessageW(retry, BM_CLICK, 0, 0); ::SendMessageW(retry, BM_CLICK, 0, 0);
	EXPECT_FALSE(::IsWindowEnabled(retry));
	DispatchTreeMessages();
	EXPECT_EQ(2, activationRequests); EXPECT_EQ(1, retryRequests);
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_ACTIVATING)), Status());
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	::SendMessageW(retry, BM_CLICK, 0, 0);
	declaredBody->SetVisible(false); DispatchTreeMessages();
	declaredBody->SetVisible(true); DispatchTreeMessages();
	EXPECT_EQ(2, activationRequests); EXPECT_TRUE(::IsWindowEnabled(retry));
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Disabled));
	EXPECT_FALSE(::GetWindowLongPtrW(retry, GWL_STYLE) & WS_VISIBLE);
	const auto retained = declaredBody->Window();
	declarations->Close(); DispatchTreeMessages();
	EXPECT_FALSE(::IsWindow(retained)); EXPECT_EQ(2, activationRequests);
	EXPECT_FALSE(declarations->Pump(SenpExtensionActivationState::Dormant));
}

TEST_F(SenpDeclaredTreeViewsTest, UnsupportedOffersKeyboardAccessibleDetailsWithoutRetry)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration(L"sakura-github-actions"));
	declaredBody->SetVisible(true);
	DispatchTreeMessages();
	const auto retry = ::GetDlgItem(declaredBody->Window(), 2);
	const auto details = ::GetDlgItem(declaredBody->Window(), 3);
	ASSERT_NE(nullptr, retry);
	ASSERT_NE(nullptr, details);
	EXPECT_FALSE(::GetWindowLongPtrW(details, GWL_STYLE) & WS_VISIBLE);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	EXPECT_FALSE(::GetWindowLongPtrW(retry, GWL_STYLE) & WS_VISIBLE);
	EXPECT_TRUE(::GetWindowLongPtrW(details, GWL_STYLE) & WS_VISIBLE);
	EXPECT_TRUE(::GetWindowLongPtrW(details, GWL_STYLE) & WS_TABSTOP);
	EXPECT_TRUE(::IsWindowEnabled(details));
	EXPECT_TRUE(declaredBody->Focus());
	EXPECT_EQ(details, ::GetFocus());
	wchar_t label[64]{};
	::GetWindowTextW(details, label, _countof(label));
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_DETAILS)), label);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	EXPECT_FALSE(::GetWindowLongPtrW(details, GWL_STYLE) & WS_VISIBLE);
	EXPECT_TRUE(::GetWindowLongPtrW(retry, GWL_STYLE) & WS_VISIBLE);
}

TEST_F(SenpDeclaredTreeViewsTest, UnsupportedDoesNotOfferGitHubGuideForOtherExtensions)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	declaredBody->SetVisible(true);
	DispatchTreeMessages();
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	EXPECT_FALSE(::GetWindowLongPtrW(::GetDlgItem(declaredBody->Window(), 3), GWL_STYLE) & WS_VISIBLE);
}

TEST_F(SenpDeclaredTreeViewsTest, ShowsTheCurrentGitHubDiagnosticAndClearsItOnRecovery)
{
	class DiagnosticSource final {
	public:
		void Publish(SenpGitHubCliDiagnostic next) noexcept { current = next; queried = false; }
		[[nodiscard]] SenpGitHubCliDiagnostic Read() noexcept { queried = true; return current; }
		[[nodiscard]] bool Queried() const noexcept { return queried; }
	private:
		SenpGitHubCliDiagnostic current{ SenpGitHubCliDiagnostic::None };
		bool queried{};
	};
	const auto diagnostic = std::make_shared<DiagnosticSource>();
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration(L"sakura-github-actions", [diagnostic] { return diagnostic->Read(); }));
	declaredBody->SetVisible(true);
	DispatchTreeMessages();
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	const auto unsupported = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_UNSUPPORTED));
	EXPECT_EQ(unsupported, Status());
	for (const auto [value, resource] : {
		std::pair{ SenpGitHubCliDiagnostic::ExecutableMissing, STR_WORKBENCH_VIEW_GITHUB_CLI_MISSING },
		std::pair{ SenpGitHubCliDiagnostic::VersionTooOld, STR_WORKBENCH_TREE_TOKEN_UNSUPPORTED_VERSION },
		std::pair{ SenpGitHubCliDiagnostic::TimedOut, STR_WORKBENCH_TREE_TOKEN_TIMED_OUT },
		std::pair{ SenpGitHubCliDiagnostic::Unavailable, STR_WORKBENCH_TREE_TOKEN_TOOL_UNAVAILABLE },
		std::pair{ SenpGitHubCliDiagnostic::Untrusted, STR_WORKBENCH_VIEW_GITHUB_CLI_UNTRUSTED },
		std::pair{ SenpGitHubCliDiagnostic::ProbeFailed, STR_WORKBENCH_VIEW_GITHUB_CLI_PROBE_FAILED },
		std::pair{ SenpGitHubCliDiagnostic::SignInRequired, STR_WORKBENCH_VIEW_GITHUB_CLI_SIGN_IN },
		std::pair{ SenpGitHubCliDiagnostic::Reauthenticate, STR_WORKBENCH_VIEW_GITHUB_CLI_REAUTH },
		std::pair{ SenpGitHubCliDiagnostic::Checking, STR_WORKBENCH_VIEW_GITHUB_CLI_CHECKING } }) {
		diagnostic->Publish(value);
		ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
		EXPECT_TRUE(diagnostic->Queried());
		const auto message = Status();
		EXPECT_FALSE(message.empty());
		EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(resource)), message);
		if (value == SenpGitHubCliDiagnostic::VersionTooOld) EXPECT_NE(std::wstring::npos, message.find(L"2.93.0"));
		if (value == SenpGitHubCliDiagnostic::SignInRequired) EXPECT_NE(std::wstring::npos, message.find(L"gh auth login"));
		EXPECT_TRUE(::GetWindowLongPtrW(::GetDlgItem(declaredBody->Window(), 3), GWL_STYLE) & WS_VISIBLE);
	}
	diagnostic->Publish(SenpGitHubCliDiagnostic::None);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	EXPECT_TRUE(diagnostic->Queried());
	EXPECT_EQ(unsupported, Status());
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	const auto failed = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_ACTIVATION_FAILED));
	EXPECT_EQ(failed, Status());
	diagnostic->Publish(SenpGitHubCliDiagnostic::ExecutableMissing);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	EXPECT_FALSE(diagnostic->Queried());
	EXPECT_EQ(failed, Status());
}

TEST_F(SenpDeclaredTreeViewsTest, UnrelatedExtensionIgnoresGitHubCliDiagnostic)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration(L"test.extension", [] { return SenpGitHubCliDiagnostic::ExecutableMissing; }));
	declaredBody->SetVisible(true);
	DispatchTreeMessages();
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_VIEW_UNSUPPORTED)), Status());
}

TEST_F(SenpDeclaredTreeViewsTest, RuntimeReplacementDefersNativeSwapAndRetainsDeclarationBody)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	ASSERT_NE(nullptr, declaredBody);
	const auto retained = declaredBody->Window();
	declaredBody->SetVisible(true); DispatchTreeMessages();
	auto initial = declarations->PrepareBinding(Identity(1), { { L"test.tree", provider } });
	ASSERT_NE(nullptr, initial); ASSERT_TRUE(initial->Commit());
	EXPECT_TRUE(runtime->Calls().empty());
	ASSERT_TRUE(initial->Pump()); DispatchTreeMessages();
	ASSERT_EQ(1U, runtime->Calls().size());
	const auto firstTree = ::FindWindowExW(retained, nullptr, L"SakuraSenpTreeView", nullptr);
	ASSERT_NE(nullptr, firstTree);
	EXPECT_FALSE(declarations->PrepareBinding(Identity(1), { { L"test.tree", provider } }));
	auto newerRuntime = std::make_shared<NativeTreeRuntime>();
	auto newerProvider = std::make_shared<SenpTreeProvider>(SenpTreeProviderOptions{ L"test.tree", { 1, 2, 3 }, {}, newerRuntime });
	auto replacement = declarations->PrepareBinding(Identity(2), { { L"test.tree", newerProvider } });
	ASSERT_NE(nullptr, replacement); ASSERT_TRUE(replacement->Commit());
	initial->Close();
	EXPECT_TRUE(::IsWindow(firstTree)); EXPECT_TRUE(newerRuntime->Calls().empty());
	ASSERT_TRUE(replacement->Pump()); DispatchTreeMessages();
	EXPECT_EQ(retained, declaredBody->Window()); EXPECT_FALSE(::IsWindow(firstTree));
	EXPECT_TRUE(provider->Model().IsClosed()); EXPECT_EQ(1U, runtime->Cancelled().size());
	EXPECT_EQ(1U, newerRuntime->Calls().size());
	const auto secondTree = ::FindWindowExW(retained, nullptr, L"SakuraSenpTreeView", nullptr);
	ASSERT_NE(nullptr, secondTree);
	replacement->Close();
	EXPECT_TRUE(::IsWindow(secondTree));
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Failed));
	EXPECT_FALSE(::IsWindow(secondTree)); EXPECT_TRUE(newerProvider->Model().IsClosed());
	EXPECT_EQ(retained, declaredBody->Window()); EXPECT_TRUE(::IsWindow(retained));
	EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_VIEW_ACTIVATION_FAILED)), Status());
	EXPECT_FALSE(replacement->Pump());
}

TEST_F(SenpDeclaredTreeViewsTest, LosingPreparedCandidateCannotCloseWinningRuntime)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	ASSERT_NE(nullptr, declaredBody);
	declaredBody->SetVisible(true); DispatchTreeMessages();
	auto winner = declarations->PrepareBinding(Identity(1), { { L"test.tree", provider } });
	ASSERT_NE(nullptr, winner);
	auto losingRuntime = std::make_shared<NativeTreeRuntime>();
	auto losingProvider = std::make_shared<SenpTreeProvider>(SenpTreeProviderOptions{ L"test.tree", { 1, 2, 3 }, {}, losingRuntime });
	auto loser = declarations->PrepareBinding(Identity(2), { { L"test.tree", losingProvider } });
	ASSERT_NE(nullptr, loser); ASSERT_TRUE(loser->CanCommit());
	ASSERT_TRUE(winner->Commit()); ASSERT_TRUE(winner->Pump()); DispatchTreeMessages();
	const auto winningTree = ::FindWindowExW(declaredBody->Window(), nullptr, L"SakuraSenpTreeView", nullptr);
	ASSERT_NE(nullptr, winningTree);
	EXPECT_FALSE(loser->CanCommit()); EXPECT_FALSE(loser->Commit());
	loser->Close();
	EXPECT_TRUE(losingRuntime->Calls().empty()); EXPECT_TRUE(losingProvider->Model().IsClosed());
	EXPECT_FALSE(provider->Model().IsClosed()); EXPECT_TRUE(runtime->Cancelled().empty());
	EXPECT_TRUE(::IsWindow(winningTree)); EXPECT_TRUE(winner->Pump());
	EXPECT_EQ(1U, runtime->Calls().size());
}

TEST_F(SenpDeclaredTreeViewsTest, FailedPreparedNativeTreeCannotPoisonTheCurrentBinding)
{
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	declaredBody->SetVisible(true);
	DispatchTreeMessages();
	auto current = declarations->PrepareBinding(Identity(1), { { L"test.tree", provider } });
	ASSERT_NE(nullptr, current);
	ASSERT_TRUE(current->Commit());
	ASSERT_TRUE(current->Pump());
	DispatchTreeMessages();
	const auto window = declaredBody->Window();
	const auto retained = ::FindWindowExW(window, nullptr, L"SakuraSenpTreeView", nullptr);
	ASSERT_NE(nullptr, retained);

	auto nextRuntime = std::make_shared<NativeTreeRuntime>();
	auto nextProvider = std::make_shared<SenpTreeProvider>(SenpTreeProviderOptions{ L"test.tree", { 2, 2, 3 }, {}, nextRuntime });
	auto candidate = declarations->PrepareBinding(Identity(2), { { L"test.tree", nextProvider } });
	ASSERT_NE(nullptr, candidate);
	ASSERT_TRUE(candidate->CanCommit());
	auto pending = ::FindWindowExW(window, nullptr, L"SakuraSenpTreeView", nullptr);
	if (pending == retained) pending = ::FindWindowExW(window, retained, L"SakuraSenpTreeView", nullptr);
	ASSERT_NE(nullptr, pending);
	ASSERT_TRUE(::DestroyWindow(pending));
	EXPECT_FALSE(candidate->CanCommit());
	EXPECT_FALSE(candidate->Commit());
	candidate->Close();
	EXPECT_TRUE(nextProvider->Model().IsClosed());
	EXPECT_TRUE(nextRuntime->Calls().empty());
	EXPECT_TRUE(declarations->IsUsable());
	EXPECT_TRUE(current->Pump());
	EXPECT_TRUE(::IsWindow(retained));
	EXPECT_FALSE(provider->Model().IsClosed());
	EXPECT_TRUE(runtime->Cancelled().empty());
	EXPECT_EQ(1u, runtime->Calls().size());
}

TEST_F(SenpDeclaredTreeViewsTest, ReentrantPumpCannotReplaceTheActivationBeingProjected)
{
	int diagnostics{};
	declarations = CSenpDeclaredTreeViews::Create(L"sakura-github-actions", {
		{ "first.tree", "test.container", "First", 0, true, true, "senp.tree" },
		{ "second.tree", "test.container", "Second", 1, true, true, "senp.tree" },
	}, [](std::wstring_view, bool) { return SenpExtensionActivationState::Preparing; }, [&] {
		++diagnostics;
		EXPECT_FALSE(declarations->Pump(SenpExtensionActivationState::Failed));
		return SenpGitHubCliDiagnostic::None;
	});
	ASSERT_NE(nullptr, declarations);
	declaredBody = declarations->CreateBody(L"first.tree", { left, {}, {} });
	auto second = declarations->CreateBody(L"second.tree", { right, {}, {} });
	ASSERT_NE(nullptr, declaredBody);
	ASSERT_NE(nullptr, second);
	ASSERT_TRUE(declarations->Pump(SenpExtensionActivationState::Unsupported));
	EXPECT_EQ(2, diagnostics);
	const auto expected = std::wstring(LS(STR_WORKBENCH_VIEW_UNSUPPORTED));
	EXPECT_EQ(expected, Status());
	wchar_t label[512]{};
	::GetWindowTextW(::GetDlgItem(second->Window(), 1), label, _countof(label));
	EXPECT_EQ(expected, label);
	EXPECT_FALSE(::GetWindowLongPtrW(::GetDlgItem(second->Window(), 2), GWL_STYLE) & WS_VISIBLE);
	EXPECT_TRUE(::GetWindowLongPtrW(::GetDlgItem(second->Window(), 3), GWL_STYLE) & WS_VISIBLE);
}

TEST_F(SenpDeclaredTreeViewsTest, PreparedAndRefreshedRowsShowSelectedLanguageFailureText)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration());
	ASSERT_NE(nullptr, declaredBody);
	declaredBody->SetVisible(true); DispatchTreeMessages();
	BindVisual();
	const auto lastRow = [&] {
		auto row = TreeView_GetRoot(tree);
		while (const auto next = TreeView_GetNextSibling(tree, row)) row = next;
		return row;
	};
	const auto rowText = [&] { return Text(lastRow()); };
	const auto fail = [&](std::wstring_view message) {
		senp::effect::PublishTreePage page{ L"test.tree", L"", {}, L"", 1, senp::effect::PageStatus::Failed, std::wstring(message) };
		ASSERT_EQ(TreeResult::Applied, provider->Apply(runtime->Calls().back().context, std::move(page), std::chrono::steady_clock::now()));
		DispatchTreeMessages();
	};
	// The Prepare install point: a declared tree body localizes an executor
	// token and a host reason in the selected language from creation, not in
	// the built-in English and never the raw wire token.
	provider->Refresh(std::chrono::steady_clock::now()); DispatchTreeMessages();
	fail(L"tool-unavailable");
	const auto retryText = std::wstring(LS(STR_WORKBENCH_TREE_RETRY));
	const auto japaneseToken = retryText + L" - " + std::wstring(LS(STR_WORKBENCH_TREE_TOKEN_TOOL_UNAVAILABLE));
	EXPECT_EQ(japaneseToken, rowText());
	EXPECT_NE(rowText(), L"Retry - The GitHub tool is unavailable. Check the account connection.");
	EXPECT_NE(rowText(), L"Retry - tool-unavailable");
	provider->Refresh(std::chrono::steady_clock::now()); DispatchTreeMessages();
	provider->Pump(std::chrono::steady_clock::now() + SenpTreeProvider::kLoadLifetime * 2);
	DispatchTreeMessages();
	const auto japaneseTimedOut = retryText + L" - " + std::wstring(LS(STR_WORKBENCH_TREE_FAIL_REQUEST_TIMED_OUT));
	EXPECT_EQ(japaneseTimedOut, rowText());
	// The RefreshStrings install point: switching the selected language repaints
	// the existing Retry row in the new language.
	CSelectLang::InitializeLanguageEnvironment();
	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	declarations->RefreshStrings(); DispatchTreeMessages();
	const auto englishTimedOut = std::wstring(LS(STR_WORKBENCH_TREE_RETRY)) + L" - "
		+ std::wstring(LS(STR_WORKBENCH_TREE_FAIL_REQUEST_TIMED_OUT));
	ASSERT_NE(englishTimedOut, japaneseTimedOut);
	EXPECT_EQ(englishTimedOut, rowText());
}

TEST_F(SenpDeclaredTreeViewsTest, DISABLED_VisualCaptureProbe)
{
	wchar_t enabled[2]{};
	if (::GetEnvironmentVariableW(L"SAKURA_SENP_VIEW_PROBE", enabled, 2) != 1 || enabled[0] != L'1')
		GTEST_SKIP() << "Use tools/verify-senp-view-rendering.ps1 -ProbeSet DeclaredTreeViews";
	ASSERT_NO_FATAL_FAILURE(CreateDeclaration(L"sakura-github-actions", [this] { return probeDiagnostic; }));
	ASSERT_NE(nullptr, declarations);
	ASSERT_NE(nullptr, declaredBody);
	::SetWindowTextW(window, L"SENP declared TreeView verification");
	declaredBody->SetVisible(true); DispatchTreeMessages();
	::tests1::MessageDeadline deadline(120000);
	ASSERT_TRUE(deadline.Valid());
	ASSERT_TRUE(::SetWindowSubclass(window, DeclarationProbe, 297, reinterpret_cast<DWORD_PTR>(this)));
	while (!probeDone && declarations->IsUsable() && deadline.Wait(50)) {
		DispatchTreeMessages();
	}
	EXPECT_TRUE(::RemoveWindowSubclass(window, DeclarationProbe, 297));
	EXPECT_TRUE(probeDone); EXPECT_TRUE(declarations->IsUsable());
}

} // namespace
} // namespace workbench::tree
