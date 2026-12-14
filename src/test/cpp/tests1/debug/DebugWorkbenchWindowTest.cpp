/*! @file
 * @brief Native debug views over a host-owned local debug service.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "debug/dap/ILocalDebugAdapter.h"
#include "debug/runtime/LocalDebugService.h"
#include "debug/window/DebugWorkbenchTool.h"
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
		.name = L"Python", .type = L"debugpy", .request = L"launch",
		.raw = { { L"program", std::wstring(source) } },
	};
	return { .configurations = { std::move(config) }, .workspaceFolder = L"C:\\workspace",
		.activeFile = source, .line = 12 };
}

std::wstring ControlText(HWND control)
{
	std::wstring result(static_cast<std::size_t>(::GetWindowTextLengthW(control)) + 1, L'\0');
	result.resize(::GetWindowTextW(control, result.data(), static_cast<int>(result.size())));
	return result;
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

	HWND parent{};
};

TEST_F(DebugWorkbenchWindowTest, SidebarButtonsEraseWithTheThemeBeforeOwnerDraw)
{
	LocalDebugService service;
	DebugWorkbenchTool sidebar(service, DebugSurface::RunAndDebug);
	ASSERT_TRUE(sidebar.Create(parent));
	sidebar.Layout({ 0, 0, 350, 640 }, 96);
	const auto button = ::FindWindowExW(sidebar.GetHwnd(), nullptr, L"BUTTON", nullptr);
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
		::SendMessageW(button, WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc), 0);
		EXPECT_EQ(palette.sideBar.ToColorRef(), ::GetPixel(dc, 0, 0));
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
	::SendMessageW(sidebar.GetHwnd(), WM_COMMAND, MAKEWPARAM(::GetDlgCtrlID(points), LBN_DBLCLK),
		reinterpret_cast<LPARAM>(points));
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
	::SendMessageW(console.GetHwnd(), WM_COMMAND, MAKEWPARAM(::GetDlgCtrlID(selector), CBN_SELCHANGE),
		reinterpret_cast<LPARAM>(selector));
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
