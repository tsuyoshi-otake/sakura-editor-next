/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "markdown/MarkdownParser.h"

#include <cassert>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace markdown {

enum class InlineStyleFlag : std::uint8_t {
	Strong = 1U << 0,
	Emphasis = 1U << 1,
	Link = 1U << 2,
	Code = 1U << 3,
	Image = 1U << 4,
	Strikethrough = 1U << 5,
	Math = 1U << 6,
};

[[nodiscard]] constexpr std::uint8_t InlineStyleMask(InlineStyleFlag flag) noexcept
{
	return static_cast<std::uint8_t>(flag);
}

struct InlineStyleRun final {
	constexpr InlineStyleRun(std::size_t offset, std::size_t count, std::uint8_t flags) noexcept
		: start(offset), length(count), styles(flags) {}

	const std::size_t start;
	const std::size_t length;
	const std::uint8_t styles;

	[[nodiscard]] constexpr std::size_t End() const noexcept { return start + length; }
	[[nodiscard]] constexpr bool Has(InlineStyleFlag flag) const noexcept
	{
		return (styles & InlineStyleMask(flag)) != 0;
	}
};

struct InlineStyleRunBuildStatistics final {
	const std::size_t inputSpanCount;
	const std::size_t boundaryEventCount;
	const std::size_t boundaryGroupCount;
	const std::size_t outputRunCount;
};

class InlineStyleRunBuildResult final {
public:
	InlineStyleRunBuildResult(std::size_t input, std::size_t events, std::size_t groups,
		std::vector<InlineStyleRun> output)
		: statistics{ input, events, groups, output.size() }, m_runs(std::move(output)) {}

	const InlineStyleRunBuildStatistics statistics;
	[[nodiscard]] const std::vector<InlineStyleRun>& Runs() const& noexcept { return m_runs; }
	[[nodiscard]] std::vector<InlineStyleRun> TakeRuns() && noexcept { return std::move(m_runs); }

private:
	std::vector<InlineStyleRun> m_runs;
};

namespace detail {

class InlineBoundaryEvent final {
public:
	enum class Action { End, Begin };
	InlineBoundaryEvent(std::size_t offset, std::uint8_t style, Action action) noexcept
		: m_offset(offset), m_style(style), m_action(action) {}
	[[nodiscard]] std::size_t Offset() const noexcept { return m_offset; }
	[[nodiscard]] bool Before(const InlineBoundaryEvent& other) const noexcept
	{
		if (m_offset != other.m_offset) return m_offset < other.m_offset;
		if (m_style != other.m_style) return m_style < other.m_style;
		return m_action < other.m_action;
	}
	void Apply(std::array<std::size_t, 7>& depth) const noexcept
	{
		auto& count = depth[m_style];
		if (m_action == Action::Begin) ++count;
		else if (count != 0) --count;
	}

private:
	std::size_t m_offset;
	std::uint8_t m_style;
	Action m_action;
};

[[nodiscard]] inline std::optional<std::uint8_t> InlineStyleIndex(InlineKind kind) noexcept
{
	switch (kind) {
	case InlineKind::Strong: return static_cast<std::uint8_t>(0);
	case InlineKind::Emphasis: return static_cast<std::uint8_t>(1);
	case InlineKind::Link: return static_cast<std::uint8_t>(2);
	case InlineKind::Autolink: return static_cast<std::uint8_t>(2);
	case InlineKind::Code: return static_cast<std::uint8_t>(3);
	case InlineKind::Math: return static_cast<std::uint8_t>(6);
	case InlineKind::Image: return static_cast<std::uint8_t>(4);
	case InlineKind::Strikethrough: return static_cast<std::uint8_t>(5);
	default:
		// New/unsupported inline nodes retain their literal text until the native
		// renderer defines an explicit style. They never terminate the sweep early.
		return std::nullopt;
	}
}

} // namespace detail

//! Normalizes possibly unsorted, overlapping, and duplicate spans once into
//! non-overlapping half-open style runs. Complexity is O(S log S + R), where S
//! is the span count and R is the number of emitted runs. The result covers the
//! entire text, including undecorated ranges, so paint needs one linear sweep.
[[nodiscard]] inline InlineStyleRunBuildResult BuildInlineStyleRuns(
	std::size_t textLength, const std::vector<InlineSpan>& spans, std::size_t markerLength = 0)
{
	if (textLength == 0) return { spans.size(), 0, 0, {} };
	using Event = detail::InlineBoundaryEvent;

	std::vector<Event> events;
	if (spans.size() <= std::numeric_limits<std::size_t>::max() / 2) {
		events.reserve(spans.size() * 2);
	}
	for (const auto& span : spans) {
		const auto styleIndex = detail::InlineStyleIndex(span.Kind());
		if (!styleIndex || !span.Length() || markerLength >= textLength
			|| span.Start() >= textLength - markerLength) continue;
		const auto start = markerLength + span.Start();
		const auto end = start + std::min(span.Length(), textLength - start);
		events.emplace_back(start, *styleIndex, Event::Action::Begin);
		events.emplace_back(end, *styleIndex, Event::Action::End);
	}
	std::sort(events.begin(), events.end(), [](const Event& left, const Event& right) {
		return left.Before(right);
	});

	// size_t cannot overflow before the input event vector itself exhausts the
	// process address space, including pathological duplicate-span inputs.
	std::array<std::size_t, 7> depth{};
	std::uint8_t activeStyles = 0;
	std::size_t position = 0;
	std::size_t eventIndex = 0;
	std::size_t groupCount = 0;
	std::vector<InlineStyleRun> runs;
	runs.reserve(events.size() + 1);
	while (eventIndex < events.size()) {
		const auto boundary = events[eventIndex].Offset();
		if (boundary > position) {
			runs.push_back({ position, boundary - position, activeStyles });
			position = boundary;
		}
		++groupCount;
		while (eventIndex < events.size() && events[eventIndex].Offset() == boundary) {
			events[eventIndex++].Apply(depth);
		}
		activeStyles = 0;
		for (std::size_t index = 0; index < depth.size(); ++index) {
			activeStyles |= depth[index] == 0 ? 0
				: static_cast<std::uint8_t>(1U << index);
		}
	}
	if (position < textLength) runs.push_back({ position, textLength - position, activeStyles });
	InlineStyleRunBuildResult result(spans.size(), events.size(), groupCount, std::move(runs));
	// A nonempty source always covers both endpoints, even with no styles.
	assert(!result.Runs().empty());
	assert(result.Runs().front().start == 0);
	assert(result.Runs().back().End() == textLength);
	return result;
}

//! Clips already normalized runs to one wrapped line. A lower_bound skips every
//! earlier run in O(log R), after which only the runs that paint this line are
//! visited. Returned offsets are relative to lineStart.
[[nodiscard]] inline std::vector<InlineStyleRun> ClipInlineStyleRuns(
	const std::vector<InlineStyleRun>& runs, std::size_t lineStart, std::size_t lineLength)
{
	std::vector<InlineStyleRun> clipped;
	if (lineLength == 0 || runs.empty()) return clipped;
	const auto maximumLength = std::numeric_limits<std::size_t>::max() - lineStart;
	const auto lineEnd = lineStart + std::min(lineLength, maximumLength);
	const auto first = std::lower_bound(runs.begin(), runs.end(), lineStart,
		[](const InlineStyleRun& run, std::size_t start) { return run.End() <= start; });
	for (auto iterator = first; iterator != runs.end() && iterator->start < lineEnd; ++iterator) {
		const auto start = std::max(lineStart, iterator->start);
		const auto end = std::min(lineEnd, iterator->End());
		if (start < end) clipped.push_back({ start - lineStart, end - start, iterator->styles });
	}
	return clipped;
}

} // namespace markdown
