/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/outline/COutlineWorkbenchTool.h"

#include "outline/CDlgFuncList.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CodiconGlyphTable.h"

#include <algorithm>

namespace workbench::outline {
namespace {

constexpr unsigned int kDefaultDpi = 96;
constexpr int kOutlineRowHeightDip = 22;
constexpr int kSymbolImageSizeDip = 18;

int ScaleDip( int dip, unsigned int dpi ) noexcept
{
	return ::MulDiv( dip, static_cast<int>(dpi == 0 ? kDefaultDpi : dpi), kDefaultDpi );
}

COLORREF BlendColor( COLORREF first, COLORREF second ) noexcept
{
	return RGB(
		(GetRValue(first) + GetRValue(second)) / 2,
		(GetGValue(first) + GetGValue(second)) / 2,
		(GetBValue(first) + GetBValue(second)) / 2 );
}

void DrawCodiconGlyph( HDC dc, int size, std::wstring_view name, COLORREF color ) noexcept
{
	if( dc == nullptr || size <= 0 ) return;
	const auto glyph = workbench::icons::FindCodiconGlyph(name);
	const auto faceName = workbench::icons::CCodiconFont::Instance().FaceName();
	if( !glyph.has_value() || faceName.empty() || faceName.size() >= LF_FACESIZE ) return;
	LOGFONTW logFont{};
	logFont.lfHeight = -size;
	logFont.lfWeight = FW_NORMAL;
	logFont.lfCharSet = DEFAULT_CHARSET;
	logFont.lfOutPrecision = OUT_TT_PRECIS;
	logFont.lfClipPrecision = CLIP_DEFAULT_PRECIS;
	logFont.lfQuality = CLEARTYPE_QUALITY;
	logFont.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
	std::copy(faceName.begin(), faceName.end(), logFont.lfFaceName);
	logFont.lfFaceName[faceName.size()] = L'\0';
	const HFONT font = ::CreateFontIndirectW(&logFont);
	if( font == nullptr ) return;
	const HGDIOBJ oldFont = ::SelectObject( dc, font );
	const int oldBkMode = ::SetBkMode( dc, TRANSPARENT );
	const COLORREF oldTextColor = ::SetTextColor( dc, color );
	const wchar_t text[] = { *glyph, L'\0' };
	RECT bounds{ 0, 0, size, size };
	::DrawTextW( dc, text, 1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX );
	::SetTextColor( dc, oldTextColor );
	::SetBkMode( dc, oldBkMode );
	::SelectObject( dc, oldFont );
	::DeleteObject( font );
}

} // namespace

OutlineToolLifecycle AdvanceOutlineToolLifecycle(
	OutlineToolLifecycle current,
	OutlineToolEvent event ) noexcept
{
	if( current == OutlineToolLifecycle::Closed ) return current;
	if( event == OutlineToolEvent::Close ) return OutlineToolLifecycle::Closed;

	switch( current ) {
	case OutlineToolLifecycle::Idle:
		return event == OutlineToolEvent::Create ? OutlineToolLifecycle::Inactive : current;
	case OutlineToolLifecycle::Inactive:
		return event == OutlineToolEvent::Activate ? OutlineToolLifecycle::Active : current;
	case OutlineToolLifecycle::Active:
		return event == OutlineToolEvent::Deactivate ? OutlineToolLifecycle::Inactive : current;
	case OutlineToolLifecycle::Closed:
		break;
	}
	return current;
}

OutlineToolLayout::OutlineToolLayout( const RECT& contentRect, unsigned int dpi ) noexcept
	: m_dpi(dpi == 0 ? kDefaultDpi : dpi)
{
	m_bounds.left = (std::max<LONG>)(0, contentRect.left);
	m_bounds.top = (std::max<LONG>)(0, contentRect.top);
	m_bounds.right = (std::max)(m_bounds.left, contentRect.right);
	m_bounds.bottom = (std::max)(m_bounds.top, contentRect.bottom);
}

bool ShouldShowOutlineDialog( OutlineToolLifecycle lifecycle ) noexcept
{
	return lifecycle == OutlineToolLifecycle::Inactive || lifecycle == OutlineToolLifecycle::Active;
}

bool ShouldRelayoutOutlineAfterReload(
	bool commandSucceeded,
	bool rightPanelVisible,
	bool dialogCreated ) noexcept
{
	return commandSucceeded && rightPanelVisible && dialogCreated;
}

COLORREF OutlineBackgroundColor( const theme::ThemePalette& palette ) noexcept
{
	return palette.Color(theme::ColorRole::SideBar).ToColorRef();
}

COutlineWorkbenchTool::COutlineWorkbenchTool( CDlgFuncList& dialog ) noexcept
	: m_dialog(dialog)
{
}

COutlineWorkbenchTool::~COutlineWorkbenchTool()
{
	Close();
}

bool COutlineWorkbenchTool::Create( cxx::WindowMessage::Handle parent )
{
	if( m_lifecycle == OutlineToolLifecycle::Closed ) return false;
	if( m_lifecycle != OutlineToolLifecycle::Idle ) return m_dialog.HasWorkbenchHost(parent);
	if( !m_dialog.AttachWorkbenchHost(parent, [this]( HDC dc, const RECT& rect ) noexcept {
		(void)SubmitNativeSurface(dc, rect);
	}) ) return false;
	m_lifecycle = AdvanceOutlineToolLifecycle(m_lifecycle, OutlineToolEvent::Create);
	return true;
}

void COutlineWorkbenchTool::Layout( const RECT& contentRect, unsigned int dpi )
{
	if( m_lifecycle == OutlineToolLifecycle::Closed ) return;
	m_layout = OutlineToolLayout(contentRect, dpi);
	if( m_font.Dpi() != m_layout.Dpi() ){
		(void)m_font.Recreate( theme::ThemeFontKind::Chrome, m_layout.Dpi() );
		RecreateSymbolImages();
		m_appearanceDirty = true;
	}
	ApplyLayout();
}

void COutlineWorkbenchTool::Activate()
{
	if( m_lifecycle == OutlineToolLifecycle::Idle || m_lifecycle == OutlineToolLifecycle::Closed ) return;
	m_lifecycle = AdvanceOutlineToolLifecycle( m_lifecycle, OutlineToolEvent::Activate );
	ApplyLayout();
	const auto window = GetHwnd();
	if( window == nullptr ) return;
	const auto first = ::GetNextDlgTabItem(window, nullptr, FALSE);
	::SetFocus(first && ::IsWindowVisible(first) && ::IsWindowEnabled(first) ? first : window);
}

void COutlineWorkbenchTool::Deactivate()
{
	if( m_lifecycle == OutlineToolLifecycle::Closed ) return;
	m_lifecycle = AdvanceOutlineToolLifecycle( m_lifecycle, OutlineToolEvent::Deactivate );
}

bool COutlineWorkbenchTool::PreTranslateMessage( MSG& message )
{
	if( m_lifecycle != OutlineToolLifecycle::Active ) return false;
	const auto window = GetHwnd();
	if( window == nullptr || (message.hwnd != window && !::IsChild(window, message.hwnd)) ) return false;
	return ::IsDialogMessageW( window, &message ) != FALSE;
}

void COutlineWorkbenchTool::Close()
{
	if( m_lifecycle == OutlineToolLifecycle::Closed ) return;
	const bool attached = m_lifecycle != OutlineToolLifecycle::Idle;
	// Destruction can synchronously reenter the owner. Close the gate first.
	m_lifecycle = AdvanceOutlineToolLifecycle(m_lifecycle, OutlineToolEvent::Close);
	if( attached ) m_dialog.DetachWorkbenchHost();
	(void)m_nativeSurface.Close();
	m_projectedChild = nullptr;
	m_appliedLayout.reset();
	if( m_symbolImages != nullptr ){
		::ImageList_Destroy( m_symbolImages );
		m_symbolImages = nullptr;
	}
}

void COutlineWorkbenchTool::SetVisible( bool visible ) noexcept
{
	m_visible = visible;
	const auto window = GetHwnd();
	if( window != nullptr && (::IsWindowVisible(window) != FALSE) != visible ) {
		::ShowWindow(window, visible ? SW_SHOWNA : SW_HIDE);
	}
}

void COutlineWorkbenchTool::SetNativeSurfaceSink(
	rendering::FrameNativeSurfacePayloadSink sink) noexcept
{
	m_nativeSurface.SetSink(std::move(sink));
}

rendering::FrameNativeSurfacePayloadResult COutlineWorkbenchTool::RegisterNativeSurface(
	const rendering::FrameNativeSurfacePayloadTarget& target) noexcept
{
	return m_nativeSurface.Register(target);
}

rendering::FrameNativeSurfacePayloadResult COutlineWorkbenchTool::UpdateNativeSurface(
	const rendering::FrameNativeSurfacePayloadTarget& target) noexcept
{
	return m_nativeSurface.Update(target);
}

rendering::FrameNativeSurfacePayloadResult COutlineWorkbenchTool::SubmitNativeSurface(
	const HDC sourceDc, const RECT& dirtyRect) noexcept
{
	return m_nativeSurface.Submit(sourceDc, dirtyRect);
}

rendering::FrameNativeSurfacePayloadResult COutlineWorkbenchTool::CloseNativeSurface() noexcept
{
	return m_nativeSurface.Close();
}

void COutlineWorkbenchTool::SetPalette( const theme::ThemePalette& palette )
{
	if( m_palette == palette ){
		// The frame reapplies the native child theme before projecting its
		// palette, even when the selected workbench theme did not change.
		if( GetHwnd() != nullptr ) m_dialog.SyncColor();
		return;
	}
	m_palette = palette;
	m_appearanceDirty = true;
	if( m_symbolImages != nullptr ) RecreateSymbolImages();
	ApplyAppearance();
}

void COutlineWorkbenchTool::ApplyLayout() noexcept
{
	const auto window = GetHwnd();
	if( !window ) return;
	if( m_projectedChild != window ) {
		m_projectedChild = window;
		m_appliedLayout.reset();
		m_appearanceDirty = true;
	}
	if( m_appliedLayout != m_layout ) {
		const auto requested = m_layout;
		const auto& bounds = requested.Bounds();
		if( ::SetWindowPos(window, nullptr, bounds.left, bounds.top,
			bounds.right - bounds.left, bounds.bottom - bounds.top,
			SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW) ) {
			if( window != GetHwnd() || requested != m_layout ) return;
			m_appliedLayout = requested;
		}
	}
	if( m_appearanceDirty ) ApplyAppearance();
	if( window != GetHwnd() ) return;
	// SHOW_RELOAD creates the child with SW_HIDE while the right panel is already
	// visible.  The outline must become visible on this layout pass without making
	// the panel active; Activate() remains the only focus-changing path.
	const bool shouldShow = m_visible && ShouldShowOutlineDialog(m_lifecycle);
	if( (::IsWindowVisible(window) != FALSE) != shouldShow ) {
		::ShowWindow( window, shouldShow ? SW_SHOWNA : SW_HIDE );
	}
}

void COutlineWorkbenchTool::ApplyAppearance() noexcept
{
	const auto window = GetHwnd();
	if( !window || (!m_appearanceDirty && m_projectedChild == window) ) return;
	const auto dpi = m_layout.Dpi();
	if( m_font.Get() == nullptr ) (void)m_font.Recreate( theme::ThemeFontKind::Chrome, dpi );
	if( m_symbolImages == nullptr ) RecreateSymbolImages();
	const COLORREF selection = BlendColor( m_palette.Color(theme::ColorRole::Raised).ToColorRef(), m_palette.Color(theme::ColorRole::Border).ToColorRef() );
	m_dialog.SetWorkbenchAppearance(
		m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef(),
		OutlineBackgroundColor(m_palette),
		m_palette.Color(theme::ColorRole::Raised).ToColorRef(),
		selection,
		m_palette.Color(theme::ColorRole::HighlightText).ToColorRef(),
		m_font.Get(),
		ScaleDip(kOutlineRowHeightDip, dpi),
		m_symbolImages );
	if( window == GetHwnd() ) m_appearanceDirty = false;
}

void COutlineWorkbenchTool::RecreateSymbolImages() noexcept
{
	m_appearanceDirty = true;
	if( m_symbolImages != nullptr ){
		::ImageList_Destroy( m_symbolImages );
		m_symbolImages = nullptr;
	}
	const int size = (std::max)(8, ScaleDip(kSymbolImageSizeDip, m_layout.Dpi()));
	const int imageCount = CDlgFuncList::WorkbenchSymbolImageCount();
	HIMAGELIST images = ::ImageList_Create( size, size, ILC_COLOR24, imageCount, imageCount );
	if( images == nullptr ) return;
	(void)::ImageList_SetBkColor( images, OutlineBackgroundColor(m_palette) );

	const HDC screen = ::GetDC(nullptr);
	const HDC colorDc = ::CreateCompatibleDC(screen);
	const HBITMAP colorBitmap = ::CreateCompatibleBitmap(screen, size, size);
	if( colorDc == nullptr || colorBitmap == nullptr ){
		if( colorBitmap != nullptr ) ::DeleteObject(colorBitmap);
		if( colorDc != nullptr ) ::DeleteDC(colorDc);
		if( screen != nullptr ) ::ReleaseDC(nullptr, screen);
		::ImageList_Destroy(images);
		return;
	}

	const HGDIOBJ oldColorBitmap = ::SelectObject(colorDc, colorBitmap);
	RECT bounds{ 0, 0, size, size };
	const auto clearBitmap = [&]() noexcept {
		const HBRUSH background = ::CreateSolidBrush(OutlineBackgroundColor(m_palette));
		::FillRect( colorDc, &bounds, background );
		::DeleteObject( background );
	};

	for( int imageIndex = 0; imageIndex < imageCount; ++imageIndex ){
		clearBitmap();
		DrawCodiconGlyph(
			colorDc, size, CDlgFuncList::WorkbenchSymbolCodiconName(imageIndex),
			m_palette.Color(theme::ColorRole::SecondaryText).ToColorRef() );
		(void)::ImageList_Add(images, colorBitmap, nullptr);
	}

	::SelectObject(colorDc, oldColorBitmap);
	::DeleteObject(colorBitmap);
	::DeleteDC(colorDc);
	if( screen != nullptr ) ::ReleaseDC(nullptr, screen);
	m_symbolImages = images;
}

cxx::WindowMessage::Handle COutlineWorkbenchTool::GetHwnd() const noexcept
{
	if( !ShouldShowOutlineDialog(m_lifecycle) ) return nullptr;
	const auto window = m_dialog.GetHwnd();
	return window && m_dialog.HasWorkbenchHost(::GetParent(window)) ? window : nullptr;
}

} // namespace workbench::outline
