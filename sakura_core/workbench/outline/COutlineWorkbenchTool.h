/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "theme/CThemeService.h"
#include "workbench/IWorkbenchTool.h"
#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"

#include <CommCtrl.h>
#include <cstdint>
#include <optional>

class CDlgFuncList;

namespace workbench::outline {

enum class OutlineToolLifecycle : std::uint8_t {
	Idle,
	Inactive,
	Active,
	Closed,
};

enum class OutlineToolEvent : std::uint8_t {
	Create,
	Activate,
	Deactivate,
	Close,
};

//! Normalized client coordinates and DPI are committed together.
class OutlineToolLayout final {
public:
	OutlineToolLayout() = default;
	OutlineToolLayout( const RECT& contentRect, unsigned int dpi ) noexcept;
	[[nodiscard]] const RECT& Bounds() const noexcept { return m_bounds; }
	[[nodiscard]] unsigned int Dpi() const noexcept { return m_dpi; }

	friend bool operator==( const OutlineToolLayout& left, const OutlineToolLayout& right ) noexcept
	{
		return left.m_dpi == right.m_dpi && ::EqualRect(&left.m_bounds, &right.m_bounds);
	}

private:
	RECT m_bounds{};
	unsigned int m_dpi = 96;
};

//! Pure lifecycle reducer. Closed is terminal and unsupported transitions are no-ops.
[[nodiscard]] OutlineToolLifecycle AdvanceOutlineToolLifecycle(
	OutlineToolLifecycle current,
	OutlineToolEvent event ) noexcept;

//! A created outline child stays visible while its panel is visible, even when the
//! editor remains focused.  Activation controls keyboard focus, not visibility.
[[nodiscard]] bool ShouldShowOutlineDialog( OutlineToolLifecycle lifecycle ) noexcept;

//! A successful reload that created a dialog after the host layout needs one
//! explicit layout pass.  This decision deliberately has no activation input.
[[nodiscard]] bool ShouldRelayoutOutlineAfterReload(
	bool commandSucceeded,
	bool rightPanelVisible,
	bool dialogCreated ) noexcept;

//! Outline is a View nested in the Explorer ViewContainer, so every background
//! surface it owns uses the containing Side Bar Part role.
[[nodiscard]] COLORREF OutlineBackgroundColor( const theme::ThemePalette& palette ) noexcept;

//! Adapts the existing outline dialog to the deliberately small IWorkbenchTool boundary.
//!
//! Create establishes the workbench parent/mode but does not force outline parsing. The
	//! existing Command_FUNCLIST path may create CDlgFuncList later; the next Layout call
	//! discovers that child, places it in the right panel, and shows it without taking focus.
class COutlineWorkbenchTool final : public IWorkbenchTool {
public:
	explicit COutlineWorkbenchTool( CDlgFuncList& dialog ) noexcept;
	~COutlineWorkbenchTool() override;
	COutlineWorkbenchTool( const COutlineWorkbenchTool& ) = delete;
	COutlineWorkbenchTool& operator=( const COutlineWorkbenchTool& ) = delete;

	bool Create( cxx::WindowMessage::Handle parent ) override;
	void Layout( const RECT& contentRect, unsigned int dpi ) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage( MSG& message ) override;
	void Close() override;
	void SetVisible( bool visible ) noexcept;
	void SetPalette( const theme::ThemePalette& palette );

	[[nodiscard]] OutlineToolLifecycle GetLifecycle() const noexcept { return m_lifecycle; }
	[[nodiscard]] OutlineToolLayout GetLayout() const noexcept { return m_layout; }
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;
	[[nodiscard]] bool IsVisible() const noexcept { return m_visible; }

	//! Installs the asynchronous native presentation boundary. Outline's
	//! existing dialog supplies the paint HDC through SubmitNativeSurface.
	void SetNativeSurfaceSink(rendering::FrameNativeSurfacePayloadSink sink) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult RegisterNativeSurface(
		const rendering::FrameNativeSurfacePayloadTarget& target) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult UpdateNativeSurface(
		const rendering::FrameNativeSurfacePayloadTarget& target) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult SubmitNativeSurface(
		HDC sourceDc, const RECT& dirtyRect) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult CloseNativeSurface() noexcept;

private:
	void ApplyLayout() noexcept;
	void ApplyAppearance() noexcept;
	void RecreateSymbolImages() noexcept;

	CDlgFuncList& m_dialog;
	OutlineToolLifecycle m_lifecycle = OutlineToolLifecycle::Idle;
	OutlineToolLayout m_layout{};
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont m_font;
	HIMAGELIST m_symbolImages = nullptr;
	cxx::WindowMessage::Handle m_projectedChild = nullptr;
	std::optional<OutlineToolLayout> m_appliedLayout;
	bool m_appearanceDirty = true;
	bool m_visible = true;
	rendering::FrameNativeSurfacePayloadAdapter m_nativeSurface;
};

} // namespace workbench::outline
