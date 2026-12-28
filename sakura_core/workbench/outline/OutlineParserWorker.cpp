/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"

#include "workbench/outline/OutlineParserWorker.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace workbench::outline {

namespace {

using SteadyClock = std::chrono::steady_clock;

[[nodiscard]] std::uint64_t NowUs() noexcept
{
	return static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(SteadyClock::now().time_since_epoch()).count());
}

[[nodiscard]] bool IsCancelled( const OutlineParserWorker::CancelToken& token ) noexcept
{
	return token != nullptr && token->load(std::memory_order_acquire);
}

[[nodiscard]] OutlineParserWorker::ParseFunction RequireParser(
	OutlineParserWorker::ParseFunction parser )
{
	if( !parser ) throw std::invalid_argument("Outline parser function is required");
	return parser;
}

} // namespace

// A terminal outcome and the one-slot notification it produced must be
// observed under the same lock. PostMessage queues work, it never calls the UI.
class OutlineParserWorker::SharedState final {
	friend class OutlineParserWorker;

	void SetWindowLocked(cxx::WindowMessage::Handle next) noexcept
	{
		if (window == next) return;
		window = next;
		pendingResult.reset();
		messagePosted = false;
	}

	void PublishLocked(std::unique_ptr<OutlineWorkerResult> result) noexcept
	{
		// A failed parse must release the UI's in-flight marker, while a
		// cancelled or closed request is accounted for solely by the worker.
		if (!window || (result->Terminal() != OutlineWorkerTerminal::Parsed
			&& result->Terminal() != OutlineWorkerTerminal::Failed)) return;
		if (pendingResult && pendingResult->Generation() > result->Generation()) return;
		pendingResult = std::move(result);
		if (!messagePosted) {
			messagePosted = ::PostMessageW(window, kWorkerResultMessage, 0, 0) != FALSE;
			if (!messagePosted) pendingResult.reset();
		}
	}

	std::mutex mutex;
	std::condition_variable wake;
	cxx::WindowMessage::Handle window = nullptr;
	std::unique_ptr<OutlineWorkerResult> pendingResult;
	bool messagePosted = false;
	bool closed = false;
	bool promotionPaused = false;
	std::optional<Job> active;
	std::optional<QueuedJob> pending;
	std::uint64_t nextGeneration = 0;
	std::uint64_t startedCount = 0;
	std::uint64_t completedCount = 0;
	std::uint64_t cancelledCount = 0;
	std::uint64_t failedCount = 0;
	std::uint64_t supersededCount = 0;
	std::uint64_t lastGeneration = 0;
	OutlineWorkerTerminal lastTerminal = OutlineWorkerTerminal::Closed;
	OutlinePhaseTimings lastTimings{};
};

OutlineParserWorker::OutlineParserWorker( ParseFunction parser )
	: m_shared(std::make_shared<SharedState>())
{
	if( !m_worker.TryStart(WorkerMain, m_shared, RequireParser(std::move(parser))) ) {
		m_shared->closed = true;
	}
}

OutlineParserWorker::~OutlineParserWorker()
{
	Close();
}

void OutlineParserWorker::SetNotificationWindow(cxx::WindowMessage::Handle window, bool accepting) noexcept
{
	std::lock_guard lock(m_shared->mutex);
	m_shared->SetWindowLocked(!m_shared->closed && accepting ? window : nullptr);
}

OutlineWorkerSubmitResult OutlineParserWorker::Submit(
	Snapshot snapshot,
	int outlineType,
	int listType,
	std::uint64_t snapshotCaptureUs )
{
	if( snapshot == nullptr || !snapshot->IsValid() ) {
		return { OutlineWorkerRequestStatus::InvalidSnapshot, 0 };
	}

	OutlineWorkerRequestStatus status = OutlineWorkerRequestStatus::Closed;
	std::uint64_t generation = 0;
	{
		std::lock_guard lock(m_shared->mutex);
		if( m_shared->closed || !m_shared->window ) return { status, 0 };
		if( m_shared->nextGeneration == (std::numeric_limits<std::uint64_t>::max)() ) {
			return { OutlineWorkerRequestStatus::GenerationExhausted, 0 };
		}

		auto matches = [&]( const Job& job ) noexcept {
			return job.outlineType == outlineType
				&& job.listType == listType
				&& job.snapshot != nullptr
				&& job.snapshot->metadata.documentVersion == snapshot->metadata.documentVersion;
		};
		if( m_shared->active && matches(*m_shared->active) ) {
			return { OutlineWorkerRequestStatus::ActiveDeduplicated, m_shared->active->generation };
		}
		if( m_shared->pending && matches(m_shared->pending->request) ) {
			return { OutlineWorkerRequestStatus::PendingDeduplicated, m_shared->pending->request.generation };
		}

		QueuedJob queued;
		queued.output = std::make_unique<OutlineWorkerResult>();
		auto& job = queued.request;
		job.cancelToken = std::make_shared<std::atomic_bool>(false);
		job.snapshot = std::move(snapshot);
		job.outlineType = outlineType;
		job.listType = listType;
		// Generation zero is reserved for "no request".  The max value is a
		// valid final generation; the next request fails closed above instead of
		// wrapping back to zero and colliding with an old result.
		job.generation = ++m_shared->nextGeneration;
		generation = job.generation;
		job.submittedAtUs = NowUs();
		job.snapshotCaptureUs = snapshotCaptureUs;

		if (m_shared->active) {
			m_shared->active->cancelToken->store(true, std::memory_order_release);
		}
		if (m_shared->pending) {
			// Latest wins, including replacement before the first promotion.
			++m_shared->supersededCount;
			status = OutlineWorkerRequestStatus::PendingReplaced;
		} else {
			status = m_shared->active ? OutlineWorkerRequestStatus::Queued : OutlineWorkerRequestStatus::Started;
		}
		m_shared->pending.emplace(std::move(queued));
	}

	m_shared->wake.notify_one();
	return { status, generation };
}

OutlineWorkerCancellationResult OutlineParserWorker::CancelObsolete(
	OutlineDocumentVersion currentVersion ) noexcept
{
	std::lock_guard lock(m_shared->mutex);
	if( m_shared->closed ) return {};
	bool activeCancelled = false;
	bool pendingDiscarded = false;
	if( m_shared->active && m_shared->active->snapshot != nullptr
		&& m_shared->active->snapshot->metadata.documentVersion != currentVersion ) {
		m_shared->active->cancelToken->store(true, std::memory_order_release);
		activeCancelled = true;
	}
	if( m_shared->pending && m_shared->pending->request.snapshot != nullptr
		&& m_shared->pending->request.snapshot->metadata.documentVersion != currentVersion ) {
		m_shared->lastGeneration = m_shared->pending->request.generation;
		m_shared->lastTerminal = OutlineWorkerTerminal::Superseded;
		++m_shared->supersededCount;
		m_shared->pending.reset();
		pendingDiscarded = true;
	}
	return { activeCancelled, pendingDiscarded };
}

void OutlineParserWorker::SetPromotionPausedForTest( bool paused ) noexcept
{
	{
		std::lock_guard lock(m_shared->mutex);
		m_shared->promotionPaused = paused;
	}
	m_shared->wake.notify_all();
}

void OutlineParserWorker::SetNextGenerationForTest( std::uint64_t nextGeneration ) noexcept
{
	std::lock_guard lock(m_shared->mutex);
	m_shared->nextGeneration = nextGeneration;
}

std::unique_ptr<OutlineWorkerResult> OutlineParserWorker::TakePendingResult(
	cxx::WindowMessage::Handle receiver ) noexcept
{
	std::lock_guard lock(m_shared->mutex);
	if( !receiver || receiver != m_shared->window || !m_shared->messagePosted ) return nullptr;
	m_shared->messagePosted = false;
	return std::move(m_shared->pendingResult);
}

OutlineWorkerStateSnapshot OutlineParserWorker::GetStateSnapshot() const noexcept
{
	std::lock_guard lock(m_shared->mutex);
	const auto* active = m_shared->active ? &*m_shared->active : nullptr;
	const auto* pending = m_shared->pending ? &m_shared->pending->request : nullptr;
	return {
		.acceptingNotifications = m_shared->window != nullptr,
		.closed = m_shared->closed,
		.active = active != nullptr,
		.pending = pending != nullptr,
		.activeGeneration = active ? active->generation : 0,
		.pendingGeneration = pending ? pending->generation : 0,
		.resultPending = m_shared->pendingResult != nullptr,
		.resultMessagePosted = m_shared->messagePosted,
		.activeVersion = active ? active->snapshot->metadata.documentVersion : OutlineDocumentVersion{},
		.pendingVersion = pending ? pending->snapshot->metadata.documentVersion : OutlineDocumentVersion{},
		.startedCount = m_shared->startedCount,
		.completedCount = m_shared->completedCount,
		.cancelledCount = m_shared->cancelledCount,
		.failedCount = m_shared->failedCount,
		.supersededCount = m_shared->supersededCount,
		.lastGeneration = m_shared->lastGeneration,
		.lastTerminal = m_shared->lastTerminal,
		.lastTimings = m_shared->lastTimings,
	};
}

void OutlineParserWorker::Close() noexcept
{
	{
		std::lock_guard lock(m_shared->mutex);
		if (!m_shared->closed) {
			m_shared->closed = true;
			m_shared->SetWindowLocked(nullptr);
			if( m_shared->active ) m_shared->active->cancelToken->store(true, std::memory_order_release);
			m_shared->active.reset();
			m_shared->pending.reset();
		}
	}
	m_shared->wake.notify_all();
	m_worker.Retire();
}

void OutlineParserWorker::WorkerMain(std::shared_ptr<SharedState> shared, ParseFunction parser) noexcept
{
	for (;;) {
		Job job;
		std::unique_ptr<OutlineWorkerResult> result;
		{
			std::unique_lock lock(shared->mutex);
			shared->wake.wait(lock, [&shared] {
				return shared->closed || (shared->pending.has_value() && !shared->promotionPaused);
			});
			if( shared->closed ) return;
			job = std::move(shared->pending->request);
			result = std::move(shared->pending->output);
			shared->pending.reset();
			shared->active.emplace(job);
			++shared->startedCount;
		}

		result->m_generation = job.generation;
		const auto parseBegin = NowUs();
		const bool parsed = platform::foundation::CallbackBoundary::Try([&] {
			result->m_parse = parser(*job.snapshot, job.outlineType, job.listType, job.cancelToken);
		});
		result->m_parse.m_documentVersion = job.snapshot->metadata.documentVersion;
		auto& timings = result->m_parse.m_timings;
		timings.m_snapshotCaptureUs = job.snapshotCaptureUs;
		timings.m_queueWaitUs = parseBegin >= job.submittedAtUs ? parseBegin - job.submittedAtUs : 0;
		// Capture start to DTO-ready. The UI adds projection and selection.
		timings.m_totalUs = timings.m_snapshotCaptureUs + timings.m_queueWaitUs
			+ (parsed ? timings.m_parserUs + timings.m_dtoConstructionUs : 0);

		{
			std::lock_guard lock(shared->mutex);
			// Cancellation and Close win even if they arrive between parsing
			// and the lock that retires this generation.
			shared->active.reset();
			if (shared->closed) result->m_terminal = OutlineWorkerTerminal::Closed;
			else if (IsCancelled(job.cancelToken)) result->m_terminal = OutlineWorkerTerminal::Cancelled;
			else result->m_terminal = parsed ? OutlineWorkerTerminal::Parsed : OutlineWorkerTerminal::Failed;
			switch( result->m_terminal ) {
			case OutlineWorkerTerminal::Parsed:
				++shared->completedCount;
				break;
			case OutlineWorkerTerminal::Cancelled:
			case OutlineWorkerTerminal::Closed:
				++shared->cancelledCount;
				break;
			case OutlineWorkerTerminal::Failed:
				++shared->failedCount;
				break;
			default:
				break;
			}
			shared->lastGeneration = result->m_generation;
			shared->lastTerminal = result->m_terminal;
			shared->lastTimings = timings;
			shared->PublishLocked(std::move(result));
		}
	}
}

} // namespace workbench::outline
