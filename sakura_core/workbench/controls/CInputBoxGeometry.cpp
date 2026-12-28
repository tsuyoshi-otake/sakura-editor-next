/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/controls/CInputBoxGeometry.h"

#include <memory>
#include <type_traits>

namespace workbench::controls {

int MeasureTextLineHeight(cxx::WindowMessage::Handle owner, HFONT font) noexcept
{
	if (!owner || (font && ::GetObjectType(font) != OBJ_FONT)) return 0;
	const auto release = [owner](HDC dc) noexcept { (void)::ReleaseDC(owner, dc); };
	const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(release)> dc(::GetDC(owner), release);
	if (!dc) return 0;

	// A failed selection must not cache the DC's previous font for this DPI.
	const auto previous = font ? ::SelectObject(dc.get(), font) : nullptr;
	if (font && (!previous || previous == HGDI_ERROR)) return 0;
	TEXTMETRICW metrics{};
	const auto measured = ::GetTextMetricsW(dc.get(), &metrics);
	if (previous) (void)::SelectObject(dc.get(), previous);
	return measured ? static_cast<int>(metrics.tmHeight) : 0;
}

} // namespace workbench::controls
