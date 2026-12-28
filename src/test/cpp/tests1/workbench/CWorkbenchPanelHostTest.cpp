/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/CWorkbenchPanelHost.h"
#include "cxx/ResourceHolder.hpp"
#include "CSelectLang.h"
#include "ScopedLanguageSelection.h"
#include "sakura_rc.h"

#include <functional>
#include <memory>
#include <utility>

namespace {

class MouseDownRecorder final {
public:
	void Record(POINT point) noexcept { ++m_count; m_point = point; }
	[[nodiscard]] int Count() const noexcept { return m_count; }
	[[nodiscard]] POINT Position() const noexcept { return m_point; }

private:
	int m_count = 0;
	POINT m_point{};
};

LRESULT CALLBACK RecordingParentProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		::SetWindowLongPtrW(window, GWLP_USERDATA,
			reinterpret_cast<LONG_PTR>(create->lpCreateParams));
	}
	auto* recorder = reinterpret_cast<MouseDownRecorder*>(
		::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_LBUTTONDOWN && recorder != nullptr) {
		recorder->Record({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
		return 0;
	}
	if (message == WM_NCDESTROY) ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	return ::DefWindowProcW(window, message, wParam, lParam);
}

cxx::WindowMessage::Handle CreateRecordingParent(MouseDownRecorder& recorder)
{
	constexpr wchar_t className[] = L"SakuraWorkbenchPanelHostTestParent";
	const HINSTANCE instance = ::GetModuleHandleW(nullptr);
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.lpfnWndProc = RecordingParentProc;
	windowClass.lpszClassName = className;
	if (::RegisterClassExW(&windowClass) == 0
		&& ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
	return ::CreateWindowExW(0, className, L"", WS_POPUP,
		0, 0, 800, 600, nullptr, nullptr, instance, &recorder);
}

class RecordingTool final : public workbench::IWorkbenchTool {
public:
	using CreateTool = std::function<bool(cxx::WindowMessage::Handle)>;
	explicit RecordingTool(std::function<void()> close = {}, CreateTool start = {})
		: m_close(std::move(close)), m_start(std::move(start)) {}
	bool Create(cxx::WindowMessage::Handle parent) override { return parent && (!m_start || m_start(parent)); }
	void Layout(const RECT& rect, unsigned int dpi) override { m_layout = rect; m_dpi = dpi; }
	void Activate() override { ++m_activations; }
	void Deactivate() override {}
	bool PreTranslateMessage(MSG&) override { return true; }
	void Close() override { if (m_close) m_close(); }

	const RECT& LastLayout() const noexcept { return m_layout; }
	unsigned int LastDpi() const noexcept { return m_dpi; }
	int Activations() const noexcept { return m_activations; }

private:
	std::function<void()> m_close;
	CreateTool m_start;
	RECT m_layout{};
	unsigned int m_dpi = 0;
	int m_activations = 0;
};

class FormattingRectTool final : public workbench::IWorkbenchTool {
public:
	bool Create(cxx::WindowMessage::Handle parent) override
	{
		m_input = ::CreateWindowExW(0, L"EDIT", L"",
			WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL,
			0, 0, 0, 0, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		return m_input != nullptr && ::SetWindowSubclass(m_input, FontMessageProbe, 1,
			reinterpret_cast<DWORD_PTR>(this)) != FALSE;
	}
	void Layout(const RECT&, unsigned int) override
	{
		m_fontAtLayout = cxx::WindowMessage::Send<HFONT>(m_input, WM_GETFONT);
		::SetWindowPos(m_input, nullptr, 0, 0, 200, 24,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
		RECT formatting{ 4, 4, 196, 20 };
		cxx::WindowMessage::Send(m_input, EM_SETRECTNP, 0, &formatting);
	}
	void Activate() override {}
	void Deactivate() override {}
	bool PreTranslateMessage(MSG&) override { return false; }
	void Close() override
	{
		if (m_input != nullptr) ::DestroyWindow(m_input);
		m_input = nullptr;
	}

	[[nodiscard]] RECT FormattingRect() const
	{
		RECT formatting{};
		cxx::WindowMessage::Send(m_input, EM_GETRECT, 0, &formatting);
		return formatting;
	}

	[[nodiscard]] HFONT FontAtLayout() const noexcept { return m_fontAtLayout; }
	[[nodiscard]] int FontSetCalls() const noexcept { return m_fontSetCalls; }

private:
	HFONT m_fontAtLayout{};
	int m_fontSetCalls = 0;

	static LRESULT CALLBACK FontMessageProbe(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR data)
	{
		if (message == WM_SETFONT) {
			++reinterpret_cast<FormattingRectTool*>(data)->m_fontSetCalls;
		}
		return ::DefSubclassProc(window, message, wParam, lParam);
	}

	cxx::WindowMessage::Handle m_input{};
};

TEST(WorkbenchPanelHost, FailedToolCreationReleasesChildrenAndPermitsRetry)
{
	int closed = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280);
	const auto instance = ::GetModuleHandleW(nullptr);
	for (const bool throws : { false, true }) {
		cxx::WindowMessage::Handle child = nullptr;
		auto tool = std::make_unique<RecordingTool>([&] { ++closed; },
			[&](auto parent) {
				child = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD,
					0, 0, 1, 1, parent, nullptr, instance, nullptr);
				if (throws) throw 7;
				return false;
			});
		EXPECT_FALSE(host.Create(::GetDesktopWindow(), instance, std::move(tool)));
		ASSERT_NE(nullptr, child);
		EXPECT_FALSE(::IsWindow(child));
		EXPECT_EQ(nullptr, host.GetHwnd());
		EXPECT_EQ(nullptr, host.GetSashHwnd());
		EXPECT_EQ(workbench::WorkbenchPanelState::Hidden, host.GetState());
	}
	EXPECT_EQ(2, closed);
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), instance,
		std::make_unique<RecordingTool>([&] { ++closed; })));
	host.Close();
	EXPECT_EQ(3, closed);
}

TEST(WorkbenchPanelHost, CloseInsideCreateCannotPublishADeadPanel)
{
	int closed = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Right, 280);
	auto tool = std::make_unique<RecordingTool>([&] { ++closed; },
		[&](auto) { host.Close(); return true; });
	const auto instance = ::GetModuleHandleW(nullptr);
	EXPECT_FALSE(host.Create(::GetDesktopWindow(), instance, std::move(tool)));
	EXPECT_EQ(nullptr, host.GetHwnd());
	EXPECT_EQ(nullptr, host.GetSashHwnd());
	EXPECT_FALSE(host.Create(::GetDesktopWindow(), instance, std::make_unique<RecordingTool>()));
	host.Close();
	EXPECT_EQ(1, closed);
}

TEST(WorkbenchPanelHost, UsesHideWithoutClosingOwnedToolAndCommitsOnlyAcceptedResize)
{
	int callbackCount = 0;
	int persistedExtent = 0;
	workbench::CWorkbenchPanelHost* hostForCallback = nullptr;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280,
		[&](workbench::WorkbenchEdge edge, int extent) {
			EXPECT_EQ(workbench::WorkbenchEdge::Left, edge);
			EXPECT_NE(nullptr, hostForCallback);
			if (hostForCallback != nullptr) EXPECT_EQ(280, hostForCallback->GetExtentDip());
			++callbackCount;
			persistedExtent = extent;
			return true;
		});
	hostForCallback = &host;
	auto tool = std::make_unique<RecordingTool>();
	auto* recordingTool = tool.get();
	const HINSTANCE instance = ::GetModuleHandleW(nullptr);
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), instance, std::move(tool)));

	const RECT bounds{ 0, 0, 360, 500 };
	host.Layout(bounds, 144);
	host.Show();
	EXPECT_EQ(workbench::WorkbenchPanelState::Visible, host.GetState());
	EXPECT_EQ(45, host.GetHeaderHeightPixels());
	EXPECT_EQ(45, recordingTool->LastLayout().top);
	EXPECT_EQ(500, recordingTool->LastLayout().bottom);
	EXPECT_EQ(0, recordingTool->Activations());
	host.ActivateTool();
	EXPECT_EQ(1, recordingTool->Activations());
	host.BeginResize();
	host.UpdateResize(320);
	EXPECT_EQ(0, callbackCount);
	host.CancelResize();
	EXPECT_EQ(280, host.GetExtentDip());
	host.BeginResize();
	host.UpdateResize(320);
	EXPECT_TRUE(host.CommitResize());
	EXPECT_EQ(1, callbackCount);
	EXPECT_EQ(320, persistedExtent);
	EXPECT_EQ(320, host.GetExtentDip());
	host.Hide();
	EXPECT_EQ(workbench::WorkbenchPanelState::Hidden, host.GetState());
	EXPECT_EQ(1, callbackCount);
	host.Close();
	host.Close();
}

TEST(WorkbenchPanelHost, RejectedResizeRestoresPriorExtentAndLeavesVisible)
{
	int callbackCount = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Bottom, 220,
		[&](workbench::WorkbenchEdge edge, int extent) {
			EXPECT_EQ(workbench::WorkbenchEdge::Bottom, edge);
			EXPECT_EQ(280, extent);
			++callbackCount;
			return false;
		});
	auto tool = std::make_unique<RecordingTool>();
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));
	host.Show();

	host.BeginResize();
	host.UpdateResize(280);
	EXPECT_FALSE(host.CommitResize());

	EXPECT_EQ(1, callbackCount);
	EXPECT_EQ(220, host.GetExtentDip());
	EXPECT_EQ(220, host.GetPendingExtentDip());
	EXPECT_EQ(workbench::WorkbenchPanelState::Visible, host.GetState());
	host.Close();
}

TEST(WorkbenchPanelHost, ReentrantResizeCannotReplaceTheOuterCommitOrLeaveAPendingExtent)
{
	int calls = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280,
		[&](workbench::WorkbenchEdge, int) {
			++calls;
			if (calls == 1) {
				host.BeginResize();
				host.UpdateResize(410);
				EXPECT_FALSE(host.CommitResize());
				throw 17;
			}
			return true;
		});
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::make_unique<RecordingTool>()));
	host.Show();
	host.BeginResize();
	host.UpdateResize(330);
	EXPECT_FALSE(host.CommitResize());
	EXPECT_EQ(1, calls);
	EXPECT_EQ(280, host.GetExtentDip());
	EXPECT_EQ(280, host.GetPendingExtentDip());
	EXPECT_EQ(workbench::WorkbenchPanelState::Visible, host.GetState());
	host.BeginResize();
	host.UpdateResize(350);
	EXPECT_TRUE(host.CommitResize());
	EXPECT_EQ(2, calls);
	EXPECT_EQ(350, host.GetExtentDip());
}

TEST(WorkbenchPanelHost, CloseDuringResizeRetiresTheRequestAndClosesAFaultingToolOnce)
{
	int closed = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280,
		[&](workbench::WorkbenchEdge, int) { host.Close(); return true; });
	auto tool = std::make_unique<RecordingTool>([&] { ++closed; host.Close(); throw 19; });
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));
	host.Show();
	const auto window = host.GetHwnd();
	const auto sash = host.GetSashHwnd();
	host.BeginResize();
	host.UpdateResize(330);
	EXPECT_FALSE(host.CommitResize());
	EXPECT_EQ(280, host.GetExtentDip());
	EXPECT_EQ(280, host.GetPendingExtentDip());
	EXPECT_EQ(workbench::WorkbenchPanelState::Hidden, host.GetState());
	EXPECT_FALSE(::IsWindow(window));
	EXPECT_FALSE(::IsWindow(sash));
	host.Close();
	EXPECT_EQ(1, closed);
}

TEST(WorkbenchPanelHost, CancelResizeDoesNotCallModelCommit)
{
	int callbackCount = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280,
		[&](workbench::WorkbenchEdge, int) { ++callbackCount; return true; });
	auto tool = std::make_unique<RecordingTool>();
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));
	host.Show();

	host.BeginResize();
	host.UpdateResize(320);
	host.CancelResize();

	EXPECT_EQ(0, callbackCount);
	EXPECT_EQ(280, host.GetExtentDip());
	EXPECT_EQ(280, host.GetPendingExtentDip());
	EXPECT_EQ(workbench::WorkbenchPanelState::Visible, host.GetState());
	host.Close();
}

TEST(WorkbenchPanelHost, BuffersTheTitleAndNativePageTogetherOnlyInTheSideBars)
{
	for (const auto edge : { workbench::WorkbenchEdge::Left, workbench::WorkbenchEdge::Right,
		workbench::WorkbenchEdge::Bottom }) {
		workbench::CWorkbenchPanelHost host(edge, 280);
		ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::make_unique<RecordingTool>()));
		const auto style = ::GetWindowLongPtrW(host.GetHwnd(), GWL_EXSTYLE);
		EXPECT_EQ(edge != workbench::WorkbenchEdge::Bottom, (style & WS_EX_COMPOSITED) != 0);
		host.Close();
	}
}

TEST(WorkbenchPanelHost, GivesBottomToolTheCompleteClientForItsOwnedHeader)
{
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Bottom, 220);
	auto tool = std::make_unique<RecordingTool>();
	auto* recordingTool = tool.get();
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));

	host.Layout(RECT{ 0, 0, 640, 260 }, 192);

	EXPECT_EQ(0, host.GetHeaderHeightPixels());
	EXPECT_EQ(0, recordingTool->LastLayout().left);
	EXPECT_EQ(0, recordingTool->LastLayout().top);
	EXPECT_EQ(640, recordingTool->LastLayout().right);
	EXPECT_EQ(260, recordingTool->LastLayout().bottom);
	EXPECT_EQ(192U, recordingTool->LastDpi());
	host.Close();
}

TEST(WorkbenchPanelHost, SharedExtentApplicationDoesNotPersistOrEnterResize)
{
	int persistCount = 0;
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Right, 260,
		[&](workbench::WorkbenchEdge, int) { ++persistCount; return true; });

	host.ApplyExtentDip(315);

	EXPECT_EQ(315, host.GetExtentDip());
	EXPECT_EQ(315, host.GetPendingExtentDip());
	EXPECT_EQ(workbench::WorkbenchPanelState::Hidden, host.GetState());
	EXPECT_EQ(0, persistCount);
}

TEST(WorkbenchPanelHost, AcceptsTheCompletePersistedLayoutExtentDomain)
{
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Right, 260);
	for (const int extent : { 10'000, 10'001, 65'535 }) {
		host.ApplyExtentDip(extent);
		EXPECT_EQ(extent, host.GetExtentDip());
		EXPECT_EQ(extent, host.GetPendingExtentDip());
	}

	host.ApplyExtentDip(65'536);
	EXPECT_EQ(65'535, host.GetExtentDip());
	EXPECT_EQ(65'535, host.GetPendingExtentDip());
}

TEST(WorkbenchPanelHost, OwnsViewContainerTitleOverflowGeometry)
{
	tests1::ScopedLanguageSelection restore;
	CSelectLang::InitializeLanguageEnvironment();
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280);
	auto tool = std::make_unique<RecordingTool>();
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));
	host.SetHeaderMenu({ {
		.title = L"Install from .senp...",
		.enabled = true,
		.invoke = []() {},
	} });
	host.Layout(RECT{ 0, 0, 360, 500 }, 96);
	host.Show();

	const auto button = ::FindWindowExW(host.GetHwnd(), nullptr, L"BUTTON",
		LS(STR_WORKBENCH_PANEL_MORE_ACTIONS));
	ASSERT_NE(nullptr, button);
	EXPECT_NE(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE);
	EXPECT_NE(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_TABSTOP);
	EXPECT_EQ(BS_OWNERDRAW, ::GetWindowLongPtrW(button, GWL_STYLE) & BS_TYPEMASK);
	RECT bounds{};
	ASSERT_TRUE(::GetWindowRect(button, &bounds));
	::MapWindowPoints(nullptr, host.GetHwnd(), reinterpret_cast<POINT*>(&bounds), 2);
	EXPECT_EQ(330, bounds.left);
	EXPECT_EQ(2, bounds.top);
	EXPECT_EQ(356, bounds.right);
	EXPECT_EQ(28, bounds.bottom);

	for (const auto* dll : { L"", L"sakura_lang_en_US.dll", L"sakura_lang_zh_CN.dll" }) {
		SCOPED_TRACE(dll);
		CSelectLang::ChangeLang(dll);
		host.RefreshLocalizedText();
		wchar_t label[128]{};
		ASSERT_GT(::GetWindowTextW(button, label, 128), 0);
		EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_PANEL_MORE_ACTIONS)), label);
		RECT refreshed{};
		ASSERT_TRUE(::GetWindowRect(button, &refreshed));
		::MapWindowPoints(nullptr, host.GetHwnd(), reinterpret_cast<POINT*>(&refreshed), 2);
		EXPECT_TRUE(::EqualRect(&bounds, &refreshed));
		EXPECT_NE(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE);
	}

	host.SetHeaderMenu({});
	EXPECT_EQ(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE);
	host.Close();
}

TEST(WorkbenchPanelHost, AppliesChromeFontBeforeToolLayoutEstablishesNativeGeometry)
{
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280);
	auto tool = std::make_unique<FormattingRectTool>();
	auto* formattingTool = tool.get();
	ASSERT_TRUE(host.Create(::GetDesktopWindow(), ::GetModuleHandleW(nullptr), std::move(tool)));

	host.Layout(RECT{ 0, 0, 360, 500 }, 96);

	ASSERT_NE(nullptr, formattingTool->FontAtLayout());
	const RECT formatting = formattingTool->FormattingRect();
	EXPECT_EQ(4, formatting.left);
	EXPECT_EQ(4, formatting.top);
	EXPECT_EQ(196, formatting.right);
	EXPECT_EQ(20, formatting.bottom);
	const int initialFontSetCalls = formattingTool->FontSetCalls();
	EXPECT_GT(initialFontSetCalls, 0);
	host.Layout(RECT{ 0, 0, 320, 500 }, 96);
	EXPECT_EQ(initialFontSetCalls, formattingTool->FontSetCalls());
	host.Layout(RECT{ 0, 0, 320, 500 }, 144);
	EXPECT_EQ(initialFontSetCalls + 1, formattingTool->FontSetCalls());
	host.Close();
}

TEST(WorkbenchPanelHost, SashOverlaysAdjacentChildrenAndForwardsInitialPress)
{
	MouseDownRecorder recorder;
	const cxx::ResourceHolder<&::DestroyWindow> owner{ CreateRecordingParent(recorder) };
	const auto parent = owner.get();
	ASSERT_NE(nullptr, parent);
	workbench::CWorkbenchPanelHost host(workbench::WorkbenchEdge::Left, 280);
	auto tool = std::make_unique<RecordingTool>();
	ASSERT_TRUE(host.Create(parent, ::GetModuleHandleW(nullptr), std::move(tool)));
	host.Layout(RECT{ 0, 0, 360, 500 }, 144);
	host.Show();
	host.LayoutSash(RECT{ 360, 0, 361, 500 });

	const auto sash = host.GetSashHwnd();
	ASSERT_NE(nullptr, sash);
	EXPECT_NE(0L, ::GetWindowLongPtrW(sash, GWL_STYLE) & WS_VISIBLE);
	RECT sashBounds{};
	ASSERT_TRUE(::GetWindowRect(sash, &sashBounds));
	POINT corners[2]{
		{ sashBounds.left, sashBounds.top },
		{ sashBounds.right, sashBounds.bottom },
	};
	(void)::MapWindowPoints(HWND_DESKTOP, parent, corners, 2);
	EXPECT_EQ(6, corners[1].x - corners[0].x);
	EXPECT_LE(corners[0].x, 360);
	EXPECT_GT(corners[1].x, 360);

	(void)cxx::WindowMessage::Send(sash, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(0, 12));
	EXPECT_EQ(1, recorder.Count());
	EXPECT_EQ(corners[0].x, recorder.Position().x);
	EXPECT_EQ(12, recorder.Position().y);

	host.Hide();
	EXPECT_EQ(0L, ::GetWindowLongPtrW(sash, GWL_STYLE) & WS_VISIBLE);
	host.Close();
}

} // namespace
