/*! @file
 * @brief Native debug views over a host-owned local debug service.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/WindowMessage.hpp"

#include <gtest/gtest.h>
#include <windowsx.h>

#include <sakura/serialization/JsoncDocument.h>
#include "debug/dap/ILocalDebugAdapter.h"
#include "debug/runtime/LocalDebugService.h"
#include "debug/presentation/DebugWorkbenchTool.h"
#include "workbench/layout/WorkbenchIds.h"

#include <memory>
#include <string>
#include <utility>

namespace {

using debug::runtime::LocalDebugService;
using debug::window::DebugLaunchContext;
using debug::window::DebugSurface;
using debug::window::DebugWorkbenchTool;
namespace ids = workbench::layout::ids::view;

constexpr wchar_t source[] = L"C:\\workspace\\main.py";

DebugLaunchContext Source()
{
	debug::launch::LaunchConfiguration config{
		L"Python", L"debugpy", L"launch", { { L"program", platform::serialization::JsoncValue(std::wstring(source)) } },
	};
	return { .configurations = { std::move(config) }, .workspaceFolder = L"C:\\workspace",
		.activeFile = source, .line = 12 };
}

std::wstring ControlText(cxx::WindowMessage::Handle control)
{
	std::wstring result(static_cast<std::size_t>(::GetWindowTextLengthW(control)) + 1, L'\0');
	result.resize(::GetWindowTextW(control, result.data(), static_cast<int>(result.size())));
	return result;
}

bool ChildIsShown(cxx::WindowMessage::Handle control)
{
	return (::GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
}

RECT ChildBounds(cxx::WindowMessage::Handle child)
{
	RECT bounds{};
	::GetWindowRect(child, &bounds);
	::MapWindowPoints(nullptr, ::GetParent(child), reinterpret_cast<POINT*>(&bounds), 2);
	return bounds;
}

class DebugWorkbenchWindowTest : public testing::Test {
protected:
	void SetUp() override
	{
		parent = ::CreateWindowExW(0, L"STATIC", L"Debug host", WS_OVERLAPPED, 0, 0, 900, 700,
			nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, parent);
	}

	void TearDown() override
	{
		if (parent) ::DestroyWindow(parent);
	}

	cxx::WindowMessage::Handle parent{};
};

TEST_F(DebugWorkbenchWindowTest, SidebarButtonsEraseWithTheThemeBeforeOwnerDraw)
{
	LocalDebugService service;
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.Layout({ 0, 0, 350, 640 }, 96);
	const auto button = ::GetDlgItem(sidebar.GetHwnd(), 14);
	ASSERT_NE(nullptr, button);
	const auto screen = ::GetDC(button);
	const auto dc = ::CreateCompatibleDC(screen);
	const auto pixel = ::CreateCompatibleBitmap(screen, 1, 1);
	::ReleaseDC(button, screen);
	const auto previous = ::SelectObject(dc, pixel);
	for (const auto mode : { theme::ThemeMode::Dark, theme::ThemeMode::Light }) {
		const auto palette = theme::CThemeService::PaletteFor(mode);
		sidebar.SetPalette(palette);
		sidebar.SetVisible(true);
		::SetPixel(dc, 0, 0, RGB(255, 0, 255));
		FORWARD_WM_ERASEBKGND(button, dc, ::SendMessageW);
		EXPECT_EQ(palette.Color(theme::ColorRole::SideBar).ToColorRef(), ::GetPixel(dc, 0, 0));
		// A stale owner-draw focus bit alone must not put a focus border on the action.
		ASSERT_NE(button, ::GetFocus());
		DRAWITEMSTRUCT draw{ ODT_BUTTON, 14, 0, ODA_DRAWENTIRE, ODS_FOCUS, button, dc, { 0, 0, 1, 1 }, 0 };
		FORWARD_WM_DRAWITEM(sidebar.GetHwnd(), &draw, ::SendMessageW);
		EXPECT_EQ(palette.Color(theme::ColorRole::Raised).ToColorRef(), ::GetPixel(dc, 0, 0));
		sidebar.SetVisible(false);
	}
	::SelectObject(dc, previous);
	::DeleteObject(pixel);
	::DeleteDC(dc);
}

TEST_F(DebugWorkbenchWindowTest, BreakpointBelongsToTheServiceAndTheCorrectView)
{
	LocalDebugService service;
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	sidebar.SetLaunchSource(Source);
	std::wstring visited;
	int line = 0;
	sidebar.SetOpenLocation([&](std::wstring_view path, int number) {
		visited = path;
		line = number;
	});
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.Layout({ 0, 0, 350, 640 }, 120);
	sidebar.SetVisible(true);
	auto points = sidebar.GetViewHwnd(ids::DebugBreakpoints);
	ASSERT_NE(nullptr, points);
	EXPECT_TRUE(sidebar.OwnsFocus(points));
	EXPECT_FALSE(sidebar.OwnsFocus(parent));
	EXPECT_NE(nullptr, sidebar.GetViewHwnd(ids::DebugCallStack));
	EXPECT_NE(nullptr, sidebar.GetViewHwnd(ids::DebugVariables));
	EXPECT_EQ(nullptr, sidebar.GetViewHwnd(ids::DebugConsole));
	EXPECT_EQ(nullptr, sidebar.GetViewHwnd(ids::DebugWatch));
	ASSERT_TRUE(sidebar.ToggleBreakpointAtCursor());
	ASSERT_EQ(1, ::SendMessageW(points, LB_GETCOUNT, 0, 0));
	::SendMessageW(points, LB_SETCURSEL, 0, 0);
	FORWARD_WM_COMMAND(sidebar.GetHwnd(), ::GetDlgCtrlID(points), points, LBN_DBLCLK, ::SendMessageW);
	EXPECT_EQ(source, visited);
	EXPECT_EQ(12, line);

	sidebar.SetVisible(false);
	ASSERT_TRUE(service.ToggleBreakpoint(source, 27));
	sidebar.Refresh();
	sidebar.SetVisible(true);
	EXPECT_EQ(2, ::SendMessageW(points, LB_GETCOUNT, 0, 0));
	sidebar.Close();
	EXPECT_FALSE(::IsWindow(points));
	EXPECT_EQ(2U, service.Snapshot().breakpoints.size());
}

TEST_F(DebugWorkbenchWindowTest, StartupGuidanceWrapsBeforeTheFirstPaneAndLaunchControlsReturn)
{
	LocalDebugService service;
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	// Japanese guidance with both a path token and CJK line-breaking opportunities.
	const std::wstring guidance = L"\u30c7\u30d0\u30c3\u30b0\u3092\u958b\u59cb\u3059\u308b\u306b\u306f .vscode/launch.json "
		L"\u304c\u3042\u308b\u30d5\u30a9\u30eb\u30c0\u30fc\u3092\u958b\u3044\u3066\u304f\u3060\u3055\u3044\u3002";
	auto context = Source();
	context.configurations.clear();
	context.diagnostic = guidance;
	sidebar.SetLaunchSource([&] { return context; });
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.SetVisible(true);
	const auto window = sidebar.GetHwnd();
	const auto start = ::GetDlgItem(window, 2);
	const auto configuration = ::GetDlgItem(window, 1);
	const auto session = ::GetDlgItem(window, 6);
	const auto status = ::GetDlgItem(window, 7);
	const auto heading = ::GetDlgItem(window, 12);
	const auto toggle = ::GetDlgItem(window, 14);
	const auto variables = sidebar.GetViewHwnd(ids::DebugVariables);
	ASSERT_TRUE(start && configuration && session && status && heading && toggle && variables);

	LONG previousHeight = 0;
	LONG wideHeight = 0;
	for (const int width : { 400, 280, 218 }) {
		SCOPED_TRACE(width);
		sidebar.Layout({ 0, 0, width, 440 }, 96);
		EXPECT_EQ(guidance, ControlText(status));
		EXPECT_TRUE(ChildIsShown(status));
		EXPECT_FALSE(ChildIsShown(start));
		EXPECT_FALSE(ChildIsShown(configuration));
		EXPECT_FALSE(ChildIsShown(session));
		EXPECT_FALSE(ChildIsShown(variables));
		EXPECT_TRUE(ChildIsShown(heading));
		EXPECT_TRUE(ChildIsShown(toggle));
		const auto message = ChildBounds(status);
		const auto pane = ChildBounds(heading);
		EXPECT_LT(0, message.left);
		EXPECT_LT(message.right, width);
		EXPECT_LE(message.bottom, pane.top);
		EXPECT_EQ(22, pane.bottom - pane.top);
		EXPECT_LE(previousHeight, message.bottom - message.top);
		if (width == 400) wideHeight = message.bottom - message.top;
		if (width == 218) EXPECT_GT(message.bottom - message.top, wideHeight);
		previousHeight = message.bottom - message.top;
	}

	context = Source();
	sidebar.SetLaunchSource([&] { return context; });
	EXPECT_TRUE(ChildIsShown(start));
	EXPECT_TRUE(::IsWindowEnabled(start));
	EXPECT_TRUE(ChildIsShown(configuration));
	EXPECT_TRUE(ChildIsShown(variables));
	EXPECT_EQ(1, ::SendMessageW(configuration, CB_GETCOUNT, 0, 0));
}

TEST_F(DebugWorkbenchWindowTest, BreakpointsHeadingKeyboardCollapseHidesItsActionsAndPreservesRows)
{
	LocalDebugService service;
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	auto context = Source();
	context.configurations.clear();
	sidebar.SetLaunchSource([&] { return context; });
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.Layout({ 0, 0, 218, 440 }, 96);
	sidebar.SetVisible(true);
	const auto heading = ::GetDlgItem(sidebar.GetHwnd(), 12);
	const auto toggle = ::GetDlgItem(sidebar.GetHwnd(), 14);
	const auto list = sidebar.GetViewHwnd(ids::DebugBreakpoints);
	ASSERT_TRUE(heading && toggle && list);
	ASSERT_TRUE(sidebar.ToggleBreakpointAtCursor());
	ASSERT_EQ(1, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
	MSG enter{ heading, WM_KEYDOWN, VK_RETURN };
	EXPECT_TRUE(sidebar.PreTranslateMessage(enter));
	EXPECT_FALSE(ChildIsShown(toggle));
	EXPECT_FALSE(ChildIsShown(list));
	EXPECT_TRUE(sidebar.PreTranslateMessage(enter));
	EXPECT_TRUE(ChildIsShown(toggle));
	EXPECT_TRUE(ChildIsShown(list));
	EXPECT_EQ(1, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
	EXPECT_EQ(1U, service.Snapshot().breakpoints.size());
}

TEST_F(DebugWorkbenchWindowTest, ChangedWorkspaceCannotLaunchThePreviousSelection)
{
	int attempts = 0;
	LocalDebugService service([&]() -> std::unique_ptr<debug::dap::ILocalDebugAdapter> {
		++attempts;
		return {};
	});
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	auto context = Source();
	sidebar.SetLaunchSource([&] { return context; });
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.SetVisible(true);
	context.workspaceFolder = L"C:\\other";
	EXPECT_FALSE(sidebar.StartSelected());
	EXPECT_EQ(0, attempts);
	context.configurations.clear();
	context.diagnostic = L"Cannot read launch.json";
	EXPECT_FALSE(sidebar.StartSelected());
	EXPECT_EQ(0, attempts);
	EXPECT_TRUE(service.Snapshot().sessions.empty());
	context.activeFile.clear();
	EXPECT_FALSE(sidebar.ToggleBreakpointAtCursor());
	EXPECT_TRUE(service.Snapshot().breakpoints.empty());
}

// Adapters may emit output during initialization. Keep the handshake
// outstanding to make an accidental shutdown on panel disposal observable.
class EarlyOutputAdapter final : public debug::dap::ILocalDebugAdapter {
public:
	explicit EarlyOutputAdapter(int serial, int& closed) : closed(closed)
	{
		const auto body = std::string(R"({"seq":1,"type":"event","event":"output","body":{"category":"stdout","output":"early-)")
			+ std::to_string(serial) + R"(\n"}})";
		pending = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
	}

	bool Start() override { return true; }
	bool Send(std::string_view) noexcept override { return true; }
	bool Poll(std::string& bytes) override
	{
		bytes = std::exchange(pending, std::string{});
		return true;
	}
	std::wstring Error() const override { return {}; }
	void Close() noexcept override { ++closed; }

private:
	std::string pending;
	int& closed;
};

TEST_F(DebugWorkbenchWindowTest, ConsoleShowsTheEmptyStateOnceAndRevealsTheFirstSession)
{
	int closed = 0;
	LocalDebugService service([&] { return std::make_unique<EarlyOutputAdapter>(1, closed); });
	DebugWorkbenchTool console(service, DebugSurface::Console);
	ASSERT_TRUE(console.Create(parent));
	console.Layout({ 0, 0, 760, 260 }, 96);
	console.SetVisible(true);
	const auto selector = ::GetDlgItem(console.GetHwnd(), 6);
	const auto status = ::GetDlgItem(console.GetHwnd(), 7);
	ASSERT_NE(nullptr, selector);
	ASSERT_NE(nullptr, status);
	EXPECT_EQ(0L, ::GetWindowLongW(selector, GWL_STYLE) & WS_VISIBLE);
	EXPECT_FALSE(ControlText(status).empty());
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	sidebar.SetLaunchSource(Source);
	ASSERT_TRUE(sidebar.StartSelected());
	console.Refresh();
	EXPECT_NE(0L, ::GetWindowLongW(selector, GWL_STYLE) & WS_VISIBLE);
	EXPECT_EQ(1, ::SendMessageW(selector, CB_GETCOUNT, 0, 0));
}

TEST_F(DebugWorkbenchWindowTest, SwitchingAndHidingTheConsoleDoesNotRestartOrMixSessions)
{
	int created = 0;
	int closed = 0;
	LocalDebugService service([&] { return std::make_unique<EarlyOutputAdapter>(++created, closed); });
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	DebugWorkbenchTool console(service, DebugSurface::Console);
	sidebar.SetLaunchSource(Source);
	// F5 can start a session before either view has created any native children.
	ASSERT_TRUE(sidebar.StartSelected());
	(void)service.Poll();
	ASSERT_TRUE(console.Create(parent));
	console.Layout({ 0, 0, 760, 260 }, 96);
	console.SetVisible(true);
	ASSERT_EQ(console.GetHwnd(), console.GetViewHwnd(ids::DebugConsole));
	EXPECT_EQ(nullptr, console.GetViewHwnd(ids::DebugVariables));
	const auto text = ::GetDlgItem(console.GetHwnd(), 15);
	const auto selector = ::GetDlgItem(console.GetHwnd(), 6);
	ASSERT_NE(nullptr, text);
	ASSERT_NE(nullptr, selector);
	EXPECT_NE(std::wstring::npos, ControlText(text).find(L"early-1"));
	EXPECT_NE(0L, ::GetWindowLongW(text, GWL_STYLE) & ES_READONLY);
	console.SetVisible(false);
	ASSERT_TRUE(sidebar.StartSelected());
	(void)service.Poll();
	console.Refresh();
	console.SetVisible(true);
	EXPECT_EQ(2, ::SendMessageW(selector, CB_GETCOUNT, 0, 0));
	EXPECT_NE(std::wstring::npos, ControlText(text).find(L"early-2"));
	EXPECT_EQ(std::wstring::npos, ControlText(text).find(L"early-1"));
	::SendMessageW(selector, CB_SETCURSEL, 0, 0);
	FORWARD_WM_COMMAND(console.GetHwnd(), ::GetDlgCtrlID(selector), selector, CBN_SELCHANGE, ::SendMessageW);
	EXPECT_NE(std::wstring::npos, ControlText(text).find(L"early-1"));
	EXPECT_EQ(std::wstring::npos, ControlText(text).find(L"early-2"));
	console.Close();
	sidebar.Close();
	EXPECT_EQ(2, created);
	EXPECT_EQ(0, closed);
	service.Shutdown();
	EXPECT_EQ(2, closed);
}

} // namespace
