/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace view::line_number {

//! VS Code's `editor.lineNumbersMinChars` default.
inline constexpr int kMinimumDigitCount = 5;
//! VS Code reserves this width for line decorations between numbers and text.
inline constexpr int kDecorationWidthDip = 10;
inline constexpr unsigned int kDefaultDpi = 96;

// One measurement feeds both drawing and the text area's left edge.
class LineNumberLayout final {
public:
	constexpr LineNumberLayout() noexcept = default;
	[[nodiscard]] static constexpr LineNumberLayout Numbered(int digits, int width, int decorations) noexcept
	{
		const auto pixels = static_cast<std::int64_t>(digits) * width;
		return { digits, width, ClampedWidth(pixels), decorations };
	}
	[[nodiscard]] static constexpr LineNumberLayout Unnumbered(int inset, int width, int decorations) noexcept
	{
		return { 0, width, inset, decorations };
	}

	[[nodiscard]] constexpr int Digits() const noexcept { return m_digits; }
	[[nodiscard]] constexpr int DigitWidth() const noexcept { return m_digitWidth; }
	[[nodiscard]] constexpr int NumberWidth() const noexcept { return m_numberWidth; }
	[[nodiscard]] constexpr int DecorationsWidth() const noexcept { return m_decorations; }
	[[nodiscard]] constexpr int TotalWidth() const noexcept
	{
		return ClampedWidth(static_cast<std::int64_t>(m_numberWidth) + m_decorations);
	}
	[[nodiscard]] constexpr int RightAlignedDigitX(int drawnDigitCount) const noexcept
	{
		const auto width = static_cast<std::int64_t>(std::max(0, drawnDigitCount)) * m_digitWidth;
		return static_cast<int>(std::max<std::int64_t>(0, m_numberWidth - width));
	}

private:
	constexpr LineNumberLayout(int digits, int width, int pixels, int decorations) noexcept
		: m_digits(digits), m_digitWidth(width), m_numberWidth(pixels), m_decorations(decorations) {}
	[[nodiscard]] static constexpr int ClampedWidth(std::int64_t pixels) noexcept
	{
		return static_cast<int>(std::clamp<std::int64_t>(pixels,
			(std::numeric_limits<int>::min)(), (std::numeric_limits<int>::max)()));
	}

	int m_digits = 0;
	int m_digitWidth = 1;
	int m_numberWidth = 0;
	int m_decorations = 0;
};

[[nodiscard]] constexpr int DecimalDigitCount(int lineCount) noexcept
{
	int value = std::max(1, lineCount);
	int digits = 1;
	while (value >= 10) {
		value /= 10;
		++digits;
	}
	return digits;
}

[[nodiscard]] constexpr int ScaleDip(int value, unsigned int dpi) noexcept
{
	const auto effectiveDpi = dpi == 0 ? kDefaultDpi : dpi;
	return static_cast<int>((static_cast<std::int64_t>(value) * effectiveDpi + kDefaultDpi / 2)
		/ kDefaultDpi);
}

[[nodiscard]] constexpr LineNumberLayout CalculateWorkbenchLineNumberLayout(
	int lineCount, int maxDigitWidth, unsigned int dpi) noexcept
{
	return LineNumberLayout::Numbered(std::max(kMinimumDigitCount, DecimalDigitCount(lineCount)),
		std::max(1, maxDigitWidth), ScaleDip(kDecorationWidthDip, dpi));
}

} // namespace view::line_number
