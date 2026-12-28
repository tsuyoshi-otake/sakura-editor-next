/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "terminal/runtime/TerminalCaptureIndex.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace terminal {

TerminalCaptureIndex::TerminalCaptureIndex(
	TerminalRuntimeGeneration runtimeGeneration,
	TerminalInstanceId instanceId,
	std::uint64_t instanceGeneration,
	std::uint64_t screenEpoch,
	TerminalContentRevision initialRevision,
	std::uint64_t scrollbackBaseOrdinal,
	const TerminalCaptureIndexLimits& limits)
	: m_runtimeGeneration(runtimeGeneration)
	, m_instanceId(instanceId)
	, m_instanceGeneration(instanceGeneration)
	, m_screenEpoch(screenEpoch)
	, m_currentRevision(initialRevision)
	, m_scrollbackBaseOrdinal(scrollbackBaseOrdinal)
	, m_limits(limits)
{
}

bool TerminalCaptureIndex::NormalizeRanges(
	std::vector<TerminalRowRange>& ranges,
	std::size_t maximumRanges)
{
	if (ranges.size() > maximumRanges) return false;
	if (std::ranges::any_of(ranges, [](const auto& range) { return range.first > range.last; })) return false;
	std::sort(ranges.begin(), ranges.end(), [](const auto& left, const auto& right) {
		return left.first < right.first || (left.first == right.first && left.last < right.last);
	});
	std::vector<TerminalRowRange> normalized;
	normalized.reserve(ranges.size());
	for (const auto& range : ranges) {
		if (normalized.empty()
			|| (normalized.back().last != (std::numeric_limits<std::int64_t>::max)()
				&& range.first > normalized.back().last + 1)) {
			normalized.push_back(range);
		} else {
			normalized.back().last = (std::max)(normalized.back().last, range.last);
		}
	}
	ranges = std::move(normalized);
	return true;
}

ETerminalCaptureIndexRecordCode TerminalCaptureIndex::Record(TerminalChangeRecord change)
{
	if (!m_runtimeGeneration.IsValid() || !m_instanceId.IsValid() || m_instanceGeneration == 0
		|| m_screenEpoch == 0 || !m_currentRevision.IsValid() || m_limits.maximumRecords == 0) {
		return ETerminalCaptureIndexRecordCode::InvalidRecord;
	}
	if (m_currentRevision.value == (std::numeric_limits<std::uint64_t>::max)()) {
		return ETerminalCaptureIndexRecordCode::RevisionExhausted;
	}
	if (change.m_revision.value != m_currentRevision.value + 1 || change.m_screenEpoch != m_screenEpoch) {
		return ETerminalCaptureIndexRecordCode::InvalidRecord;
	}
	if (!NormalizeRanges(change.m_dirtyScreenRanges, m_limits.maximumRangesPerRecord)) {
		return change.m_dirtyScreenRanges.size() > m_limits.maximumRangesPerRecord
			? ETerminalCaptureIndexRecordCode::ResourceExhausted
			: ETerminalCaptureIndexRecordCode::InvalidRecord;
	}
	if ((change.m_appendedHistoryBeginOrdinal == 0) != (change.m_appendedHistoryEndOrdinal == 0)
		|| (change.m_appendedHistoryBeginOrdinal != 0
			&& change.m_appendedHistoryBeginOrdinal > change.m_appendedHistoryEndOrdinal)) {
		return ETerminalCaptureIndexRecordCode::InvalidRecord;
	}

	auto nextScrollbackBaseOrdinal = m_scrollbackBaseOrdinal;
	if (change.m_evictedThroughOrdinal != 0
		&& change.m_evictedThroughOrdinal >= nextScrollbackBaseOrdinal) {
		if (change.m_evictedThroughOrdinal == (std::numeric_limits<std::uint64_t>::max)()) {
			return ETerminalCaptureIndexRecordCode::RevisionExhausted;
		}
		nextScrollbackBaseOrdinal = change.m_evictedThroughOrdinal + 1;
	}
	// Insertion can allocate. Publish the revision and eviction fence only
	// when the corresponding metadata is safely retained.
	m_records.push_back(std::move(change));
	m_currentRevision = m_records.back().m_revision;
	m_scrollbackBaseOrdinal = nextScrollbackBaseOrdinal;
	while (m_records.size() > m_limits.maximumRecords) m_records.pop_front();
	return ETerminalCaptureIndexRecordCode::Succeeded;
}

ETerminalCaptureIndexRecordCode TerminalCaptureIndex::ResetScreen(
	std::uint64_t newScreenEpoch,
	std::uint64_t scrollbackBaseOrdinal)
{
	if (newScreenEpoch == 0 || newScreenEpoch == m_screenEpoch
		|| m_currentRevision.value == (std::numeric_limits<std::uint64_t>::max)()
		|| m_limits.maximumRecords == 0) {
		return ETerminalCaptureIndexRecordCode::InvalidRecord;
	}
	const TerminalContentRevision revision{ m_currentRevision.value + 1 };
	m_records.emplace_back(revision, newScreenEpoch, std::vector<TerminalRowRange>{}, 0u, 0u, 0u, true);
	while (m_records.size() > 1) m_records.pop_front();
	m_screenEpoch = newScreenEpoch;
	m_scrollbackBaseOrdinal = scrollbackBaseOrdinal;
	m_currentRevision = revision;
	return ETerminalCaptureIndexRecordCode::Succeeded;
}

bool TerminalCaptureIndex::SameInstance(const TerminalCaptureCursor& cursor) const noexcept
{
	return cursor.version == 1
		&& cursor.runtimeGeneration == m_runtimeGeneration
		&& cursor.instanceId == m_instanceId
		&& cursor.instanceGeneration == m_instanceGeneration;
}

TerminalCaptureCursor TerminalCaptureIndex::MakeCursor(TerminalContentRevision revision) const noexcept
{
	return { 1, m_runtimeGeneration, m_instanceId, m_instanceGeneration,
		m_screenEpoch, revision, m_scrollbackBaseOrdinal };
}

TerminalCaptureCursor TerminalCaptureIndex::CurrentCursor() const noexcept
{
	return MakeCursor(m_currentRevision);
}

TerminalCaptureCursor TerminalCaptureIndex::EarliestCursor() const noexcept
{
	if (m_records.empty()) return CurrentCursor();
	const auto first = m_records.front().m_revision.value;
	return MakeCursor(TerminalContentRevision{ first == 0 ? 0 : first - 1 });
}

TerminalCaptureDelta TerminalCaptureIndex::ChangesSince(const TerminalCaptureCursor& cursor) const
{
	const auto earliest = EarliestCursor();
	const auto next = CurrentCursor();
	const auto noDelta = [&](ETerminalCaptureDeltaCode code, std::uint64_t first = 0,
		std::uint64_t last = 0) {
		const bool gap = code == ETerminalCaptureDeltaCode::Gap;
		return TerminalCaptureDelta{ code, {}, first, last, earliest, next, gap, gap };
	};
	if (!SameInstance(cursor) || cursor.revision.value > m_currentRevision.value) {
		return noDelta(ETerminalCaptureDeltaCode::InvalidCursor);
	}
	if (cursor.screenEpoch != m_screenEpoch) return noDelta(ETerminalCaptureDeltaCode::Gap);
	if (cursor.scrollbackBaseOrdinal > m_scrollbackBaseOrdinal) return noDelta(ETerminalCaptureDeltaCode::InvalidCursor);
	if (cursor.scrollbackBaseOrdinal < m_scrollbackBaseOrdinal) return noDelta(ETerminalCaptureDeltaCode::Gap);
	if (cursor.revision == m_currentRevision) return noDelta(ETerminalCaptureDeltaCode::UpToDate);
	if (cursor.revision.value < earliest.revision.value) return noDelta(ETerminalCaptureDeltaCode::Gap);

	std::vector<TerminalRowRange> ranges;
	std::uint64_t first{};
	std::uint64_t last{};
	for (const auto& record : m_records) {
		if (record.m_revision.value <= cursor.revision.value) continue;
		if (record.m_fullInvalidation) return noDelta(ETerminalCaptureDeltaCode::Gap, first, last);
		ranges.insert(ranges.end(), record.m_dirtyScreenRanges.begin(), record.m_dirtyScreenRanges.end());
		if (record.m_appendedHistoryBeginOrdinal != 0) {
			if (first == 0) first = record.m_appendedHistoryBeginOrdinal;
			else if (last == (std::numeric_limits<std::uint64_t>::max)()
				|| last + 1 != record.m_appendedHistoryBeginOrdinal) {
				return noDelta(ETerminalCaptureDeltaCode::Gap);
			}
			last = record.m_appendedHistoryEndOrdinal;
		}
	}
	const auto maximumCombinedRanges = m_limits.maximumRangesPerRecord != 0
		&& m_limits.maximumRecords > (std::numeric_limits<std::size_t>::max)() / m_limits.maximumRangesPerRecord
		? (std::numeric_limits<std::size_t>::max)()
		: m_limits.maximumRecords * m_limits.maximumRangesPerRecord;
	if (!NormalizeRanges(ranges, maximumCombinedRanges)) {
		return noDelta(ETerminalCaptureDeltaCode::Gap, first, last);
	}
	return { ETerminalCaptureDeltaCode::Delta, std::move(ranges), first, last, earliest, next, false, false };
}

} // namespace terminal
