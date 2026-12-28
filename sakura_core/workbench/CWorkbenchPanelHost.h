/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "theme/CThemeService.h"
#include "workbench/IWorkbenchTool.h"
#include "workbench/rendering/CGdiBackBuffer.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace workbench {

//! Owns one CEditWnd-child host and the tool child hosted inside it.
class CWorkbenchPanelHost final {
public:
	//! One secondary action contributed to VS Code's ViewContainer title menu.
	//! The physical Part owns the button and popup; the contributing feature owns
	//! only the command callback.
	struct HeaderMenuItem final {
		const std::wstring title;
		const bool enabled = true;
		const std::function<void()> invoke;
	};
	//! Commits an extent to the authoritative layout model. Returning false leaves
	//! this host at its previously committed extent.
	using CommitExtentCallback = std::function<bool(WorkbenchEdge edge, int extentDip)>;
	//! Raised when the user drags this Part's title and releases it. VS Code makes the
	//! side-bar title a composite drag handle, so dropping it on another side bar moves
	//! the ViewContainer it currently shows. The point is in screen coordinates.
	using HeaderDragCallback = std::function<void(WorkbenchEdge edge, POINT screenPoint)>;

	CWorkbenchPanelHost(WorkbenchEdge edge, int extentDip, CommitExtentCallback commitExtent = {});
	~CWorkbenchPanelHost();
	CWorkbenchPanelHost(const CWorkbenchPanelHost&) = delete;
	CWorkbenchPanelHost& operator=(const CWorkbenchPanelHost&) = delete;

	[[nodiscard]] bool Create(cxx::WindowMessage::Handle parent, HINSTANCE instance, std::unique_ptr<IWorkbenchTool> tool);
	void Layout(const RECT& bounds, unsigned int dpi);
	void Show();
	void Hide();
	void ActivateTool();
	void SetPalette(const theme::ThemePalette& palette);
	void SetTitle(std::wstring title);
	void SetHeaderMenu(std::vector<HeaderMenuItem> items);
	//! Refreshes locale-dependent control text after the selected resource changes.
	void RefreshLocalizedText() noexcept;
	void SetHeaderDragCallback(HeaderDragCallback callback)
	{
		if (!m_closed) m_headerDrag = callback ? std::make_shared<const HeaderDragCallback>(std::move(callback)) : nullptr;
	}
	//! Applies a shared extent without entering resize state or invoking persistence.
	void ApplyExtentDip(int extentDip);
	//! Places the four-DIP interactive sash over the one-DIP visible Part boundary.
	//! The sash is a sibling overlay, so the wider hit target never consumes editor space.
	void LayoutSash(const RECT& visibleBoundary);
	void BeginResize();
	void UpdateResize(int extentDip);
	//! Returns true when the resize is accepted (or needed no model update).
	[[nodiscard]] bool CommitResize();
	void CancelResize();
	[[nodiscard]] bool PreTranslateMessage(MSG& message);
	void Close();

	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_window; }
	[[nodiscard]] cxx::WindowMessage::Handle GetSashHwnd() const noexcept { return m_sashWindow; }
	[[nodiscard]] WorkbenchEdge GetEdge() const noexcept { return m_edge; }
	[[nodiscard]] WorkbenchPanelState GetState() const noexcept { return m_state; }
	[[nodiscard]] int GetExtentDip() const noexcept { return m_extentDip; }
	[[nodiscard]] int GetPendingExtentDip() const noexcept { return m_pendingExtentDip; }
	[[nodiscard]] unsigned int GetDpi() const noexcept { return m_dpi; }
	[[nodiscard]] int GetHeaderHeightPixels() const noexcept;
	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	static LRESULT CALLBACK SashWindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	static LRESULT CALLBACK HeaderMenuButtonSubclassProc(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);

private:
	enum class Child { Panel, Sash };
	[[nodiscard]] static LRESULT DispatchChild(Child child, cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	LRESULT HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	LRESULT HandleSashMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	void LayoutTool();
	void LayoutHeaderMenuButton();
	void Paint();
	void PaintHeaderMenuButton(const DRAWITEMSTRUCT& draw);
	void ShowHeaderMenu();
	[[nodiscard]] HFONT AcquireCodiconFont(int height) noexcept;
	void ReleaseCodiconFont() noexcept;
	//! True while the pointer is over this Part's title, the only drag handle it owns.
	[[nodiscard]] bool IsHeaderPoint(POINT clientPoint) const noexcept;
	void EndHeaderDrag(bool deliver, POINT clientPoint);
	static int ClampExtent(int extentDip) noexcept;

	WorkbenchEdge m_edge;
	WorkbenchPanelState m_state = WorkbenchPanelState::Hidden;
	int m_extentDip = 0;
	int m_pendingExtentDip = 0;
	unsigned int m_dpi = 96;
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont m_font;
	RECT m_bounds{};
	rendering::CGdiBackBuffer m_backBuffer;
	cxx::WindowMessage::Handle m_window = nullptr;
	cxx::WindowMessage::Handle m_sashWindow = nullptr;
	cxx::WindowMessage::Handle m_headerMenuButton = nullptr;
	// The host owns shutdown. Each synchronous call pins the tool so closing
	// the host from inside the call cannot destroy the running target.
	std::shared_ptr<IWorkbenchTool> m_tool;
	std::wstring m_title;
	using HeaderMenu = std::vector<HeaderMenuItem>;
	std::shared_ptr<const HeaderMenu> m_headerMenu;
	HFONT m_codiconFont = nullptr;
	int m_codiconFontHeight = 0;
	std::shared_ptr<const CommitExtentCallback> m_commitExtent;
	std::shared_ptr<const HeaderDragCallback> m_headerDrag;
	bool m_committingExtent = false;
	POINT m_headerDragOrigin{};
	bool m_headerPressed = false;
	bool m_headerDragging = false;
	bool m_headerMenuHovered = false;
	bool m_headerMenuTrackingMouse = false;
	bool m_closed = false;
};

} // namespace workbench
