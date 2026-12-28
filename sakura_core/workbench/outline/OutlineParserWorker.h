/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/outline/OutlineDocumentSnapshot.h"
#include "workbench/RetiringWorker.h"

#include "cxx/WindowMessage.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench::outline {

//! Exclusive phase durations, apart from the inclusive native commit and total.
//! The UI updates a copy. It cannot change the worker's parser measurements.
class OutlinePhaseTimings final {
public:
	enum class Phase : std::uint8_t { Layout, LineMarks, Tree, Appearance, Expansion, Selection, Count };

	[[nodiscard]] static OutlinePhaseTimings CaptureFailed( std::uint64_t capture, std::uint64_t elapsed ) noexcept
	{
		OutlinePhaseTimings result;
		result.m_snapshotCaptureUs = capture;
		result.m_totalUs = elapsed;
		return result;
	}

	[[nodiscard]] std::uint64_t SnapshotCaptureUs() const noexcept { return m_snapshotCaptureUs; }
	[[nodiscard]] std::uint64_t QueueWaitUs() const noexcept { return m_queueWaitUs; }
	[[nodiscard]] std::uint64_t ParserUs() const noexcept { return m_parserUs; }
	[[nodiscard]] std::uint64_t DtoConstructionUs() const noexcept { return m_dtoConstructionUs; }
	[[nodiscard]] std::uint64_t NativeCommitUs() const noexcept { return m_nativeCommitUs; }
	[[nodiscard]] std::uint64_t TotalUs() const noexcept { return m_totalUs; }

	void Record( Phase phase, std::uint64_t elapsed ) noexcept
	{
		if( phase < Phase::Count ) m_projection[static_cast<std::size_t>(phase)] = elapsed;
	}

	[[nodiscard]] std::uint64_t ElapsedUs( Phase phase ) const noexcept
	{
		return phase < Phase::Count ? m_projection[static_cast<std::size_t>(phase)] : 0;
	}

	void ResetNativeBuild() noexcept
	{
		Record(Phase::LineMarks, 0);
		Record(Phase::Tree, 0);
		Record(Phase::Appearance, 0);
		Record(Phase::Expansion, 0);
	}

	// Capture start to selection completion includes delivery delay. Native
	// commit includes the projection phases above; do not sum them again.
	void Commit( std::uint64_t nativeElapsed, std::uint64_t totalElapsed ) noexcept
	{
		m_nativeCommitUs = nativeElapsed;
		m_totalUs = totalElapsed;
	}

private:
	friend class OutlineParserWorker;
	std::uint64_t m_snapshotCaptureUs = 0;
	std::uint64_t m_queueWaitUs = 0;
	std::uint64_t m_parserUs = 0;
	std::uint64_t m_dtoConstructionUs = 0;
	std::array<std::uint64_t, static_cast<std::size_t>(Phase::Count)> m_projection{};
	std::uint64_t m_nativeCommitUs = 0;
	std::uint64_t m_totalUs = 0;
};

//! Logical, value-owned symbol data returned by a background parser.
class OutlineSymbolDto final {
public:
	OutlineSymbolDto( int line, int column, std::wstring name, std::wstring fileName, int info, int depth )
		: m_line(line), m_column(column), m_name(std::move(name)), m_fileName(std::move(fileName))
		, m_info(info), m_depth(depth) {}

	[[nodiscard]] int LogicalLine() const noexcept { return m_line; }
	[[nodiscard]] int LogicalColumn() const noexcept { return m_column; }
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::wstring& FileName() const noexcept { return m_fileName; }
	[[nodiscard]] int Info() const noexcept { return m_info; }
	[[nodiscard]] int Depth() const noexcept { return m_depth; }

private:
	int m_line;
	int m_column;
	std::wstring m_name;
	std::wstring m_fileName;
	int m_info;
	int m_depth;
};

//! Value-owned presentation plan.  Parent indices always refer to an earlier
//! node, so the native tree can be materialized in bounded UI chunks.
class OutlineTreeNodeDto final {
public:
	OutlineTreeNodeDto(
		int symbolIndex,
		int parentNodeIndex,
		int info,
		int depth,
		bool dummy,
		std::wstring label )
		: m_symbolIndex(symbolIndex)
		, m_parentNodeIndex(parentNodeIndex)
		, m_info(info)
		, m_depth(depth)
		, m_dummy(dummy)
		, m_label(std::move(label))
	{
	}

	[[nodiscard]] int SymbolIndex() const noexcept { return m_symbolIndex; }
	[[nodiscard]] int ParentNodeIndex() const noexcept { return m_parentNodeIndex; }
	[[nodiscard]] int Info() const noexcept { return m_info; }
	[[nodiscard]] int Depth() const noexcept { return m_depth; }
	[[nodiscard]] bool IsDummy() const noexcept { return m_dummy; }
	[[nodiscard]] const std::wstring& Label() const noexcept { return m_label; }

private:
	int m_symbolIndex = -1;
	int m_parentNodeIndex = -1;
	int m_info = 0;
	int m_depth = 0;
	bool m_dummy = false;
	std::wstring m_label;
};

//! Only the parser constructs the tree plan. Consumers cannot change a symbol
//! without rebuilding every index into that same vector.
class OutlineParseResult final {
public:
	OutlineParseResult() = default;
	OutlineParseResult( const OutlineDocumentSnapshot& snapshot, int outlineType, int listType,
		std::vector<OutlineSymbolDto> symbols = {} )
		: m_documentVersion(snapshot.metadata.documentVersion)
		, m_outlineType(outlineType)
		, m_listType(listType)
		, m_filePath(snapshot.metadata.filePath)
		, m_symbols(std::move(symbols))
		, m_appendText(snapshot.metadata.appendText) {}

	[[nodiscard]] OutlineDocumentVersion DocumentVersion() const noexcept { return m_documentVersion; }
	[[nodiscard]] int OutlineType() const noexcept { return m_outlineType; }
	[[nodiscard]] int ListType() const noexcept { return m_listType; }
	[[nodiscard]] const std::wstring& FilePath() const noexcept { return m_filePath; }
	[[nodiscard]] const std::vector<OutlineSymbolDto>& Symbols() const noexcept { return m_symbols; }
	[[nodiscard]] const std::map<int, std::wstring>& AppendText() const noexcept { return m_appendText; }
	[[nodiscard]] const std::vector<OutlineTreeNodeDto>& TreeNodes() const noexcept { return m_treeNodes; }
	[[nodiscard]] const OutlinePhaseTimings& Timings() const noexcept { return m_timings; }

private:
	friend class OutlineParserWorker;
	OutlineDocumentVersion m_documentVersion{};
	int m_outlineType = 0;
	int m_listType = 0;
	std::wstring m_filePath;
	std::vector<OutlineSymbolDto> m_symbols;
	std::map<int, std::wstring> m_appendText;
	std::vector<OutlineTreeNodeDto> m_treeNodes;
	OutlinePhaseTimings m_timings{};
};

enum class OutlineWorkerTerminal : std::uint8_t {
	Parsed,
	Cancelled,
	Failed,
	Superseded,
	Closed,
};

//! Reserved before submission. Only the worker can finalize the outcome and
//! only the receiving owner may move the model out of a completed result.
class OutlineWorkerResult final {
public:
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] OutlineWorkerTerminal Terminal() const noexcept { return m_terminal; }
	[[nodiscard]] const OutlineParseResult& Parse() const noexcept { return m_parse; }
	[[nodiscard]] OutlineParseResult TakeParse() && { return std::move(m_parse); }

private:
	friend class OutlineParserWorker;
	std::uint64_t m_generation = 0;
	OutlineWorkerTerminal m_terminal = OutlineWorkerTerminal::Failed;
	OutlineParseResult m_parse;
};

enum class OutlineWorkerRequestStatus : std::uint8_t {
	Started,
	Queued,
	PendingReplaced,
	ActiveDeduplicated,
	PendingDeduplicated,
	InvalidSnapshot,
	GenerationExhausted,
	Closed,
};

//! The status and generation are assigned together while the scheduler mutex
//! is held.  Callers must retain this generation; reconstructing it from a
//! later state snapshot races the worker promotion/completion path.
struct OutlineWorkerSubmitResult final {
	const OutlineWorkerRequestStatus status = OutlineWorkerRequestStatus::Closed;
	const std::uint64_t generation = 0;
};

struct OutlineWorkerCancellationResult final {
	const bool activeCancelled = false;
	const bool pendingDiscarded = false;
};

struct OutlineWorkerStateSnapshot final {
	const bool acceptingNotifications = false;
	const bool closed = false;
	const bool active = false;
	const bool pending = false;
	const std::uint64_t activeGeneration = 0;
	const std::uint64_t pendingGeneration = 0;
	const bool resultPending = false;
	const bool resultMessagePosted = false;
	const OutlineDocumentVersion activeVersion{};
	const OutlineDocumentVersion pendingVersion{};
	const std::uint64_t startedCount = 0;
	const std::uint64_t completedCount = 0;
	const std::uint64_t cancelledCount = 0;
	const std::uint64_t failedCount = 0;
	const std::uint64_t supersededCount = 0;
	const std::uint64_t lastGeneration = 0;
	const OutlineWorkerTerminal lastTerminal = OutlineWorkerTerminal::Closed;
	const OutlinePhaseTimings lastTimings{};
};

//! One-worker/latest-pending scheduler for snapshot-safe built-in Outline parsing.
class OutlineParserWorker final {
public:
	using Snapshot = std::shared_ptr<const OutlineDocumentSnapshot>;
	using CancelToken = std::shared_ptr<std::atomic_bool>;
	using ParseFunction = std::function<OutlineParseResult(
		const OutlineDocumentSnapshot&, int outlineType, int listType, const CancelToken&)>;

	static constexpr UINT kWorkerResultMessage = WM_APP + 0x572;

	OutlineParserWorker();
	explicit OutlineParserWorker( ParseFunction parser );
	~OutlineParserWorker();
	OutlineParserWorker( const OutlineParserWorker& ) = delete;
	OutlineParserWorker& operator=( const OutlineParserWorker& ) = delete;

	//! Gate is armed only while the dialog HWND owns the result message.
	void SetNotificationWindow( cxx::WindowMessage::Handle window, bool accepting ) noexcept;

	[[nodiscard]] OutlineWorkerSubmitResult Submit(
		Snapshot snapshot,
		int outlineType,
		int listType,
		std::uint64_t snapshotCaptureUs );

	//! Cancels queued/running work that cannot produce the current document version.
	//! This is intentionally snapshot-free so an edit can shed stale O(N) work
	//! immediately while the replacement snapshot remains debounced.
	[[nodiscard]] OutlineWorkerCancellationResult CancelObsolete(
		OutlineDocumentVersion currentVersion ) noexcept;

	//! Deterministic test seam for the pre-promotion pending-only window.
	//! Production callers leave this disabled.
	void SetPromotionPausedForTest( bool paused ) noexcept;

	//! Deterministic boundary seam; production callers never seed generations.
	void SetNextGenerationForTest( std::uint64_t nextGeneration ) noexcept;

	//! The message is a wake-up only. No pointers cross the queue. Only the
	//! current notification window may claim the latest result, once.
	[[nodiscard]] std::unique_ptr<OutlineWorkerResult> TakePendingResult(
		cxx::WindowMessage::Handle receiver ) noexcept;

	[[nodiscard]] OutlineWorkerStateSnapshot GetStateSnapshot() const noexcept;

	//! Stop accepting notifications and cancel/wake.  The owner never waits for
	//! parser completion; a non-UI reaper retires the worker thread.
	void Close() noexcept;

	//! Snapshot-only parser entry point used by production and deterministic tests.
	[[nodiscard]] static OutlineParseResult ParseSnapshot(
		const OutlineDocumentSnapshot& snapshot,
		int outlineType,
		int listType,
		const CancelToken& cancelToken );

private:
	class Job final {
		friend class OutlineParserWorker;
		Snapshot snapshot;
		int outlineType = 0;
		int listType = 0;
		std::uint64_t generation = 0;
		std::uint64_t submittedAtUs = 0;
		std::uint64_t snapshotCaptureUs = 0;
		CancelToken cancelToken;
	};

	// Reserve an output slot before committing a generation. WorkerMain is
	// noexcept and must still be able to deliver a parser allocation failure.
	class QueuedJob final {
		friend class OutlineParserWorker;
		Job request;
		std::unique_ptr<OutlineWorkerResult> output;
	};
	class SharedState;

	static void WorkerMain(std::shared_ptr<SharedState> shared, ParseFunction parser) noexcept;

	std::shared_ptr<SharedState> m_shared;
	workbench::RetiringWorker m_worker;
};

} // namespace workbench::outline
