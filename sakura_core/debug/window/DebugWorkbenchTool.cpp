/*! @file
 * @brief Window-local debug controls. No adapter handle or polling timer belongs to a view.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "debug/presentation/DebugWorkbenchTool.h"

#include "CSelectLang.h"
#include "debug/runtime/LocalDebugService.h"
#include "workbench/controls/CInputBoxGeometry.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"

#include <CommCtrl.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <numeric>
#include <optional>
#include <utility>

namespace debug::window {
namespace {

using State = runtime::LocalDebugState;
using Snapshot = runtime::LocalDebugSnapshot;
namespace panes = workbench::viewcontainer;
constexpr wchar_t kClassName[] = L"SakuraDebugWorkbenchTool";
constexpr UINT kStatusTextFlags = DT_NOPREFIX | DT_WORDBREAK | DT_EDITCONTROL;

enum Control {
	Configuration = 1, Start, Continue, Restart, Stop, Session, Status,
	VariablesHeading, Variables, StackHeading, Stack, BreakpointsHeading, Breakpoints,
	ToggleBreakpoint, Transcript, Expression, Count
};

constexpr std::array<Control, 3> headings{ VariablesHeading, StackHeading, BreakpointsHeading };
constexpr std::array<Control, 3> lists{ Variables, Stack, Breakpoints };

std::wstring StateLabel(State state)
{
	switch (state) {
	case State::Starting: return LS(STR_WORKBENCH_DEBUG_STARTING);
	case State::Running: return LS(STR_WORKBENCH_DEBUG_RUNNING);
	case State::Paused: return LS(STR_WORKBENCH_DEBUG_PAUSED);
	case State::Stopping: return LS(STR_WORKBENCH_DEBUG_STOPPING);
	case State::Ended: return LS(STR_WORKBENCH_DEBUG_ENDED);
	case State::Failed: return LS(STR_WORKBENCH_DEBUG_FAILED);
	default: return LS(STR_WORKBENCH_DEBUG_NO_SESSION);
	}
}

std::wstring ReadText(cxx::WindowMessage::Handle control)
{
	const int length = ::GetWindowTextLengthW(control);
	std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
	text.resize(::GetWindowTextW(control, text.data(), length + 1));
	return text;
}

std::wstring Location(std::wstring_view path, int line)
{
	const auto slash = path.find_last_of(L"\\/");
	const auto name = slash == path.npos ? path : path.substr(slash + 1);
	auto result = std::wstring(name) + L":" + std::to_wstring(line);
	if (slash != path.npos) result += L"   " + std::wstring(path.substr(0, slash));
	return result;
}

std::wstring EditLines(std::wstring_view text)
{
	// Native EDIT uses CRLF. Preserve lone CR and replace embedded zeroes
	// for display so one adapter output cannot hide subsequent messages.
	std::wstring result;
	result.reserve(text.size());
	for (wchar_t ch : text) {
		if (ch == L'\n' && (result.empty() || result.back() != L'\r')) result.push_back(L'\r');
		result.push_back(ch ? ch : L'\u2400');
	}
	return result;
}

void SetItems(cxx::WindowMessage::Handle control, const std::vector<std::wstring>& items, int selected, bool combo)
{
	const UINT reset = combo ? CB_RESETCONTENT : LB_RESETCONTENT;
	const UINT append = combo ? CB_ADDSTRING : LB_ADDSTRING;
	const UINT select = combo ? CB_SETCURSEL : LB_SETCURSEL;
	const bool shown = (::GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
	if (shown) ::SendMessageW(control, WM_SETREDRAW, FALSE, 0);
	::SendMessageW(control, reset, 0, 0);
	// The control must receive items in model order. Stop sending at the
	// first failure and never act on a shifted model index.
	const bool inserted = std::accumulate(items.begin(), items.end(), true,
		[control, append](bool ok, const std::wstring& item) {
			return ok && ::SendMessageW(control, append, 0, cxx::WindowMessage::ToLong(item.c_str())) >= 0;
		});
	if (!inserted) ::SendMessageW(control, reset, 0, 0);
	::SendMessageW(control, select, selected, 0);
	if (!combo) {
		const auto dc = ::GetDC(control);
		if (dc) {
			const auto previous = ::SelectObject(dc, reinterpret_cast<HFONT>(::SendMessageW(control, WM_GETFONT, 0, 0)));
			SIZE size{};
			LONG extent = 0;
			for (const auto& item : items) {
				if (::GetTextExtentPoint32W(dc, item.data(), static_cast<int>(item.size()), &size)) {
					extent = (std::max)(extent, size.cx);
				}
			}
			if (previous) ::SelectObject(dc, previous);
			::ReleaseDC(control, dc);
			::SendMessageW(control, LB_SETHORIZONTALEXTENT, extent + 6, 0);
		}
	}
	if (shown) ::SendMessageW(control, WM_SETREDRAW, TRUE, 0);
	::InvalidateRect(control, nullptr, TRUE);
}

} // namespace

struct DebugWorkbenchTool::Impl final {
	Impl(runtime::LocalDebugService& service, DebugSurface surface) : service(service), surface(surface) {}

	Impl(const Impl&) = delete;
	Impl& operator=(const Impl&) = delete;

	~Impl()
	{
		if (background) ::DeleteObject(background);
	}

private:
	friend class DebugWorkbenchTool;

	runtime::LocalDebugService& service;
	const DebugSurface surface;
	LaunchSource launchSource;
	OpenLocation openLocation;
	cxx::WindowMessage::Handle window{};
	std::array<cxx::WindowMessage::Handle, Count> controls{};
	theme::ThemePalette palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont chrome;
	theme::CThemeFont text;
	RECT expressionFrame{};
	int expressionLineHeight{};
	HBRUSH background{};
	unsigned dpi = 96;
	bool closed = false;
	bool visible = false;
	bool sidebarLayoutDirty = true;
	std::array<bool, 3> expanded{ true, true, true };

	// Keep labels and the represented row identities together. Launch payloads
	// are reacquired on Start, never executed from cached selector contents.
	std::wstring folder;
	std::wstring selectedName;
	std::vector<std::wstring> configurations;
	std::wstring launchDiagnostic;
	std::wstring operationDiagnostic;
	Snapshot displayed;
	std::optional<std::size_t> historyIndex;
	std::wstring draft;

	bool IsConsole() const noexcept { return surface == DebugSurface::Console; }
	int Scale(int value) const noexcept { return ::MulDiv(value, static_cast<int>(dpi), 96); }

	COLORREF Background() const noexcept
	{
		return (IsConsole() ? palette.Color(theme::ColorRole::BottomPanel) : palette.Color(theme::ColorRole::SideBar)).ToColorRef();
	}

	void ApplyColors()
	{
		if (const auto brush = ::CreateSolidBrush(Background())) {
			if (background) ::DeleteObject(background);
			background = brush;
		}
		if (window) ::RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
	}

	void UpdateFonts()
	{
		(void)chrome.Recreate(theme::ThemeFontKind::Chrome, dpi);
		(void)text.Recreate(theme::ThemeFontKind::Editor, dpi);
		if (IsConsole()) expressionLineHeight = workbench::controls::MeasureTextLineHeight(window, text.Get());
		for (int i = 1; i < Count; ++i) {
			if (!controls[i]) continue;
			const auto font = (i == Transcript || i == Expression) ? text.Get() : chrome.Get();
			SetWindowFont(controls[i], font, IsConsole());
		}
	}

	bool CreateControls(HINSTANCE instance)
	{
		auto add = [&](Control id, LPCWSTR type, DWORD style) {
			const auto visibility = IsConsole() ? WS_VISIBLE : 0;
			controls[id] = ::CreateWindowExW(0, type, L"", WS_CHILD | WS_CLIPSIBLINGS | visibility | style,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
			return controls[id] != nullptr;
		};
		constexpr auto dropdown = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP;
		constexpr auto button = BS_OWNERDRAW | WS_TABSTOP;
		if (!IsConsole()) {
			if (!add(Start, L"BUTTON", button) || !add(Configuration, L"COMBOBOX", dropdown)) return false;
			for (auto id : { Continue, Restart, Stop }) {
				if (!add(id, L"BUTTON", button)) return false;
			}
			if (!add(Session, L"COMBOBOX", dropdown) || !add(Status, L"STATIC", SS_OWNERDRAW)) return false;
			for (std::size_t i = 0; i < lists.size(); ++i) {
				if (!add(headings[i], L"BUTTON", button)) return false;
				if (lists[i] == Breakpoints && !add(ToggleBreakpoint, L"BUTTON", button)) return false;
				if (!add(lists[i], L"LISTBOX", WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT))
					return false;
			}
			return true;
		} else {
			if (!add(Transcript, L"EDIT", ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL | WS_TABSTOP)
				|| !add(Expression, L"EDIT", WS_TABSTOP | ES_AUTOHSCROLL)) return false;
			::SendMessageW(controls[Transcript], EM_SETLIMITTEXT, 0, 0);
			::SendMessageW(controls[Expression], EM_SETLIMITTEXT, 16384, 0);
		}
		return add(Session, L"COMBOBOX", dropdown) && add(Status, L"STATIC", SS_NOPREFIX | SS_EDITCONTROL);
	}

	void Arrange()
	{
		RECT rect{};
		if (!window || !::GetClientRect(window, &rect)) return;
		if (!IsConsole()) {
			ArrangeSidebar(static_cast<int>(rect.right), static_cast<int>(rect.bottom));
			return;
		}
		const int gap = Scale(4);
		const int width = (std::max)(0, static_cast<int>(rect.right) - 2 * gap);
		const int height = static_cast<int>(rect.bottom);
		const int row = Scale(26);
		int top = gap;
		auto place = [&](Control id, int x, int y, int w, int h) {
			if (!controls[id]) return;
			::SetWindowPos(controls[id], nullptr, x, y, (std::max)(0, w), (std::max)(0, h),
				SWP_NOZORDER | SWP_NOACTIVATE);
		};
		::ShowWindow(controls[Session], displayed.sessions.empty() ? SW_HIDE : SW_SHOWNA);
		if (displayed.sessions.empty()) {
			place(Status, gap, top + gap, width, row);
			top += row + gap;
		} else if (width >= Scale(420)) {
			const int selector = (std::min)(width / 2, Scale(320));
			place(Session, gap, top, selector, row * 9);
			place(Status, selector + 2 * gap, top, width - selector - gap, row + gap);
			top += row + gap;
		} else {
			place(Session, gap, top, width, row * 9);
			top += row + gap;
			place(Status, gap, top, width, Scale(36));
			top += Scale(36) + gap;
		}
		const int inputTop = (std::max)(0, height - row - gap);
		place(Transcript, gap, top, width, inputTop - top - gap);
		expressionFrame = { gap, inputTop, gap + width, inputTop + row };
		const auto line = workbench::controls::CenterSingleLineEditor(
			expressionFrame, expressionLineHeight, Scale(5), Scale(16));
		place(Expression, line.left, line.top, line.right - line.left, line.bottom - line.top);
		::InvalidateRect(window, nullptr, TRUE);
	}

	int MeasureStatus(int width) const
	{
		const auto label = ReadText(controls[Status]);
		RECT bounds{ 0, 0, width, 0 };
		if (const auto dc = ::GetDC(window)) {
			const auto previous = ::SelectObject(dc, chrome.Get());
			::DrawTextW(dc, label.c_str(), -1, &bounds, kStatusTextFlags | DT_CALCRECT);
			if (previous) ::SelectObject(dc, previous);
			::ReleaseDC(window, dc);
		}
		return (std::max)(Scale(18), static_cast<int>(bounds.bottom));
	}

	void ArrangeSidebar(int width, int height)
	{
		if (!controls[Status]) return;
		sidebarLayoutDirty = false;
		std::array<RECT, Count> bounds{};
		const bool hasLaunch = !configurations.empty();
		const bool hasSession = !displayed.sessions.empty();
		const int inset = Scale(panes::kViewPaneRowInsetDip);
		const int gap = Scale(4);
		const int row = Scale(26);
		const int header = Scale(panes::kViewPaneHeaderDip);
		const int innerWidth = (std::max)(0, width - 2 * inset);
		int top = Scale(8);
		auto place = [&](Control id, int left, int y, int w, int h) {
			if (w > 0 && h > 0) bounds[id] = { left, y, left + w, y + h };
		};
		if (hasLaunch) {
			const int button = (std::min)(Scale(64), innerWidth / 3);
			place(Start, inset, top, button, row);
			place(Configuration, inset + button + gap, top, innerWidth - button - gap, row * 9);
			top += row + gap;
		}
		const int statusHeight = MeasureStatus(innerWidth);
		place(Status, inset, top + gap, innerWidth, statusHeight);
		top += statusHeight + 2 * gap;
		if (hasSession) {
			place(Session, inset, top, innerWidth, row * 9);
			top += row + gap;
			if (::IsWindowEnabled(controls[Continue]) || ::IsWindowEnabled(controls[Restart]) || ::IsWindowEnabled(controls[Stop])) {
				const int buttonsWidth = (std::max)(0, innerWidth - gap * 2);
				for (const auto id : { Continue, Restart, Stop }) {
					const int index = id - Continue;
					const int left = index * buttonsWidth / 3;
					place(id, inset + left + index * gap, top, (index + 1) * buttonsWidth / 3 - left, row);
				}
				top += row + gap;
			}
		}
		const auto first = hasLaunch || hasSession ? std::size_t{ 0 } : lists.size() - 1;
		const int actionHeight = row + 2 * gap;
		const std::array<panes::ViewPaneSize, 3> sizes{{
			{ !expanded[0], 40, 0 }, { !expanded[1], 30, 0 }, { !expanded[2], 20 + actionHeight, actionHeight },
		}};
		const auto stack = panes::BuildViewPaneStackLayout(std::span(sizes).subspan(first),
			(std::max)(0, height - top), header);
		for (std::size_t i = first; i < lists.size() && stack.Valid(); ++i) {
			const auto& frame = stack.Panes()[i - first];
			place(headings[i], 0, top + frame.Top(), width, header);
			if (!expanded[i]) continue;
			int bodyTop = frame.HeaderBottom();
			if (lists[i] == Breakpoints) {
				place(ToggleBreakpoint, inset, top + bodyTop + gap, innerWidth, row);
				bodyTop += actionHeight;
			}
			place(lists[i], 0, top + bodyTop, width, frame.Bottom() - bodyTop);
		}

		// Position and show style commit together. Repaint the parent and all
		// children after the batch so no old body survives a pane collapse.
		const auto focus = ::GetFocus();
		const auto flags = [](const RECT& rect) {
			return SWP_NOREDRAW | SWP_NOACTIVATE | SWP_NOZORDER |
				(::IsRectEmpty(&rect) ? SWP_HIDEWINDOW : SWP_SHOWWINDOW);
		};
		HDWP batch = ::BeginDeferWindowPos(Count - 1);
		for (int i = 1; i < Count && batch; ++i) {
			if (!controls[i]) continue;
			const auto& rect = bounds[i];
			batch = ::DeferWindowPos(batch, controls[i], nullptr, rect.left, rect.top,
				rect.right - rect.left, rect.bottom - rect.top, flags(rect));
		}
		if (!batch || !::EndDeferWindowPos(batch)) {
			for (int i = 1; i < Count; ++i) {
				if (!controls[i]) continue;
				const auto& rect = bounds[i];
				::SetWindowPos(controls[i], nullptr, rect.left, rect.top,
					rect.right - rect.left, rect.bottom - rect.top, flags(rect));
			}
		}
		if (focus && ::IsChild(window, focus) && !::IsWindowVisible(focus) && ::IsWindowVisible(window)) {
			::SetFocus(controls[headings[first]]);
		}
		::RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
	}

	void Labels()
	{
		::SetWindowTextW(window, LS(IsConsole() ? STR_WORKBENCH_PANEL_DEBUG_CONSOLE : STR_WORKBENCH_DEBUG_TITLE));
		if (IsConsole()) {
			::SendMessageW(controls[Expression], EM_SETCUEBANNER, FALSE,
				cxx::WindowMessage::ToLong(LS(STR_WORKBENCH_DEBUG_EVALUATE)));
			return;
		}
		::SetWindowTextW(controls[Start], LS(STR_WORKBENCH_DEBUG_START));
		::SetWindowTextW(controls[Continue], LS(STR_WORKBENCH_DEBUG_CONTINUE));
		::SetWindowTextW(controls[Restart], LS(STR_WORKBENCH_DEBUG_RESTART));
		::SetWindowTextW(controls[Stop], LS(STR_WORKBENCH_DEBUG_STOP));
		::SetWindowTextW(controls[ToggleBreakpoint], LS(STR_WORKBENCH_DEBUG_TOGGLE_BREAKPOINT));
		::SetWindowTextW(controls[VariablesHeading], LS(STR_WORKBENCH_DEBUG_VARIABLES));
		::SetWindowTextW(controls[StackHeading], LS(STR_WORKBENCH_DEBUG_CALL_STACK));
		::SetWindowTextW(controls[BreakpointsHeading], LS(STR_WORKBENCH_DEBUG_BREAKPOINTS));
	}

	void DrawButton(const DRAWITEMSTRUCT& item) const
	{
		const auto section = std::find(headings.begin(), headings.end(), static_cast<Control>(item.CtlID));
		const bool heading = section != headings.end();
		const auto previousFont = ::SelectObject(item.hDC, chrome.Get());
		const auto label = ReadText(item.hwndItem);
		const bool primary = !heading && (item.itemState & ODS_DISABLED) == 0
			&& (item.CtlID == Start || item.CtlID == Continue);
		const auto color = heading ? palette.Color(theme::ColorRole::SideBar) : primary
			? ((item.itemState & ODS_SELECTED) ? palette.Color(theme::ColorRole::ButtonHoverBackground) : palette.Color(theme::ColorRole::ButtonBackground)) : palette.Color(theme::ColorRole::Raised);
		const auto foreground = (item.itemState & ODS_DISABLED) ? palette.Color(theme::ColorRole::DisabledText)
			: (primary ? palette.Color(theme::ColorRole::ButtonForeground) : palette.Color(theme::ColorRole::PrimaryText));
		const auto brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
		::SetDCBrushColor(item.hDC, color.ToColorRef());
		::FillRect(item.hDC, &item.rcItem, brush);
		RECT content = item.rcItem;
		if (heading) {
			panes::PaintViewPaneHeader(item.hDC, content, label, !expanded[section - headings.begin()],
				true, dpi, palette);
		} else {
			::SetTextColor(item.hDC, foreground.ToColorRef());
			::SetBkMode(item.hDC, TRANSPARENT);
			::DrawTextW(item.hDC, label.c_str(), -1, &content,
				DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | DT_CENTER);
		}
		if (::GetFocus() == item.hwndItem && !(item.itemState & ODS_NOFOCUSRECT)) {
			::SetDCBrushColor(item.hDC, palette.Color(theme::ColorRole::Accent).ToColorRef());
			::FrameRect(item.hDC, &item.rcItem, brush);
		}
		if (previousFont) ::SelectObject(item.hDC, previousFont);
	}

	void DrawStatus(const DRAWITEMSTRUCT& item) const
	{
		const auto font = ::SelectObject(item.hDC, chrome.Get());
		::FillRect(item.hDC, &item.rcItem, background);
		::SetTextColor(item.hDC, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		::SetBkMode(item.hDC, TRANSPARENT);
		auto bounds = item.rcItem;
		const auto label = ReadText(item.hwndItem);
		::DrawTextW(item.hDC, label.c_str(), -1, &bounds, kStatusTextFlags);
		if (font) ::SelectObject(item.hDC, font);
	}

	void ReadLaunchOptions(const DebugLaunchContext& source)
	{
		const auto previous = selectedName;
		std::vector<std::wstring> names;
		names.reserve(source.configurations.size());
		std::ranges::transform(source.configurations, std::back_inserter(names), &launch::LaunchConfiguration::Name);
		const bool sameFolder = folder == source.workspaceFolder;
		const auto found = std::find(names.begin(), names.end(), selectedName);
		const auto index = sameFolder && found != names.end() ? static_cast<int>(found - names.begin()) : 0;
		selectedName = names.empty() ? std::wstring{} : names[index];
		if (controls[Configuration] && (!sameFolder || names != configurations || previous != selectedName
			|| (!names.empty() && ::SendMessageW(controls[Configuration], CB_GETCOUNT, 0, 0) == 0))) {
			SetItems(controls[Configuration], names, index, true);
		}
		sidebarLayoutDirty |= configurations.empty() != names.empty();
		configurations = std::move(names);
		folder = source.workspaceFolder;
		launchDiagnostic = source.diagnostic;
		if (configurations.empty() && launchDiagnostic.empty()) launchDiagnostic = LS(STR_WORKBENCH_DEBUG_NO_CONFIG);
		if (controls[Start]) ::EnableWindow(controls[Start], !configurations.empty());
	}

	void ReloadConfigurations()
	{
		if (!IsConsole()) ReadLaunchOptions(launchSource ? launchSource() : DebugLaunchContext{});
	}

	bool Launch()
	{
		if (closed || IsConsole() || !launchSource) return false;
		const auto previous = selectedName;
		const auto previousFolder = folder;
		const auto source = launchSource();
		ReadLaunchOptions(source);
		operationDiagnostic.clear();
		if (!previous.empty() && (previous != selectedName || previousFolder != folder)) {
			operationDiagnostic = LS(STR_WORKBENCH_DEBUG_CHANGED);
			Render();
			return false;
		}
		const auto choice = std::find_if(source.configurations.begin(), source.configurations.end(),
			[&](const auto& config) { return config.Name() == selectedName; });
		if (choice == source.configurations.end()) {
			Render();
			return false;
		}
		return Result(service.Start(*choice, source.workspaceFolder, source.activeFile));
	}

	bool Toggle()
	{
		if (closed || IsConsole() || !launchSource) return false;
		auto source = launchSource();
		if (source.activeFile.empty() || source.line <= 0) {
			operationDiagnostic = LS(STR_WORKBENCH_DEBUG_NO_FILE);
			Render();
			return false;
		}
		if (!Result(service.ToggleBreakpoint(source.activeFile, source.line))) return false;
		if (visible) {
			const auto current = std::find_if(displayed.breakpoints.begin(), displayed.breakpoints.end(),
				[&](const auto& bp) {
					return bp.line == source.line &&
						::CompareStringOrdinal(bp.path.c_str(), -1, source.activeFile.c_str(), -1, TRUE) == CSTR_EQUAL;
				});
			if (current != displayed.breakpoints.end()) {
				if (!expanded.back()) {
					expanded.back() = true;
					::InvalidateRect(controls[BreakpointsHeading], nullptr, TRUE);
					Arrange();
				}
				::SendMessageW(controls[Breakpoints], LB_SETCURSEL, current - displayed.breakpoints.begin(), 0);
			}
		}
		return true;
	}

	bool Result(bool accepted)
	{
		operationDiagnostic.clear();
		if (!accepted && service.Snapshot().diagnostic.empty()) operationDiagnostic = LS(STR_WORKBENCH_DEBUG_REJECTED);
		Render();
		return accepted;
	}

	void RenderSessions(const Snapshot& next, bool relabel)
	{
		const bool same = !relabel && displayed.activeSessionId == next.activeSessionId &&
			std::equal(next.sessions.begin(), next.sessions.end(), displayed.sessions.begin(), displayed.sessions.end(),
				[](const auto& a, const auto& b) { return a.id == b.id && a.name == b.name && a.state == b.state; });
		if (same && ::SendMessageW(controls[Session], CB_GETCOUNT, 0, 0) != 0) return;
		std::vector<std::wstring> names;
		int active = -1;
		for (const auto& session : next.sessions) {
			if (next.activeSessionId == session.id) active = static_cast<int>(names.size());
			const auto name = session.name.empty() ? std::wstring(LS(STR_WORKBENCH_DEBUG_SESSION)) : session.name;
			names.push_back(name + L" #" + std::to_wstring(session.id) + L" (" + StateLabel(session.state) + L")");
		}
		if (names.empty()) {
			names.emplace_back(LS(STR_WORKBENCH_DEBUG_NO_SESSION));
			active = 0;
		}
		SetItems(controls[Session], names, active, true);
		::EnableWindow(controls[Session], next.sessions.size() > 1);
	}

	void RenderSidebar(const Snapshot& next, bool relabel)
	{
		sidebarLayoutDirty |= displayed.state != next.state || displayed.sessions.empty() != next.sessions.empty();
		const bool paused = next.state == State::Paused;
		const bool running = paused || next.state == State::Running;
		::EnableWindow(controls[Continue], paused);
		::EnableWindow(controls[Stop], running || next.state == State::Starting);
		::EnableWindow(controls[Restart], running || next.state == State::Ended || next.state == State::Failed);

		std::vector<std::wstring> rows;
		if (relabel || displayed.state != next.state || !std::equal(next.breakpoints.begin(), next.breakpoints.end(), displayed.breakpoints.begin(),
			displayed.breakpoints.end(), [](const auto& a, const auto& b) {
				return a.path == b.path && a.line == b.line && a.verified == b.verified;
			})) {
			for (const auto& bp : next.breakpoints) {
				auto row = bp.verified ? std::wstring(L"\u25CF ") : std::wstring(L"\u25CB ");
				row += Location(bp.path, bp.line);
				if (!bp.verified && running) row += L" (" + std::wstring(LS(STR_WORKBENCH_DEBUG_UNVERIFIED)) + L")";
				rows.push_back(std::move(row));
			}
			SetItems(controls[Breakpoints], rows, -1, false);
		}
		// Console output does not disturb the user's selection in stack or variables.
		if (displayed.activeFrameId != next.activeFrameId ||
			!std::equal(next.frames.begin(), next.frames.end(), displayed.frames.begin(), displayed.frames.end(),
				[](const auto& a, const auto& b) {
					return a.id == b.id && a.path == b.path && a.name == b.name && a.line == b.line;
				})) {
			rows.clear();
			int selected = -1;
			for (const auto& frame : next.frames) {
				if (frame.id == next.activeFrameId) selected = static_cast<int>(rows.size());
				rows.push_back(frame.path.empty() ? frame.name : frame.name + L"   " + Location(frame.path, frame.line));
			}
			SetItems(controls[Stack], rows, selected, false);
		}
		if (!std::equal(next.variables.begin(), next.variables.end(), displayed.variables.begin(), displayed.variables.end(),
			[](const auto& a, const auto& b) { return a.name == b.name && a.value == b.value && a.scope == b.scope; })) {
			rows.clear();
			rows.reserve(next.variables.size());
			std::ranges::transform(next.variables, std::back_inserter(rows), [](const auto& variable) {
				return variable.scope + L"   " + variable.name + L" = " + variable.value;
			});
			SetItems(controls[Variables], rows, -1, false);
		}
	}

	void RenderConsole(const Snapshot& next)
	{
		const auto input = controls[Expression];
		const auto output = controls[Transcript];
		const bool switched = next.activeSessionId != displayed.activeSessionId;
		if (switched || next.history != displayed.history) {
			historyIndex.reset();
			draft.clear();
			if (switched) ::SetWindowTextW(input, L"");
		}
		const bool paused = next.state == State::Paused;
		const bool enableInputFocus = paused && !::IsWindowEnabled(input) && ::GetFocus() == output;
		::EnableWindow(input, paused);
		if (enableInputFocus) ::SetFocus(input);
		if (!switched && next.transcript == displayed.transcript) return;

		DWORD begin = 0, end = 0;
		::SendMessageW(output, EM_GETSEL, cxx::WindowMessage::ToWord(&begin), cxx::WindowMessage::ToLong(&end));
		const auto first = ::SendMessageW(output, EM_GETFIRSTVISIBLELINE, 0, 0);
		SCROLLINFO scroll{ sizeof(scroll), SIF_POS | SIF_PAGE | SIF_RANGE };
		const bool bottom = switched || (begin == end && (!::GetScrollInfo(output, SB_VERT, &scroll)
			|| scroll.nPos + static_cast<int>(scroll.nPage) >= scroll.nMax));
		const bool append = !switched && next.transcript.starts_with(displayed.transcript)
			&& !displayed.transcript.ends_with(L'\r');
		const auto update = EditLines(std::wstring_view(next.transcript).substr(append ? displayed.transcript.size() : 0));
		if (append) {
			const auto oldLength = ::GetWindowTextLengthW(output);
			::SendMessageW(output, EM_SETSEL, oldLength, oldLength);
			::SendMessageW(output, EM_REPLACESEL, FALSE, cxx::WindowMessage::ToLong(update.c_str()));
			if (::GetWindowTextLengthW(output) != oldLength + static_cast<int>(update.size())) {
				::SetWindowTextW(output, EditLines(next.transcript).c_str());
			}
		} else {
			::SetWindowTextW(output, update.c_str());
		}
		if (bottom) {
			const auto length = ::GetWindowTextLengthW(output);
			::SendMessageW(output, EM_SETSEL, length, length);
			::SendMessageW(output, EM_SCROLLCARET, 0, 0);
		} else {
			::SendMessageW(output, EM_SETSEL, begin, end);
			::SendMessageW(output, EM_LINESCROLL, 0, first - ::SendMessageW(output, EM_GETFIRSTVISIBLELINE, 0, 0));
		}
	}

	void Render(bool relabel = false)
	{
		if (!window || closed || !visible) return;
		auto next = service.Snapshot();
		if (next.activeSessionId != displayed.activeSessionId) operationDiagnostic.clear();
		RenderSessions(next, relabel);
		std::wstring label = operationDiagnostic;
		if (label.empty()) label = next.diagnostic;
		if (label.empty() && !IsConsole()) label = launchDiagnostic;
		if (label.empty() && IsConsole() && next.pendingEvaluations) label = LS(STR_WORKBENCH_DEBUG_BUSY);
		if (label.empty()) label = StateLabel(next.state);
		if (label != ReadText(controls[Status])) {
			const bool defer = !IsConsole() && (::GetWindowLongPtrW(controls[Status], GWL_STYLE) & WS_VISIBLE) != 0;
			if (defer) ::SendMessageW(controls[Status], WM_SETREDRAW, FALSE, 0);
			::SetWindowTextW(controls[Status], label.c_str());
			if (defer) ::SendMessageW(controls[Status], WM_SETREDRAW, TRUE, 0);
			sidebarLayoutDirty = true;
		}
		if (IsConsole()) {
			RenderConsole(next);
		} else {
			RenderSidebar(next, relabel);
		}
		const bool sessionVisibilityChanged = IsConsole() && (relabel ||
			displayed.sessions.empty() != next.sessions.empty());
		displayed = std::move(next);
		if (IsConsole() ? sessionVisibilityChanged : sidebarLayoutDirty) Arrange();
	}

	bool IsCurrent() const
	{
		// A queued window message can be older than a session switch in the sibling projection.
		return displayed.activeSessionId == service.Snapshot().activeSessionId;
	}

	void VisitSelection(Control id, bool remove)
	{
		const auto index = static_cast<std::size_t>(::SendMessageW(controls[id], LB_GETCURSEL, 0, 0));
		if (id == Stack && index < displayed.frames.size()) {
			const auto frame = displayed.frames[index];
			const auto current = service.Snapshot();
			if (current.activeSessionId != displayed.activeSessionId ||
				!std::any_of(current.frames.begin(), current.frames.end(), [&](const auto& row) {
					return row.id == frame.id && row.path == frame.path && row.line == frame.line;
				})) {
				Render();
				return;
			}
			if (!Result(service.SelectFrame(frame.id))) return;
			if (openLocation && !frame.path.empty() && frame.line > 0) openLocation(frame.path, frame.line);
		} else if (id == Breakpoints && index < displayed.breakpoints.size()) {
			const auto bp = displayed.breakpoints[index];
			if (remove) {
				const auto current = service.Snapshot();
				if (std::any_of(current.breakpoints.begin(), current.breakpoints.end(), [&](const auto& candidate) {
					return candidate.line == bp.line && candidate.path == bp.path;
				})) Result(service.ToggleBreakpoint(bp.path, bp.line));
			} else if (openLocation) {
				openLocation(bp.path, bp.line);
			}
		}
	}

	bool InputKey(cxx::WindowMessage::Word key)
	{
		if (key != VK_RETURN && key != VK_UP && key != VK_DOWN) return false;
		if (!IsCurrent() || displayed.state != State::Paused) {
			Render();
			return true;
		}
		auto input = controls[Expression];
		if (key == VK_RETURN) {
			const auto expression = ReadText(input);
			if (!expression.empty() && Result(service.Evaluate(expression))) {
				historyIndex.reset();
				draft.clear();
				::SetWindowTextW(input, L"");
			}
			return true;
		}
		if (key == VK_UP) {
			if (displayed.history.empty()) return true;
			if (!historyIndex) {
				draft = ReadText(input);
				historyIndex = displayed.history.size();
			}
			if (*historyIndex > 0) --*historyIndex;
		} else {
			if (!historyIndex) return true;
			if (++*historyIndex >= displayed.history.size()) historyIndex.reset();
		}
		const auto& value = historyIndex ? displayed.history[*historyIndex] : draft;
		::SetWindowTextW(input, value.c_str());
		::SendMessageW(input, EM_SETSEL, value.size(), value.size());
		return true;
	}

	void Command(Control id, WORD code)
	{
		if (id == Configuration && code == CBN_DROPDOWN) {
			ReloadConfigurations();
			Render();
		} else if (id == Configuration && code == CBN_SELCHANGE) {
			const auto index = static_cast<std::size_t>(::SendMessageW(controls[id], CB_GETCURSEL, 0, 0));
			if (index < configurations.size()) selectedName = configurations[index];
			operationDiagnostic.clear();
			Render();
		} else if (id == Session && code == CBN_SELCHANGE) {
			const auto index = static_cast<std::size_t>(::SendMessageW(controls[id], CB_GETCURSEL, 0, 0));
			if (index < displayed.sessions.size()) Result(service.SelectSession(displayed.sessions[index].id));
		} else if ((id == Stack && code == LBN_SELCHANGE) || (id == Breakpoints && code == LBN_DBLCLK)) {
			VisitSelection(id, false);
		} else if (code == BN_CLICKED) {
			if ((id == Continue || id == Stop || id == Restart) && !IsCurrent()) {
				Render();
				return;
			}
			switch (id) {
			case Start: Launch(); break;
			case Continue: Result(service.Continue()); break;
			case Restart: Result(service.Restart()); break;
			case Stop: Result(service.Stop()); break;
			case ToggleBreakpoint: Toggle(); break;
			default:
				for (std::size_t i = 0; i < headings.size(); ++i) {
					if (headings[i] != id) continue;
					expanded[i] = !expanded[i];
					::InvalidateRect(controls[id], nullptr, TRUE);
					Arrange();
					break;
				}
				break;
			}
		}
	}

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle hwnd, UINT msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
	{
		auto* self = reinterpret_cast<Impl*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (msg == WM_NCCREATE) {
			self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
			self->window = hwnd;
			::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		}
		if (!self) return ::DefWindowProcW(hwnd, msg, wParam, lParam);
		return platform::foundation::CallbackBoundary::Invoke([&]() -> LRESULT {
			switch (msg) {
			case WM_NCDESTROY:
				::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
				self->controls.fill(nullptr);
				self->window = nullptr;
				self->closed = true;
				break;
			case WM_COMMAND:
				if (LOWORD(wParam) == Expression && (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS))
					::InvalidateRect(hwnd, &self->expressionFrame, TRUE);
				if (LOWORD(wParam) > 0 && LOWORD(wParam) < Count && lParam &&
					GET_WM_COMMAND_HWND(wParam, lParam) == self->controls[LOWORD(wParam)]) {
					self->Command(static_cast<Control>(LOWORD(wParam)), HIWORD(wParam));
					return 0;
				}
				break;
			case WM_DRAWITEM:
				if (const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam)) {
					if (item->CtlType == ODT_BUTTON) {
						self->DrawButton(*item);
						return TRUE;
					}
					if (item->CtlType == ODT_STATIC && item->hwndItem == self->controls[Status]) {
						self->DrawStatus(*item);
						return TRUE;
					}
				}
				break;
			case WM_ERASEBKGND:
				if (self->background) {
					RECT rect{};
					::GetClientRect(hwnd, &rect);
					::FillRect(reinterpret_cast<HDC>(wParam), &rect, self->background);
					if (self->IsConsole()) {
						const auto dc = reinterpret_cast<HDC>(wParam);
						const auto brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
						const auto previous = ::SetDCBrushColor(dc, self->palette.Color(theme::ColorRole::InputBackground).ToColorRef());
						::FillRect(dc, &self->expressionFrame, brush);
						const bool focused = ::GetFocus() == self->controls[Expression];
						::SetDCBrushColor(dc, (focused ? self->palette.Color(theme::ColorRole::Accent) : self->palette.Color(theme::ColorRole::InputBorder)).ToColorRef());
						::FrameRect(dc, &self->expressionFrame, brush);
						::SetDCBrushColor(dc, previous);
					}
					return TRUE;
				}
				break;
			// Owner-drawn buttons erase with this brush before WM_DRAWITEM.
			case WM_CTLCOLORBTN:
			case WM_CTLCOLORLISTBOX:
			case WM_CTLCOLOREDIT:
			case WM_CTLCOLORSTATIC:
				if (self->background) {
					const auto dc = reinterpret_cast<HDC>(wParam);
					::SetTextColor(dc, self->palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
					if (self->IsConsole() && cxx::WindowMessage::Sender(lParam) == self->controls[Expression]) {
						::SetBkColor(dc, self->palette.Color(theme::ColorRole::InputBackground).ToColorRef());
						::SetDCBrushColor(dc, self->palette.Color(theme::ColorRole::InputBackground).ToColorRef());
						return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
					}
					::SetBkColor(dc, self->Background());
					return reinterpret_cast<LRESULT>(self->background);
				}
				break;
			}
			return ::DefWindowProcW(hwnd, msg, wParam, lParam);
		}, [&]() -> LRESULT {
			// A workbench callback must not unwind through USER32.
			if (self->controls[Status]) ::SetWindowTextW(self->controls[Status], LS(STR_WORKBENCH_DEBUG_REJECTED));
			return 0;
		});
	}
};

DebugWorkbenchTool::DebugWorkbenchTool(runtime::LocalDebugService& service, DebugSurface surface)
	: m_impl(std::make_unique<Impl>(service, surface))
{
}

DebugWorkbenchTool::~DebugWorkbenchTool() { Close(); }

bool DebugWorkbenchTool::Create(cxx::WindowMessage::Handle parent)
{
	auto& view = *m_impl;
	if (!::IsWindow(parent) || view.closed || view.window) return false;
	auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (!instance) instance = ::GetModuleHandleW(nullptr);
	WNDCLASSEXW wc{ sizeof(wc) };
	wc.hInstance = instance;
	wc.lpfnWndProc = &Impl::WindowProc;
	wc.lpszClassName = kClassName;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	if (!::RegisterClassExW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
	if (!::CreateWindowExW(WS_EX_CONTROLPARENT, kClassName, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
		0, 0, 0, 0, parent, nullptr, instance, &view)) return false;
	if (!view.CreateControls(instance)) {
		::DestroyWindow(view.window);
		view.closed = false;
		return false;
	}
	view.ApplyColors();
	view.UpdateFonts();
	view.Labels();
	return true;
}

void DebugWorkbenchTool::Layout(const RECT& rect, unsigned int dpi)
{
	auto& view = *m_impl;
	if (!view.window) return;
	if (dpi == 0) dpi = 96;
	if (view.dpi != dpi) {
		view.dpi = dpi;
		view.UpdateFonts();
	}
	::SetWindowPos(view.window, nullptr, rect.left, rect.top,
		(std::max)(0L, rect.right - rect.left), (std::max)(0L, rect.bottom - rect.top),
		SWP_NOACTIVATE | SWP_NOZORDER | (view.IsConsole() ? 0 : SWP_NOREDRAW));
	view.Arrange();
}

void DebugWorkbenchTool::Activate()
{
	auto& view = *m_impl;
	if (!view.window) return;
	if (!view.visible) SetVisible(true);
	else {
		view.ReloadConfigurations();
		view.Render();
	}
	if (view.IsConsole()) {
		::SetFocus(view.controls[::IsWindowEnabled(view.controls[Expression]) ? Expression : Transcript]);
	} else {
		::SetFocus(view.controls[!view.configurations.empty() ? Configuration :
			view.displayed.sessions.empty() ? BreakpointsHeading : VariablesHeading]);
	}
}

void DebugWorkbenchTool::Deactivate()
{
	// Focus and visibility are projected independently by the page host.
	// Neither transition interrupts a session or a pending evaluation.
}

bool DebugWorkbenchTool::PreTranslateMessage(MSG& message)
{
	auto& view = *m_impl;
	if (!view.visible || message.message != WM_KEYDOWN || !OwnsFocus(message.hwnd)) return false;
	if ((::GetKeyState(VK_CONTROL) & 0x8000) || (::GetKeyState(VK_MENU) & 0x8000)) return false;
	if (message.wParam == VK_TAB) {
		const bool backwards = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
		const auto next = ::GetNextDlgTabItem(view.window, message.hwnd, backwards);
		if (!next) return false;
		::SetFocus(next);
		return true;
	}
	if (message.hwnd == view.controls[Expression]) return view.InputKey(message.wParam);
	if (message.hwnd == view.controls[Breakpoints] && message.wParam == VK_DELETE) {
		view.VisitSelection(Breakpoints, true);
		return true;
	}
	if (message.wParam != VK_RETURN) return false;
	for (const auto id : { Stack, Breakpoints }) {
		if (message.hwnd != view.controls[id]) continue;
		view.VisitSelection(id, false);
		return true;
	}
	constexpr Control buttons[] = { Start, Continue, Stop, Restart, ToggleBreakpoint,
		VariablesHeading, StackHeading, BreakpointsHeading };
	if (!std::ranges::any_of(buttons, [&](Control id) { return message.hwnd == view.controls[id]; })) return false;
	::SendMessageW(message.hwnd, BM_CLICK, 0, 0);
	return true;
}

void DebugWorkbenchTool::Close()
{
	auto& view = *m_impl;
	view.visible = false;
	view.closed = true;
	if (view.window) ::DestroyWindow(view.window);
	view.launchSource = {};
	view.openLocation = {};
	view.displayed = {};
	view.draft.clear();
}

void DebugWorkbenchTool::SetPalette(const theme::ThemePalette& palette)
{
	m_impl->palette = palette;
	m_impl->ApplyColors();
}

void DebugWorkbenchTool::SetLaunchSource(LaunchSource source)
{
	m_impl->launchSource = std::move(source);
	if (m_impl->visible) {
		m_impl->ReloadConfigurations();
		m_impl->Render();
	}
}

void DebugWorkbenchTool::SetOpenLocation(OpenLocation open)
{
	m_impl->openLocation = std::move(open);
}

void DebugWorkbenchTool::SetVisible(bool visible)
{
	auto& view = *m_impl;
	if (!view.window || view.visible == visible) return;
	view.visible = visible;
	if (visible) {
		view.ReloadConfigurations();
		view.Render();
	}
	::ShowWindow(view.window, visible ? SW_SHOWNA : SW_HIDE);
}

void DebugWorkbenchTool::Refresh() { m_impl->Render(); }

void DebugWorkbenchTool::RefreshStrings()
{
	auto& view = *m_impl;
	if (!view.window) return;
	view.Labels();
	if (view.visible) view.ReloadConfigurations();
	view.Render(true);
}

bool DebugWorkbenchTool::StartSelected() { return m_impl->Launch(); }

bool DebugWorkbenchTool::ToggleBreakpointAtCursor() { return m_impl->Toggle(); }

cxx::WindowMessage::Handle DebugWorkbenchTool::GetHwnd() const noexcept { return m_impl->window; }

cxx::WindowMessage::Handle DebugWorkbenchTool::GetViewHwnd(std::string_view viewId) const noexcept
{
	namespace ids = workbench::layout::ids::view;
	if (m_impl->IsConsole()) return viewId == ids::DebugConsole ? m_impl->window : nullptr;
	if (viewId == ids::DebugVariables) return m_impl->controls[Variables];
	if (viewId == ids::DebugCallStack) return m_impl->controls[Stack];
	if (viewId == ids::DebugBreakpoints) return m_impl->controls[Breakpoints];
	return nullptr;
}

bool DebugWorkbenchTool::OwnsFocus(cxx::WindowMessage::Handle focus) const noexcept
{
	return focus && m_impl->window && (m_impl->window == focus || ::IsChild(m_impl->window, focus));
}

} // namespace debug::window
