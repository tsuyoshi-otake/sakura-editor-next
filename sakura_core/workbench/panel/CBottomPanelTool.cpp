/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/panel/CBottomPanelTool.h"
#include "CSelectLang.h"
#include "debug/presentation/DebugWorkbenchTool.h"
#include "workbench/controls/CInputBoxGeometry.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "workbench/explorer/ExplorerFileIcon.h"
#include "workbench/icons/CSetiFont.h"
#include "workbench/icons/SetiFileIcon.h"
#include "workbench/icons/SetiIconPainter.h"
#include "workbench/output/OutputServiceTypes.h"
#include "workbench/ports/CPortsTool.h"
#include "workbench/rendering/CGdiBackBuffer.h"
#include "workbench/viewcontainer/CViewContainerPages.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"

#include <CommCtrl.h>
#include <Richedit.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace workbench::panel {
namespace {

using platform::foundation::CallbackBoundary;

template<class Callback>
std::shared_ptr<const Callback> RetainCallback(Callback callback)
{
	return callback ? std::make_shared<const Callback>(std::move(callback)) : nullptr;
}

constexpr wchar_t kWindowClass[] = L"SakuraBottomPanel";
constexpr UINT_PTR kTerminalButton = 100;
constexpr UINT_PTR kProblemsButton = 101;
constexpr UINT_PTR kOutputButton = 102;
constexpr UINT_PTR kDebugConsoleButton = 103;
constexpr UINT_PTR kPortsButton = 104;
constexpr UINT_PTR kProblemsTree = 105;
constexpr UINT_PTR kOutputSelector = 106;
constexpr UINT_PTR kOutputText = 107;
constexpr UINT_PTR kOutputTextSubclassId = 1;
constexpr UINT_PTR kPanelMaximizeButton = 108;
constexpr UINT_PTR kPanelCloseButton = 109;
constexpr UINT_PTR kProblemsFilterEdit = 110;
constexpr UINT_PTR kProblemsFilterBadge = 111;
constexpr UINT_PTR kProblemsFilterButton = 112;
constexpr UINT_PTR kProblemsCollapseAllButton = 113;
constexpr UINT_PTR kProblemsEmptyMessage = 114;
constexpr UINT_PTR kProblemsClearFilters = 115;
constexpr UINT_PTR kOutputFilterEdit = 116;
constexpr UINT_PTR kOutputClearButton = 117;
constexpr UINT_PTR kOutputScrollLockButton = 118;
constexpr UINT_PTR kOutputMoreActionsButton = 119;
constexpr UINT_PTR kOutputFindEdit = 120;
constexpr UINT_PTR kOutputFindCount = 121;
constexpr unsigned int kDefaultDpi = 96;
//! Panel header metrics in DIP. Layout and paint must read the same values:
//! the header rule is the header row's last device rows, so a painter that
//! derives the row from its own copy of the metric can miss the row entirely.
constexpr int kPanelHeaderHeightDip = 34;
constexpr int kOutputSelectorHeightDip = 28;
constexpr int kHeaderRuleThicknessDip = 1;
//! VS Code's Problems tree row height (VirtualDelegate.LINE_HEIGHT) and the
//! `.viewpane-filter-container` body row height when the filter leaves the title.
constexpr int kProblemsRowHeightDip = 22;
constexpr int kProblemsFilterRowHeightDip = 44;
constexpr int kProblemsFilterWidthDipThreshold = 600;
constexpr int kProblemsFilterHeightDipThreshold = 100;
//! The Output view's find widget row and its view-title filter's body row
//! reuse the Problems view's upstream thresholds and row heights.
constexpr int kOutputFindRowHeightDip = 30;
constexpr int kOutputSelectorWidthDip = 200;
//! Upstream's panel-title filter: `.panel > .title .viewpane-filter-container`
//! is 150-200px wide, 400px while it has focus, with a 10px right margin.
constexpr int kOutputTitleFilterMinimumWidthDip = 150;
constexpr int kOutputTitleFilterMaximumWidthDip = 200;
constexpr int kOutputTitleFilterFocusedWidthDip = 400;
constexpr int kOutputTitleFilterMarginDip = 10;
constexpr int kOutputViewActionWidthDip = 28;
constexpr int kOutputViewActionCount = 3;
//! Upstream's output editor `lineDecorationsWidth`.
constexpr int kOutputTextLeftMarginDip = 20;

bool IsPanelTabId(UINT_PTR id) noexcept
{
	return id == kTerminalButton || id == kProblemsButton || id == kOutputButton
		|| id == kDebugConsoleButton || id == kPortsButton;
}

bool IsPanelActionId(UINT_PTR id) noexcept
{
	return id == kPanelMaximizeButton || id == kPanelCloseButton;
}

int Scale(int value, unsigned int dpi) noexcept
{
	return ::MulDiv(value, static_cast<int>(dpi ? dpi : kDefaultDpi), kDefaultDpi);
}

//! Fills the header's bottom rule across one cell of the header row.
//!
//! VS Code paints that edge as part of the title row and lets
//! `panelTitle.activeBorder` replace it under the active tab. The Panel host is
//! a WS_CLIPCHILDREN window and every tab and action button is one of its
//! children, so a rule filled once across the parent's client area is clipped
//! out of every child rectangle and survives only in the gaps between them.
//! Each painter therefore fills its own span, and all of them derive the row
//! from the same clamped header height so the spans meet exactly.
void FillHeaderRule(HDC dc, const RECT& cell, int headerHeight, unsigned int dpi, COLORREF color)
{
	if (dc == nullptr || cell.right <= cell.left) return;
	const int thickness = std::min(std::max(0, headerHeight),
		std::max(1, Scale(kHeaderRuleThicknessDip, dpi)));
	if (thickness <= 0) return;
	RECT rule{ cell.left, cell.bottom - thickness, cell.right, cell.bottom };
	rule.top = std::max(rule.top, cell.top);
	if (rule.top >= rule.bottom) return;
	const HBRUSH brush = ::CreateSolidBrush(color);
	if (brush == nullptr) return;
	::FillRect(dc, &rule, brush);
	::DeleteObject(brush);
}

std::string_view ContainerIdForButtonId(UINT_PTR id) noexcept
{
	switch (id) {
	case kProblemsButton: return containerIds::Problems;
	case kOutputButton: return containerIds::Output;
	case kDebugConsoleButton: return containerIds::DebugConsole;
	case kPortsButton: return containerIds::Ports;
	case kTerminalButton: return containerIds::Terminal;
	default: return {};
	}
}

std::optional<std::string_view> ContainerIdForTab(const BottomPanelTab tab) noexcept
{
	switch (tab) {
	case BottomPanelTab::Problems: return containerIds::Problems;
	case BottomPanelTab::Output: return containerIds::Output;
	case BottomPanelTab::DebugConsole: return containerIds::DebugConsole;
	case BottomPanelTab::Ports: return containerIds::Ports;
	case BottomPanelTab::Terminal: return containerIds::Terminal;
	}
	return std::nullopt;
}

std::optional<BottomPanelTab> TabForContainerId(const std::string_view containerId) noexcept
{
	if (containerId == containerIds::Problems) return BottomPanelTab::Problems;
	if (containerId == containerIds::Output) return BottomPanelTab::Output;
	if (containerId == containerIds::DebugConsole) return BottomPanelTab::DebugConsole;
	if (containerId == containerIds::Ports) return BottomPanelTab::Ports;
	if (containerId == containerIds::Terminal) return BottomPanelTab::Terminal;
	return std::nullopt;
}

bool EnsureClass(HINSTANCE instance)
{
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
	windowClass.lpfnWndProc = CBottomPanelTool::WindowProc;
	windowClass.lpszClassName = kWindowClass;
	return ::RegisterClassExW(&windowClass) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool IsProblemsViewActionId(UINT_PTR id) noexcept
{
	return id == kProblemsFilterButton || id == kProblemsCollapseAllButton;
}

//! The Output view's inline view-title actions (upstream `MenuId.ViewTitle`,
//! group `navigation`): clear-all, the scroll lock toggle, and the `...` menu
//! holding Open Output in Editor / Save Output As...
bool IsOutputViewActionId(UINT_PTR id) noexcept
{
	return id == kOutputClearButton || id == kOutputScrollLockButton
		|| id == kOutputMoreActionsButton;
}

//! Row identity stored on each HTREEITEM's lParam: index into Impl::problemsRows.
enum class ProblemsRowKind : std::uint8_t { Resource, Marker, RelatedInformation };
struct ProblemsRowRef {
	HTREEITEM item{};
	ProblemsRowKind kind{ ProblemsRowKind::Resource };
	std::size_t resource{};
	std::size_t marker{};
	std::size_t related{};
};

[[nodiscard]] COLORREF SeverityIconColor(const theme::ThemePalette& palette,
	const win32::EProblemsPanelSeverity severity) noexcept
{
	switch (severity) {
	case win32::EProblemsPanelSeverity::Error: return palette.Color(theme::ColorRole::Danger).ToColorRef();
	case win32::EProblemsPanelSeverity::Warning: return palette.Color(theme::ColorRole::Warning).ToColorRef();
	case win32::EProblemsPanelSeverity::Information: return palette.Color(theme::ColorRole::Accent).ToColorRef();
	case win32::EProblemsPanelSeverity::Hint: return palette.Color(theme::ColorRole::SecondaryText).ToColorRef();
	}
	return palette.Color(theme::ColorRole::SecondaryText).ToColorRef();
}

[[nodiscard]] std::wstring_view SeverityCodicon(const win32::EProblemsPanelSeverity severity) noexcept
{
	switch (severity) {
	case win32::EProblemsPanelSeverity::Error: return L"error";
	case win32::EProblemsPanelSeverity::Warning: return L"warning";
	case win32::EProblemsPanelSeverity::Information: return L"info";
	case win32::EProblemsPanelSeverity::Hint: return L"info";
	}
	return L"info";
}

[[nodiscard]] std::wstring MarkerLocationText(const win32::ProblemsPanelRange& range)
{
	return L"[Ln " + std::to_wstring(static_cast<std::uint64_t>(range.StartLine()) + 1)
		+ L", Col " + std::to_wstring(static_cast<std::uint64_t>(range.StartColumn()) + 1) + L"]";
}

void DrawTextRuns(HDC dc, RECT bounds, const std::wstring& primary, COLORREF primaryColor,
	const std::wstring& secondary, COLORREF secondaryColor, int gapPx)
{
	if (dc == nullptr || bounds.right <= bounds.left) return;
	const auto previousColor = ::SetTextColor(dc, primaryColor);
	RECT left = bounds;
	if (!secondary.empty()) {
		SIZE primarySize{}, secondarySize{};
		::GetTextExtentPoint32W(dc, primary.data(), static_cast<int>(primary.size()), &primarySize);
		::GetTextExtentPoint32W(dc, secondary.data(), static_cast<int>(secondary.size()), &secondarySize);
		const int available = bounds.right - bounds.left;
		const int primaryWidth = std::max(0, std::min(static_cast<int>(primarySize.cx),
			available - std::min(static_cast<int>(secondarySize.cx) + gapPx, available / 3)));
		left.right = left.left + primaryWidth;
	}
	::DrawTextW(dc, primary.data(), static_cast<int>(primary.size()), &left,
		DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
	if (secondary.empty() || left.right >= bounds.right) {
		::SetTextColor(dc, previousColor);
		return;
	}
	::SetTextColor(dc, secondaryColor);
	RECT right = bounds;
	right.left = std::min(bounds.right, left.right + gapPx);
	::DrawTextW(dc, secondary.data(), static_cast<int>(secondary.size()), &right,
		DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
	::SetTextColor(dc, previousColor);
}

//! Replaces `{0}` and `{1}` in a localized message.
[[nodiscard]] std::wstring FormatProblemsMessage(std::wstring text, std::wstring_view first,
	std::wstring_view second)
{
	const auto replace = [&text](std::wstring_view token, std::wstring_view value) {
		const std::size_t position = text.find(token);
		if (position != std::wstring::npos) text.replace(position, token.size(), value);
	};
	replace(L"{0}", first);
	replace(L"{1}", second);
	return text;
}

//! VS Code's count badge: a rounded pill drawn right after the resource label.
int DrawCountBadge(HDC dc, int left, int top, int rowHeight, const std::wstring& text,
	const theme::ThemePalette& palette, HFONT font)
{
	if (dc == nullptr || text.empty()) return left;
	const auto previousFont = font ? ::SelectObject(dc, font) : nullptr;
	SIZE size{};
	::GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
	const int height = std::max(1, rowHeight - 6);
	const int width = std::max(height, static_cast<int>(size.cx) + 12);
	RECT pill{ left, top + (rowHeight - height) / 2, left + width, top + (rowHeight + height) / 2 };
	const HBRUSH brush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Raised).ToColorRef());
	const HBRUSH previousBrush = brush ? static_cast<HBRUSH>(::SelectObject(dc, brush)) : nullptr;
	const HPEN pen = ::CreatePen(PS_SOLID, 1, palette.Color(theme::ColorRole::Border).ToColorRef());
	const HPEN previousPen = pen ? static_cast<HPEN>(::SelectObject(dc, pen)) : nullptr;
	::RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, height, height);
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
	::DrawTextW(dc, text.data(), static_cast<int>(text.size()), &pill, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	if (previousPen) ::SelectObject(dc, previousPen);
	if (pen) ::DeleteObject(pen);
	if (previousBrush) ::SelectObject(dc, previousBrush);
	if (brush) ::DeleteObject(brush);
	if (previousFont) ::SelectObject(dc, previousFont);
	return pill.right;
}

//! Own the final visibility and geometry for one resize. A failed deferred
//! batch is replayed in full, with identical flags and one caller invalidation.
class PanelPlacementBatch final {
public:
	void Add(cxx::WindowMessage::Handle child, int left, int top, int width, int height, bool visible = true)
	{
		if (!child || m_count >= m_items.size()) return;
		m_items[m_count++].emplace(child, left, top, width, height, visible);
	}

	void Apply() const noexcept
	{
		if (m_count == 0) return;
		auto positions = ::BeginDeferWindowPos(static_cast<int>(m_count));
		for (std::size_t i = 0; positions && i < m_count; ++i) {
			const auto& item = *m_items[i];
			positions = ::DeferWindowPos(positions, item.child, nullptr, item.left, item.top,
				item.width, item.height, item.flags);
		}
		if (positions && ::EndDeferWindowPos(positions)) return;
		for (std::size_t i = 0; i < m_count; ++i) {
			const auto& item = *m_items[i];
			::SetWindowPos(item.child, nullptr, item.left, item.top, item.width, item.height, item.flags);
		}
	}

private:
	struct Placement final {
		Placement(cxx::WindowMessage::Handle window, int x, int y, int cx, int cy, bool visible) noexcept
			: child(window), left(x), top(y), width(std::max(0, cx)), height(std::max(0, cy)),
			  flags(SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS
				  | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW)) {}

		const cxx::WindowMessage::Handle child;
		const int left;
		const int top;
		const int width;
		const int height;
		const UINT flags;
	};
	std::array<std::optional<Placement>, 28> m_items;
	std::size_t m_count = 0;
};

} // namespace

struct CBottomPanelTool::Impl {
	explicit Impl(terminal::TerminalTabManagerDependencies dependencies,
		std::shared_ptr<viewcontainer::IViewContainerPageHostService> retainedPages)
		: terminal(std::make_unique<terminal::CTerminalTool>(std::move(dependencies)))
		, sharedPages(std::move(retainedPages))
	{
	}

private:
	friend class CBottomPanelTool;
	std::unique_ptr<terminal::CTerminalTool> terminal;
	debug::window::DebugWorkbenchTool* console = nullptr;
	ports::CPortsTool* portsTool = nullptr;
	bool portsAvailable = false;
	std::shared_ptr<viewcontainer::IViewContainerPageHostService> sharedPages;
	cxx::WindowMessage::Handle window = nullptr;
	cxx::WindowMessage::Handle terminalButton = nullptr;
	cxx::WindowMessage::Handle problemsButton = nullptr;
	cxx::WindowMessage::Handle outputButton = nullptr;
	cxx::WindowMessage::Handle debugConsoleButton = nullptr;
	cxx::WindowMessage::Handle portsButton = nullptr;
	cxx::WindowMessage::Handle problemsTree = nullptr;
	cxx::WindowMessage::Handle problemsFilterEdit = nullptr;
	cxx::WindowMessage::Handle problemsFilterBadge = nullptr;
	cxx::WindowMessage::Handle problemsFilterButton = nullptr;
	cxx::WindowMessage::Handle problemsCollapseAllButton = nullptr;
	cxx::WindowMessage::Handle problemsEmptyMessage = nullptr;
	cxx::WindowMessage::Handle problemsClearFilters = nullptr;
	cxx::WindowMessage::Handle problemsTooltip = nullptr;
	cxx::WindowMessage::Handle outputSelector = nullptr;
	cxx::WindowMessage::Handle outputText = nullptr;
	cxx::WindowMessage::Handle outputFilterEdit = nullptr;
	cxx::WindowMessage::Handle outputClearButton = nullptr;
	cxx::WindowMessage::Handle outputScrollLockButton = nullptr;
	cxx::WindowMessage::Handle outputMoreActionsButton = nullptr;
	cxx::WindowMessage::Handle outputFindEdit = nullptr;
	cxx::WindowMessage::Handle outputFindCount = nullptr;
	cxx::WindowMessage::Handle maximizeButton = nullptr;
	cxx::WindowMessage::Handle closeButton = nullptr;
	//! Msftedit.dll provides the Output text surface (plain-text Rich Edit).
	//! A null module means the OS component could not be loaded; the plain EDIT
	//! fallback then keeps text/copy/scroll working but loses caret tracking
	//! (smart-scroll click lock) and the include-match highlight decorations.
	HMODULE outputRichEditModule = nullptr;
	RECT terminalHeaderBounds{};
	RECT filterFrame{};
	RECT findFrame{};
	int inputLineHeight{};
	RECT bounds{};
	unsigned int dpi = kDefaultDpi;
	theme::ThemePalette palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont font;
	//! The Output body is a read-only text editor in VS Code, so it uses the
	//! editor font, not the chrome font (#422).
	theme::CThemeFont editorFont;
	HBRUSH panelBrush = nullptr;
	HBRUSH raisedBrush = nullptr;
	rendering::CGdiBackBuffer backBuffer;
	std::string activeContainerId{ containerIds::Terminal };
	std::optional<std::string> attachedContainerId;
	ProblemActivationCallback problemActivation;
	std::shared_ptr<const OutputChannelSelectionCallback> outputChannelSelection;
	std::shared_ptr<const ContainerSelectionCallback> containerSelection;
	win32::ProblemsPanelSnapshot problems;
	win32::ProblemsViewTree problemsView;
	win32::ProblemsViewFilterState problemsFilter;
	controls::COverlayScrollbar problemsScrollbar;
	std::vector<ProblemsRowRef> problemsRows;
	std::optional<std::wstring> problemsActiveResource;
	bool problemsAutoReveal = true;
	//! `problems.action.showMultilineMessage`/`showSinglelineMessage` state;
	//! upstream's MarkersView multiline default is true.
	bool problemsMultiline = true;
	//! Set while the tool itself rewrites the filter input, so the resulting
	//! EN_CHANGE is not mistaken for the user typing.
	bool problemsFilterUpdating = false;
	win32::OutputPanelSnapshot outputs;
	std::optional<std::string> selectedOutputChannelId;
	//! Channel id per selector row; an empty entry marks the Output/Log group
	//! separator row, which cannot be selected.
	std::vector<std::string> outputSelectorIds;
	//! The text currently committed to the output control, kept for incremental
	//! appends and the logical-line math the smart-scroll rule needs.
	std::wstring outputDisplayText;
	std::wstring outputFilterText;
	std::shared_ptr<const OutputViewCommandCallback> outputViewCommand;
	bool outputScrollLock = false;
	bool outputSmartScroll = true;
	bool outputFindVisible = false;
	bool outputFilterInHeader = true;
	//! The title filter widens to its focused width while it has focus.
	bool outputFilterFocused = false;
	//! Set while the tool itself rewrites a control, so the resulting
	//! EN_CHANGE / EN_SELCHANGE is not mistaken for user input.
	bool outputFilterUpdating = false;
	bool outputTextUpdating = false;
	CBottomPanelTool::PanelActions panelActions;
	bool closed = false;
	bool projecting = false;
	bool closePending = false;
	bool requestingContainer = false;
	bool requestingChannel = false;

	// Page callbacks may pump messages. Defer Close until attachment has a
	// physical owner again, and never let a second page transition overtake it.
	class PageTransition final {
	public:
		explicit PageTransition(Impl& panel) noexcept : m_panel(panel) { m_panel.projecting = true; }
		PageTransition(const PageTransition&) = delete;
		PageTransition& operator=(const PageTransition&) = delete;
		~PageTransition()
		{
			m_panel.projecting = false;
			if (m_panel.closePending) m_panel.Close();
		}
	private:
		Impl& m_panel;
	};

	void Close();

public:

	void ApplyFont(cxx::WindowMessage::Handle control) const
	{
		if (control && font.Get()) cxx::WindowMessage::Send(control, WM_SETFONT, font.Get(), FALSE);
	}

	void DestroyBrushes() noexcept
	{
		if (panelBrush) ::DeleteObject(panelBrush);
		if (raisedBrush) ::DeleteObject(raisedBrush);
		panelBrush = nullptr;
		raisedBrush = nullptr;
	}

	void RecreateBrushes()
	{
		DestroyBrushes();
		panelBrush = ::CreateSolidBrush(palette.Color(theme::ColorRole::BottomPanel).ToColorRef());
		raisedBrush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Raised).ToColorRef());
	}

	void ApplyControlPalette()
	{
		if (problemsTree) {
			TreeView_SetBkColor(problemsTree, palette.Color(theme::ColorRole::BottomPanel).ToColorRef());
			TreeView_SetTextColor(problemsTree, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			problemsScrollbar.SetColors(controls::ResolveOverlayScrollbarColors(palette,
				palette.Color(theme::ColorRole::BottomPanel)));
			problemsScrollbar.SetDpi(dpi);
			problemsScrollbar.Update();
			::InvalidateRect(problemsTree, nullptr, FALSE);
		}
		for (const cxx::WindowMessage::Handle control : { problemsFilterEdit, problemsFilterBadge, problemsFilterButton,
			problemsCollapseAllButton, problemsEmptyMessage, problemsClearFilters,
			outputFilterEdit, outputClearButton, outputScrollLockButton,
			outputMoreActionsButton, outputFindEdit, outputFindCount }) {
			if (control) ::InvalidateRect(control, nullptr, FALSE);
		}
		if (outputText) {
			// EM_SETBKGNDCOLOR's wParam is the system-color flag: a nonzero value
			// makes the control paint COLOR_WINDOW and ignore lParam entirely.
			// Passing 0 applies the panel role as a plain COLORREF, the same way
			// SenpTextResourceView themes its own Rich Edit surface.
			cxx::WindowMessage::Send<void>(outputText, EM_SETBKGNDCOLOR, 0, palette.Color(theme::ColorRole::BottomPanel).ToColorRef());
			// The Rich Edit surface keeps its own character colors; reapplying
			// the current text re-renders them against the new palette.
			outputTextUpdating = true;
			const_cast<Impl*>(this)->RenderOutputText(true);
			outputTextUpdating = false;
			::InvalidateRect(outputText, nullptr, FALSE);
		}
		if (outputSelector) ::InvalidateRect(outputSelector, nullptr, FALSE);
	}

	void DrawOwnerButton(const DRAWITEMSTRUCT& item) const
	{
		if (item.hDC == nullptr) return;
		const UINT_PTR id = static_cast<UINT_PTR>(item.CtlID);
		const bool action = IsPanelActionId(id);
		const bool tab = IsPanelTabId(id);
		const std::string_view buttonContainerId = ContainerIdForButtonId(id);
		const bool disabled = (item.itemState & ODS_DISABLED) != 0;
		const bool viewAction = IsProblemsViewActionId(id) || IsOutputViewActionId(id);
		const bool activeTab = tab && activeContainerId == buttonContainerId;
		const bool pressed = (item.itemState & ODS_SELECTED) != 0;
		const HBRUSH background = (activeTab || pressed) ? raisedBrush : panelBrush;
		if (background) ::FillRect(item.hDC, &item.rcItem, background);
		// The filter action follows its edit into the body on narrow panels.
		if (id != kProblemsFilterButton || filterFrame.top < Scale(kPanelHeaderHeightDip, dpi)) {
			FillHeaderRule(item.hDC, item.rcItem, item.rcItem.bottom - item.rcItem.top, dpi,
				palette.Color(theme::ColorRole::Border).ToColorRef());
		}

		if (action) {
			const int centerX = (item.rcItem.left + item.rcItem.right) / 2;
			const int centerY = (item.rcItem.top + item.rcItem.bottom) / 2;
			const int half = Scale(5, dpi);
			const COLORREF iconColor = palette.Color(theme::ColorRole::SecondaryText).ToColorRef();
			const HPEN pen = ::CreatePen(PS_SOLID, std::max(1, Scale(1, dpi)), iconColor);
			const HGDIOBJ previousPen = pen ? ::SelectObject(item.hDC, pen) : nullptr;
			if (id == kPanelCloseButton) {
				::MoveToEx(item.hDC, centerX - half, centerY - half, nullptr);
				::LineTo(item.hDC, centerX + half + 1, centerY + half + 1);
				::MoveToEx(item.hDC, centerX + half, centerY - half, nullptr);
				::LineTo(item.hDC, centerX - half - 1, centerY + half + 1);
			} else {
				const bool maximized = panelActions.isMaximized && panelActions.isMaximized();
				const RECT outer{ centerX - half, centerY - half, centerX + half + 1, centerY + half + 1 };
				if (maximized) {
					::Rectangle(item.hDC, outer.left + Scale(2, dpi), outer.top,
						outer.right, outer.bottom - Scale(2, dpi));
					::Rectangle(item.hDC, outer.left, outer.top + Scale(2, dpi),
						outer.right - Scale(2, dpi), outer.bottom);
				} else {
					::Rectangle(item.hDC, outer.left, outer.top, outer.right, outer.bottom);
				}
			}
			if (previousPen) ::SelectObject(item.hDC, previousPen);
			if (pen) ::DeleteObject(pen);
			return;
		}

		if (viewAction) {
			const int centerX = (item.rcItem.left + item.rcItem.right) / 2;
			const int centerY = (item.rcItem.top + item.rcItem.bottom) / 2;
			const int side = Scale(16, dpi);
			std::wstring_view glyph = L"collapse-all";
			switch (id) {
			case kProblemsFilterButton: glyph = L"filter"; break;
			case kProblemsCollapseAllButton: glyph = L"collapse-all"; break;
			case kOutputClearButton: glyph = L"clear-all"; break;
			// Upstream's toggleAutoScroll base icon is codicon-lock while
			// scrolling is live; CONTEXT_OUTPUT_SCROLL_LOCK toggles it to
			// codicon-unlock in the locked state.
			case kOutputScrollLockButton: glyph = outputScrollLock ? L"unlock" : L"lock"; break;
			case kOutputMoreActionsButton: glyph = L"ellipsis"; break;
			default: break;
			}
			viewcontainer::PaintViewPaneIcon(item.hDC,
				{ centerX - side / 2, centerY - side / 2, centerX + (side + 1) / 2, centerY + (side + 1) / 2 },
				glyph, disabled ? palette.Color(theme::ColorRole::DisabledText).ToColorRef() : palette.Color(theme::ColorRole::SecondaryText).ToColorRef());
			return;
		}

		// The terminal button is the stable Panel tab label. The active session
		// title belongs to the terminal's own tab/list presentation, not to the
		// physical Panel Part label.
		wchar_t fallback[128]{};
		::GetWindowTextW(item.hwndItem, fallback, static_cast<int>(std::size(fallback)));
		const std::wstring label = fallback;
		::SetBkMode(item.hDC, TRANSPARENT);
		::SetTextColor(item.hDC, disabled ? palette.Color(theme::ColorRole::DisabledText).ToColorRef()
			: activeTab ? palette.Color(theme::ColorRole::PrimaryText).ToColorRef() : palette.Color(theme::ColorRole::SecondaryText).ToColorRef());
		RECT text = item.rcItem;
		text.left += Scale(12, dpi);
		text.right -= Scale(8, dpi);
		::DrawTextW(item.hDC, label.c_str(), -1, &text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
		// VS Code activityBadge = NumberBadge(errors + warnings + infos), absent at
		// zero. The badge sits right after the "Problems" label.
		if (id == kProblemsButton && problemsView.TotalMarkers() > 0) {
			SIZE labelSize{};
			::GetTextExtentPoint32W(item.hDC, label.c_str(), -1, &labelSize);
			const auto countText = std::to_wstring(problemsView.TotalMarkers());
			DrawCountBadge(item.hDC, text.left + std::min<int>(labelSize.cx, text.right - text.left)
				+ Scale(6, dpi), item.rcItem.top, item.rcItem.bottom - item.rcItem.top,
				countText, palette, font.Get());
		}
		if (activeTab) {
			RECT underline = item.rcItem;
			underline.left += Scale(8, dpi);
			underline.right -= Scale(8, dpi);
			underline.top = std::max(underline.top, underline.bottom - Scale(2, dpi));
			const HBRUSH accentBrush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Accent).ToColorRef());
			if (accentBrush) {
				::FillRect(item.hDC, &underline, accentBrush);
				::DeleteObject(accentBrush);
			}
		}
		if ((item.itemState & ODS_FOCUS) != 0) {
			RECT focus = item.rcItem;
			::InflateRect(&focus, -Scale(2, dpi), -Scale(2, dpi));
			::DrawFocusRect(item.hDC, &focus);
		}
	}

	void DrawOutputItem(const DRAWITEMSTRUCT& item) const
	{
		if (item.hDC == nullptr) return;
		const bool selected = (item.itemState & ODS_SELECTED) != 0;
		const HBRUSH background = selected ? raisedBrush : panelBrush;
		if (background) ::FillRect(item.hDC, &item.rcItem, background);
		wchar_t label[256]{};
		int itemIndex = item.itemID == static_cast<UINT>(-1)
			? static_cast<int>(cxx::WindowMessage::Send(outputSelector, CB_GETCURSEL, 0, 0))
			: static_cast<int>(item.itemID);
		// The Output/Log group separator row has no channel id; it paints as a
		// rule, like upstream's separator entry in the channel dropdown.
		if (itemIndex >= 0 && static_cast<std::size_t>(itemIndex) < outputSelectorIds.size()
			&& outputSelectorIds[static_cast<std::size_t>(itemIndex)].empty()) {
			const int centerY = (item.rcItem.top + item.rcItem.bottom) / 2;
			RECT rule{ item.rcItem.left + Scale(8, dpi), centerY,
				item.rcItem.right - Scale(8, dpi), centerY + std::max(1, Scale(1, dpi)) };
			const HBRUSH ruleBrush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Border).ToColorRef());
			if (ruleBrush) {
				::FillRect(item.hDC, &rule, ruleBrush);
				::DeleteObject(ruleBrush);
			}
			return;
		}
		if (itemIndex >= 0) {
			cxx::WindowMessage::Send<void>(outputSelector, CB_GETLBTEXT, itemIndex, label);
		}
		::SetBkMode(item.hDC, TRANSPARENT);
		::SetTextColor(item.hDC, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		RECT text = item.rcItem;
		text.left += Scale(8, dpi);
		text.right -= Scale(24, dpi);
		::DrawTextW(item.hDC, label, -1, &text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
	}

	[[nodiscard]] bool IsActivePageAttached() const noexcept
	{
		if (!attachedContainerId || *attachedContainerId != activeContainerId) return false;
		if (activeContainerId == containerIds::Ports && !HasPorts()) return false;
		return !IsSharedPage(activeContainerId) || OwnsSharedPage(activeContainerId);
	}

	void DeactivatePage(const std::string_view containerId) noexcept
	{
		if (containerId == containerIds::Terminal) terminal->Deactivate();
		else if (containerId == containerIds::DebugConsole && console) console->Deactivate();
		else if (containerId == containerIds::Ports && portsTool) portsTool->Deactivate();
		else if (IsSharedPage(containerId)) sharedPages->DeactivatePage(containerId);
	}

	[[nodiscard]] bool HasPorts() const noexcept
	{
		return portsAvailable && portsTool && portsTool->IsConnected();
	}

	[[nodiscard]] bool IsSharedPage(const std::string_view containerId) const noexcept
	{
		return sharedPages != nullptr && sharedPages->IsUsable()
			&& sharedPages->SupportsLocation(containerId,
				layout::EViewContainerLocation::Panel);
	}

	[[nodiscard]] bool SupportsContainer(const std::string_view containerId) const noexcept
	{
		const auto support = ClassifyBottomPanelContainer(containerId, console != nullptr, HasPorts());
		return support == EBottomPanelContainerSupport::Supported
			|| (support == EBottomPanelContainerSupport::Invalid && IsSharedPage(containerId));
	}

	[[nodiscard]] bool PrepareAuxiliaryPage() noexcept
	{
		return CallbackBoundary::Invoke([this] {
			if (activeContainerId == containerIds::DebugConsole) {
				return console && window && (console->GetHwnd() || console->Create(window));
			}
			if (activeContainerId == containerIds::Ports) {
				return HasPorts() && window && (portsTool->GetHwnd() || portsTool->Create(window));
			}
			return true;
		}, []() noexcept { return false; });
	}

	[[nodiscard]] bool OwnsSharedPage(const std::string_view containerId) const noexcept
	{
		return IsSharedPage(containerId) && window != nullptr
			&& sharedPages->AttachedHost(containerId) == window;
	}

	[[nodiscard]] bool OwnsFinalState(const std::string_view id,
		const std::optional<viewcontainer::ViewContainerPageState>& state) const noexcept
	{
		if (!state) return OwnsSharedPage(id);
		return window && state->IsAttachedTo(reinterpret_cast<viewcontainer::ViewContainerNativeHandle>(window));
	}

	[[nodiscard]] bool TryLayoutChildren() noexcept
	{
		return CallbackBoundary::Try([this] { LayoutChildren(); });
	}

	bool ProjectSelection() noexcept
	{
		const bool showTerminal = activeContainerId == containerIds::Terminal;
		cxx::WindowMessage::Send<void>(terminalButton, BM_SETSTATE, showTerminal, 0);
		cxx::WindowMessage::Send<void>(problemsButton, BM_SETSTATE,
			activeContainerId == containerIds::Problems, 0);
		cxx::WindowMessage::Send<void>(outputButton, BM_SETSTATE,
			activeContainerId == containerIds::Output, 0);
		if (debugConsoleButton) cxx::WindowMessage::Send(debugConsoleButton, BM_SETSTATE,
			activeContainerId == containerIds::DebugConsole, 0);
		if (portsButton) cxx::WindowMessage::Send(portsButton, BM_SETSTATE,
			activeContainerId == containerIds::Ports, 0);
		const bool projected = TryLayoutChildren();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
		return projected && !closePending;
	}

	bool ApplyActiveContainer(const std::string_view requestedContainerId) noexcept
	{
		if (closed || projecting || !SupportsContainer(requestedContainerId)) return false;
		const PageTransition transition(*this);
		if (activeContainerId == requestedContainerId) return ProjectSelection();
		std::string replacement;
		if (!CallbackBoundary::Try([&] { replacement.assign(requestedContainerId); })) return false;
		activeContainerId.swap(replacement);
		if (ProjectSelection()) return true;
		activeContainerId.swap(replacement);
		if (!closePending) (void)ProjectSelection();
		return false;
	}

	// Publish only a page that physically belongs to this host. A failed focus
	// restoration can leave it attached, even though the transition failed.
	[[nodiscard]] bool Mount(std::string& id, const viewcontainer::ViewContainerPageHost& host) noexcept
	{
		bool applied = true;
		if (IsSharedPage(id)) {
			if (!window || !::IsWindow(window)) return false;
			const auto result = sharedPages->Attach(id, host);
			if (!OwnsFinalState(id, result.FinalState())) return false;
			applied = result.Succeeded();
		} else if (!SupportsContainer(id)) {
			return false;
		}
		attachedContainerId.emplace(std::move(id));
		return applied;
	}

	[[nodiscard]] bool Unmount() noexcept
	{
		if (!attachedContainerId) return true;
		if (IsSharedPage(*attachedContainerId) && !OwnsSharedPage(*attachedContainerId)) {
			// A different Part has already taken this page. Do not deactivate it.
			attachedContainerId.reset();
			return true;
		}
		DeactivatePage(*attachedContainerId);
		if (OwnsSharedPage(*attachedContainerId)) {
			const auto result = sharedPages->Detach(*attachedContainerId);
			if (OwnsFinalState(*attachedContainerId, result.FinalState())) return false;
			attachedContainerId.reset();
			return result.Succeeded();
		}
		attachedContainerId.reset();
		return true;
	}

	EBottomPanelPageAttachStatus AttachActivePage() noexcept
	{
		using Status = EBottomPanelPageAttachStatus;
		if (closed || closePending) return Status::Closed;
		if (projecting) return Status::Failed;
		const PageTransition transition(*this);
		if (IsActivePageAttached()) return Status::AlreadyAttached;

		// Allocate both ids and the rollback host before native work. No string
		// copy is needed after the pool has moved a retained window.
		std::string desired;
		std::optional<std::string> previous;
		std::optional<viewcontainer::ViewContainerPageHost> host;
		if (!CallbackBoundary::Try([&] {
			desired = activeContainerId;
			previous = attachedContainerId;
			host.emplace(std::string(layout::ids::part::Panel), layout::EViewContainerLocation::Panel,
				reinterpret_cast<viewcontainer::ViewContainerNativeHandle>(window));
		})) return Status::Failed;
		if (!PrepareAuxiliaryPage()) return Status::Failed;
		if (closePending) return Status::Closed;
		if (previous && IsSharedPage(*previous) && !OwnsSharedPage(*previous)) previous.reset();
		if (!Unmount()) {
			(void)TryLayoutChildren();
			return Status::Failed;
		}
		if (closePending) return Status::Closed;
		if (Mount(desired, *host) && TryLayoutChildren()) {
			return closePending ? Status::Closed : Status::Attached;
		}

		if (closePending) return Status::Closed;
		// A failed layout is a failed attachment. If cleanup cannot detach the
		// destination, keep its id and never add a second page beside it.
		(void)Unmount();
		if (!attachedContainerId && previous && !closePending) (void)Mount(*previous, *host);
		if (!closePending) (void)TryLayoutChildren();
		return closePending ? Status::Closed : Status::Failed;
	}

	EBottomPanelPageDetachStatus DetachActivePage() noexcept
	{
		using Status = EBottomPanelPageDetachStatus;
		if (closed || closePending) return Status::Closed;
		if (projecting) return Status::Failed;
		if (!attachedContainerId) return Status::AlreadyDetached;
		const PageTransition transition(*this);
		const bool detached = Unmount();
		const bool projected = !closePending && TryLayoutChildren();
		if (closePending) return Status::Closed;
		return detached && projected ? Status::Detached : Status::Failed;
	}

	[[nodiscard]] OutputViewTitleMetrics OutputTitleMetrics() const noexcept
	{
		return {
			.actionWidth = Scale(kOutputViewActionWidthDip, dpi),
			.actionCount = kOutputViewActionCount,
			.selectorWidth = Scale(kOutputSelectorWidthDip, dpi),
			.selectorGap = Scale(4, dpi),
			.filterMinimumWidth = Scale(kOutputTitleFilterMinimumWidthDip, dpi),
			.filterMaximumWidth = Scale(outputFilterFocused ? kOutputTitleFilterFocusedWidthDip
				: kOutputTitleFilterMaximumWidthDip, dpi),
			.filterMargin = Scale(kOutputTitleFilterMarginDip, dpi),
		};
	}

	void LayoutChildren()
	{
		if (!window) return;
		const int width = std::max(0L, bounds.right - bounds.left);
		const int height = std::max(0L, bounds.bottom - bounds.top);
		const bool outputActivePage = IsActivePageAttached() && activeContainerId == containerIds::Output;
		const bool problemsActive = IsActivePageAttached() && activeContainerId == containerIds::Problems;
		const int headerHeight = std::min(height, Scale(kPanelHeaderHeightDip, dpi));
		const int actionWidth = Scale(30, dpi);
		::SetWindowPos(window, nullptr, bounds.left, bounds.top, width, height,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS);
		PanelPlacementBatch placements;

		filterFrame = findFrame = {};
		const auto placeInput = [&](cxx::WindowMessage::Handle edit, int left, int top, int w, int h) {
			auto& frame = edit == outputFindEdit ? findFrame : filterFrame;
			frame = { left, top, left + w, top + h };
			const auto line = controls::CenterSingleLineEditor(frame, inputLineHeight, Scale(5, dpi), Scale(16, dpi));
			placements.Add(edit, line.left, line.top, line.right - line.left, line.bottom - line.top);
		};
		int commonActionLeft = width;
		const auto placeAction = [&](cxx::WindowMessage::Handle button, bool visible) {
			if (!button) return;
			if (visible) {
				commonActionLeft = std::max(0, commonActionLeft - actionWidth);
				placements.Add(button, commonActionLeft, 0,
					std::min(actionWidth, std::max(0, width - commonActionLeft)), headerHeight, true);
			} else {
				placements.Add(button, 0, 0, 0, 0, false);
			}
		};
		placeAction(closeButton, static_cast<bool>(panelActions.closePanel));
		placeAction(maximizeButton, static_cast<bool>(panelActions.toggleMaximize));

		// Keep the terminal actions in the same physical row as the view-container
		// tabs. The toolbar gets a bounded trailing region; the tabs retain a compact
		// intrinsic width and leave the middle as intentional breathing room.
		// VS Code's panel order is Problems, Output, Debug Console, Terminal,
		// Ports. A missing service reserves neither a tab nor an empty gap.
		const std::array tabButtons{
			problemsButton, outputButton, debugConsoleButton, terminalButton, portsButton,
		};
		const std::array desiredTabWidthsDip{ 82, 70, console ? 148 : 0, 78, HasPorts() ? 70 : 0 };
		int desiredTabWidthTotal = 0;
		int remainingTabs = 0;
		for (const int desired : desiredTabWidthsDip) {
			if (!desired) continue;
			desiredTabWidthTotal += Scale(desired, dpi);
			++remainingTabs;
		}
		// FilterViewPane's width rule alone cannot account for the native tab
		// strip. Also move the edit to the body when the actual title cannot
		// accommodate it. Decide before allocating the find row or placing HWNDs.
		const int room = std::max(0, commonActionLeft - desiredTabWidthTotal - Scale(20, dpi));
		const bool preferHeader = !(width < Scale(kProblemsFilterWidthDipThreshold, dpi)
			&& height - headerHeight > Scale(kProblemsFilterHeightDipThreshold, dpi));
		const auto metrics = OutputTitleMetrics();
		const int viewActionWidth = Scale(28, dpi);
		const int filterBadgeWidth = problemsView.VisibleMarkers() != problemsView.TotalMarkers()
			? Scale(110, dpi) : 0;
		const int problemsExtras = viewActionWidth * 2 + filterBadgeWidth + Scale(8, dpi);
		const bool problemsFilterInHeader = preferHeader && room >= problemsExtras + metrics.filterMinimumWidth;
		outputFilterInHeader = preferHeader && CalculateOutputViewTitleLayout(0, room, metrics, true).filterWidth > 0;
		const int filterRowHeight = Scale(kProblemsFilterRowHeightDip, dpi);
		const int outputRows = (outputActivePage && !outputFilterInHeader ? filterRowHeight : 0)
			+ (outputActivePage && outputFindVisible ? Scale(kOutputFindRowHeightDip, dpi) : 0);
		const auto vertical = CalculateBottomPanelVerticalLayout(height, headerHeight, outputRows);

		int toolbarWidth = std::min(Scale(260, dpi), room);
		if (outputActivePage) {
			// Leave the actions and a usable selector even when tabs must shrink.
			const int minimum = metrics.actionWidth * metrics.actionCount + metrics.selectorGap + Scale(64, dpi);
			toolbarWidth = std::min(OutputViewTitlePreferredWidth(metrics, outputFilterInHeader),
				std::max(room, std::min(minimum, commonActionLeft / 2)));
		} else if (problemsActive) {
			toolbarWidth = problemsFilterInHeader ? std::min(room, problemsExtras + Scale(200, dpi))
				: std::min(viewActionWidth, commonActionLeft);
		}
		const int toolbarLeft = std::max(0, commonActionLeft - toolbarWidth);
		terminalHeaderBounds = IsActivePageAttached() && activeContainerId == containerIds::Terminal
			&& toolbarWidth > 0 && headerHeight > 0
			? RECT{ toolbarLeft, 0, commonActionLeft, headerHeight } : RECT{};

		int remainingWidth = std::min(toolbarLeft, desiredTabWidthTotal);
		int tabLeft = 0;
		for (std::size_t index = 0; index < tabButtons.size(); ++index) {
			if (!desiredTabWidthsDip[index]) {
				placements.Add(tabButtons[index], 0, 0, 0, 0, false);
				continue;
			}
			const int desired = Scale(desiredTabWidthsDip[index], dpi);
			const int tabWidth = toolbarLeft >= desiredTabWidthTotal
				? desired
				: remainingTabs > 0 ? remainingWidth / remainingTabs : 0;
			placements.Add(tabButtons[index], tabLeft, 0, std::max(0, tabWidth), headerHeight);
			tabLeft += tabWidth;
			remainingWidth = std::max(0, remainingWidth - tabWidth);
			--remainingTabs;
		}

		const auto pageLayout = CalculateBottomPanelPageLayout(width, vertical);
		const RECT content = pageLayout.wrapperBounds;
		const bool showConsole = IsActivePageAttached() && activeContainerId == containerIds::DebugConsole;
		const bool showPorts = IsActivePageAttached() && activeContainerId == containerIds::Ports;
		if (console && !showConsole) console->SetVisible(false);
		if (portsTool && !showPorts) placements.Add(portsTool->GetHwnd(), 0, vertical.contentTop, width, vertical.contentHeight, false);
		if (sharedPages && sharedPages->IsUsable()) {
			for (const auto& containerId : sharedPages->PageIds()) {
				if (sharedPages->AttachedHost(containerId) != window) continue;
				if (IsActivePageAttached() && containerId == activeContainerId) continue;
				sharedPages->SetPageVisible(containerId, false);
			}
		}
		// Each HWND must appear once in the deferred positioning transaction.
		// A hide followed by a show of the same edit can leave it hidden.
		const int bodyFilterHeight = std::min(filterRowHeight, vertical.contentHeight);
		const int treeTop = vertical.contentTop + (problemsFilterInHeader ? 0 : bodyFilterHeight);
		const int treeHeight = vertical.contentTop + vertical.contentHeight - treeTop;
		const bool problemsEmpty = problemsActive
			&& problemsView.EmptyState() != win32::EProblemsViewEmptyState::None;
		if (problemsActive) {
			const int collapseLeft = std::max(toolbarLeft, commonActionLeft - viewActionWidth);
			placements.Add(problemsCollapseAllButton, collapseLeft, 0, commonActionLeft - collapseLeft, headerHeight);
			const int rowTop = problemsFilterInHeader ? 0 : vertical.contentTop;
			const int rowHeight = problemsFilterInHeader ? headerHeight : bodyFilterHeight;
			const int left = problemsFilterInHeader ? toolbarLeft + Scale(4, dpi) : Scale(8, dpi);
			const int right = problemsFilterInHeader ? collapseLeft : width;
			const int buttonLeft = std::max(0, right - viewActionWidth);
			placements.Add(problemsFilterButton, buttonLeft, rowTop, right - buttonLeft, rowHeight);
			const int badgeRight = std::max(0, buttonLeft - (problemsFilterInHeader ? 0 : Scale(4, dpi)));
			const int badgeWidth = std::min(filterBadgeWidth, std::max(0, badgeRight - left - metrics.filterMinimumWidth));
			placements.Add(problemsFilterBadge, badgeRight - badgeWidth, rowTop, badgeWidth, rowHeight, badgeWidth > 0);
			const int editHeight = std::min(Scale(24, dpi), rowHeight);
			const int padding = problemsFilterInHeader ? Scale(4, dpi) : 0;
			placeInput(problemsFilterEdit, left, rowTop + (rowHeight - editHeight) / 2,
				std::max(0, badgeRight - badgeWidth - padding - left), editHeight);
		} else {
			placements.Add(problemsCollapseAllButton, 0, 0, 0, 0, false);
			placements.Add(problemsFilterEdit, 0, 0, 0, 0, false);
			placements.Add(problemsFilterBadge, 0, 0, 0, 0, false);
			placements.Add(problemsFilterButton, 0, 0, 0, 0, false);
		}
		placements.Add(problemsTree, 0, treeTop, width, treeHeight, problemsActive && !problemsEmpty);
		if (problemsActive) {
			// Empty-state message centered in the content region, with the
			// "Clear Filters" action under the filtered-variant text.
			const int messageHeight = Scale(24, dpi);
			const int centerY = treeTop + treeHeight / 2;
			placements.Add(problemsEmptyMessage, 0, std::max(treeTop, centerY - messageHeight), width, messageHeight, problemsEmpty);
			placements.Add(problemsClearFilters,
				std::max(0, width / 2 - Scale(60, dpi)), centerY + Scale(4, dpi), Scale(120, dpi),
				Scale(26, dpi), problemsEmpty && problemsView.EmptyState() == win32::EProblemsViewEmptyState::Filtered);
		} else {
			placements.Add(problemsEmptyMessage, 0, 0, 0, 0, false);
			placements.Add(problemsClearFilters, 0, 0, 0, 0, false);
		}
		// Output title order: filter (when it fits), selector, then actions.
		const auto title = CalculateOutputViewTitleLayout(toolbarLeft, commonActionLeft, metrics, outputFilterInHeader);
		if (outputActivePage && toolbarWidth > 0 && headerHeight > 0) {
			int actionRight = commonActionLeft;
			const auto placeViewAction = [&](cxx::WindowMessage::Handle button) {
				const int left = std::max(toolbarLeft, actionRight - metrics.actionWidth);
				placements.Add(button, left, 0, actionRight - left, headerHeight, actionRight > left);
				actionRight = left;
			};
			placeViewAction(outputMoreActionsButton);
			placeViewAction(outputScrollLockButton);
			placeViewAction(outputClearButton);
			RECT selector{};
			::GetWindowRect(outputSelector, &selector);
			const int selectorEditHeight = selector.bottom - selector.top;
			// A dropdown combo's window height bounds its dropped list, not the
			// edit field; the field top-aligns inside the rect.
			placements.Add(outputSelector, title.selectorLeft,
				std::max(0, (headerHeight - selectorEditHeight) / 2), title.selectorWidth,
				std::max(selectorEditHeight, Scale(240, dpi)), title.selectorWidth > 0);
		} else {
			placements.Add(outputSelector, 0, 0, 0, 0, false);
			placements.Add(outputClearButton, 0, 0, 0, 0, false);
			placements.Add(outputScrollLockButton, 0, 0, 0, 0, false);
			placements.Add(outputMoreActionsButton, 0, 0, 0, 0, false);
		}
		// Body rows beneath the header: the filter widget when it dropped out
		// of the title, then the find widget while it is open.
		int outputBodyTop = vertical.contentTop;
		if (outputActivePage && outputFilterInHeader) {
			const int editHeight = std::min(Scale(24, dpi), headerHeight);
			placeInput(outputFilterEdit, title.filterLeft, (headerHeight - editHeight) / 2,
				title.filterWidth, editHeight);
		} else if (outputActivePage && bodyFilterHeight > 0) {
			const int editHeight = std::min(Scale(24, dpi), bodyFilterHeight);
			placeInput(outputFilterEdit, Scale(8, dpi),
				outputBodyTop + (bodyFilterHeight - editHeight) / 2,
				std::max(0, width - Scale(16, dpi)), editHeight);
			outputBodyTop += bodyFilterHeight;
		} else {
			placements.Add(outputFilterEdit, 0, 0, 0, 0, false);
		}
		if (outputActivePage && outputFindVisible
			&& vertical.outputSelectorHeight - (outputBodyTop - vertical.contentTop) > 0) {
			const int rowHeight = std::min(Scale(kOutputFindRowHeightDip, dpi),
				vertical.outputSelectorHeight - (outputBodyTop - vertical.contentTop));
			const int editHeight = Scale(24, dpi);
			const int editTop = outputBodyTop + std::max(0, (rowHeight - editHeight) / 2);
			const int countWidth = Scale(96, dpi);
			placeInput(outputFindEdit, Scale(8, dpi), editTop,
				std::max(0, width - countWidth - Scale(20, dpi)), editHeight);
			placements.Add(outputFindCount, std::max(0, width - countWidth - Scale(8, dpi)),
				outputBodyTop, countWidth, rowHeight, true);
			outputBodyTop += rowHeight;
		} else {
			placements.Add(outputFindEdit, 0, 0, 0, 0, false);
			placements.Add(outputFindCount, 0, 0, 0, 0, false);
		}
		placements.Add(outputText, 0, outputBodyTop, width,
			std::max(0, vertical.contentTop + vertical.contentHeight - outputBodyTop),
			outputActivePage);
		// CTerminalTool::Layout uses SWP_SHOWWINDOW for its own root. Keep an
		// inactive terminal hidden in this transaction and only invoke that layout
		// after the chrome transaction when Terminal is the committed tab.
		if (!IsActivePageAttached() || activeContainerId != containerIds::Terminal) {
			placements.Add(terminal->GetHwnd(), 0, vertical.contentTop, width, vertical.contentHeight, false);
		}
		placements.Apply();
		if (IsActivePageAttached() && activeContainerId == containerIds::Terminal) {
			terminal->Layout(content, dpi);
		} else if (showConsole) {
			console->Layout(content, dpi);
			console->SetVisible(true);
		} else if (showPorts) {
			portsTool->Layout(content, dpi);
			::ShowWindow(portsTool->GetHwnd(), SW_SHOWNA);
		} else if (IsActivePageAttached() && IsSharedPage(activeContainerId)) {
			sharedPages->LayoutPageProjection(activeContainerId,
				pageLayout.wrapperBounds, pageLayout.contentBounds, dpi);
			sharedPages->SetPageVisible(activeContainerId, true);
			sharedPages->NotifyPageLayout(activeContainerId);
		}
		problemsScrollbar.Update();
		::RedrawWindow(window, nullptr, nullptr,
			RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
	}

	//! One committed problem row's identity. Activation/copy read the projection,
	//! never the tree control itself.
	[[nodiscard]] const win32::ProblemsPanelEntry* SelectedProblemsEntry() const noexcept
	{
		const auto item = TreeView_GetSelection(problemsTree);
		if (item == nullptr) return nullptr;
		TVITEMW query{};
		query.hItem = item;
		query.mask = TVIF_PARAM;
		if (!TreeView_GetItem(problemsTree, &query)) return nullptr;
		const auto index = static_cast<std::size_t>(query.lParam);
		if (index >= problemsRows.size()) return nullptr;
		const auto& row = problemsRows[index];
		if (row.kind != ProblemsRowKind::Marker) return nullptr;
		if (row.resource >= problemsView.Resources().size()) return nullptr;
		const auto& markers = problemsView.Resources()[row.resource].Markers();
		if (row.marker >= markers.size()) return nullptr;
		return &markers[row.marker].Entry();
	}

	void ActivateSelectedProblem()
	{
		const auto* entry = SelectedProblemsEntry();
		if (entry && problemActivation) problemActivation(*entry);
	}

	void CopySelectedProblems(const bool messageOnly)
	{
		std::vector<const win32::ProblemsPanelEntry*> entries;
		const auto item = TreeView_GetSelection(problemsTree);
		if (item == nullptr) return;
		TVITEMW query{};
		query.hItem = item;
		query.mask = TVIF_PARAM;
		if (!TreeView_GetItem(problemsTree, &query)) return;
		const auto index = static_cast<std::size_t>(query.lParam);
		if (index >= problemsRows.size()) return;
		const auto& row = problemsRows[index];
		if (row.resource >= problemsView.Resources().size()) return;
		const auto& resource = problemsView.Resources()[row.resource];
		if (row.kind == ProblemsRowKind::Resource) {
			std::ranges::transform(resource.Markers(), std::back_inserter(entries),
				[](const auto& marker) { return &marker.Entry(); });
		} else if (row.kind == ProblemsRowKind::Marker && row.marker < resource.Markers().size()) {
			entries.push_back(&resource.Markers()[row.marker].Entry());
		} else if (row.kind == ProblemsRowKind::RelatedInformation && row.marker < resource.Markers().size()) {
			const auto& related = resource.Markers()[row.marker].Entry().RelatedInformation();
			if (row.related < related.size()) {
				const auto text = related[row.related].Message();
				SetClipboardText(text);
			}
			return;
		}
		if (entries.empty()) return;
		std::wstring text;
		if (messageOnly) {
			for (std::size_t index2 = 0; index2 < entries.size(); ++index2) {
				if (index2) text += L'\n';
				text += entries[index2]->Message();
			}
		} else {
			text = win32::BuildProblemsViewCopyText(entries);
		}
		SetClipboardText(text);
	}

	void SetClipboardText(const std::wstring& text) noexcept
	{
		if (!::OpenClipboard(window)) return;
		::EmptyClipboard();
		const auto bytes = static_cast<SIZE_T>((text.size() + 1) * sizeof(wchar_t));
		HGLOBAL handle = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
		if (handle != nullptr) {
			if (void* memory = ::GlobalLock(handle)) {
				::memcpy(memory, text.c_str(), bytes);
				::GlobalUnlock(handle);
				::SetClipboardData(CF_UNICODETEXT, handle);
				handle = nullptr;
			}
		}
		if (handle != nullptr) ::GlobalFree(handle);
		::CloseClipboard();
	}

	void CollapseProblemsTree() noexcept
	{
		// This SDK predates TVE_COLLAPSERECURSE. Collect every expanded item
		// first (collapsing hides descendants mid-walk), then collapse all so
		// re-expanding a resource does not reveal still-expanded children.
		std::vector<HTREEITEM> expanded;
		for (auto item = TreeView_GetRoot(problemsTree); item;
			item = TreeView_GetNextItem(problemsTree, item, TVGN_NEXT)) {
			if (TreeView_GetChild(problemsTree, item)) expanded.push_back(item);
		}
		for (const auto item : expanded) {
			TreeView_Expand(problemsTree, item, TVE_COLLAPSE);
		}
		TreeView_SelectItem(problemsTree, nullptr);
		::SetFocus(problemsTree);
	}

	void ShowProblemsFilterMenu()
	{
		HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return;
		auto checkItem = [&](UINT id, UINT textId, bool checked) {
			MENUITEMINFOW itemInfo{};
			itemInfo.cbSize = sizeof(itemInfo);
			itemInfo.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE;
			itemInfo.wID = id;
			itemInfo.dwTypeData = const_cast<wchar_t*>(LS(textId));
			itemInfo.fState = checked ? MFS_CHECKED : 0;
			::InsertMenuItemW(menu, static_cast<UINT>(-1), TRUE, &itemInfo);
		};
		checkItem(1, STR_WORKBENCH_PANEL_PROBLEMS_SHOW_ERRORS, problemsFilter.ShowErrors());
		checkItem(2, STR_WORKBENCH_PANEL_PROBLEMS_SHOW_WARNINGS, problemsFilter.ShowWarnings());
		checkItem(3, STR_WORKBENCH_PANEL_PROBLEMS_SHOW_INFOS, problemsFilter.ShowInfos());
		::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		checkItem(4, STR_WORKBENCH_PANEL_PROBLEMS_ACTIVE_FILE_ONLY, problemsFilter.ActiveFileOnly());
		RECT buttonRect{};
		::GetWindowRect(problemsFilterButton, &buttonRect);
		const UINT flags = TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON;
		const int selected = ::TrackPopupMenu(menu, flags | TPM_RETURNCMD | TPM_NONOTIFY,
			buttonRect.left, buttonRect.bottom, 0, window, nullptr);
		::DestroyMenu(menu);
		bool changed = true;
		switch (selected) {
		case 1: problemsFilter.Flip(win32::ProblemsViewFilterState::Toggle::Errors); break;
		case 2: problemsFilter.Flip(win32::ProblemsViewFilterState::Toggle::Warnings); break;
		case 3: problemsFilter.Flip(win32::ProblemsViewFilterState::Toggle::Infos); break;
		case 4: problemsFilter.Flip(win32::ProblemsViewFilterState::Toggle::ActiveFile); break;
		default: changed = false; break;
		}
		if (changed) RebuildProblemsView();
	}

	void ClearProblemsFilters()
	{
		problemsFilter.Clear();
		if (problemsFilterEdit) {
			problemsFilterUpdating = true;
			::SetWindowTextW(problemsFilterEdit, L"");
			problemsFilterUpdating = false;
		}
		RebuildProblemsView();
		::SetFocus(problemsTree);
	}

	//! `problems.action.clearFilterText`: Esc clears only the text box; the
	//! More Filters toggles keep their state, matching upstream's command.
	void ClearProblemsFilterText()
	{
		if (problemsFilter.Text().empty()) return;
		problemsFilter.SetText({});
		if (problemsFilterEdit) {
			problemsFilterUpdating = true;
			::SetWindowTextW(problemsFilterEdit, L"");
			problemsFilterUpdating = false;
		}
		RebuildProblemsView();
	}

	HTREEITEM InsertProblemsRow(HTREEITEM parent, const std::size_t resource,
		const std::size_t marker, const std::size_t related, const ProblemsRowKind kind,
		const int heightLines)
	{
		problemsRows.push_back({ nullptr, kind, resource, marker, related });
		const auto rowIndex = problemsRows.size() - 1;
		TVINSERTSTRUCTW insert{};
		insert.hParent = parent;
		insert.hInsertAfter = TVI_LAST;
		insert.item.mask = TVIF_PARAM;
		insert.item.lParam = cxx::WindowMessage::ToLong(rowIndex);
		const HTREEITEM item = TreeView_InsertItem(problemsTree, &insert);
		problemsRows.back().item = item;
		if (item && heightLines > 1) {
			// TVS_NONEVENHEIGHT: a per-item height is a multiple of the base row.
			cxx::WindowMessage::Send<void>(problemsTree, TVM_SETITEMHEIGHT, heightLines,
				item);
		}
		return item;
	}

	void RebuildProblemsView()
	{
		problemsView = win32::ProjectProblemsViewTree(problems, problemsFilter, problemsActiveResource);
		if (problemsTree) {
			cxx::WindowMessage::Send<void>(problemsTree, WM_SETREDRAW, FALSE, 0);
			TreeView_DeleteAllItems(problemsTree);
			problemsRows.clear();
			for (std::size_t r = 0; r < problemsView.Resources().size(); ++r) {
				const auto& resource = problemsView.Resources()[r];
				const HTREEITEM resourceItem = InsertProblemsRow(TVI_ROOT, r, 0, 0,
					ProblemsRowKind::Resource, 1);
				for (std::size_t m = 0; m < resource.Markers().size(); ++m) {
					const auto& marker = resource.Markers()[m];
					const HTREEITEM markerItem = InsertProblemsRow(resourceItem, r, m, 0,
						ProblemsRowKind::Marker,
						problemsMultiline
							? static_cast<int>(std::max<std::size_t>(1, marker.Lines().size())) : 1);
					for (std::size_t n = 0; n < marker.Entry().RelatedInformation().size(); ++n) {
						InsertProblemsRow(markerItem, r, m, n,
							ProblemsRowKind::RelatedInformation, 1);
					}
					TreeView_Expand(problemsTree, markerItem, TVE_EXPAND);
				}
				TreeView_Expand(problemsTree, resourceItem, TVE_EXPAND);
			}
			cxx::WindowMessage::Send<void>(problemsTree, WM_SETREDRAW, TRUE, 0);
			problemsScrollbar.Update();
			::InvalidateRect(problemsTree, nullptr, FALSE);
		}
		// The Problems tab keeps its plain "Problems" label; the count moves to a
		// NumberBadge drawn in DrawOwnerButton. A repaint is required here because
		// the badge count lives in the projection, not the window text.
		if (problemsButton) ::InvalidateRect(problemsButton, nullptr, FALSE);
		if (problemsFilterBadge) {
			// Upstream's filtered-count badge: "Showing {0} of {1}", hidden while
			// the filter changes nothing (the widget's badge only appears when
			// filtered != total).
			const std::wstring badge = problemsView.VisibleMarkers() != problemsView.TotalMarkers()
				? FormatProblemsMessage(LS(STR_WORKBENCH_PANEL_PROBLEMS_FILTER_BADGE),
					std::to_wstring(problemsView.VisibleMarkers()),
					std::to_wstring(problemsView.TotalMarkers()))
				: std::wstring{};
			::SetWindowTextW(problemsFilterBadge, badge.c_str());
		}
		if (problemsEmptyMessage) {
			UINT textId = 0;
			switch (problemsView.EmptyState()) {
			case win32::EProblemsViewEmptyState::Workspace:
				textId = STR_WORKBENCH_PANEL_PROBLEMS_EMPTY_WORKSPACE; break;
			case win32::EProblemsViewEmptyState::ActiveFile:
				textId = STR_WORKBENCH_PANEL_PROBLEMS_EMPTY_ACTIVE_FILE; break;
			case win32::EProblemsViewEmptyState::Filtered:
				textId = STR_WORKBENCH_PANEL_PROBLEMS_EMPTY_FILTERED; break;
			default: break;
			}
			if (textId != 0) ::SetWindowTextW(problemsEmptyMessage, LS(textId));
		}
		UpdateProblemsTooltips();
		RevealProblemsForActiveDocument();
		LayoutChildren();
	}

	//! Scrolls the tree so that `target` is its first visible row. A TreeView has
	//! no "set top row" message, so the row is reached by walking visible items.
	void SetProblemsFirstVisibleRow(int target)
	{
		if (problemsTree == nullptr) return;
		auto item = TreeView_GetRoot(problemsTree);
		for (int index = 0; item != nullptr && index < std::max(0, target); ++index) {
			item = TreeView_GetNextVisible(problemsTree, item);
		}
		if (item != nullptr) (void)TreeView_SelectSetFirstVisible(problemsTree, item);
	}

	[[nodiscard]] TOOLINFOW TooltipInfo(cxx::WindowMessage::Handle control) const noexcept
	{
		TOOLINFOW tool{};
		tool.cbSize = sizeof(tool);
		tool.uFlags = TTF_IDISHWND;
		tool.hwnd = window;
		tool.uId = reinterpret_cast<UINT_PTR>(control);
		return tool;
	}

	void RegisterTooltip(cxx::WindowMessage::Handle control) const
	{
		if (!control || !problemsTooltip) return;
		auto tool = TooltipInfo(control);
		tool.uFlags |= TTF_SUBCLASS;
		tool.lpszText = LPSTR_TEXTCALLBACKW;
		cxx::WindowMessage::Send<void>(problemsTooltip, TTM_ADDTOOLW, 0, &tool);
	}

	void SetTooltip(cxx::WindowMessage::Handle control, std::wstring text) const
	{
		if (!control || !problemsTooltip) return;
		auto tool = TooltipInfo(control);
		tool.lpszText = text.data();
		cxx::WindowMessage::Send<void>(problemsTooltip, TTM_UPDATETIPTEXTW, 0, &tool);
	}

	//! The Problems tab's `title` is upstream's `Total {0} Problems`; the two
	//! view-title actions carry their command titles as tooltips.
	void UpdateProblemsTooltips()
	{
		if (problemsTooltip == nullptr) return;
		SetTooltip(problemsButton, FormatProblemsMessage(LS(STR_WORKBENCH_PANEL_PROBLEMS_TAB_TOOLTIP),
			std::to_wstring(problemsView.TotalMarkers()), {}));
		SetTooltip(problemsCollapseAllButton, LS(STR_WORKBENCH_PANEL_PROBLEMS_COLLAPSE_ALL));
		SetTooltip(problemsFilterButton, LS(STR_WORKBENCH_PANEL_PROBLEMS_MORE_FILTERS));
	}

	//! `problems.action.open` / `problems.action.openToSide`. This fork has no
	//! SIDE_GROUP yet, so both ids take the same activation path; recorded in
	//! window/CLAUDE.md. On a non-marker row Enter toggles expansion, the same
	//! behavior the upstream workbench tree has for a non-leaf element.
	void OpenSelectedProblemsRow()
	{
		const auto* entry = SelectedProblemsEntry();
		if (entry != nullptr) {
			if (problemActivation) problemActivation(*entry);
			return;
		}
		const auto item = TreeView_GetSelection(problemsTree);
		if (item == nullptr) return;
		TVITEMW query{};
		query.mask = TVIF_STATE | TVIF_CHILDREN;
		query.hItem = item;
		query.stateMask = TVIS_EXPANDED;
		if (!TreeView_GetItem(problemsTree, &query) || query.cChildren <= 0) return;
		TreeView_Expand(problemsTree, item,
			(query.state & TVIS_EXPANDED) != 0 ? TVE_COLLAPSE : TVE_EXPAND);
	}

	void RevealProblemsForActiveDocument()
	{
		if (!problemsAutoReveal || problemsFilter.ActiveFileOnly() || !problemsActiveResource
			|| !problemsTree) return;
		for (const auto& row : problemsRows) {
			if (row.kind != ProblemsRowKind::Resource) continue;
			const auto& resource = problemsView.Resources()[row.resource];
			if (resource.ResourceUri() == *problemsActiveResource) {
				TreeView_Expand(problemsTree, row.item, TVE_EXPAND);
				TreeView_EnsureVisible(problemsTree, row.item);
				return;
			}
		}
	}

	//! Executes one registered Problems-view command id (`problems.action.*`
	//! and the `workbench.actions.*.workbench.panel.markers.view.*` actions).
	//! `toggleProblems`/`showErrorsWarnings` are owned by the panel host, not
	//! this tool. Returns false where upstream's command needs a service this
	//! fork does not ship; the caller reports that as the typed unsupported
	//! terminal rather than silently succeeding.
	[[nodiscard]] bool ExecuteProblemsViewCommand(std::string_view commandId) noexcept
	{
		static constexpr std::string_view kMarkersView =
			"workbench.actions.workbench.panel.markers.view.";
		static constexpr std::string_view kMarkersTreeView =
			"workbench.actions.treeView.workbench.panel.markers.view.";
		static constexpr std::string_view kMarkersTableView =
			"workbench.actions.table.workbench.panel.markers.view.";
		const auto toggle = [this](win32::ProblemsViewFilterState::Toggle flag) {
			problemsFilter.Flip(flag);
			RebuildProblemsView();
			return true;
		};
		if (commandId == "problems.action.open") { OpenSelectedProblemsRow(); return true; }
		// "Open to the Side" needs a split editor group, which does not exist here.
		if (commandId == "problems.action.openToSide") return false;
		if (commandId == "problems.action.copy") { CopySelectedProblems(false); return true; }
		if (commandId == "problems.action.copyMessage"
			|| commandId == "problems.action.copyRelatedInformationMessage") {
			CopySelectedProblems(true);
			return true;
		}
		if (commandId == "problems.action.clearFilterText") { ClearProblemsFilterText(); return true; }
		if (commandId == "problems.action.focusFilter") {
			if (problemsFilterEdit) ::SetFocus(problemsFilterEdit);
			return problemsFilterEdit != nullptr;
		}
		if (commandId == "problems.action.focusProblemsFromFilter") {
			if (problemsTree) ::SetFocus(problemsTree);
			return problemsTree != nullptr;
		}
		if (commandId == "problems.action.showMultilineMessage") {
			problemsMultiline = true;
			RebuildProblemsView();
			return true;
		}
		if (commandId == "problems.action.showSinglelineMessage") {
			problemsMultiline = false;
			RebuildProblemsView();
			return true;
		}
		// Quick fixes need a code-action service this fork does not ship.
		if (commandId == "problems.action.showQuickFixes") return false;
		if (commandId.size() > kMarkersView.size() && commandId.starts_with(kMarkersView)) {
			const std::string_view name = commandId.substr(kMarkersView.size());
			if (name == "toggleErrors") return toggle(win32::ProblemsViewFilterState::Toggle::Errors);
			if (name == "toggleWarnings") return toggle(win32::ProblemsViewFilterState::Toggle::Warnings);
			if (name == "toggleInfos") return toggle(win32::ProblemsViewFilterState::Toggle::Infos);
			if (name == "toggleActiveFile") return toggle(win32::ProblemsViewFilterState::Toggle::ActiveFile);
			// Hiding excluded files needs a files-exclude configuration store.
			if (name == "toggleExcludedFiles") return false;
		}
		if (commandId.size() > kMarkersTreeView.size() && commandId.starts_with(kMarkersTreeView)) {
			if (commandId.substr(kMarkersTreeView.size()) == "collapseAll") {
				CollapseProblemsTree();
				return true;
			}
		}
		if (commandId.size() > kMarkersTableView.size() && commandId.starts_with(kMarkersTableView)) {
			const std::string_view name = commandId.substr(kMarkersTableView.size());
			// Tree is the only implemented view mode; `viewAsTable` reports the
			// unsupported terminal rather than switching to a nonexistent table.
			if (name == "viewAsTree") return true;
			if (name == "viewAsTable") return false;
		}
		return false;
	}

	void DrawProblemsItem(NMTVCUSTOMDRAW& draw)
	{
		const auto item = reinterpret_cast<HTREEITEM>(draw.nmcd.dwItemSpec);
		TVITEMW query{};
		query.hItem = item;
		query.mask = TVIF_PARAM;
		if (!TreeView_GetItem(problemsTree, &query)) return;
		const auto index = static_cast<std::size_t>(query.lParam);
		if (index >= problemsRows.size()) return;
		const auto& row = problemsRows[index];
		if (row.resource >= problemsView.Resources().size()) return;
		const auto& resource = problemsView.Resources()[row.resource];

		RECT line{};
		if (!TreeView_GetItemRect(problemsTree, item, &line, FALSE)) return;
		RECT text{};
		if (!TreeView_GetItemRect(problemsTree, item, &text, TRUE)) return;
		RECT client{};
		::GetClientRect(problemsTree, &client);
		line.left = client.left;
		line.right = client.right;
		const bool selected = (draw.nmcd.uItemState & CDIS_SELECTED) != 0;
		const bool focused = ::GetFocus() == problemsTree;
		const HBRUSH background = ::CreateSolidBrush(
			(selected ? focused ? palette.Color(theme::ColorRole::ListActiveSelectionBackground) : palette.Color(theme::ColorRole::Raised)
				: palette.Color(theme::ColorRole::BottomPanel)).ToColorRef());
		if (background) {
			::FillRect(draw.nmcd.hdc, &line, background);
			::DeleteObject(background);
		}
		const auto previousFont = ::SelectObject(draw.nmcd.hdc, font.Get());
		::SetBkMode(draw.nmcd.hdc, TRANSPARENT);
		const auto mainColor = selected && focused ? palette.Color(theme::ColorRole::ListActiveSelectionForeground)
			: palette.Color(theme::ColorRole::PrimaryText);
		const auto secondaryColor = selected && focused ? palette.Color(theme::ColorRole::ListActiveSelectionForeground)
			: palette.Color(theme::ColorRole::DescriptionText);
		const int rowHeight = Scale(kProblemsRowHeightDip, dpi);
		const int iconSide = Scale(16, dpi);
		const int iconTop = line.top + std::max(0, (rowHeight - iconSide) / 2);
		text.right = std::max(text.left, client.right - Scale(10, dpi));
		if (row.kind == ProblemsRowKind::Resource) {
			// Twistie + file icon + basename + folder description + count badge.
			TVITEMW itemState{};
			itemState.mask = TVIF_STATE;
			itemState.hItem = item;
			itemState.stateMask = TVIS_EXPANDED;
			TreeView_GetItem(problemsTree, &itemState);
			const bool expanded = (itemState.state & TVIS_EXPANDED) != 0;
			viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc,
				{ text.left - iconSide, iconTop, text.left, iconTop + iconSide },
				expanded ? L"chevron-down" : L"chevron-right", secondaryColor.ToColorRef());
			const RECT iconBox{ text.left, iconTop, text.left + iconSide, iconTop + iconSide };
			if (icons::CSetiFont::Instance().IsAvailable()) {
				// The bundled `vs-seti` theme is VS Code's default file icon theme;
				// its `light` section applies to ColorThemeKind.Light alone.
				const auto icon = icons::seti::ResolveSetiFileIcon(resource.Name(), false,
					theme::CThemeService::IsActiveColorThemeLightKind()
						? icons::seti::EIconVariant::Light : icons::seti::EIconVariant::Dark);
				if (icon) {
					icons::seti::DrawSetiIcon(draw.nmcd.hdc, iconBox, icon->character,
						icon->color == icons::seti::kInheritColor
							? mainColor.ToColorRef() : icons::seti::ColorRefFromThemeRgb(icon->color));
					text.left += iconSide + Scale(6, dpi);
				}
			} else {
				// seti.ttf could not be registered: fall back to the first-party
				// Codicon association table rather than paint unrelated glyphs.
				viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, iconBox,
					explorer::ResolveExplorerFileIconCodicon(resource.Name(), false, expanded, false),
					mainColor.ToColorRef());
				text.left += iconSide + Scale(6, dpi);
			}
			const int textEnd = text.right;
			SIZE nameSize{}, descriptionSize{};
			::SetTextColor(draw.nmcd.hdc, mainColor.ToColorRef());
			::GetTextExtentPoint32W(draw.nmcd.hdc, resource.Name().data(),
				static_cast<int>(resource.Name().size()), &nameSize);
			::GetTextExtentPoint32W(draw.nmcd.hdc, resource.Description().data(),
				static_cast<int>(resource.Description().size()), &descriptionSize);
			const int available = textEnd - text.left;
			const int nameWidth = std::max(0, std::min(static_cast<int>(nameSize.cx),
				available - std::min(static_cast<int>(descriptionSize.cx) + Scale(6, dpi), available / 3)));
			RECT name = text;
			name.right = name.left + nameWidth;
			::DrawTextW(draw.nmcd.hdc, resource.Name().data(), static_cast<int>(resource.Name().size()),
				&name, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
			int cursor = std::min(textEnd, static_cast<int>(name.right) + Scale(6, dpi));
			if (!resource.Description().empty() && cursor < textEnd) {
				::SetTextColor(draw.nmcd.hdc, secondaryColor.ToColorRef());
				RECT descriptionRect{ cursor, text.top, textEnd, text.bottom };
				::DrawTextW(draw.nmcd.hdc, resource.Description().data(),
					static_cast<int>(resource.Description().size()), &descriptionRect,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
				cursor += static_cast<int>(descriptionSize.cx);
			}
			// CountBadge = the number of *visible* markers under this resource.
			const auto count = std::to_wstring(resource.Markers().size());
			DrawCountBadge(draw.nmcd.hdc, cursor + Scale(8, dpi), line.top, rowHeight,
				count, palette, font.Get());
		} else if (row.kind == ProblemsRowKind::Marker) {
			if (row.marker >= resource.Markers().size()) return;
			const auto& marker = resource.Markers()[row.marker];
			// Twistie only when the marker owns related-information children.
			if (!marker.Entry().RelatedInformation().empty()) {
				TVITEMW itemState{};
				itemState.mask = TVIF_STATE;
				itemState.hItem = item;
				itemState.stateMask = TVIS_EXPANDED;
				TreeView_GetItem(problemsTree, &itemState);
				const bool expanded = (itemState.state & TVIS_EXPANDED) != 0;
				viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc,
					{ text.left - iconSide, iconTop, text.left, iconTop + iconSide },
					expanded ? L"chevron-down" : L"chevron-right", secondaryColor.ToColorRef());
			}
			viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc,
				{ text.left, iconTop, text.left + iconSide, iconTop + iconSide },
				SeverityCodicon(marker.Entry().Severity()),
				SeverityIconColor(palette, marker.Entry().Severity()));
			text.left += iconSide + Scale(6, dpi);
			const int firstLineHeight = rowHeight;
			// Line 1 carries message + details ([Ln X, Col Y] + source + code).
			std::wstring details;
			if (!marker.Entry().Source().empty()) details += marker.Entry().Source();
			if (!marker.Entry().Code().empty()) {
				if (!details.empty()) details += L' ';
				details += marker.Entry().Code();
			}
			if (!details.empty()) details += L' ';
			details += MarkerLocationText(marker.Entry().Range());
			RECT firstLine{ text.left, line.top, text.right, line.top + firstLineHeight };
			DrawTextRuns(draw.nmcd.hdc, firstLine,
				marker.Lines().empty() ? std::wstring{} : marker.Lines()[0],
				mainColor.ToColorRef(), details, secondaryColor.ToColorRef(), Scale(6, dpi));
			::SetTextColor(draw.nmcd.hdc, mainColor.ToColorRef());
			const std::size_t lineCount = problemsMultiline ? marker.Lines().size() : 1;
			for (std::size_t index2 = 1; index2 < lineCount; ++index2) {
				RECT lineRect{ text.left, line.top + static_cast<int>(index2) * rowHeight,
					text.right, line.top + static_cast<int>(index2 + 1) * rowHeight };
				::DrawTextW(draw.nmcd.hdc, marker.Lines()[index2].data(),
					static_cast<int>(marker.Lines()[index2].size()), &lineRect,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
			}
		} else {
			// RelatedInformation: file basename + [Ln X, Col Y] + ':' + message.
			if (row.marker >= resource.Markers().size()) return;
			const auto& related = resource.Markers()[row.marker].Entry().RelatedInformation();
			if (row.related >= related.size()) return;
			const auto& item2 = related[row.related];
			const auto separator = item2.ResourceUri().find_last_of(L"/\\");
			std::wstring name = separator == std::wstring::npos ? item2.ResourceUri()
				: item2.ResourceUri().substr(separator + 1);
			name += L' ';
			name += MarkerLocationText(item2.Range());
			::SetTextColor(draw.nmcd.hdc, mainColor.ToColorRef());
			RECT nameRect = text;
			SIZE nameSize{};
			::GetTextExtentPoint32W(draw.nmcd.hdc, name.data(), static_cast<int>(name.size()), &nameSize);
			nameRect.right = nameRect.left + static_cast<int>(nameSize.cx);
			::DrawTextW(draw.nmcd.hdc, name.data(), static_cast<int>(name.size()), &nameRect,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
			::SetTextColor(draw.nmcd.hdc, secondaryColor.ToColorRef());
			RECT sep{ nameRect.right, text.top, std::min(text.right, nameRect.right + Scale(6, dpi)), text.bottom };
			::DrawTextW(draw.nmcd.hdc, L":", 1, &sep, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
			::SetTextColor(draw.nmcd.hdc, mainColor.ToColorRef());
			RECT message{ sep.right, text.top, text.right, text.bottom };
			::DrawTextW(draw.nmcd.hdc, item2.Message().data(), static_cast<int>(item2.Message().size()),
				&message, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
		}
		::SelectObject(draw.nmcd.hdc, previousFont);
	}

	[[nodiscard]] const win32::OutputPanelChannel* SelectedOutputChannel() const noexcept
	{
		if (!selectedOutputChannelId) return nullptr;
		return outputs.Find(*selectedOutputChannelId);
	}

	//! Marks programmatic Output body changes so the selection notifications they
	//! raise are not taken for a user caret move, and restores the previous mark.
	class OutputTextUpdatingScope {
	public:
		explicit OutputTextUpdatingScope(Impl& owner) noexcept
			: m_owner(owner), m_was(owner.outputTextUpdating) { m_owner.outputTextUpdating = true; }
		~OutputTextUpdatingScope() { m_owner.outputTextUpdating = m_was; }
		OutputTextUpdatingScope(const OutputTextUpdatingScope&) = delete;
		OutputTextUpdatingScope& operator=(const OutputTextUpdatingScope&) = delete;

	private:
		Impl& m_owner;
		const bool m_was;
	};

	//! Applies the filtered text to the control. A pure append is committed with
	//! EM_REPLACESEL at the end so live channels do not repaint the whole body
	//! on every produced line; any other change is a full replace.
	void WriteOutputText(const win32::OutputViewFilteredText& filtered)
	{
		if (outputText == nullptr) return;
		const OutputTextUpdatingScope updating{ *this };
		const bool append = filtered.text.size() >= outputDisplayText.size()
			&& filtered.text.compare(0, outputDisplayText.size(), outputDisplayText) == 0;
		if (append && !outputDisplayText.empty()) {
			const int length = static_cast<int>(outputDisplayText.size());
			cxx::WindowMessage::Send<void>(outputText, EM_SETSEL, length, length);
			cxx::WindowMessage::Send<void>(outputText, EM_REPLACESEL, FALSE,
				filtered.text.data() + length);
		} else if (outputRichEditModule != nullptr) {
			SETTEXTEX replace{ ST_DEFAULT, 1200 };
			cxx::WindowMessage::Send<void>(outputText, EM_SETTEXTEX,
				&replace,
				filtered.text.c_str());
		} else {
			::SetWindowTextW(outputText, filtered.text.c_str());
		}
		outputDisplayText = filtered.text;
		if (outputRichEditModule == nullptr) return;
		ApplyOutputTextFormat(filtered.matchRanges);
		if (!filtered.matchRanges.empty()) {
			cxx::WindowMessage::Send<void>(outputText, EM_SETSEL, outputDisplayText.size(), outputDisplayText.size());
		}
	}

	//! Paints the displayed Output text in the palette colors: base colors
	//! first, then the include-pattern match ranges as upstream's find-match
	//! highlight decorations. It changes the selection and leaves restoring it
	//! to the caller.
	void ApplyOutputTextFormat(std::span<const win32::OutputViewTextRange> matches)
	{
		CHARFORMAT2W base{};
		base.cbSize = sizeof(base);
		base.dwMask = CFM_COLOR | CFM_BACKCOLOR;
		base.crTextColor = palette.Color(theme::ColorRole::PrimaryText).ToColorRef();
		base.crBackColor = palette.Color(theme::ColorRole::BottomPanel).ToColorRef();
		// SCF_DEFAULT too, so the empty body's caret and the next insertion start
		// in the palette color rather than the automatic system text color.
		cxx::WindowMessage::Send<void>(outputText, EM_SETCHARFORMAT, SCF_DEFAULT, &base);
		cxx::WindowMessage::Send<void>(outputText, EM_SETCHARFORMAT, SCF_ALL, &base);
		if (!matches.empty()) {
			CHARFORMAT2W match{};
			match.cbSize = sizeof(match);
			match.dwMask = CFM_BACKCOLOR;
			match.crBackColor = palette.Color(theme::ColorRole::SearchMatchHighlightBackground).ToColorRef();
			for (const auto& range : matches) {
				CHARRANGE matchRange{
					static_cast<LONG>(range.offset),
					static_cast<LONG>(range.offset + range.length) };
				cxx::WindowMessage::Send<void>(outputText, EM_EXSETSEL, 0,
					&matchRange);
				cxx::WindowMessage::Send<void>(outputText, EM_SETCHARFORMAT, SCF_SELECTION,
					&match);
			}
		}
	}

	//! Upstream's output editors set `lineDecorationsWidth: 20` with line
	//! numbers, glyph margin and folding off, so the text starts 20px in.
	void ApplyOutputTextMargins() const noexcept
	{
		if (outputText == nullptr) return;
		cxx::WindowMessage::Send<void>(outputText, EM_SETMARGINS, EC_LEFTMARGIN,
			MAKELPARAM(Scale(kOutputTextLeftMarginDip, dpi), 0));
	}

	//! Paints the Output body's text again after its font changed. A plain-text
	//! Rich Edit resets every character, and its default format, to the
	//! automatic system text color (black) on WM_SETFONT, so without this the
	//! body stays black until the next line arrives (#420). The body's own
	//! subclass calls it after every WM_SETFONT, whoever sent it: the panel
	//! host also sends its chrome font to every descendant before each tool
	//! layout. The text, selection, and scroll position are unchanged.
	void RestoreOutputTextFormat()
	{
		if (closed || outputText == nullptr || outputRichEditModule == nullptr) return;
		const OutputTextUpdatingScope updating{ *this };
		CHARRANGE selection{};
		cxx::WindowMessage::Send<void>(outputText, EM_EXGETSEL, 0, &selection);
		const auto firstVisibleLine = cxx::WindowMessage::Send(outputText, EM_GETFIRSTVISIBLELINE, 0, 0);
		// The match ranges index the text on screen; if the channel has moved on
		// since the last render, repaint the base colors only and let the next
		// render bring the highlights.
		const auto filtered = FilteredOutputText();
		ApplyOutputTextFormat(filtered.MatchesFor(outputDisplayText));
		cxx::WindowMessage::Send<void>(outputText, EM_EXSETSEL, 0, &selection);
		const auto delta = firstVisibleLine - cxx::WindowMessage::Send(outputText, EM_GETFIRSTVISIBLELINE, 0, 0);
		if (delta != 0) cxx::WindowMessage::Send(outputText, EM_LINESCROLL, 0, delta);
	}

	static LRESULT CALLBACK OutputTextSubclassProc(cxx::WindowMessage::Handle hwnd, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR subclassId, DWORD_PTR data)
	{
		if (message == WM_NCDESTROY) {
			::RemoveWindowSubclass(hwnd, OutputTextSubclassProc, subclassId);
			return ::DefSubclassProc(hwnd, message, wParam, lParam);
		}
		if (message == WM_STYLECHANGING && lParam) {
			// DarkMode::setDarkRichEdit reapplies native edges on theme changes.
			// The panel owns the separator. Keep scrolling and other style changes.
			auto& style = *reinterpret_cast<STYLESTRUCT*>(lParam);
			if (wParam == cxx::WindowMessage::ToWord(GWL_STYLE)) style.styleNew &= ~WS_BORDER;
			if (wParam == cxx::WindowMessage::ToWord(GWL_EXSTYLE)) style.styleNew &= ~WS_EX_CLIENTEDGE;
		}
		if (message == WM_SETFONT) {
			// The body is an editor surface: whatever font a sender passes (the
			// panel host sends its chrome font to every descendant before each
			// layout), it keeps the editor font (#422).
			auto& impl = *reinterpret_cast<Impl*>(data);
			if (const HFONT editor = impl.editorFont.Get()) wParam = cxx::WindowMessage::ToWord(editor);
			const LRESULT result = ::DefSubclassProc(hwnd, message, wParam, lParam);
			impl.ApplyOutputTextMargins();
			impl.RestoreOutputTextFormat();
			return result;
		}
		return ::DefSubclassProc(hwnd, message, wParam, lParam);
	}

	//! The selected channel's text through the current view filter.
	[[nodiscard]] win32::OutputViewFilteredText FilteredOutputText() const
	{
		const auto* channel = SelectedOutputChannel();
		return win32::ApplyOutputViewFilter(
			channel != nullptr ? std::wstring_view(channel->projectedText) : std::wstring_view{},
			win32::ParseOutputViewFilterText(outputFilterText));
	}

	//! The committed render path: selected channel text through the view filter,
	//! then reveal-last-line unless the user locked scrolling.
	void RenderOutputText(bool forceFullReplace = false)
	{
		const auto filtered = FilteredOutputText();
		if (forceFullReplace) outputDisplayText.clear();
		WriteOutputText(filtered);
		if (!outputScrollLock) {
			// Upstream reveals the last line on every content change unless the
			// scroll lock is set; EM_SCROLLCARET after a caret-at-end write lands
			// on the last wrapped line.
			cxx::WindowMessage::Send<void>(outputText, EM_SETSEL, outputDisplayText.size(), outputDisplayText.size());
			cxx::WindowMessage::Send<void>(outputText, EM_SCROLLCARET, 0, 0);
		}
	}

	//! `output.smartScroll.enabled`: an explicit caret move onto a non-last
	//! logical line locks auto-scrolling; a caret on the last line unlocks it.
	void UpdateOutputScrollLockFromCaret()
	{
		if (!outputSmartScroll || outputTextUpdating || outputRichEditModule == nullptr) return;
		CHARRANGE selection{};
		cxx::WindowMessage::Send<void>(outputText, EM_EXGETSEL, 0, &selection);
		const auto caret = static_cast<std::size_t>(std::max<LONG>(0, selection.cpMin));
		const auto clamped = std::min(caret, outputDisplayText.size());
		const std::size_t caretLine = static_cast<std::size_t>(std::count(
			outputDisplayText.begin(), outputDisplayText.begin() + clamped, L'\n'));
		const std::size_t lastLine = static_cast<std::size_t>(std::count(
			outputDisplayText.begin(), outputDisplayText.end(), L'\n'));
		const bool locked = caretLine != lastLine;
		if (locked != outputScrollLock) SetOutputScrollLock(locked);
	}

	void SetOutputScrollLock(const bool locked)
	{
		outputScrollLock = locked;
		UpdateOutputTooltips();
		if (outputScrollLockButton) ::InvalidateRect(outputScrollLockButton, nullptr, FALSE);
		if (!locked && outputText != nullptr) {
			// Unlocking means auto-scrolling is on again; upstream's next content
			// change reveals the end, and doing it immediately matches the
			// "Turn Auto Scrolling On" affordance the user just picked.
			cxx::WindowMessage::Send<void>(outputText, EM_SETSEL, outputDisplayText.size(), outputDisplayText.size());
			cxx::WindowMessage::Send<void>(outputText, EM_SCROLLCARET, 0, 0);
		}
	}

	void ClearOutputFilterText()
	{
		if (outputFilterText.empty()) return;
		outputFilterText.clear();
		if (outputFilterEdit) {
			outputFilterUpdating = true;
			::SetWindowTextW(outputFilterEdit, L"");
			outputFilterUpdating = false;
		}
		RenderOutputText();
	}

	void ShowOutputFind(const bool show)
	{
		if (outputFindVisible == show) {
			if (show && outputFindEdit) ::SetFocus(outputFindEdit);
			return;
		}
		outputFindVisible = show;
		LayoutChildren();
		if (show) {
			if (outputFindEdit) {
				::SetFocus(outputFindEdit);
				cxx::WindowMessage::Send<void>(outputFindEdit, EM_SETSEL, 0, -1);
			}
		} else {
			if (outputFindEdit) ::SetWindowTextW(outputFindEdit, L"");
			if (outputFindCount) ::SetWindowTextW(outputFindCount, L"");
			if (outputText) ::SetFocus(outputText);
		}
	}

	//! Finds the next/previous case-insensitive occurrence in the displayed
	//! (filtered) text and reports "n of m" like upstream's find widget count.
	void OutputFindNext(const bool previous)
	{
		if (outputText == nullptr || outputFindEdit == nullptr) return;
		const int length = ::GetWindowTextLengthW(outputFindEdit);
		std::wstring query(static_cast<std::size_t>(std::max(0, length)), L'\0');
		if (!query.empty()) ::GetWindowTextW(outputFindEdit, query.data(),
			static_cast<int>(query.size() + 1));
		const auto lower = [](const std::wstring& value) {
			std::wstring lowered = value;
			std::ranges::transform(lowered, lowered.begin(),
				[](wchar_t character) { return static_cast<wchar_t>(std::towlower(character)); });
			return lowered;
		};
		const std::wstring loweredText = lower(outputDisplayText);
		const std::wstring loweredQuery = lower(query);
		std::vector<std::size_t> matches;
		if (!loweredQuery.empty()) {
			for (std::size_t position = loweredText.find(loweredQuery);
				position != std::wstring::npos;
				position = loweredText.find(loweredQuery, position + 1)) {
				matches.push_back(position);
			}
		}
		std::size_t current = matches.size();
		if (!matches.empty()) {
			DWORD start = 0, end = 0;
			cxx::WindowMessage::Send<void>(outputText, EM_GETSEL,
				&start, &end);
			if (previous) {
				const auto above = std::lower_bound(matches.begin(), matches.end(),
					static_cast<std::size_t>(start));
				current = above == matches.begin() ? matches.size() - 1
					: static_cast<std::size_t>(above - matches.begin() - 1);
			} else {
				const auto next = std::upper_bound(matches.begin(), matches.end(),
					static_cast<std::size_t>(end));
				current = next == matches.end() ? 0
					: static_cast<std::size_t>(next - matches.begin());
			}
			const auto begin = static_cast<int>(matches[current]);
			cxx::WindowMessage::Send<void>(outputText, EM_SETSEL, begin, begin + static_cast<int>(query.size()));
			cxx::WindowMessage::Send<void>(outputText, EM_SCROLLCARET, 0, 0);
		}
		if (outputFindCount) {
			std::wstring count;
			if (!query.empty() && matches.empty()) count = LS(STR_WORKBENCH_PANEL_OUTPUT_FIND_NO_RESULTS);
			else if (!matches.empty()) {
				count = FormatProblemsMessage(LS(STR_WORKBENCH_PANEL_OUTPUT_FIND_COUNT),
					std::to_wstring(current + 1), std::to_wstring(matches.size()));
			}
			::SetWindowTextW(outputFindCount, count.c_str());
		}
	}

	void ShowOutputActionsMenu()
	{
		HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return;
		const auto appendItem = [&](UINT id, UINT textId, bool enabled) {
			MENUITEMINFOW itemInfo{};
			itemInfo.cbSize = sizeof(itemInfo);
			itemInfo.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE;
			itemInfo.wID = id;
			itemInfo.fState = enabled ? MFS_ENABLED : MFS_DISABLED;
			itemInfo.dwTypeData = const_cast<wchar_t*>(LS(textId));
			::InsertMenuItemW(menu, static_cast<UINT>(-1), TRUE, &itemInfo);
		};
		// Upstream's precondition is a file-backed active channel
		// (CONTEXT_ACTIVE_FILE_OUTPUT); here only Log channels have a file (#421).
		const auto* active = SelectedOutputChannel();
		appendItem(1, STR_WORKBENCH_PANEL_OUTPUT_OPEN_IN_EDITOR,
			active != nullptr && active->kind == output::EOutputChannelKind::Log);
		appendItem(2, STR_WORKBENCH_PANEL_OUTPUT_SAVE_AS, true);
		RECT buttonRect{};
		::GetWindowRect(outputMoreActionsButton, &buttonRect);
		const UINT flags = TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON;
		const int selected = ::TrackPopupMenu(menu, flags | TPM_RETURNCMD | TPM_NONOTIFY,
			buttonRect.left, buttonRect.bottom, 0, window, nullptr);
		::DestroyMenu(menu);
		switch (selected) {
		case 1: (void)RunOutputCommand("workbench.action.openActiveLogOutputFile"); break;
		case 2: (void)RunOutputCommand("workbench.action.saveActiveLogOutputAs"); break;
		default: break;
		}
	}

	//! One user-originated view-title action, executed through the registered
	//! stable command so enablement and terminal status stay the registry's.
	bool RunOutputCommand(std::string_view commandId) noexcept
	{
		const auto callback = outputViewCommand;
		if (closed || !callback) return false;
		return CallbackBoundary::Invoke([&] { return (*callback)(commandId); },
			[]() noexcept { return false; });
	}

	//! Executes one registered Output-view command. Only commands whose state is
	//! view-local are handled here; everything else returns false so the host
	//! executor answers its own typed terminal (service mutations, file routes).
	[[nodiscard]] bool ExecuteOutputViewCommand(std::string_view commandId) noexcept
	{
		if (commandId == "workbench.output.action.toggleAutoScroll") {
			SetOutputScrollLock(!outputScrollLock);
			return true;
		}
		if (commandId == "workbench.actions.workbench.panel.output.clearFilterText") {
			ClearOutputFilterText();
			return true;
		}
		return false;
	}

	//! Upstream command titles on the view-title action tooltips: Clear Output,
	//! Turn Auto Scrolling On/Off, and the `...` menu's first entry.
	void UpdateOutputTooltips()
	{
		if (problemsTooltip == nullptr) return;
		SetTooltip(outputClearButton, LS(STR_WORKBENCH_PANEL_OUTPUT_CLEAR));
		SetTooltip(outputScrollLockButton, LS(outputScrollLock
			? STR_WORKBENCH_PANEL_OUTPUT_AUTO_SCROLL_ON : STR_WORKBENCH_PANEL_OUTPUT_AUTO_SCROLL_OFF));
		SetTooltip(outputMoreActionsButton, LS(STR_WORKBENCH_PANEL_MORE_ACTIONS));
	}

	void SelectOutput(int index)
	{
		if (index < 0 || static_cast<std::size_t>(index) >= outputs.Channels().size()) {
			selectedOutputChannelId.reset();
			RenderOutputText();
			return;
		}
		selectedOutputChannelId = outputs.Channels()[static_cast<std::size_t>(index)].channelId;
		RestoreOutputSelection();
		RenderOutputText();
	}

	void SelectOutputForSnapshot()
	{
		if (const auto* active = outputs.Active()) {
			selectedOutputChannelId = active->channelId;
			return;
		}
		if (selectedOutputChannelId && outputs.Find(*selectedOutputChannelId)) return;
		if (!outputs.Channels().empty()) {
			selectedOutputChannelId = outputs.Channels().front().channelId;
		} else {
			selectedOutputChannelId.reset();
		}
	}

	void RefreshOutputs()
	{
		cxx::WindowMessage::Send<void>(outputSelector, CB_RESETCONTENT, 0, 0);
		// Upstream's `workbench.output.menu.switchOutput` selector lists the
		// `0_ext_outputchannels` group, then `1_core_outputchannels`, with a
		// separator row between the non-empty groups and each group ordered by
		// label. The parallel channel ids resolve a selection back to the
		// model's identity; an empty id marks the separator row, which cannot
		// be selected.
		const auto groups = win32::GroupOutputViewChannels(outputs.Channels());
		outputSelectorIds.clear();
		outputSelectorIds.reserve(outputs.Channels().size() + 1);
		int selected = -1;
		const auto appendGroup = [&](const std::vector<std::size_t>& indexes) {
			for (const std::size_t channelIndex : indexes) {
				const auto& channel = outputs.Channels()[channelIndex];
				cxx::WindowMessage::Send<void>(outputSelector, CB_ADDSTRING, 0,
					channel.label.c_str());
				outputSelectorIds.push_back(channel.channelId);
				if (selectedOutputChannelId && channel.channelId == *selectedOutputChannelId) {
					selected = static_cast<int>(channelIndex);
				}
			}
		};
		appendGroup(groups.extensionChannels);
		if (groups.HasSeparator()) {
			cxx::WindowMessage::Send<void>(outputSelector, CB_ADDSTRING, 0, L"");
			outputSelectorIds.emplace_back();
		}
		appendGroup(groups.coreChannels);
		SelectOutput(selected);
	}

	void RestoreOutputSelection() noexcept
	{
		if (!outputSelector || closed) return;
		const auto selected = selectedOutputChannelId
			? std::ranges::find(outputSelectorIds, *selectedOutputChannelId) : outputSelectorIds.end();
		cxx::WindowMessage::Send<void>(outputSelector, CB_SETCURSEL, selected == outputSelectorIds.end()
			? -1 : selected - outputSelectorIds.begin(), 0);
	}

	bool RequestOutputSelection(const std::string& channelId) noexcept
	{
		if (requestingChannel || closed) return false;
		const auto selected = std::find_if(outputs.Channels().begin(), outputs.Channels().end(), [&](const auto& channel) {
			return channel.channelId == channelId;
		});
		if (selected == outputs.Channels().end()) {
			RestoreOutputSelection();
			return false;
		}
		if (selectedOutputChannelId && *selectedOutputChannelId == channelId) {
			RestoreOutputSelection();
			return true;
		}
		const auto callback = outputChannelSelection;
		requestingChannel = true;
		const bool accepted = CallbackBoundary::Invoke([&] {
			if (callback) {
				// SetOutputSnapshot can replace the entire combo and its backing ids.
				const std::string request(channelId);
				return (*callback)(request);
			}
			SelectOutput(static_cast<int>(std::distance(outputs.Channels().begin(), selected)));
			return true;
		}, []() noexcept { return false; });
		requestingChannel = false;
		// An owner that committed a snapshot during delivery remains authoritative,
		// even if it removed its callback before returning or reporting failure.
		if (callback || !accepted) RestoreOutputSelection();
		return !closed && accepted;
	}

	void Refresh()
	{
		if (!window || closed) return;
		RebuildProblemsView();
		RefreshOutputs();
	}
};

CBottomPanelTool::CBottomPanelTool(terminal::TerminalTabManagerDependencies terminalDependencies)
	: CBottomPanelTool(std::move(terminalDependencies), {}) {}

CBottomPanelTool::CBottomPanelTool(terminal::TerminalTabManagerDependencies terminalDependencies,
	std::shared_ptr<viewcontainer::IViewContainerPageHostService> sharedPages)
	: m_impl(std::make_unique<Impl>(std::move(terminalDependencies), std::move(sharedPages))) {}
CBottomPanelTool::~CBottomPanelTool() { Close(); }

bool CBottomPanelTool::Create(cxx::WindowMessage::Handle parent)
{
	if (!m_impl || m_impl->closed || m_impl->window || !parent) return false;
	const auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (!EnsureClass(instance)) return false;
	m_impl->window = ::CreateWindowExW(0, kWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
		0, 0, 0, 0, parent, nullptr, instance, this);
	if (!m_impl->window) return false;
	if (!m_impl->terminal->Create(m_impl->window)) {
		::DestroyWindow(m_impl->window);
		m_impl->window = nullptr;
		return false;
	}
	m_impl->terminal->SetPanelHeaderHost(m_impl->window);
	(void)m_impl->AttachActivePage();
	return true;
}

void CBottomPanelTool::Layout(const RECT& contentRect, unsigned int dpi)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->bounds = contentRect;
	m_impl->dpi = dpi ? dpi : kDefaultDpi;
	if (m_impl->font.Dpi() != m_impl->dpi) {
		(void)m_impl->font.Recreate(theme::ThemeFontKind::Chrome, m_impl->dpi);
		m_impl->ApplyFont(m_impl->terminalButton);
		m_impl->ApplyFont(m_impl->problemsButton);
		m_impl->ApplyFont(m_impl->outputButton);
		m_impl->ApplyFont(m_impl->debugConsoleButton);
		m_impl->ApplyFont(m_impl->portsButton);
		m_impl->ApplyFont(m_impl->problemsTree);
		m_impl->ApplyFont(m_impl->problemsFilterEdit);
		m_impl->ApplyFont(m_impl->problemsFilterBadge);
		m_impl->ApplyFont(m_impl->problemsEmptyMessage);
		m_impl->ApplyFont(m_impl->problemsClearFilters);
		m_impl->ApplyFont(m_impl->outputSelector);
		m_impl->inputLineHeight = controls::MeasureTextLineHeight(m_impl->window, m_impl->font.Get());
		// The closed selection and the rows in the popup have separate heights.
		cxx::WindowMessage::Send<void>(m_impl->outputSelector, CB_SETITEMHEIGHT, 0, Scale(26, m_impl->dpi));
		cxx::WindowMessage::Send<void>(m_impl->outputSelector, CB_SETITEMHEIGHT, -1,
			std::max(m_impl->inputLineHeight, Scale(18, m_impl->dpi)));
		m_impl->ApplyFont(m_impl->outputFilterEdit);
		m_impl->ApplyFont(m_impl->outputFindEdit);
		m_impl->ApplyFont(m_impl->outputFindCount);
		m_impl->ApplyFont(m_impl->maximizeButton);
		m_impl->ApplyFont(m_impl->closeButton);
	}
	if (m_impl->editorFont.Dpi() != m_impl->dpi) {
		(void)m_impl->editorFont.Recreate(theme::ThemeFontKind::Editor, m_impl->dpi);
		if (m_impl->outputText && m_impl->editorFont.Get()) {
			cxx::WindowMessage::Send<void>(m_impl->outputText, WM_SETFONT, m_impl->editorFont.Get(), FALSE);
		}
		m_impl->ApplyOutputTextMargins();
	}
	m_impl->LayoutChildren();
}

void CBottomPanelTool::Activate()
{
	if (!m_impl || m_impl->closed || !m_impl->IsActivePageAttached()) return;
	if (m_impl->activeContainerId == containerIds::Terminal) m_impl->terminal->Activate();
	else if (m_impl->activeContainerId == containerIds::Problems) ::SetFocus(m_impl->problemsTree);
	else if (m_impl->activeContainerId == containerIds::Output) ::SetFocus(m_impl->outputText);
	else if (m_impl->activeContainerId == containerIds::DebugConsole) m_impl->console->Activate();
	else if (m_impl->activeContainerId == containerIds::Ports) m_impl->portsTool->Activate();
	else if (m_impl->IsSharedPage(m_impl->activeContainerId)) {
		m_impl->sharedPages->ActivatePage(m_impl->activeContainerId);
	}
}

void CBottomPanelTool::Deactivate()
{
	if (m_impl && !m_impl->closed && m_impl->IsActivePageAttached()) {
		m_impl->DeactivatePage(m_impl->activeContainerId);
	}
}

bool CBottomPanelTool::PreTranslateMessage(MSG& message)
{
	if (!m_impl || m_impl->closed || !m_impl->IsActivePageAttached()) return false;
	if (m_impl->activeContainerId == containerIds::Terminal) {
		return m_impl->terminal->PreTranslateMessage(message);
	}
	if (m_impl->activeContainerId == containerIds::DebugConsole) return m_impl->console->PreTranslateMessage(message);
	if (m_impl->activeContainerId == containerIds::Ports) return m_impl->portsTool->PreTranslateMessage(message);
	if (m_impl->activeContainerId == containerIds::Problems
		&& message.message == WM_KEYDOWN) {
		const cxx::WindowMessage::Handle focus = ::GetFocus();
		const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
		// problems.action.focusFilter: Ctrl+F while the view owns focus.
		if (ctrl && message.wParam == 'F'
			&& (focus == m_impl->problemsTree || focus == m_impl->problemsFilterEdit)) {
			::SetFocus(m_impl->problemsFilterEdit);
			cxx::WindowMessage::Send<void>(m_impl->problemsFilterEdit, EM_SETSEL, 0, -1);
			return true;
		}
		// problems.action.clearFilterText: Esc in the filter input. The tree's
		// Esc arrives through TVN_KEYDOWN.
		if (message.wParam == VK_ESCAPE && focus == m_impl->problemsFilterEdit) {
			m_impl->ClearProblemsFilterText();
			return true;
		}
		// problems.action.focusProblemsFromFilter: Ctrl+Down moves from the
		// filter input to the tree, upstream's MarkerViewFilterFocus chord.
		if (ctrl && message.wParam == VK_DOWN && focus == m_impl->problemsFilterEdit) {
			::SetFocus(m_impl->problemsTree);
			return true;
		}
	}
	if (m_impl->activeContainerId == containerIds::Output
		&& message.message == WM_KEYDOWN) {
		const cxx::WindowMessage::Handle focus = ::GetFocus();
		const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
		// actions.find: Ctrl+F opens the find widget while the view owns focus.
		if (ctrl && message.wParam == 'F'
			&& (focus == m_impl->outputText || focus == m_impl->outputFindEdit)) {
			m_impl->ShowOutputFind(true);
			return true;
		}
		// workbench.actions.workbench.panel.output.clearFilterText: Esc in the
		// filter input.
		if (message.wParam == VK_ESCAPE && focus == m_impl->outputFilterEdit) {
			m_impl->ClearOutputFilterText();
			return true;
		}
		if (focus == m_impl->outputFindEdit) {
			if (message.wParam == VK_ESCAPE) {
				m_impl->ShowOutputFind(false);
				return true;
			}
			const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
			// editor.action.nextMatchFindAction / previousMatchFindAction.
			if (message.wParam == VK_RETURN || message.wParam == VK_F3) {
				m_impl->OutputFindNext(shift);
				return true;
			}
		}
	}
	return m_impl->IsSharedPage(m_impl->activeContainerId)
		&& m_impl->sharedPages->PreTranslatePage(m_impl->activeContainerId, message);
}

void CBottomPanelTool::Close()
{
	if (m_impl) m_impl->Close();
}

void CBottomPanelTool::Impl::Close()
{
	if (closed) return;
	if (projecting) {
		closePending = true;
		return;
	}
	closePending = false;
	closed = true;
	(void)Unmount();
	attachedContainerId.reset();
	problemActivation = {};
	outputChannelSelection = {};
	containerSelection = {};
	problems = {};
	outputs = {};
	selectedOutputChannelId.reset();
	outputSelectorIds.clear();
	outputDisplayText.clear();
	outputFilterText.clear();
	outputViewCommand = {};
	outputScrollLock = false;
	outputFindVisible = false;
	panelActions = {};
	terminal->SetPanelHeaderHost(nullptr);
	terminal->Close();
	if (console && console->GetHwnd()) console->Close();
	if (portsTool && portsTool->GetHwnd()) portsTool->Close();
	console = nullptr;
	portsTool = nullptr;
	problemsScrollbar.Destroy();
	if (window) ::DestroyWindow(window);
	window = nullptr;
	if (outputRichEditModule) ::FreeLibrary(outputRichEditModule);
	outputRichEditModule = nullptr;
	backBuffer.Reset();
	DestroyBrushes();
}

terminal::CTerminalTool* CBottomPanelTool::Terminal() noexcept
{
	return m_impl ? m_impl->terminal.get() : nullptr;
}

void CBottomPanelTool::SetAuxiliaryTools(debug::window::DebugWorkbenchTool* console, ports::CPortsTool* portsTool)
{
	if (!m_impl || m_impl->closed || m_impl->window) return;
	m_impl->console = console;
	m_impl->portsTool = portsTool;
	if (console) console->SetPalette(m_impl->palette);
	if (portsTool) portsTool->SetPalette(m_impl->palette);
}

void CBottomPanelTool::SetPortsAvailable(bool available)
{
	if (!m_impl || m_impl->closed) return;
	const bool connected = available && m_impl->portsTool && m_impl->portsTool->IsConnected();
	if (connected == m_impl->portsAvailable) return;
	m_impl->portsAvailable = connected;
	if (!m_impl->portsAvailable && m_impl->attachedContainerId == containerIds::Ports) {
		(void)m_impl->DetachActivePage();
		return;
	}
	m_impl->LayoutChildren();
}

void CBottomPanelTool::SetPalette(const theme::ThemePalette& palette)
{
	if (!m_impl) return;
	m_impl->palette = palette;
	m_impl->RecreateBrushes();
	m_impl->terminal->SetPalette(palette);
	if (m_impl->console) m_impl->console->SetPalette(palette);
	if (m_impl->portsTool) m_impl->portsTool->SetPalette(palette);
	m_impl->ApplyControlPalette();
	if (m_impl->window) ::InvalidateRect(m_impl->window, nullptr, FALSE);
}

void CBottomPanelTool::SetProblemsSnapshot(win32::ProblemsPanelSnapshot snapshot)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->problems = std::move(snapshot);
	m_impl->Refresh();
}

void CBottomPanelTool::SetProblemsActiveDocument(std::optional<std::wstring> resourceUri)
{
	if (!m_impl || m_impl->closed) return;
	if (m_impl->problemsActiveResource == resourceUri) return;
	m_impl->problemsActiveResource = std::move(resourceUri);
	m_impl->RevealProblemsForActiveDocument();
}

bool CBottomPanelTool::ExecuteProblemsViewCommand(std::string_view commandId) noexcept
{
	if (m_impl->closed || m_impl->problemsTree == nullptr) return false;
	return m_impl->ExecuteProblemsViewCommand(commandId);
}

void CBottomPanelTool::SetProblemsAutoReveal(bool enabled)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->problemsAutoReveal = enabled;
}

void CBottomPanelTool::SetOutputSnapshot(win32::OutputPanelSnapshot snapshot)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->outputs = std::move(snapshot);
	m_impl->SelectOutputForSnapshot();
	m_impl->Refresh();
}

bool CBottomPanelTool::ExecuteOutputViewCommand(std::string_view commandId) noexcept
{
	if (m_impl->closed || m_impl->outputText == nullptr) return false;
	return m_impl->ExecuteOutputViewCommand(commandId);
}

void CBottomPanelTool::SetOutputSmartScroll(bool enabled)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->outputSmartScroll = enabled;
}

void CBottomPanelTool::SetProblemActivationCallback(ProblemActivationCallback callback)
{
	if (m_impl && !m_impl->closed) m_impl->problemActivation = std::move(callback);
}

void CBottomPanelTool::SetOutputChannelSelectionCallback(OutputChannelSelectionCallback callback)
{
	if (m_impl && !m_impl->closed) m_impl->outputChannelSelection = RetainCallback(std::move(callback));
}

void CBottomPanelTool::SetOutputViewCommandCallback(OutputViewCommandCallback callback)
{
	if (m_impl && !m_impl->closed) m_impl->outputViewCommand = RetainCallback(std::move(callback));
}

void CBottomPanelTool::SetContainerSelectionCallback(ContainerSelectionCallback callback)
{
	if (m_impl && !m_impl->closed) m_impl->containerSelection = RetainCallback(std::move(callback));
}

void CBottomPanelTool::SetTabSelectionCallback(TabSelectionCallback callback)
{
	if (!m_impl || m_impl->closed) return;
	if (!callback) {
		m_impl->containerSelection = {};
		return;
	}
	SetContainerSelectionCallback([callback = std::move(callback)](const std::string_view containerId) {
		const auto tab = TabForContainerId(containerId);
		return tab && callback(*tab);
	});
}

void CBottomPanelTool::SetPanelActions(PanelActions actions)
{
	if (!m_impl || m_impl->closed) return;
	m_impl->panelActions = std::move(actions);
	m_impl->LayoutChildren();
	if (m_impl->window) ::InvalidateRect(m_impl->window, nullptr, FALSE);
}

void CBottomPanelTool::Refresh() { if (m_impl) m_impl->Refresh(); }
void CBottomPanelTool::RefreshStrings()
{
	if (!m_impl || m_impl->closed) return;
	if (m_impl->terminalButton) ::SetWindowTextW(m_impl->terminalButton, LS(STR_WORKBENCH_PANEL_TERMINAL));
	if (m_impl->outputButton) ::SetWindowTextW(m_impl->outputButton, LS(STR_WORKBENCH_PANEL_OUTPUT));
	if (m_impl->debugConsoleButton) ::SetWindowTextW(m_impl->debugConsoleButton, LS(STR_WORKBENCH_PANEL_DEBUG_CONSOLE));
	if (m_impl->portsButton) ::SetWindowTextW(m_impl->portsButton, LS(STR_WORKBENCH_PANEL_PORTS));
	if (m_impl->console) m_impl->console->RefreshStrings();
	if (m_impl->problemsFilterEdit) {
		cxx::WindowMessage::Send<void>(m_impl->problemsFilterEdit, EM_SETCUEBANNER, TRUE,
			LS(STR_WORKBENCH_PANEL_PROBLEMS_FILTER_PLACEHOLDER));
	}
	if (m_impl->problemsClearFilters) {
		::SetWindowTextW(m_impl->problemsClearFilters, LS(STR_WORKBENCH_PANEL_PROBLEMS_CLEAR_FILTERS));
	}
	if (m_impl->outputFilterEdit) {
		cxx::WindowMessage::Send<void>(m_impl->outputFilterEdit, EM_SETCUEBANNER, TRUE,
			LS(STR_WORKBENCH_PANEL_OUTPUT_FILTER_PLACEHOLDER));
	}
	if (m_impl->outputFindEdit) {
		cxx::WindowMessage::Send<void>(m_impl->outputFindEdit, EM_SETCUEBANNER, TRUE,
			LS(STR_WORKBENCH_PANEL_OUTPUT_FIND_PLACEHOLDER));
	}
	m_impl->Refresh();
	m_impl->UpdateProblemsTooltips();
	m_impl->UpdateOutputTooltips();
	if (m_impl->window) ::InvalidateRect(m_impl->window, nullptr, FALSE);
}
bool CBottomPanelTool::ApplyActiveContainer(const std::string_view containerId)
{
	return m_impl && m_impl->ApplyActiveContainer(containerId);
}

bool CBottomPanelTool::SupportsContainer(const std::string_view containerId) const noexcept
{
	return m_impl && !m_impl->closed && m_impl->SupportsContainer(containerId);
}

bool CBottomPanelTool::RequestContainerSelection(const std::string_view containerId) noexcept
{
	if (!m_impl || m_impl->closed || m_impl->requestingContainer || m_impl->projecting) return false;
	if (!m_impl->SupportsContainer(containerId)) return false;
	const auto callback = m_impl->containerSelection;
	if (!callback) return m_impl->ApplyActiveContainer(containerId);
	m_impl->requestingContainer = true;
	const bool accepted = CallbackBoundary::Invoke([&] {
		// The id may point at ActiveContainerId(), which a commit can replace.
		const std::string requested(containerId);
		return (*callback)(requested);
	}, []() noexcept { return false; });
	m_impl->requestingContainer = false;
	return !m_impl->closed && accepted;
}

std::string_view CBottomPanelTool::ActiveContainerId() const noexcept
{
	return m_impl ? m_impl->activeContainerId : std::string_view{};
}

EBottomPanelPageAttachStatus CBottomPanelTool::AttachActivePage() noexcept
{
	return m_impl ? m_impl->AttachActivePage() : EBottomPanelPageAttachStatus::Closed;
}

EBottomPanelPageDetachStatus CBottomPanelTool::DetachActivePage() noexcept
{
	return m_impl ? m_impl->DetachActivePage() : EBottomPanelPageDetachStatus::Closed;
}

std::optional<std::string_view> CBottomPanelTool::AttachedContainerId() const noexcept
{
	if (!m_impl || !m_impl->attachedContainerId) return std::nullopt;
	return std::string_view(*m_impl->attachedContainerId);
}

void CBottomPanelTool::SetActiveTab(const BottomPanelTab tab)
{
	if (const auto containerId = ContainerIdForTab(tab)) {
		(void)ApplyActiveContainer(*containerId);
	}
}

bool CBottomPanelTool::RequestTabSelection(const BottomPanelTab tab) noexcept
{
	const auto containerId = ContainerIdForTab(tab);
	return containerId && RequestContainerSelection(*containerId);
}

void CBottomPanelTool::ShowProblems() { (void)ApplyActiveContainer(containerIds::Problems); }
void CBottomPanelTool::ShowOutput() { (void)ApplyActiveContainer(containerIds::Output); }

BottomPanelTab CBottomPanelTool::ActiveTab() const noexcept
{
	const auto tab = m_impl ? TabForContainerId(m_impl->activeContainerId) : std::nullopt;
	return tab.value_or(BottomPanelTab::Terminal);
}

bool CBottomPanelTool::RequestOutputChannelSelection(const std::string& channelId) noexcept
{
	return m_impl && !m_impl->closed && m_impl->RequestOutputSelection(channelId);
}

std::optional<std::string> CBottomPanelTool::SelectedOutputChannelId() const
{
	return m_impl ? m_impl->selectedOutputChannelId : std::nullopt;
}

LRESULT CALLBACK CBottomPanelTool::WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	auto* self = reinterpret_cast<CBottomPanelTool*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		self = static_cast<CBottomPanelTool*>(create->lpCreateParams);
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		if (self && self->m_impl) self->m_impl->window = window;
	}
	if (!self || !self->m_impl) return ::DefWindowProcW(window, message, wParam, lParam);
	auto& impl = *self->m_impl;
	if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_MOUSEMOVE
		|| message == WM_MOUSELEAVE || message == WM_CAPTURECHANGED || message == WM_SETCURSOR
		|| message == WM_RBUTTONUP)
		&& impl.terminal
		&& impl.terminal->HandlePanelHeaderMessage(message, wParam, lParam,
			impl.terminalHeaderBounds, impl.dpi)) {
		return 0;
	}
	switch (message) {
	case WM_CREATE: {
		const auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(window, GWLP_HINSTANCE));
		impl.RecreateBrushes();
		const DWORD tabStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW;
		impl.terminalButton = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_TERMINAL), tabStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kTerminalButton), instance, nullptr);
		impl.problemsButton = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_PROBLEMS), tabStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsButton), instance, nullptr);
		impl.outputButton = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_OUTPUT), tabStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputButton), instance, nullptr);
		if (impl.console) {
			impl.debugConsoleButton = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_DEBUG_CONSOLE), tabStyle,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(kDebugConsoleButton), instance, nullptr);
			if (!impl.debugConsoleButton) return -1;
		}
		if (impl.portsTool) {
			impl.portsButton = ::CreateWindowExW(0, L"BUTTON", LS(STR_WORKBENCH_PANEL_PORTS), tabStyle & ~WS_VISIBLE,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(kPortsButton), instance, nullptr);
			if (!impl.portsButton) return -1;
		}
		const DWORD actionStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW;
		impl.maximizeButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kPanelMaximizeButton), instance, nullptr);
		impl.closeButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kPanelCloseButton), instance, nullptr);
		impl.problemsTree = ::CreateWindowExW(0, WC_TREEVIEWW, L"",
			WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS
				// The owner-drawn rows have no native text label. Hit testing
				// only that label misses the entire visible diagnostic.
				| TVS_FULLROWSELECT | TVS_HASBUTTONS | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_NONEVENHEIGHT,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsTree), instance, nullptr);
		if (impl.problemsTree) {
			cxx::WindowMessage::Send<void>(impl.problemsTree, TVM_SETEXTENDEDSTYLE,
				TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
			// VS Code's Problems rows are 22 DIP; a multiline marker is that many
			// lines tall (markersTreeViewer's renderElement count).
			TreeView_SetItemHeight(impl.problemsTree,
				static_cast<short>(std::max(1, Scale(kProblemsRowHeightDip, impl.dpi))));
			Impl* const owner = &impl;
			(void)impl.problemsScrollbar.Create(window, impl.problemsTree,
				[owner](int topRow) { owner->SetProblemsFirstVisibleRow(topRow); }, controls::OverlayScrollbarSource::TargetWindowBar);
		}
		impl.problemsFilterEdit = ::CreateWindowExW(0, L"EDIT", L"",
			WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsFilterEdit), instance, nullptr);
		if (impl.problemsFilterEdit) {
			cxx::WindowMessage::Send<void>(impl.problemsFilterEdit, EM_SETCUEBANNER, TRUE,
				LS(STR_WORKBENCH_PANEL_PROBLEMS_FILTER_PLACEHOLDER));
		}
		impl.problemsFilterBadge = ::CreateWindowExW(0, L"STATIC", L"",
			WS_CHILD | SS_LEFT | SS_CENTERIMAGE,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsFilterBadge), instance, nullptr);
		impl.problemsFilterButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsFilterButton), instance, nullptr);
		impl.problemsCollapseAllButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsCollapseAllButton), instance, nullptr);
		impl.problemsEmptyMessage = ::CreateWindowExW(0, L"STATIC", L"",
			WS_CHILD | SS_CENTER | SS_CENTERIMAGE,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsEmptyMessage), instance, nullptr);
		impl.problemsClearFilters = ::CreateWindowExW(0, L"BUTTON",
			LS(STR_WORKBENCH_PANEL_PROBLEMS_CLEAR_FILTERS), WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kProblemsClearFilters), instance, nullptr);
		impl.problemsTooltip = ::CreateWindowExW(0, TOOLTIPS_CLASSW, L"",
			WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
			CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, instance, nullptr);
		if (impl.problemsTooltip) {
			for (const cxx::WindowMessage::Handle control : { impl.problemsButton, impl.problemsFilterButton,
				impl.problemsCollapseAllButton }) {
				impl.RegisterTooltip(control);
			}
			impl.UpdateProblemsTooltips();
		}
		impl.outputSelector = ::CreateWindowExW(0, L"COMBOBOX", L"",
			WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputSelector), instance, nullptr);
		// VS Code's Output view is a read-only editor: word-wrapped, no line
		// numbers, find-capable. Plain-text Rich Edit supplies that surface
		// (Msftedit.dll ships with Windows); the stock EDIT fallback below
		// keeps text and copy working if the component ever fails to load.
		impl.outputRichEditModule = ::LoadLibraryExW(L"Msftedit.dll", nullptr,
			LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (impl.outputRichEditModule != nullptr) {
			impl.outputText = ::CreateWindowExW(0, MSFTEDIT_CLASS, L"",
				WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputText), instance, nullptr);
		}
		if (impl.outputText != nullptr && impl.outputRichEditModule != nullptr) {
			cxx::WindowMessage::Send<void>(impl.outputText, EM_SETTEXTMODE, TM_PLAINTEXT | TM_SINGLELEVELUNDO, 0);
			cxx::WindowMessage::Send<void>(impl.outputText, EM_SETEVENTMASK, 0, ENM_SELCHANGE);
			// A null device with a zero line width wraps at the window edge, as
			// upstream's output editors do (`wordWrap: 'on'`); 1 would turn
			// wrapping off.
			cxx::WindowMessage::Send<void>(impl.outputText, EM_SETTARGETDEVICE, 0, 0);
			// Any WM_SETFONT resets the body to the automatic text color; the
			// subclass repaints the palette colors after each one (#420).
			::SetWindowSubclass(impl.outputText, Impl::OutputTextSubclassProc,
				kOutputTextSubclassId, reinterpret_cast<DWORD_PTR>(&impl));
		} else {
			::FreeLibrary(impl.outputRichEditModule);
			impl.outputRichEditModule = nullptr;
			impl.outputText = ::CreateWindowExW(0, L"EDIT", L"",
				WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputText), instance, nullptr);
		}
		impl.outputFilterEdit = ::CreateWindowExW(0, L"EDIT", L"",
			WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputFilterEdit), instance, nullptr);
		if (impl.outputFilterEdit) {
			cxx::WindowMessage::Send<void>(impl.outputFilterEdit, EM_SETCUEBANNER, TRUE,
				LS(STR_WORKBENCH_PANEL_OUTPUT_FILTER_PLACEHOLDER));
		}
		impl.outputClearButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputClearButton), instance, nullptr);
		impl.outputScrollLockButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputScrollLockButton), instance, nullptr);
		impl.outputMoreActionsButton = ::CreateWindowExW(0, L"BUTTON", L"", actionStyle,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputMoreActionsButton), instance, nullptr);
		impl.outputFindEdit = ::CreateWindowExW(0, L"EDIT", L"",
			WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputFindEdit), instance, nullptr);
		if (impl.outputFindEdit) {
			cxx::WindowMessage::Send<void>(impl.outputFindEdit, EM_SETCUEBANNER, TRUE,
				LS(STR_WORKBENCH_PANEL_OUTPUT_FIND_PLACEHOLDER));
		}
		impl.outputFindCount = ::CreateWindowExW(0, L"STATIC", L"",
			WS_CHILD | SS_LEFT | SS_CENTERIMAGE,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(kOutputFindCount), instance, nullptr);
		if (impl.problemsTooltip) {
			for (const cxx::WindowMessage::Handle control : { impl.outputClearButton, impl.outputScrollLockButton,
				impl.outputMoreActionsButton }) {
				impl.RegisterTooltip(control);
			}
			impl.UpdateOutputTooltips();
		}
		impl.ApplyControlPalette();
		(void)impl.ApplyActiveContainer(containerIds::Terminal);
		return 0;
	}
	case WM_COMMAND:
		if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS) {
			const auto edit = cxx::WindowMessage::Sender(lParam);
			if (edit == impl.outputFindEdit) ::InvalidateRect(window, &impl.findFrame, FALSE);
			if (edit == impl.outputFilterEdit || edit == impl.problemsFilterEdit)
				::InvalidateRect(window, &impl.filterFrame, FALSE);
		}
		switch (LOWORD(wParam)) {
		case kTerminalButton: (void)self->RequestContainerSelection(containerIds::Terminal); return 0;
		case kProblemsButton: (void)self->RequestContainerSelection(containerIds::Problems); return 0;
		case kOutputButton: (void)self->RequestContainerSelection(containerIds::Output); return 0;
		case kDebugConsoleButton: (void)self->RequestContainerSelection(containerIds::DebugConsole); return 0;
		case kPortsButton: (void)self->RequestContainerSelection(containerIds::Ports); return 0;
		case kPanelMaximizeButton:
			if (HIWORD(wParam) == BN_CLICKED && impl.panelActions.toggleMaximize) {
				impl.panelActions.toggleMaximize();
			}
			return 0;
		case kPanelCloseButton:
			if (HIWORD(wParam) == BN_CLICKED && impl.panelActions.closePanel) {
				impl.panelActions.closePanel();
			}
			return 0;
		case kProblemsFilterEdit:
			if (HIWORD(wParam) == EN_CHANGE && !impl.problemsFilterUpdating) {
				const int length = ::GetWindowTextLengthW(impl.problemsFilterEdit);
				std::wstring text(static_cast<std::size_t>(std::max(0, length)), L'\0');
				if (!text.empty()) ::GetWindowTextW(impl.problemsFilterEdit, text.data(),
					static_cast<int>(text.size() + 1));
				impl.problemsFilter.SetText(std::move(text));
				impl.RebuildProblemsView();
			}
			return 0;
		case kProblemsFilterButton:
			if (HIWORD(wParam) == BN_CLICKED) impl.ShowProblemsFilterMenu();
			return 0;
		case kProblemsCollapseAllButton:
			if (HIWORD(wParam) == BN_CLICKED) impl.CollapseProblemsTree();
			return 0;
		case kProblemsClearFilters:
			if (HIWORD(wParam) == BN_CLICKED) impl.ClearProblemsFilters();
			return 0;
		case kOutputSelector:
			if (HIWORD(wParam) == CBN_SELCHANGE) {
				const auto selected = static_cast<int>(cxx::WindowMessage::Send(impl.outputSelector, CB_GETCURSEL, 0, 0));
				if (selected >= 0 && static_cast<std::size_t>(selected) < impl.outputSelectorIds.size()
					&& !impl.outputSelectorIds[static_cast<std::size_t>(selected)].empty()) {
					(void)self->RequestOutputChannelSelection(
						impl.outputSelectorIds[static_cast<std::size_t>(selected)]);
				} else {
					// The separator row is not selectable; restore the committed selection.
					impl.RestoreOutputSelection();
				}
			}
			return 0;
		case kOutputFilterEdit:
			if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS) {
				// Upstream widens the title filter to 400px while it has focus.
				const bool focused = HIWORD(wParam) == EN_SETFOCUS;
				if (impl.outputFilterFocused != focused) {
					impl.outputFilterFocused = focused;
					if (impl.outputFilterInHeader) impl.LayoutChildren();
				}
				return 0;
			}
			if (HIWORD(wParam) == EN_CHANGE && !impl.outputFilterUpdating) {
				const int length = ::GetWindowTextLengthW(impl.outputFilterEdit);
				std::wstring text(static_cast<std::size_t>(std::max(0, length)), L'\0');
				if (!text.empty()) ::GetWindowTextW(impl.outputFilterEdit, text.data(),
					static_cast<int>(text.size() + 1));
				impl.outputFilterText = text;
				impl.RenderOutputText();
			}
			return 0;
		case kOutputFindEdit:
			if (HIWORD(wParam) == EN_CHANGE) impl.OutputFindNext(false);
			return 0;
		case kOutputClearButton:
			if (HIWORD(wParam) == BN_CLICKED) {
				(void)impl.RunOutputCommand("workbench.output.action.clearOutput");
			}
			return 0;
		case kOutputScrollLockButton:
			if (HIWORD(wParam) == BN_CLICKED) {
				(void)impl.RunOutputCommand("workbench.output.action.toggleAutoScroll");
			}
			return 0;
		case kOutputMoreActionsButton:
			if (HIWORD(wParam) == BN_CLICKED) impl.ShowOutputActionsMenu();
			return 0;
		}
		break;
	case WM_DRAWITEM:
		if (lParam != 0) {
			const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
			const int saved = item.hDC ? ::SaveDC(item.hDC) : 0;
			if (IsPanelTabId(item.CtlID) || IsPanelActionId(item.CtlID)
				|| IsProblemsViewActionId(item.CtlID) || IsOutputViewActionId(item.CtlID)) {
				impl.DrawOwnerButton(item);
				if (saved != 0) ::RestoreDC(item.hDC, saved);
				return TRUE;
			}
			if (item.CtlID == kOutputSelector) {
				impl.DrawOutputItem(item);
				if (saved != 0) ::RestoreDC(item.hDC, saved);
				return TRUE;
			}
			if (saved != 0) ::RestoreDC(item.hDC, saved);
		}
		break;
	case WM_MEASUREITEM:
		if (wParam == kOutputSelector && lParam != 0) {
			auto& measure = *reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
			measure.itemHeight = static_cast<UINT>(Scale(26, impl.dpi));
			return TRUE;
		}
		break;
	case WM_CTLCOLORBTN:
	case WM_CTLCOLORLISTBOX:
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORSTATIC: {
		const HDC dc = reinterpret_cast<HDC>(wParam);
		const auto control = cxx::WindowMessage::Sender(lParam);
		if (control == impl.problemsFilterEdit || control == impl.outputFilterEdit || control == impl.outputFindEdit) {
			::SetTextColor(dc, impl.palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			::SetBkColor(dc, impl.palette.Color(theme::ColorRole::InputBackground).ToColorRef());
			::SetDCBrushColor(dc, impl.palette.Color(theme::ColorRole::InputBackground).ToColorRef());
			return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
		}
		::SetBkColor(dc, impl.palette.Color(theme::ColorRole::BottomPanel).ToColorRef());
		::SetTextColor(dc, impl.palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		return reinterpret_cast<LRESULT>(impl.panelBrush);
	}
	case WM_NOTIFY: {
		const auto* header = reinterpret_cast<const NMHDR*>(lParam);
		if (header && header->idFrom == kProblemsTree) {
			if (header->code == NM_CUSTOMDRAW) {
				auto& draw = *reinterpret_cast<NMTVCUSTOMDRAW*>(lParam);
				switch (draw.nmcd.dwDrawStage) {
				case CDDS_PREPAINT:
					return CDRF_NOTIFYITEMDRAW;
				case CDDS_ITEMPREPAINT:
					impl.DrawProblemsItem(draw);
					return CDRF_SKIPDEFAULT;
				default:
					return CDRF_DODEFAULT;
				}
			}
			if (header->code == NM_DBLCLK) {
				// problems.action.open: double-click opens the marker, matching
				// upstream's tree 'open' behavior on a marker row.
				impl.ActivateSelectedProblem();
				return 0;
			}
			if (header->code == TVN_KEYDOWN) {
				const auto& key = *reinterpret_cast<const NMTVKEYDOWN*>(lParam);
				const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
				if (key.wVKey == VK_RETURN) {
					impl.OpenSelectedProblemsRow();
					return 0;
				}
				if (ctrl && key.wVKey == 'C') {
					impl.CopySelectedProblems(false);
					return 0;
				}
				if (ctrl && key.wVKey == 'F') {
					::SetFocus(impl.problemsFilterEdit);
					cxx::WindowMessage::Send<void>(impl.problemsFilterEdit, EM_SETSEL, 0, -1);
					return 0;
				}
				if (key.wVKey == VK_ESCAPE) {
					impl.ClearProblemsFilterText();
					return 0;
				}
			}
			if (header->code == TVN_ITEMEXPANDED || header->code == TVN_SELCHANGED
				|| header->code == NM_CLICK) {
				impl.problemsScrollbar.Update();
			}
			break;
		}
		if (header && header->idFrom == kOutputText && header->code == EN_SELCHANGE) {
			impl.UpdateOutputScrollLockFromCaret();
			return 0;
		}
		break;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const HDC target = ::BeginPaint(window, &paint);
		if (target == nullptr) return 0;
		RECT client{};
		::GetClientRect(window, &client);
		const int width = std::max(0L, client.right - client.left);
		const int height = std::max(0L, client.bottom - client.top);
		const bool buffered = width > 0 && height > 0
			&& impl.backBuffer.Ensure(target, width, height);
		const HDC dc = buffered ? impl.backBuffer.Dc() : target;
		const auto paintSurface = [&](HDC surface, const RECT& fillRegion) {
			if (surface == nullptr) return;
			const int saved = ::SaveDC(surface);
			const HBRUSH brush = ::CreateSolidBrush(impl.palette.Color(theme::ColorRole::BottomPanel).ToColorRef());
			if (brush != nullptr) {
				::FillRect(surface, &fillRegion, brush);
				::DeleteObject(brush);
			}
			// Clamp with the same layout the children were placed with. The preferred
			// metric alone would draw the rule into the content area while the Panel
			// is shorter than its header during a live resize.
			const int headerHeight = CalculateBottomPanelVerticalLayout(client.bottom - client.top,
				Scale(kPanelHeaderHeightDip, impl.dpi),
				Scale(kOutputSelectorHeightDip, impl.dpi)).headerHeight;
			if (impl.terminalHeaderBounds.right > impl.terminalHeaderBounds.left) {
				impl.terminal->PaintPanelHeader(surface, impl.terminalHeaderBounds, impl.dpi);
			}
			// The host only reaches the gaps between children; each child fills the
			// rest of the rule from its own owner-draw pass.
			const RECT headerRow{ client.left, client.top, client.right, client.top + headerHeight };
			FillHeaderRule(surface, headerRow, headerHeight, impl.dpi, impl.palette.Color(theme::ColorRole::Border).ToColorRef());
			const auto paintInput = [&](const RECT& frame, bool focused) {
				if (::IsRectEmpty(&frame)) return;
				const auto fill = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
				::SetDCBrushColor(surface, impl.palette.Color(theme::ColorRole::InputBackground).ToColorRef());
				::FillRect(surface, &frame, fill);
				::SetDCBrushColor(surface, (focused ? impl.palette.Color(theme::ColorRole::Accent) : impl.palette.Color(theme::ColorRole::InputBorder)).ToColorRef());
				::FrameRect(surface, &frame, fill);
			};
			const auto focus = ::GetFocus();
			paintInput(impl.filterFrame, focus == impl.problemsFilterEdit || focus == impl.outputFilterEdit);
			paintInput(impl.findFrame, focus == impl.outputFindEdit);
			if (saved != 0) ::RestoreDC(surface, saved);
		};
		paintSurface(dc, buffered ? client : paint.rcPaint);
		// The persistent target is repainted as a whole, but only the region
		// invalidated by BeginPaint needs to cross the target DC. This avoids a
		// full-client BitBlt on every child invalidation during live resize.
		if (buffered && !impl.backBuffer.Present(target, paint.rcPaint)) {
			// BitBlt can fail after a display/driver transition. The paint DC is
			// still valid here, so recover synchronously without exposing the
			// back-buffer failure as a stale frame.
			paintSurface(target, paint.rcPaint);
		}
		::EndPaint(window, &paint);
		return 0;
	}
	case WM_NCDESTROY:
		impl.problemsScrollbar.Detach();
		impl.backBuffer.Reset();
		impl.DestroyBrushes();
		impl.window = nullptr;
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		break;
	}
	return ::DefWindowProcW(window, message, wParam, lParam);
}

} // namespace workbench::panel
