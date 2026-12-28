/*! @file @brief Bounded text extraction from the parsed terminal model. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/model/TerminalModel.h"
#include "terminal/runtime/TerminalRuntimeTypes.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace terminal {

struct TerminalCaptureExtractionRequest final {
	const std::optional<std::int64_t> startLine{};
	const std::optional<std::int64_t> endLine{};
	//! When present, extraction visits only these model coordinates. An empty
	//! selection is a successful empty delta. Range filtering happens before
	//! any text is copied or serialized.
	const std::optional<std::vector<TerminalRowRange>> selectedRanges{};
	const bool joinWrappedLines{};
	const TerminalCaptureLimits limits{};
	const std::chrono::steady_clock::time_point deadline{};
};

class TerminalCaptureExtractionResult final {
public:
	TerminalCaptureExtractionResult() = default;

	[[nodiscard]] TerminalCaptureResultCode Code() const noexcept { return m_code; }
	[[nodiscard]] const std::vector<TerminalCapturedLine>& Lines() const noexcept { return m_lines; }
	[[nodiscard]] std::vector<TerminalCapturedLine> TakeLines() && noexcept { return std::move(m_lines); }
	[[nodiscard]] bool AlternateScreen() const noexcept { return m_alternateScreen; }
	[[nodiscard]] bool Truncated() const noexcept { return m_reason != TerminalCaptureTruncationReason::None; }
	[[nodiscard]] TerminalCaptureTruncationReason TruncationReason() const noexcept { return m_reason; }
	[[nodiscard]] std::size_t PhysicalRowsVisited() const noexcept { return m_physicalRowsVisited; }
	[[nodiscard]] std::size_t CodeUnits() const noexcept { return m_codeUnits; }
	[[nodiscard]] std::size_t Utf8Bytes() const noexcept { return m_utf8Bytes; }

private:
	friend TerminalCaptureExtractionResult ExtractTerminalCapture(
		const TerminalModel&, const TerminalCaptureExtractionRequest& );

	// Called only after clipping and normalizing the requested coordinates.
	TerminalCaptureExtractionResult(const TerminalModel& model,
		const TerminalCaptureExtractionRequest& request, const std::vector<TerminalRowRange>& ranges,
		bool alternateScreen);

	void AppendRow(std::int64_t coordinate, bool wrapped, bool joinsPrevious,
		std::u16string text, std::size_t serializedBytes);

	TerminalCaptureResultCode m_code{ TerminalCaptureResultCode::InvalidRequest };
	std::vector<TerminalCapturedLine> m_lines;
	bool m_alternateScreen{};
	TerminalCaptureTruncationReason m_reason{ TerminalCaptureTruncationReason::None };
	std::size_t m_physicalRowsVisited{};
	std::size_t m_codeUnits{};
	std::size_t m_utf8Bytes{};
};

//! Extracts only the requested current-model rows. No raw PTY bytes, renderer,
//! HWND, or diagnostic trace participates in this operation.
[[nodiscard]] TerminalCaptureExtractionResult ExtractTerminalCapture(
	const TerminalModel& model,
	const TerminalCaptureExtractionRequest& request );

} // namespace terminal
