/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <Windows.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

#include "cxx/WindowMessage.hpp"
#include "theme/CThemeService.h"
#include "window/CClientMenuBar.h"
#include "window/CCustomTitleBar.h"
#include "accessibility/CustomUiAutomationProvider.h"

namespace workbench {
enum class ActivityBarLocation : std::uint8_t;
}

//! All rectangles use client coordinates after WM_NCCALCSIZE extends the client to the top edge.
struct CustomFrameLayout {
	RECT title{};
	RECT systemMenu{};
	RECT menu{};
	RECT captionText{};
	RECT layoutButton{};
	RECT primarySidebarButton{};
	RECT bottomPanelButton{};
	RECT secondarySidebarButton{};
	//! Empty unless the update state is actionable. Unlike the glyph controls this
	//! one is a labelled button, so its width is measured from the caption font
	//! instead of being the fixed compact-control width.
	RECT updateButton{};
	RECT accountButton{};
	RECT manageButton{};
	RECT minimizeButton{};
	RECT maximizeButton{};
	RECT closeButton{};
};

[[nodiscard]] int ScaleCustomFrameDip(int value, UINT dpi) noexcept;
//! `updateButtonWidth` is the measured physical width of the Update indicator, or
//! zero when the update state is not actionable. Zero must leave every other
//! rectangle exactly where it would be without the indicator.
//! `minimumMenuWidth` is the span the menubar needs even at maximum collapse --
//! upstream keeps its `overflow-menu-only` 38px hamburger ahead of the compact
//! title controls, so the controls must yield before the strip loses that floor.
//! The caption buttons remain the outer bound: when even the floor no longer
//! physically fits, the menu rect narrows instead of overlapping them.
[[nodiscard]] CustomFrameLayout CalculateCustomFrameLayout(
	int clientWidth,
	UINT dpi,
	int preferredMenuWidth,
	int updateButtonWidth = 0,
	bool showActivityBarGlobalActions = false,
	int minimumMenuWidth = 0
) noexcept;
//! Compatibility-shaped overload for callers that provide the Activity Bar
//! presentation before the optional Update measurement. The controller keeps
//! one canonical layout contract, but accepting both orders makes the two
//! independent presentation inputs explicit at call sites.
[[nodiscard]] CustomFrameLayout CalculateCustomFrameLayout(
	int clientWidth,
	UINT dpi,
	int preferredMenuWidth,
	bool showActivityBarGlobalActions,
	int updateButtonWidth = 0
) noexcept;
//! Physical width the Update indicator needs for its label, including its padding and
//! the margin that separates the painted pill from its neighbours.
[[nodiscard]] int MeasureCustomFrameUpdateButtonWidth(HDC dc, UINT dpi) noexcept;
//! The filled pill painted inside the Update indicator's action rectangle. VS Code paints
//! the actionable indicator as a button inset in the title bar rather than as a full-height
//! caption cell, so the fill, the hover feedback, and the focus ring all belong to this
//! rectangle instead of to the whole action area. Returns an empty rectangle when the
//! action rectangle is empty or too small to hold a pill.
[[nodiscard]] RECT CustomFrameUpdateIndicatorPillRect(const RECT& actionRect, UINT dpi) noexcept;

//! Popup surfaces used by the GlobalCompositeBar have different anchor semantics.
//! The vertical Activity Bar opens to the right of the action and grows upward from
//! the action's top edge; title-bar actions open below their button.
enum class CustomFramePopupPlacementKind : unsigned char {
	ActivityBar,
	TitleBar,
};

//! The result consumed by TrackPopupMenuEx. `bounds` is the predicted popup rectangle
//! after the work-area clamp and is kept in the result so the geometry can be tested
//! without creating a native menu.
struct CustomFramePopupPlacement final {
	constexpr CustomFramePopupPlacement(POINT origin, UINT menuFlags, RECT popupBounds) noexcept
		: point(origin), flags(menuFlags), bounds(popupBounds) {}
	const POINT point;
	const UINT flags;
	const RECT bounds;
};

//! Calculates the one coordinate/flag combination used by the custom-frame Account
//! and Manage menus. `anchorScreen` is in screen coordinates. For ActivityBar placement
//! its right/bottom edge is the button's right/bottom edge; for TitleBar placement the full
//! button rectangle is used. `rightAlign` applies only to TitleBar placement.
//! `popupSize` is the measured (or conservative estimated) native menu extent.
[[nodiscard]] CustomFramePopupPlacement CalculateCustomFramePopupPlacement(
	const RECT& anchorScreen,
	const SIZE& popupSize,
	const RECT& workArea,
	UINT dpi,
	CustomFramePopupPlacementKind kind,
	bool rightAlign = false
) noexcept;
[[nodiscard]] LRESULT HitTestCustomFrame(
	const CustomFrameLayout& layout,
	POINT clientPoint,
	int clientWidth,
	int clientHeight,
	int resizeBorder,
	bool maximized
) noexcept;
//! Returns the compact title-bar control at a client point, or None outside its bounds.
[[nodiscard]] CustomFrameControl HitTestCustomFrameControl(
	const CustomFrameLayout& layout,
	POINT clientPoint
) noexcept;
//! Maps a directly invokable title-bar control to its editor command; zero opens a local popup.
[[nodiscard]] UINT CustomFrameControlCommand(CustomFrameControl control) noexcept;
//! Builds the shared UIA/MSAA snapshot for one compact title-bar control.
[[nodiscard]] accessibility::CustomUiAutomationNode CustomFrameControlAccessibilityNode(
	CustomFrameControl control,
	const CustomFrameLayout& layout,
	bool focused
);

//! DWM owns a processed non-client result. HTCLIENT/HTNOWHERE are the explicit
//! exception: the extended custom client must supply its own caption/menu hits.
[[nodiscard]] bool ShouldPreferDwmNonClientResult(UINT message, LRESULT dwmResult) noexcept;
//! Maps a released custom caption button to the standard window command.
//! Returns zero for non-caption hits.
[[nodiscard]] UINT CaptionButtonSystemCommand(LRESULT hit, bool maximized) noexcept;

//! Actions available from the VS Code-compatible Manage menu.
enum class CustomFrameManageAction : unsigned char {
	None,
	ShowCommandPalette,
	OpenSettings,
	OpenKeyboardShortcuts,
	SelectColorTheme,
	//! Group `7_update`. Only the four actionable upstream entries can be chosen;
	//! the in-progress ones are contributed with `precondition: false` and are
	//! therefore drawn greyed and never produce an action.
	CheckForUpdates,
	DownloadUpdate,
	InstallUpdate,
	RestartToUpdate,
};

//! The single `7_update` entry the current update state makes visible. Upstream
//! registers eight items into `MenuId.GlobalActivity` group `7_update`, each gated
//! on `CONTEXT_UPDATE_STATE == '<state>'`, so at most one is visible at a time.
//! `None` is the `disabled`/`uninitialized` case, where upstream contributes nothing.
enum class CustomFrameUpdateMenuEntry : unsigned char {
	None,
	Check,       //!< `update.check`       "Check for Updates..."
	Checking,    //!< `update.checking`    "Checking for Updates..."  (disabled upstream)
	DownloadNow, //!< `update.downloadNow` "Download Update (1)"
	Downloading, //!< `update.downloading` "Downloading Update..."    (disabled upstream)
	Install,     //!< `update.install`     "Install Update... (1)"
	Updating,    //!< `update.updating`    "Installing Update..."     (disabled upstream)
	Cancelling,  //!< `update.cancelling`  "Cancelling Update..."     (disabled upstream)
	Restart,     //!< `update.restart`     "Restart to Update (1)"
};

//! Client rectangle the custom frame answers `WM_NCCALCSIZE` with, given the
//! rectangle the system frame produced and the window rectangle's original top.
//! VS Code (Chromium) and Windows Terminal keep the system frame on the left,
//! right, and bottom edges and extend the client over the caption only. DWM paints
//! the 1px window border and applies the Windows 11 rounded-corner clip inside the
//! frame it is left, so a client that swallows the whole window rectangle loses
//! both. `resizeHandleHeight` is added back while maximized, where the window is
//! sized one resize handle larger than the work area on every edge.
[[nodiscard]] RECT CalculateCustomFrameClientRect(
	const RECT& systemFrameClient,
	LONG windowTop,
	bool maximized,
	int resizeHandleHeight
) noexcept;

//! Physical edge covered by an input-only child overlay. Only the top edge needs
//! one: `WM_NCCALCSIZE` extends the client over the caption alone, so the top
//! resize band is the only one inside the client, where a child control would
//! otherwise consume the initial press before the frame can answer with an HT*
//! resize result. The left, right, and bottom bands stay in the surviving system
//! frame outside the client, which no child can reach.
enum class CustomFrameResizeEdge : unsigned char {
	Top,
	Count,
};

[[nodiscard]] std::array<RECT, static_cast<size_t>(CustomFrameResizeEdge::Count)>
CalculateCustomFrameResizeOverlayBounds(
	int clientWidth,
	int clientHeight,
	int resizeBorder,
	bool maximized
) noexcept;

using CustomFrameManageActionCallback = std::function<void(CustomFrameManageAction)>;

//! Invoked when the title-bar Update indicator is pressed. The frame does not know
//! which update command that means; the composition root resolves the current
//! update state to `update.downloadNow` / `update.install` / `update.restart`
//! exactly as upstream's `updateTitleBarEntry.ts` does.
using CustomFrameUpdateIndicatorCallback = std::function<void()>;

//! Presentation state for the read-only Account popup. Account providers are an
//! integration boundary owned by the composition root; the frame only projects
//! the snapshot it is given and never invents authentication commands.
enum class CustomFrameAccountMenuState : unsigned char {
	Absent,
	Loading,
	Available,
	Unavailable,
};

//! One account/provider parent in the Account popup. `label` is already localized
//! by the producer (for example, "account label (provider label)"). Every detail
//! row is deliberately read-only and is rendered disabled by the native adapter.
class CustomFrameAccountMenuParent final {
public:
	CustomFrameAccountMenuParent(std::wstring label, std::vector<std::wstring> details) noexcept
		: m_label(std::move(label)), m_details(std::move(details)) {}
	[[nodiscard]] const std::wstring& Label() const noexcept { return m_label; }
	[[nodiscard]] const std::vector<std::wstring>& DetailRows() const noexcept { return m_details; }
private:
	std::wstring m_label;
	std::vector<std::wstring> m_details;
};

//! One provider snapshot, independent of native menus. Only Available may
//! contribute rows. The composition root supplies a localized fallback for
//! the current state, or the unavailable label if all Available rows fail validation.
class CustomFrameAccountMenuModel final {
public:
	CustomFrameAccountMenuModel() = default;
	CustomFrameAccountMenuModel(CustomFrameAccountMenuState state, std::wstring fallback,
		std::vector<CustomFrameAccountMenuParent> parents = {}) noexcept
		: m_state(state), m_fallback(std::move(fallback))
	{
		if (state == CustomFrameAccountMenuState::Available) m_parents = std::move(parents);
	}
	[[nodiscard]] CustomFrameAccountMenuState State() const noexcept { return m_state; }
	[[nodiscard]] const std::wstring& FallbackLabel() const noexcept { return m_fallback; }
	[[nodiscard]] const std::vector<CustomFrameAccountMenuParent>& Parents() const noexcept { return m_parents; }
private:
	CustomFrameAccountMenuState m_state = CustomFrameAccountMenuState::Absent;
	std::wstring m_fallback;
	std::vector<CustomFrameAccountMenuParent> m_parents;
};

//! The native builder consumes a complete result. A nonempty set of
//! read-only parents and the fallback row are mutually exclusive.
class CustomFrameAccountMenuProjection final {
public:
	CustomFrameAccountMenuProjection() = default;

	[[nodiscard]] static CustomFrameAccountMenuProjection Fallback(
		CustomFrameAccountMenuState state, std::wstring label) noexcept
	{
		return { state, {}, std::move(label) };
	}
	[[nodiscard]] static CustomFrameAccountMenuProjection Available(
		std::vector<CustomFrameAccountMenuParent> parents) noexcept
	{
		return { CustomFrameAccountMenuState::Available, std::move(parents), {} };
	}

	[[nodiscard]] CustomFrameAccountMenuState State() const noexcept { return m_state; }
	[[nodiscard]] const auto& Parents() const noexcept { return m_parents; }
	[[nodiscard]] const std::wstring& FallbackLabel() const noexcept { return m_fallbackLabel; }

private:
	CustomFrameAccountMenuProjection(CustomFrameAccountMenuState state,
		std::vector<CustomFrameAccountMenuParent> parents, std::wstring label) noexcept
		: m_state(state), m_parents(std::move(parents)), m_fallbackLabel(std::move(label)) {}

	CustomFrameAccountMenuState m_state = CustomFrameAccountMenuState::Absent;
	std::vector<CustomFrameAccountMenuParent> m_parents;
	std::wstring m_fallbackLabel;
};

//! Projects account-provider presentation data without HWND/HMENU side effects.
[[nodiscard]] CustomFrameAccountMenuProjection ProjectCustomFrameAccountMenu(
	const CustomFrameAccountMenuModel& model);

//! Converts provider-owned display text to one safe Win32 menu row. Account data
//! has no accelerator semantics: ampersands are escaped as literal `&&`, and
//! embedded control characters/newlines/tabs become spaces rather than changing
//! native menu layout.
[[nodiscard]] std::wstring SanitizeCustomFrameAccountMenuText(std::wstring_view text);

//! Supplies the current Account snapshot when the popup is opened. The callback
//! result is copied/moved into a native-only projection and is never retained as
//! provider or authentication state by the frame.
using CustomFrameAccountMenuCallback = std::function<CustomFrameAccountMenuModel()>;

//! Owns non-client extension, hit-testing, custom title/menu painting, and per-window DPI state.
class CCustomFrameController final : public accessibility::ICustomUiAutomationHost {
public:
	CCustomFrameController() = default;
	~CCustomFrameController();
	CCustomFrameController(const CCustomFrameController&) = delete;
	CCustomFrameController& operator=(const CCustomFrameController&) = delete;

	void Attach(cxx::WindowMessage::Handle window, theme::ThemeMode savedMode) noexcept;
	void Detach() noexcept;
	[[nodiscard]] bool IsAttached() const noexcept { return m_window != nullptr; }

	//! Replaces but does not destroy the HMENU. Returns the previous menu to its owner.
	[[nodiscard]] HMENU ReplaceMenu(HMENU menu) noexcept;
	[[nodiscard]] HMENU GetMenu() const noexcept { return m_menuBar.GetMenu(); }
	void SetThemeMode(theme::ThemeMode savedMode) noexcept;
	void SetUiScalePercent(int percent) noexcept;
	//! Binds the window-local workbench command dispatcher used by the Manage popup.
	void SetManageMenuActionCallback(CustomFrameManageActionCallback callback) noexcept
	{
		m_manageMenuActionCallback = std::move(callback);
	}
	//! Binds the window-local dispatcher for the title-bar Update indicator.
	void SetUpdateIndicatorCallback(CustomFrameUpdateIndicatorCallback callback) noexcept
	{
		m_updateIndicatorCallback = std::move(callback);
	}
	//! Supplies a stable read-only Account presentation snapshot. Setting a model
	//! clears any live callback so there is one unambiguous input source.
	void SetAccountMenuModel(CustomFrameAccountMenuModel model) noexcept
	{
		m_accountMenuModel = std::move(model);
		m_accountMenuModelCallback = {};
	}
	//! Supplies a live Account snapshot when the popup opens. An empty callback
	//! restores the last model set through SetAccountMenuModel (Absent by default).
	void SetAccountMenuModelCallback(CustomFrameAccountMenuCallback callback) noexcept
	{
		m_accountMenuModelCallback = std::move(callback);
	}
	//! Shows or hides the Update indicator. Upstream shows it only for the
	//! actionable states and only while `update.titleBar` is enabled; both
	//! decisions belong to the composition root, so this takes the answer.
	void SetUpdateIndicatorVisible(bool visible) noexcept;
	[[nodiscard]] bool IsUpdateIndicatorVisible() const noexcept { return m_updateIndicatorVisible; }
	//! Projects Activity Bar placement into the native title bar. Accounts and
	//! Manage are GlobalCompositeBar actions: they belong on the Activity Bar for
	//! the default vertical placement and move here only for top/bottom placement.
	//! The composition root supplies that placement answer; the default is absent.
	void SetActivityBarGlobalActionsInTitleBar(bool visible) noexcept;
	//! Typed location projection for the workbench setting. Only Top and Bottom
	//! map to title-bar actions; Default (vertical) remains absent.
	void SetActivityBarLocation(workbench::ActivityBarLocation location) noexcept;
	[[nodiscard]] bool AreActivityBarGlobalActionsInTitleBar() const noexcept
	{
		return m_activityBarGlobalActionsInTitleBar;
	}
	//! Selects the `7_update` entry the Manage popup contributes. The popup is built
	//! on demand, so this needs no invalidation; `None` contributes nothing at all.
	void SetUpdateMenuEntry(CustomFrameUpdateMenuEntry entry) noexcept { m_updateMenuEntry = entry; }
	[[nodiscard]] CustomFrameUpdateMenuEntry UpdateMenuEntry() const noexcept { return m_updateMenuEntry; }
	[[nodiscard]] theme::ThemeMode GetThemeMode() const noexcept { return m_savedMode; }
	[[nodiscard]] UINT Dpi() const noexcept { return m_dpi; }
	[[nodiscard]] int TitleHeight() const noexcept { return ScaleCustomFrameDip(34, m_dpi); }

	//! May be used during WM_NCCREATE before CEditWnd's normal dispatch is enabled.
	[[nodiscard]] bool HandleWindowMessage(UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, LRESULT& result) noexcept;
	[[nodiscard]] bool PreTranslateMessage(MSG& message) noexcept;
	void Paint(HDC dc, const RECT& paintRect) noexcept;
	void InvalidateTitle() const noexcept;
	//! Re-measures translated title controls and invalidates their current bounds.
	void RefreshStrings() noexcept;
	//! Reasserts the input-only edge overlays after sibling HWND layout.
	void LayoutResizeOverlays() noexcept;
	//! Activity Bar GlobalCompositeBar popup anchors (screen coordinates).
	void ShowAccountMenuAt(POINT screenPoint) noexcept;
	//! `rightAlign` selects the shared title-bar GlobalCompositeBar alignment.
	void ShowManageMenuAt(POINT screenPoint, bool rightAlign = false) noexcept;
	static LRESULT CALLBACK ResizeOverlayWindowProc(cxx::WindowMessage::Handle window,
		UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);

private:
	[[nodiscard]] cxx::WindowMessage::Handle AccessibilityWindow() const noexcept override { return m_window; }
	[[nodiscard]] std::shared_ptr<accessibility::CustomUiAutomationLifetime> AccessibilityLifetime() const noexcept override { return m_accessibilityLifetime; }
	[[nodiscard]] std::wstring AccessibilityName() const override;
	[[nodiscard]] std::wstring AccessibilityAutomationId() const override { return L"Sakura.WindowChrome"; }
	[[nodiscard]] CONTROLTYPEID AccessibilityControlType() const noexcept override { return UIA_WindowControlTypeId; }
	[[nodiscard]] int AccessibilityChildCount(int parentId) const noexcept override;
	[[nodiscard]] int AccessibilityChildAt(int parentId, int index) const noexcept override;
	[[nodiscard]] int AccessibilityParent(int nodeId) const noexcept override;
	[[nodiscard]] accessibility::CustomUiAutomationNode AccessibilityNode(int nodeId) const override;
	[[nodiscard]] int AccessibilityFocusedNode() const noexcept override;
	[[nodiscard]] bool AccessibilityInvoke(int nodeId) noexcept override;
	void AccessibilitySetFocus(int nodeId) noexcept override;

	void RefreshMetrics() noexcept;
	//! Reapplies the DWM attributes that decide how the surviving non-client frame is
	//! painted: dark mode and the border color. The corner preference is deliberately
	//! left alone so the window rounds exactly as the system does. A system theme or
	//! setting change resets these attributes, so this runs again on those messages.
	void ApplyDwmFrameAppearance() noexcept;
	void RefreshLayout() noexcept;
	//! Zero while the indicator is hidden; the caption-font measurement otherwise.
	[[nodiscard]] int MeasureUpdateIndicatorWidth() const noexcept;
	//! Title controls that currently have a rectangle, in left-to-right order.
	[[nodiscard]] int VisibleTitleControlCount() const noexcept;
	[[nodiscard]] CustomFrameControl VisibleTitleControlAt(int index) const noexcept;
	void CreateResizeOverlays() noexcept;
	void DestroyResizeOverlays() noexcept;
	[[nodiscard]] int ResizeBorder() const noexcept;
	//! Vertical counterpart of ResizeBorder, used by the maximized client rectangle.
	[[nodiscard]] int ResizeBorderHeight() const noexcept;
	[[nodiscard]] LRESULT HitTestScreenPoint(POINT screenPoint) noexcept;
	void SetHotHit(LRESULT hit) noexcept;
	void SetPressedHit(LRESULT hit) noexcept;
	void SetHotControl(CustomFrameControl control) noexcept;
	void SetPressedControl(CustomFrameControl control) noexcept;
	void ClearAccessibilityFocus() noexcept;
	[[nodiscard]] bool IsCaptionButton(LRESULT hit) const noexcept;
	[[nodiscard]] bool HandleTitleControlMouseMessage(UINT message, POINT clientPoint, LRESULT& result) noexcept;
	void InvokeTitleControl(CustomFrameControl control) noexcept;
	void ShowLayoutMenu(const RECT& anchor) noexcept;
	void ShowAccountMenu(const RECT& anchor) noexcept;
	void ShowAccountMenuAt(POINT screenPoint, bool titleBar) noexcept;
	void ShowManageMenu(const RECT& anchor) noexcept;
	// Borrowed parent. Each input overlay is owned by this attachment and
	// disconnects its message target before the parent can be forgotten.
	cxx::WindowMessage::Handle m_window = nullptr;
	UINT m_dpi = 96;
	UINT m_physicalDpi = 96;
	int m_uiScalePercent = 100;
	theme::ThemeMode m_savedMode = theme::ThemeMode::Dark;
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont m_font;
	theme::CThemeFont m_menuFont;
	CustomFrameLayout m_layout{};
	CClientMenuBar m_menuBar;
	CCustomTitleBar m_titleBar;
	CustomFrameManageActionCallback m_manageMenuActionCallback;
	CustomFrameUpdateIndicatorCallback m_updateIndicatorCallback;
	CustomFrameAccountMenuModel m_accountMenuModel;
	CustomFrameAccountMenuCallback m_accountMenuModelCallback;
	bool m_updateIndicatorVisible = false;
	bool m_activityBarGlobalActionsInTitleBar = false;
	CustomFrameUpdateMenuEntry m_updateMenuEntry = CustomFrameUpdateMenuEntry::None;
	LRESULT m_hotHit = HTNOWHERE;
	LRESULT m_pressedHit = HTNOWHERE;
	CustomFrameControl m_hotControl = CustomFrameControl::None;
	CustomFrameControl m_pressedControl = CustomFrameControl::None;
	bool m_active = true;
	bool m_trackingNonClientLeave = false;
	bool m_trackingTitleControlLeave = false;
	int m_accessibilityFocusedNode = -1;
	std::array<cxx::WindowMessage::Handle, static_cast<size_t>(CustomFrameResizeEdge::Count)> m_resizeOverlays{};
	std::shared_ptr<accessibility::CustomUiAutomationLifetime> m_accessibilityLifetime = std::make_shared<accessibility::CustomUiAutomationLifetime>();
};
