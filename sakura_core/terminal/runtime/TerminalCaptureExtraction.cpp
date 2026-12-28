/*! @file @brief Bounded text extraction from the parsed terminal model. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "terminal/runtime/TerminalCaptureExtraction.h"
#include "terminal/model/TerminalReflow.h"

#include <algorithm>
#include <limits>
#include <string_view>

namespace terminal {
namespace {

constexpr char16_t kReplacementCharacter = u'\ufffd';

struct NormalizedText final {
	std::u16string value{};
	std::size_t utf8Bytes{};
};

bool IsHighSurrogate( char16_t value ) noexcept
{
	return value >= 0xd800 && value <= 0xdbff;
}

bool IsLowSurrogate( char16_t value ) noexcept
{
	return value >= 0xdc00 && value <= 0xdfff;
}

std::size_t Utf8Length( char32_t value ) noexcept
{
	if( value <= 0x7f ) return 1;
	if( value <= 0x7ff ) return 2;
	if( value <= 0xffff ) return 3;
	return 4;
}

void AppendNormalized( NormalizedText& output, std::wstring_view text )
{
	for( std::size_t index = 0; index < text.size(); ++index ) {
		const auto first = static_cast<char16_t>(text[index]);
		if( IsHighSurrogate(first) ) {
			if( index + 1 < text.size() ) {
				const auto second = static_cast<char16_t>(text[index + 1]);
				if( IsLowSurrogate(second) ) {
					const auto scalar = static_cast<char32_t>(0x10000)
						+ ((static_cast<char32_t>(first) - 0xd800) << 10)
						+ (static_cast<char32_t>(second) - 0xdc00);
					output.value.push_back(first);
					output.value.push_back(second);
					output.utf8Bytes += Utf8Length(scalar);
					++index;
					continue;
				}
			}
			output.value.push_back(kReplacementCharacter);
			output.utf8Bytes += 3;
			continue;
		}
		if( IsLowSurrogate(first) ) {
			output.value.push_back(kReplacementCharacter);
			output.utf8Bytes += 3;
			continue;
		}
		output.value.push_back(first);
		output.utf8Bytes += Utf8Length(first);
	}
}

NormalizedText ExtractRow( const TerminalRow& row, bool preserveTrailingSpaces )
{
	NormalizedText result;
	// Under joinWrappedLines a wrapped row contributes up to its last
	// written cell (R5): the unwritten gap it leaves does not join.
	const auto end = preserveTrailingSpaces && row.Wrapped()
		? TerminalRowWrittenEnd(row) : row.Columns();
	result.value.reserve(end);
	for( std::size_t column = 0; column < end; ++column ) {
		const auto& cell = row.CellAt(column);
		if( cell.continuation ) continue;
		if( cell.length == 0 ) {
			result.value.push_back(u' ');
			++result.utf8Bytes;
		} else {
			AppendNormalized(result, cell.Text());
		}
	}
	if( preserveTrailingSpaces ) return result;
	while( !result.value.empty() && result.value.back() == u' ' ) {
		result.value.pop_back();
		--result.utf8Bytes;
	}
	return result;
}

std::int64_t SaturatingSizeToInt64( std::size_t value ) noexcept
{
	return value > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())
		? std::numeric_limits<std::int64_t>::max() : static_cast<std::int64_t>(value);
}

const TerminalRow* ResolveRow( const TerminalModel& model, std::int64_t coordinate ) noexcept
{
	if( coordinate >= 0 ) {
		const auto row = static_cast<std::uint64_t>(coordinate);
		return row < model.Rows().size() ? &model.Rows()[static_cast<std::size_t>(row)] : nullptr;
	}
	if( model.IsAlternateScreen() ) return nullptr;
	const auto historySize = SaturatingSizeToInt64(model.ScrollbackSize());
	if( coordinate < -historySize ) return nullptr;
	const auto index = historySize + coordinate;
	return index >= 0 ? &model.Scrollback()[static_cast<std::size_t>(index)] : nullptr;
}

} // namespace

void TerminalCaptureExtractionResult::AppendRow(std::int64_t coordinate, bool wrapped,
	bool joinsPrevious, std::u16string text, std::size_t serializedBytes)
{
	const auto units = text.size();
	if (joinsPrevious) {
		auto& previous = m_lines.back();
		previous.m_text.append(text);
		previous.m_lastRow = coordinate;
		previous.m_wrapped = wrapped;
	} else {
		m_lines.emplace_back(coordinate, wrapped, std::move(text));
	}
	++m_physicalRowsVisited;
	m_codeUnits += units;
	m_utf8Bytes += serializedBytes;
}

TerminalCaptureExtractionResult ExtractTerminalCapture(
	const TerminalModel& model,
	const TerminalCaptureExtractionRequest& request )
{
	const bool alternateScreen = model.IsAlternateScreen();
	const auto invalid = [alternateScreen] {
		TerminalCaptureExtractionResult result;
		result.m_alternateScreen = alternateScreen;
		return result;
	};
	if( request.limits.maximumPhysicalRows == 0 || request.limits.maximumCodeUnits == 0
		|| request.limits.maximumUtf8Bytes == 0 || request.limits.uiBudget <= std::chrono::milliseconds::zero() ) {
		return invalid();
	}

	const auto historySize = alternateScreen ? 0 : SaturatingSizeToInt64(model.ScrollbackSize());
	const auto firstRetained = -historySize;
	const auto lastScreen = SaturatingSizeToInt64(model.RowCount()) - 1;
	if( lastScreen < 0 ) return invalid();
	std::int64_t start = request.startLine.value_or(0);
	std::int64_t end = request.endLine.value_or(lastScreen);
	start = std::clamp(start, firstRetained, lastScreen);
	end = std::clamp(end, firstRetained, lastScreen);
	if( start > end ) return invalid();
	std::vector<TerminalRowRange> ranges;
	if( request.selectedRanges ) {
		if( request.selectedRanges->size() > request.limits.maximumPhysicalRows ) return invalid();
		ranges.reserve(request.selectedRanges->size());
		for( const auto& selected : *request.selectedRanges ) {
			if( selected.first > selected.last ) return invalid();
			const auto first = (std::max)({ selected.first, firstRetained, start });
			const auto last = (std::min)({ selected.last, lastScreen, end });
			if( first <= last ) ranges.push_back({ first, last });
		}
		std::sort(ranges.begin(), ranges.end(), [](const auto& left, const auto& right) {
			return left.first < right.first || (left.first == right.first && left.last < right.last);
		});
		std::vector<TerminalRowRange> normalized;
		normalized.reserve(ranges.size());
		for( const auto& range : ranges ) {
			if( normalized.empty() || (normalized.back().last != (std::numeric_limits<std::int64_t>::max)()
				&& range.first > normalized.back().last + 1) ) {
				normalized.push_back(range);
			} else {
				normalized.back().last = (std::max)(normalized.back().last, range.last);
			}
		}
		ranges = std::move(normalized);
	} else {
		ranges.push_back({ start, end });
	}

	return TerminalCaptureExtractionResult(model, request, ranges, alternateScreen);
}

TerminalCaptureExtractionResult::TerminalCaptureExtractionResult(const TerminalModel& model,
	const TerminalCaptureExtractionRequest& request, const std::vector<TerminalRowRange>& ranges,
	bool alternateScreen)
	: m_alternateScreen(alternateScreen)
{
	const auto started = std::chrono::steady_clock::now();
	m_code = TerminalCaptureResultCode::Succeeded;
	for( const auto& range : ranges ) {
		for( auto coordinate = range.first; coordinate <= range.last; ++coordinate ) {
			if( m_physicalRowsVisited >= request.limits.maximumPhysicalRows ) {
				m_reason = TerminalCaptureTruncationReason::Rows;
				break;
			}
			if( m_physicalRowsVisited % 32 == 0 ) {
				const auto now = std::chrono::steady_clock::now();
				if( request.deadline != std::chrono::steady_clock::time_point{} && now >= request.deadline ) {
					m_reason = TerminalCaptureTruncationReason::Deadline;
					break;
				}
				if( now - started >= request.limits.uiBudget ) {
					m_reason = TerminalCaptureTruncationReason::UiBudget;
					break;
				}
			}

			const auto* row = ResolveRow(model, coordinate);
			if( row == nullptr ) {
				m_code = TerminalCaptureResultCode::InvalidRequest;
				m_lines.clear();
				return;
			}
			auto text = ExtractRow(*row, request.joinWrappedLines);
			if( text.value.size() > request.limits.maximumCodeUnits - m_codeUnits ) {
				m_reason = TerminalCaptureTruncationReason::CodeUnits;
				break;
			}
			const bool joinsPrevious = request.joinWrappedLines && !m_lines.empty()
				&& m_lines.back().Wrapped() && m_lines.back().LastRow() + 1 == coordinate;
			const auto serializedBytes = text.utf8Bytes + (joinsPrevious ? 0u : 1u);
			if( serializedBytes > request.limits.maximumUtf8Bytes - m_utf8Bytes ) {
				m_reason = TerminalCaptureTruncationReason::Utf8Bytes;
				break;
			}

			AppendRow(coordinate, row->Wrapped(), joinsPrevious, std::move(text.value), serializedBytes);
			if( coordinate == std::numeric_limits<std::int64_t>::max() ) break;
		}
	}
}

} // namespace terminal
