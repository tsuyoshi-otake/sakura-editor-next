/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/problems/MarkerPositionAdapter.h"

#include <algorithm>
#include <limits>

namespace workbench::problems {
namespace {

//! `CLogicInt` is a 32-bit signed `CStrictInteger`; a `MarkerRange` field is
//! `std::uint32_t`. No real document reaches this bound, but the conversion
//! must still be total, so anything past it is clamped rather than
//! truncated/wrapped by a narrowing cast.
constexpr std::uint32_t kMaxLogicValue = static_cast<std::uint32_t>((std::numeric_limits<int>::max)());

[[nodiscard]] bool IsHighSurrogate(wchar_t value) noexcept
{
	return value >= 0xD800 && value <= 0xDBFF;
}

[[nodiscard]] bool IsLowSurrogate(wchar_t value) noexcept
{
	return value >= 0xDC00 && value <= 0xDFFF;
}

} // namespace

ConvertedLogicPosition ConvertMarkerPositionToLogicPoint(
	std::uint32_t zeroBasedLine,
	std::uint32_t zeroBasedUtf16Column,
	std::uint32_t totalLineCount,
	const LogicLineContentLookup& lineContent)
{
	// Clamp the document line before lookup, then clamp to the content of
	// that line. An empty document has a single legal position and no lookup.
	const auto clampedLine = totalLineCount ? std::min(zeroBasedLine, totalLineCount - 1) : 0U;
	const auto content = totalLineCount ? lineContent(clampedLine) : std::wstring_view{};
	const auto lineLength = content.size();
	auto clampedColumn = std::min<std::size_t>(zeroBasedUtf16Column, lineLength);

	// Surrogate safety: never let the position land strictly inside a UTF-16
	// surrogate pair. `content[clampedColumn - 1]` / `content[clampedColumn]`
	// are both in bounds here because 0 < clampedColumn < lineLength.
	if (clampedColumn > 0 && clampedColumn < lineLength) {
		if (IsHighSurrogate(content[clampedColumn - 1]) && IsLowSurrogate(content[clampedColumn])) {
			--clampedColumn;
		}
	}

	// Derive both flags from the final result, including surrogate and logic
	// integer corrections, so a later correction cannot erase an earlier one.
	const auto safeLine = std::min(clampedLine, kMaxLogicValue);
	const auto safeColumn = std::min<std::size_t>(clampedColumn, kMaxLogicValue);
	return {
		CLogicPoint(static_cast<int>(safeColumn), static_cast<int>(safeLine)),
		{ safeLine != zeroBasedLine, safeColumn != zeroBasedUtf16Column },
	};
}

ConvertedLogicPosition ConvertMarkerRangeStartToLogicPoint(
	const MarkerRange& range,
	std::uint32_t totalLineCount,
	const LogicLineContentLookup& lineContent)
{
	return ConvertMarkerPositionToLogicPoint(range.startLine, range.startColumn, totalLineCount, lineContent);
}

ConvertedLogicRange ConvertMarkerRangeToLogicRange(
	const MarkerRange& range,
	std::uint32_t totalLineCount,
	const LogicLineContentLookup& lineContent)
{
	return {
		ConvertMarkerRangeStartToLogicPoint(range, totalLineCount, lineContent),
		ConvertMarkerPositionToLogicPoint(range.endLine, range.endColumn, totalLineCount, lineContent),
	};
}

} // namespace workbench::problems
