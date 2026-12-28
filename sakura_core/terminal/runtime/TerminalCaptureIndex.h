/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/runtime/TerminalRuntimeTypes.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <utility>
#include <vector>

namespace terminal {

//! The index alone can normalize the staged ranges. Published records never
//! change their revision or their history boundaries.
class TerminalChangeRecord final {
public:
	TerminalChangeRecord(TerminalContentRevision revision, std::uint64_t screenEpoch,
		std::vector<TerminalRowRange> dirty, std::uint64_t historyBegin, std::uint64_t historyEnd,
		std::uint64_t evictedThrough, bool fullInvalidation)
		: m_revision(revision), m_screenEpoch(screenEpoch), m_dirtyScreenRanges(std::move(dirty)),
		  m_appendedHistoryBeginOrdinal(historyBegin), m_appendedHistoryEndOrdinal(historyEnd),
		  m_evictedThroughOrdinal(evictedThrough), m_fullInvalidation(fullInvalidation) {}

private:
	friend class TerminalCaptureIndex;
	const TerminalContentRevision m_revision;
	const std::uint64_t m_screenEpoch;
	std::vector<TerminalRowRange> m_dirtyScreenRanges;
	const std::uint64_t m_appendedHistoryBeginOrdinal;
	const std::uint64_t m_appendedHistoryEndOrdinal;
	const std::uint64_t m_evictedThroughOrdinal;
	const bool m_fullInvalidation;
};

struct TerminalCaptureIndexLimits final {
	const std::size_t maximumRecords{ 256 };
	const std::size_t maximumRangesPerRecord{ 4096 };
};

enum class ETerminalCaptureIndexRecordCode : std::uint8_t {
	Succeeded,
	InvalidRecord,
	RevisionExhausted,
	ResourceExhausted,
};

enum class ETerminalCaptureDeltaCode : std::uint8_t {
	UpToDate,
	Delta,
	Gap,
	InvalidCursor,
};

struct TerminalCaptureDelta final {
	const ETerminalCaptureDeltaCode code{ ETerminalCaptureDeltaCode::InvalidCursor };
	const std::vector<TerminalRowRange> dirtyScreenRanges{};
	const std::uint64_t appendedHistoryBeginOrdinal{};
	const std::uint64_t appendedHistoryEndOrdinal{};
	const TerminalCaptureCursor earliestCursor{};
	const TerminalCaptureCursor nextCursor{};
	const bool gap{};
	const bool resyncSnapshot{};
};

//! Bounded metadata-only journal for context-efficient terminal capture.
//!
//! Text and cells remain owned by TerminalModel. This index records only
//! revisions, row ranges, screen epochs, and scrollback eviction fences.
class TerminalCaptureIndex final {
public:
	TerminalCaptureIndex(
		TerminalRuntimeGeneration runtimeGeneration,
		TerminalInstanceId instanceId,
		std::uint64_t instanceGeneration,
		std::uint64_t screenEpoch,
		TerminalContentRevision initialRevision,
		std::uint64_t scrollbackBaseOrdinal,
		const TerminalCaptureIndexLimits& limits = {});

	[[nodiscard]] ETerminalCaptureIndexRecordCode Record(TerminalChangeRecord change);
	[[nodiscard]] ETerminalCaptureIndexRecordCode ResetScreen(
		std::uint64_t newScreenEpoch,
		std::uint64_t scrollbackBaseOrdinal);
	[[nodiscard]] TerminalCaptureDelta ChangesSince(const TerminalCaptureCursor& cursor) const;

	[[nodiscard]] TerminalCaptureCursor CurrentCursor() const noexcept;
	[[nodiscard]] TerminalCaptureCursor EarliestCursor() const noexcept;
	[[nodiscard]] std::size_t RetainedRecordCount() const noexcept { return m_records.size(); }

private:
	[[nodiscard]] bool SameInstance(const TerminalCaptureCursor& cursor) const noexcept;
	[[nodiscard]] TerminalCaptureCursor MakeCursor(TerminalContentRevision revision) const noexcept;
	[[nodiscard]] static bool NormalizeRanges(
		std::vector<TerminalRowRange>& ranges,
		std::size_t maximumRanges);

	TerminalRuntimeGeneration m_runtimeGeneration;
	TerminalInstanceId m_instanceId;
	std::uint64_t m_instanceGeneration{};
	std::uint64_t m_screenEpoch{};
	TerminalContentRevision m_currentRevision;
	std::uint64_t m_scrollbackBaseOrdinal{};
	TerminalCaptureIndexLimits m_limits;
	std::deque<TerminalChangeRecord> m_records;
};

} // namespace terminal
