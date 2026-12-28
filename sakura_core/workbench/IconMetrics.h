/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <tuple>

namespace workbench::icons {

//! Shared optical metrics for Sakura Editor NEXT's compact, single-colour line icons.
constexpr int kActivityIconDip = 20;
constexpr int kStatusIconDip = 16;
constexpr int kLineStrokeDip = 1;
constexpr int kStatusItemInsetDip = 4;
constexpr int kStatusItemAdjacentGapDip = 8;
constexpr int kNativeStatusPartChromeDip = 0;
static_assert(kStatusItemAdjacentGapDip == 2 * kStatusItemInsetDip);

struct IconRect {
	constexpr IconRect() noexcept : IconRect(0, 0, 0, 0) {}
	constexpr IconRect(int x1, int y1, int x2, int y2) noexcept
		: left(x1), top(y1), right(x2), bottom(y2) {}

	const int left;
	const int top;
	const int right;
	const int bottom;

	[[nodiscard]] constexpr int Width() const noexcept { return right - left; }
	[[nodiscard]] constexpr int Height() const noexcept { return bottom - top; }
	[[nodiscard]] constexpr bool operator==(const IconRect& other) const noexcept
	{
		return std::tie(left, top, right, bottom) == std::tie(other.left, other.top, other.right, other.bottom);
	}

	//! A square never exceeds either edge of its host. The same rounding
	//! convention applies to glyph placement and the SVG viewport.
	[[nodiscard]] constexpr IconRect CenteredSquare(int maximumSide) const noexcept
	{
		const int side = std::max(0, std::min({ maximumSide, Width(), Height() }));
		const int x = left + (Width() - side) / 2;
		const int y = top + (Height() - side) / 2;
		return { x, y, x + side, y + side };
	}
};

[[nodiscard]] constexpr int ScaleDip(int dip, unsigned int dpi) noexcept
{
	const unsigned int effectiveDpi = dpi == 0 ? 96U : dpi;
	return std::max(0, (dip * static_cast<int>(effectiveDpi) + 48) / 96);
}

[[nodiscard]] constexpr int LineStrokePixels(unsigned int dpi) noexcept
{
	return std::max(1, ScaleDip(kLineStrokeDip, dpi));
}

[[nodiscard]] constexpr int StatusItemHorizontalPaddingPixels(unsigned int dpi) noexcept
{
	return ScaleDip(kStatusItemAdjacentGapDip, dpi);
}

//! Includes the space reserved internally by the native status-bar part rectangle.
[[nodiscard]] constexpr int StatusItemPartWidthPaddingPixels(unsigned int dpi) noexcept
{
	return StatusItemHorizontalPaddingPixels(dpi) + ScaleDip(kNativeStatusPartChromeDip, dpi);
}

//! Returns the intrinsic width of one right-aligned status item, including only its adjacent gap.
[[nodiscard]] constexpr int StatusItemPartWidthPixels(int textWidth, unsigned int dpi) noexcept
{
	return std::max(0, textWidth) + StatusItemPartWidthPaddingPixels(dpi);
}

//! Centers an icon's optical square inside a caller-owned physical-pixel rectangle.
[[nodiscard]] constexpr IconRect CenteredIconBounds(IconRect bounds, int iconDip, unsigned int dpi) noexcept
{
	return bounds.CenteredSquare(ScaleDip(iconDip, dpi));
}

} // namespace workbench::icons
