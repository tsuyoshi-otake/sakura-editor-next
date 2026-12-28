/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <unordered_map>
#include <vector>

namespace workbench::rendering {

using FrameSurfaceId = std::uint64_t;

//! Compact observation of the occupied surface slots. Capture owns the
//! count, never exposes empty slots, and never allocates. A sample keeps
//! its original identity even if the owner changes or closes that surface.
template<typename Sample, std::size_t Capacity>
class FrameSurfaceSamples final {
public:
	FrameSurfaceSamples() noexcept = default;

	template<typename Slot, typename Observe>
	FrameSurfaceSamples(const std::array<Slot, Capacity>& slots, Observe observe) noexcept
	{
		for (const auto& slot : slots) {
			static_assert(noexcept(observe(slot)));
			if (auto sample = observe(slot)) {
				m_samples[m_size++].emplace(*sample);
			}
		}
	}

	[[nodiscard]] std::size_t size() const noexcept { return m_size; }
	[[nodiscard]] const Sample* At(std::size_t index) const & noexcept
	{
		return index < m_size ? &*m_samples[index] : nullptr;
	}
	[[nodiscard]] const Sample* At(std::size_t) const && = delete;

private:
	std::array<std::optional<Sample>, Capacity> m_samples;
	std::size_t m_size = 0;
};

enum class EFrameWorkClass : std::uint8_t {
	Background,
	Visible,
	Interactive,
};

enum class EFrameSurfacePhase : std::uint8_t {
	Idle,
	Requested,
	CpuRunning,
	CpuReady,
	GpuQueued,
	GpuUpdating,
	Publishable,
	Closing,
	Withdrawn,
	Closed,
};

enum class EFrameOperationStatus : std::uint8_t {
	Succeeded,
	Replaced,
	Superseded,
	Stale,
	Exhausted,
	Invalid,
	UnknownSurface,
	Busy,
	Closed,
};

struct FrameSurfaceRequest {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t requestId = 0;
	const std::uint64_t contentGeneration = 0;
	const std::uint64_t layoutEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const EFrameWorkClass workClass = EFrameWorkClass::Background;
	const bool visible = false;

	[[nodiscard]] bool IsValid() const noexcept;
};

struct FrameWorkTicket {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t requestId = 0;
	const std::uint64_t contentGeneration = 0;
	const std::uint64_t layoutEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const EFrameWorkClass workClass = EFrameWorkClass::Background;
	const bool visible = false;

	[[nodiscard]] bool IsValid() const noexcept;
	//! A completion may consume only the exact scheduled work, including
	//! the visibility and priority captured when the owner admitted it.
	[[nodiscard]] bool MatchesWork(const FrameWorkTicket& completion) const noexcept;
};

struct FrameOperationResult {
	const EFrameOperationStatus status = EFrameOperationStatus::Invalid;
	const EFrameSurfacePhase phase = EFrameSurfacePhase::Closed;

	[[nodiscard]] bool Accepted() const noexcept
	{
		return status == EFrameOperationStatus::Succeeded
			|| status == EFrameOperationStatus::Replaced;
	}
};

struct FramePublication {
	const FrameWorkTicket ticket{};
};

struct FrameLateSurface {
	const FrameSurfaceId surfaceId = 0;
	const bool hasLastGoodContent = false;
};

//! One commit owns both lists. Moving it to the publication mailbox
//! transfers their buffers, while consumers only borrow immutable views.
class FrameCommitCohort final {
public:
	FrameCommitCohort(std::uint64_t frame, std::uint64_t layout, std::uint64_t device,
		std::vector<FramePublication> ready, std::vector<FrameLateSurface> late) noexcept
		: windowFrameId(frame), layoutEpoch(layout), deviceEpoch(device),
		  m_publications(std::move(ready)), m_lateSurfaces(std::move(late)) {}

	const std::uint64_t windowFrameId;
	const std::uint64_t layoutEpoch;
	const std::uint64_t deviceEpoch;

	[[nodiscard]] std::span<const FramePublication> Publications() const & noexcept { return m_publications; }
	[[nodiscard]] std::span<const FrameLateSurface> LateSurfaces() const & noexcept { return m_lateSurfaces; }
	[[nodiscard]] std::span<const FramePublication> Publications() const && = delete;
	[[nodiscard]] std::span<const FrameLateSurface> LateSurfaces() const && = delete;

private:
	std::vector<FramePublication> m_publications;
	std::vector<FrameLateSurface> m_lateSurfaces;
};

struct FrameSurfaceSnapshot {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const EFrameSurfacePhase phase = EFrameSurfacePhase::Closed;
	const std::size_t pendingDepth = 0;
	const std::uint64_t activeRequestId = 0;
	const std::uint64_t newestRequestId = 0;
	const std::uint64_t publishedRequestId = 0;
	const std::uint32_t aging = 0;
	const bool hasLastGoodContent = false;
	const bool closeRequested = false;
};

struct FrameCoordinatorTelemetry {
	const std::uint64_t acceptedRequests = 0;
	const std::uint64_t replacedRequests = 0;
	const std::uint64_t staleRequests = 0;
	const std::uint64_t scheduledCpuWork = 0;
	const std::uint64_t supersededWork = 0;
	const std::uint64_t assembledFrames = 0;
	const std::uint64_t publishedSurfaces = 0;
	const std::uint64_t lateSurfaceObservations = 0;
	const std::uint64_t deviceResets = 0;
};

//! Pure single-writer scheduling model for one top-level window.
//!
//! This type owns no thread, HWND, worker, or GPU object.  The presentation
//! owner calls it to enforce latest-only mailboxes, epoch fencing, bounded
//! scheduling, and commit cohorts that never wait for every dirty surface.
class FrameCoordinatorModel final {
public:
	explicit FrameCoordinatorModel( std::uint64_t deviceEpoch = 1 ) noexcept;

	[[nodiscard]] FrameOperationResult RegisterSurface(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch );
	[[nodiscard]] FrameOperationResult CloseSurface(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch );
	//! Forces a registered lifetime to its terminal state during owner shutdown.
	//! The presentation owner may call this only after fencing external work and
	//! discarding publications; normal surface removal must use CloseSurface().
	[[nodiscard]] FrameOperationResult FinalizeCloseSurface(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch ) noexcept;

	[[nodiscard]] FrameOperationResult Request( const FrameSurfaceRequest& request );
	[[nodiscard]] std::optional<FrameWorkTicket> TakeNextCpuWork();
	[[nodiscard]] FrameOperationResult CancelCpu( const FrameWorkTicket& ticket );
	[[nodiscard]] FrameOperationResult CompleteCpu( const FrameWorkTicket& ticket );
	[[nodiscard]] FrameOperationResult QueueGpu( const FrameWorkTicket& ticket );
	[[nodiscard]] FrameOperationResult BeginGpu( const FrameWorkTicket& ticket );
	[[nodiscard]] FrameOperationResult CompleteGpu( const FrameWorkTicket& ticket );
	[[nodiscard]] FrameOperationResult RetireWithdrawn( const FrameWorkTicket& ticket );

	[[nodiscard]] FrameCommitCohort AssembleCommit(
		std::uint64_t windowFrameId, std::uint64_t layoutEpoch,
		std::size_t maximumPublications );
	[[nodiscard]] FrameOperationResult CompleteCommit( const FrameCommitCohort& cohort );

	[[nodiscard]] FrameOperationResult ResetDevice( std::uint64_t newDeviceEpoch );

	[[nodiscard]] std::optional<FrameSurfaceSnapshot> SurfaceSnapshot(
		FrameSurfaceId surfaceId ) const;
	[[nodiscard]] FrameCoordinatorTelemetry Telemetry() const noexcept;
	[[nodiscard]] std::uint64_t DeviceEpoch() const noexcept { return m_deviceEpoch; }

private:
	class SurfaceSlot final {
		friend class FrameCoordinatorModel;

		void Open(std::uint64_t epoch) noexcept;
		void DiscardWork(EFrameSurfacePhase terminal) noexcept;
		void FinishActive() noexcept;
		void StartCpu() noexcept;
		std::uint64_t lifetimeEpoch = 0;
		EFrameSurfacePhase phase = EFrameSurfacePhase::Closed;
		std::optional<FrameSurfaceRequest> pending;
		std::optional<FrameWorkTicket> active;
		std::uint64_t newestRequestId = 0;
		std::uint64_t publishedRequestId = 0;
		std::uint32_t aging = 0;
		bool hasLastGoodContent = false;
		bool closeRequested = false;
	};

	[[nodiscard]] FrameOperationResult Transition(
		const FrameWorkTicket& ticket, EFrameSurfacePhase expected,
		EFrameSurfacePhase next );
	[[nodiscard]] static FrameWorkTicket MakeTicket( const FrameSurfaceRequest& request ) noexcept;
	[[nodiscard]] static bool IsWorkOutstanding( const SurfaceSlot& slot ) noexcept;

	std::uint64_t m_deviceEpoch = 1;
	std::uint64_t m_lastCompletedFrameId = 0;
	std::unordered_map<FrameSurfaceId, SurfaceSlot> m_surfaces;
	std::uint64_t m_acceptedRequests = 0;
	std::uint64_t m_replacedRequests = 0;
	std::uint64_t m_staleRequests = 0;
	std::uint64_t m_scheduledCpuWork = 0;
	std::uint64_t m_supersededWork = 0;
	std::uint64_t m_assembledFrames = 0;
	std::uint64_t m_publishedSurfaces = 0;
	std::uint64_t m_lateSurfaceObservations = 0;
	std::uint64_t m_deviceResets = 0;
};

} // namespace workbench::rendering
