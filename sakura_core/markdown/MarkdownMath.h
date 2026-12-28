/*! @file
 * @brief Bounded native TeX math layout for the Markdown preview.
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace markdown::math {

inline constexpr std::array kFontSizes{ 20, 16, 12, 10, 8 };
inline constexpr std::size_t kMaximumExpression = 1024;

struct Metrics {
	int width{}, ascent{}, descent{};
};

struct Glyph {
	std::wstring text{};
	int font{}, x{}, baseline{};
};

struct Stroke {
	int x1{}, y1{}, x2{}, y2{};
};

//! All coordinates are relative to the left edge and the common baseline.
//! The result is immutable during paint. Unsupported or incomplete input has
//! no partial output. The grammar cannot execute macros or read files.
struct Layout : Metrics {
	std::vector<Glyph> glyphs{};
	std::vector<Stroke> strokes{};
};

using Measure = std::function<Metrics(std::wstring_view, int)>;
[[nodiscard]] std::optional<Layout> Typeset(std::wstring_view expression, bool display, const Measure& measure);

} // namespace markdown::math
