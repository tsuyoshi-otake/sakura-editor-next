/*! @file
	@brief The workbench's VS Code-style overlay scrollbar

	VS Code does not use the platform scrollbar in its lists: it draws a thin
	overlay that sits on top of the scrolled content, has no arrow buttons, and
	takes no layout width. Native controls can keep a real scroll state that the
	overlay reads, while surfaces with their own pixel model can provide that
	state explicitly.

	One implementation serves every such view. A per-view copy is what let the
	Source Control list keep the platform scrollbar while the Explorer had the
	themed one, which is exactly the kind of divergence this component removes.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "theme/CThemeService.h"
#include "cxx/WindowMessage.hpp"
#include <memory>

#include <Windows.h>

#include <algorithm>
#include <functional>
#include <optional>

namespace workbench::controls {

//! The one bar thickness of the workbench: VS Code's list and tree scrollbar.
//! The Explorer, the other lists and the editor views all use it (#447).
inline constexpr unsigned int kOverlayScrollbarThicknessDip = 10;

//! That thickness at a window DPI, rounded like MulDiv. Zero means 96 DPI.
//! The editor reserves this strip for each bar and the overlay paints all of it.
[[nodiscard]] constexpr int OverlayScrollbarThickness(unsigned int dpi) noexcept
{
	return static_cast<int>((kOverlayScrollbarThicknessDip * (dpi == 0 ? 96u : dpi) + 48u) / 96u);
}

//! Theme tokens the overlay paints with, mapped by the owning view from its own
//! palette so this component never depends on a particular palette type.
class OverlayScrollbarColors final {
public:
	constexpr OverlayScrollbarColors() noexcept = default;
	constexpr OverlayScrollbarColors(COLORREF track, COLORREF activeTrack, COLORREF thumb,
		COLORREF hoverThumb, COLORREF activeThumb) noexcept
		: m_track(track), m_activeTrack(activeTrack), m_thumb(thumb),
		  m_hoverThumb(hoverThumb), m_activeThumb(activeThumb) {}

	[[nodiscard]] constexpr COLORREF Track(bool active) const noexcept
	{
		return active ? m_activeTrack : m_track;
	}
	[[nodiscard]] constexpr COLORREF Thumb(bool hover, bool dragging) const noexcept
	{
		return dragging ? m_activeThumb : (hover ? m_hoverThumb : m_thumb);
	}
	[[nodiscard]]
	friend constexpr bool operator==(const OverlayScrollbarColors&, const OverlayScrollbarColors&) noexcept = default;

private:
	COLORREF m_track = RGB(0x20, 0x23, 0x2A);
	COLORREF m_activeTrack = RGB(0x2A, 0x2E, 0x36);
	COLORREF m_thumb = RGB(0x38, 0x3E, 0x49);
	COLORREF m_hoverThumb = RGB(0x8B, 0x91, 0x9B);
	COLORREF m_activeThumb = RGB(0x8B, 0x91, 0x9B);
};

//! Resolves VS Code's translucent scrollbar tokens over the concrete surface
//! that owns the overlay. The track does not change color on hover; only the
//! slider moves through normal, hover, and active roles upstream.
[[nodiscard]] constexpr OverlayScrollbarColors ResolveOverlayScrollbarColors(
	const theme::ThemePalette& palette, theme::ThemeColor surface) noexcept
{
	const theme::ThemeColor track = theme::CompositeThemeColor(palette.Color(theme::ColorRole::ScrollbarBackground), surface);
	return {
		track.ToColorRef(),
		track.ToColorRef(),
		theme::CompositeThemeColor(palette.Color(theme::ColorRole::ScrollbarSliderBackground), track).ToColorRef(),
		theme::CompositeThemeColor(palette.Color(theme::ColorRole::ScrollbarSliderHoverBackground), track).ToColorRef(),
		theme::CompositeThemeColor(palette.Color(theme::ColorRole::ScrollbarSliderActiveBackground), track).ToColorRef(),
	};
}

//! Pixel extents and offset used by an overlay with an explicit scroll model.
//!
//! The model is normalized by COverlayScrollbar::SetScrollModel: all extents
//! are non-negative and offset is clamped to the largest valid scroll offset.
struct OverlayScrollbarModel {
	int contentExtent{};
	int viewportExtent{};
	int offset{};
};

//! Pure normalization shared by the control and model-level tests.
[[nodiscard]] constexpr OverlayScrollbarModel NormalizeOverlayScrollbarModel(
	OverlayScrollbarModel model) noexcept
{
	model.contentExtent = std::max(0, model.contentExtent);
	model.viewportExtent = std::max(0, model.viewportExtent);
	const int maximumOffset = model.contentExtent > model.viewportExtent
		? model.contentExtent - model.viewportExtent : 0;
	model.offset = std::clamp(model.offset, 0, maximumOffset);
	return model;
}

//! Which axis the overlay scrolls. VS Code paints the same thin bar on both.
enum class OverlayScrollbarOrientation {
	Vertical,
	Horizontal,
};

//! Where the overlay reads its scroll state, and how it places itself.
enum class OverlayScrollbarSource {
	//! The target window's native scroll state, placed over its client area.
	//! The target keeps its own scrolling; the overlay hides the platform bar.
	TargetWindowBar,
	/*!
		@brief `SB_CTL` of a standalone `WC_SCROLLBAR` control the owner keeps

		The editor view owns a real scrollbar control that already carries the
		layout-line range, page, and position. Reusing that state keeps one model
		while the platform control itself stops being drawn: the owner hides it
		and gives the overlay the same rectangle through SetBounds().
	*/
	ScrollbarControl,
	//! A caller-owned pixel model; the target remains the visibility, bounds,
	//! focus, and wheel-routing surface, but supplies no scroll metadata.
	ExplicitModel,
};

/*!
	@brief An overlay scrollbar bound to one scrolling child control or model

	For TargetWindowBar and ScrollbarControl, the target's SCROLLINFO gives the
	range, page, and position. ExplicitModel uses OverlayScrollbarModel instead.
	In every mode, `setTopRow` is how the overlay asks the owner to scroll, and
	the owner calls Update() whenever content, size, position, or visibility may
	have changed.
*/
class COverlayScrollbar final {
	using Me = COverlayScrollbar;

public:
	//! Applies a scroll position, expressed as rows for native models or pixels
	//! for ExplicitModel, when the user drags the thumb or clicks the track.
	using SetTopRowCallback = std::function<void(int position)>;

	COverlayScrollbar() = default;
	explicit COverlayScrollbar(OverlayScrollbarOrientation orientation) noexcept
		: m_orientation(orientation) {}
	~COverlayScrollbar();
	COverlayScrollbar(const Me&) = delete;
	Me& operator=(const Me&) = delete;
	COverlayScrollbar(Me&&) = delete;
	Me& operator=(Me&&) = delete;

	/*!
		@brief Creates the overlay over `target` as a child of `parent`

		Only one creation or live binding can own this overlay. If a synchronous
		callback destroys or replaces the child, the original Create returns false
		and leaves any replacement intact.

		@param parent The window the overlay is positioned in, normally the same
		       parent the target control has.
		@param target The scrolling surface whose native state the overlay reads,
		       or whose explicit model the overlay presents. A sibling target that
		       overlaps the overlay must have WS_CLIPSIBLINGS; otherwise its paint
		       can cover the slider after scrolling.
		@param setTopRow Applied when the user drags the thumb or clicks the track.
	*/
	[[nodiscard]] bool Create(cxx::WindowMessage::Handle parent, cxx::WindowMessage::Handle target,
		SetTopRowCallback setTopRow, OverlayScrollbarSource source);

	//! Destroys the overlay window. Safe to call when it was never created.
	void Destroy() noexcept;

	//! Forgets the overlay window without destroying it, for a parent-destroyed path.
	void Detach() noexcept;

	[[nodiscard]] cxx::WindowMessage::Handle Get() const noexcept { return m_window; }

	void SetDpi(unsigned int dpi) noexcept { m_dpi = dpi == 0 ? 96u : dpi; }

	//! Hides a native bar exposed by an ExplicitModel target before painting the
	//! overlay. Leave this off for pure pixel-model surfaces such as Markdown,
	//! which must not query or mutate native scrollbar state.
	void SetHideNativeBar(bool hide) noexcept { m_hideNativeBar = hide; }

	/*!
		@brief Places the overlay explicitly, in parent client coordinates

		Required for OverlayScrollbarSource::ScrollbarControl, whose target is a
		hidden control rather than the scrolled surface. Once set, Update() uses
		this rectangle instead of deriving one from the target.
	*/
	void SetBounds(const RECT& parentRect) noexcept { m_bounds = parentRect; m_hasBounds = true; }
	void SetColors(const OverlayScrollbarColors& colors) noexcept {
		if (m_colors == colors) return;
		m_colors = colors;
		Invalidate();
	}

	//! Replaces the pixel model used by OverlayScrollbarSource::ExplicitModel.
	//! Extents are clamped to non-negative values and offset to its valid range.
	void SetScrollModel(const OverlayScrollbarModel& model) noexcept;

	//! Repositions, shows or hides, and repaints the overlay from its scroll model.
	void Update();

	//! Repaints without recomputing placement, for a palette change.
	void Invalidate() const noexcept;

private:
	struct Layout {
		RECT track{};
		RECT thumb{};
		int contentExtent{};
		int viewportExtent{};
		int offset{};
		int maximumOffset{};
		bool scrollable{};
	};

	[[nodiscard]] int ScaleDip(int value) const noexcept;
	//! The window that owns the scrolled content, for focus and wheel routing.
	[[nodiscard]] cxx::WindowMessage::Handle ScrolledWindow() const noexcept;
	[[nodiscard]] Layout GetLayout() const noexcept;
	void Paint(HDC dc) const;
	void UpdateHover(POINT point);
	void DragTo(int pointerPosition);
	//! True while the overlay scrolls the horizontal axis; the layout swaps axes.
	[[nodiscard]] bool IsHorizontal() const noexcept {
		return m_orientation == OverlayScrollbarOrientation::Horizontal;
	}
	void EndDrag(bool releaseCapture) noexcept;
	void ScrollToPosition(int position);

	// Focus, wheel forwarding and model callbacks can synchronously revoke this
	// binding. A replacement must not inherit the initiating gesture.
	using ScrollBinding = std::shared_ptr<const SetTopRowCallback>;
	[[nodiscard]] static bool StillBound(cxx::WindowMessage::Handle window,
		const COverlayScrollbar* owner, const ScrollBinding& binding) noexcept;
	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	[[nodiscard]] static bool EnsureClass(HINSTANCE instance);

	cxx::WindowMessage::Handle m_window{};
	cxx::WindowMessage::Handle m_parent{};
	cxx::WindowMessage::Handle m_target{};
	OverlayScrollbarSource m_source = OverlayScrollbarSource::TargetWindowBar;
	const OverlayScrollbarOrientation m_orientation = OverlayScrollbarOrientation::Vertical;
	RECT m_bounds{};
	bool m_hasBounds{};
	bool m_hideNativeBar{};
	ScrollBinding m_setTopRow;
	std::optional<OverlayScrollbarModel> m_scrollModel;
	OverlayScrollbarColors m_colors;
	unsigned int m_dpi = 96;
	bool m_hover{};
	bool m_dragging{};
	bool m_trackingMouseLeave{};
	int m_thumbGrabOffset{};
};

} // namespace workbench::controls
