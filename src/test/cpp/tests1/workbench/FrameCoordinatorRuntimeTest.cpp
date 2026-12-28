/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/rendering/FrameCoordinatorRuntime.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace workbench::rendering {
namespace {

using namespace std::chrono_literals;

FrameSurfaceRequest RequestFor(
	const FrameSurfaceId surfaceId,
	const std::uint64_t requestId,
	const std::uint64_t lifetimeEpoch = 1,
	const std::uint64_t layoutEpoch = 1,
	const std::uint64_t deviceEpoch = 1 )
{
	return {
		.surfaceId = surfaceId,
		.surfaceLifetimeEpoch = lifetimeEpoch,
		.requestId = requestId,
		.contentGeneration = requestId,
		.layoutEpoch = layoutEpoch,
		.deviceEpoch = deviceEpoch,
		.workClass = EFrameWorkClass::Visible,
		.visible = true,
	};
}

template<class Value, class Poll>
Value WaitForValue( Poll&& poll )
{
	const auto deadline = std::chrono::steady_clock::now() + 2s;
	for( ;; ) {
		if( auto value = poll() ) return *value;
		if( std::chrono::steady_clock::now() >= deadline ) return {};
		std::this_thread::sleep_for(1ms);
	}
}

FrameWorkTicket TakeCpu( FrameCoordinatorRuntime& runtime )
{
	return WaitForValue<FrameWorkTicket>([&] { return runtime.TakeCpuWork(); });
}

std::shared_ptr<const FrameCommitCohort> TakePublication( FrameCoordinatorRuntime& runtime )
{
	return WaitForValue<std::shared_ptr<const FrameCommitCohort>>([&]()
		-> std::optional<std::shared_ptr<const FrameCommitCohort>> {
		auto value = runtime.TakePublication();
		if( value ) return value;
		return std::nullopt;
	});
}

TEST(FrameCoordinatorRuntime, PublishesThroughPullMailboxesWithoutOwnerCallbacks)
{
	FrameCoordinatorRuntime runtime;
	ASSERT_TRUE(runtime.RegisterSurface(10, 1).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(10, 1)).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(10, 2)).Accepted());

	const auto ticket = TakeCpu(runtime);
	ASSERT_TRUE(ticket.IsValid());
	EXPECT_EQ(2u, ticket.requestId);
	ASSERT_TRUE(runtime.SubmitCpuCompletion(ticket).Accepted());
	const auto publication = TakePublication(runtime);
	ASSERT_TRUE(publication);
	ASSERT_EQ(1u, publication->Publications().size());
	EXPECT_EQ(2u, publication->Publications().front().ticket.requestId);
	EXPECT_GE(runtime.Telemetry().publishedSurfaces, 1u);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
}

TEST(FrameCoordinatorRuntime, SlowConsumerCannotBlockOwnerOrUnboundCpuMailbox)
{
	const FrameCoordinatorRuntimeOptions options{
		.maxControlQueueDepth = 4,
		.maxCpuWorkQueueDepth = 1,
	};
	FrameCoordinatorRuntime runtime(options);
	ASSERT_TRUE(runtime.RegisterSurface(20, 1).Accepted());
	ASSERT_TRUE(runtime.RegisterSurface(21, 1).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(20, 1)).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(21, 1)).Accepted());

	const auto first = TakeCpu(runtime);
	ASSERT_TRUE(first.IsValid());
	EXPECT_LE(runtime.Snapshot().cpuWorkQueueDepth, 1u);
	const auto started = std::chrono::steady_clock::now();
	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_LT(std::chrono::steady_clock::now() - started, 250ms);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Closed,
		runtime.Request(RequestFor(20, 2)).status);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	const auto stopped = runtime.Snapshot();
	EXPECT_EQ(EFrameCoordinatorRuntimeState::Stopped, stopped.state);
	EXPECT_FALSE(stopped.ownerThreadRunning);
	EXPECT_EQ(0u, stopped.controlQueueDepth);
	EXPECT_EQ(0u, stopped.cpuWorkQueueDepth);
	EXPECT_FALSE(stopped.publicationPending);
	EXPECT_FALSE(stopped.tickPending);
	for (const FrameSurfaceId surfaceId : { 20u, 21u }) {
		const auto surface = runtime.SurfaceSnapshot(surfaceId);
		ASSERT_TRUE(surface.has_value());
		EXPECT_EQ(EFrameSurfacePhase::Closed, surface->phase);
		EXPECT_EQ(0u, surface->pendingDepth);
		EXPECT_EQ(0u, surface->activeRequestId);
		EXPECT_FALSE(surface->closeRequested);
	}
}

TEST(FrameCoordinatorRuntime, CloseDiscardsPendingPublicationAndClosesSurface)
{
	FrameCoordinatorRuntime runtime;
	ASSERT_TRUE(runtime.RegisterSurface(22, 1).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(22, 1)).Accepted());
	const auto ticket = TakeCpu(runtime);
	ASSERT_TRUE(ticket.IsValid());
	ASSERT_TRUE(runtime.SubmitCpuCompletion(ticket).Accepted());
	const auto deadline = std::chrono::steady_clock::now() + 2s;
	while (!runtime.Snapshot().publicationPending
		&& std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
	ASSERT_TRUE(runtime.Snapshot().publicationPending);

	ASSERT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	EXPECT_FALSE(runtime.Snapshot().publicationPending);
	EXPECT_EQ(nullptr, runtime.TakePublication());
	ASSERT_TRUE(runtime.SurfaceSnapshot(22).has_value());
	EXPECT_EQ(EFrameSurfacePhase::Closed, runtime.SurfaceSnapshot(22)->phase);
}

TEST(FrameCoordinatorRuntime, PublicationMailboxIsLatestOnlyAndBounded)
{
	FrameCoordinatorRuntime runtime;
	ASSERT_TRUE(runtime.RegisterSurface(30, 1).Accepted());
	for( std::uint64_t requestId = 1; requestId <= 2; ++requestId ) {
		ASSERT_TRUE(runtime.Request(RequestFor(30, requestId)).Accepted());
		const auto ticket = TakeCpu(runtime);
		ASSERT_TRUE(ticket.IsValid());
		ASSERT_TRUE(runtime.SubmitCpuCompletion(ticket).Accepted());
		const auto deadline = std::chrono::steady_clock::now() + 2s;
		while( (!runtime.Snapshot().publicationPending
			|| (requestId == 2 && runtime.Snapshot().replacedPublications == 0))
			&& std::chrono::steady_clock::now() < deadline ) std::this_thread::sleep_for(1ms);
	}
	const auto publication = TakePublication(runtime);
	ASSERT_TRUE(publication);
	ASSERT_EQ(1u, publication->Publications().size());
	EXPECT_EQ(2u, publication->Publications().front().ticket.requestId);
	EXPECT_GE(runtime.Snapshot().replacedPublications, 1u);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
}

TEST(FrameCoordinatorRuntime, DeviceResetFencesOldRequestsBeforeRepublish)
{
	FrameCoordinatorRuntime runtime;
	ASSERT_TRUE(runtime.RegisterSurface(40, 1).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(40, 1, 1, 1, 1)).Accepted());
	const auto oldTicket = TakeCpu(runtime);
	ASSERT_TRUE(oldTicket.IsValid());
	ASSERT_TRUE(runtime.ResetDevice(2).Accepted());
	EXPECT_TRUE(runtime.SubmitCpuCompletion(oldTicket).Accepted());
	ASSERT_TRUE(runtime.Request(RequestFor(40, 2, 1, 1, 2)).Accepted());
	const auto currentTicket = TakeCpu(runtime);
	ASSERT_TRUE(currentTicket.IsValid());
	EXPECT_EQ(2u, currentTicket.deviceEpoch);
	ASSERT_TRUE(runtime.SubmitCpuCompletion(currentTicket).Accepted());
	const auto publication = TakePublication(runtime);
	ASSERT_TRUE(publication);
	EXPECT_EQ(2u, publication->Publications().front().ticket.deviceEpoch);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
}

TEST(FrameCoordinatorRuntime, WaitRequiresCloseAndTickIsCoalesced)
{
	FrameCoordinatorRuntime runtime;
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Busy, runtime.Wait().status);
	EXPECT_TRUE(runtime.Tick().Accepted());
	const auto second = runtime.Tick();
	EXPECT_TRUE(second.status == EFrameCoordinatorRuntimeStatus::Replaced || second.Accepted());
	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	EXPECT_EQ(EFrameCoordinatorRuntimeState::Stopped, runtime.Snapshot().state);
	EXPECT_FALSE(runtime.Snapshot().ownerThreadRunning);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Closed, runtime.BeginClose().status);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	EXPECT_EQ(EFrameCoordinatorRuntimeState::Stopped, runtime.Snapshot().state);
}

TEST(FrameCoordinatorRuntime, TracksUiOwnedGdiFallbackOnTheOwnerThread)
{
	const FrameCoordinatorRuntimeOptions options{
		.presentationOwner = { .forceSoftware = true },
	};
	FrameCoordinatorRuntime runtime(options);
	FramePresentationSurfaceSpec spec{
		.surfaceId = 50,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 1,
		.layoutEpoch = 1,
		.width = 320,
		.height = 480,
		.visible = true,
	};
	ASSERT_TRUE(runtime.RegisterPresentedSurface(spec).Accepted());
	ASSERT_TRUE(runtime.RecordGdiFallback(FrameGdiSurfaceCommit{
		.surfaceId = 50,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 1,
		.layoutEpoch = 2,
		.requestId = 1,
		.width = 640,
		.height = 480,
		.visible = true,
	}).Accepted());

	const auto snapshot = WaitForValue<FramePresentationSurfaceSnapshot>([&]()
		-> std::optional<FramePresentationSurfaceSnapshot> {
		auto value = runtime.PresentationSurfaceSnapshot(50);
		if (value && value->state == EFramePresentationSurfaceState::GdiFallback) return value;
		return std::nullopt;
	});
	EXPECT_EQ(EFramePresentationSurfaceState::GdiFallback, snapshot.state);
	EXPECT_EQ(640u, snapshot.width);
	EXPECT_EQ(480u, snapshot.height);
	EXPECT_EQ(2u, snapshot.layoutEpoch);
	EXPECT_EQ(1u, snapshot.lastPresentedRequestId);
	EXPECT_TRUE(snapshot.hasLastGoodContent);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	const auto closed = runtime.PresentationSurfaceSnapshot(50);
	ASSERT_TRUE(closed.has_value());
	EXPECT_EQ(EFramePresentationSurfaceState::Closed, closed->state);
	EXPECT_EQ(EFramePresentationOwnerState::Closed,
		runtime.Snapshot().presentationState);
}

TEST(FrameCoordinatorRuntime, NativeSurfacePayloadMailboxIsBoundedLatestWins)
{
	const FrameCoordinatorRuntimeOptions options{
		.maxControlQueueDepth = 2,
		.presentationOwner = { .allowHardware = false, .allowWarp = false, .forceSoftware = true },
	};
	FrameCoordinatorRuntime runtime(options);

	ASSERT_TRUE(runtime.RegisterPresentedSurface(FrameNativeSurfaceRegistration{
		.presentation = FramePresentationSurfaceSpec{
			.surfaceId = 501,
			.surfaceLifetimeEpoch = 1,
			.deviceEpoch = 2,
			.layoutEpoch = 1,
			.width = 2,
			.height = 2,
			.visible = true,
		},
	}).Accepted());

	const auto makeFrame = [](const std::uint64_t requestId) {
		return FrameNativeSurfaceFrame{
			.surfaceId = 501,
			.surfaceLifetimeEpoch = 1,
			.deviceEpoch = 2,
			.displayEpoch = 1,
			.layoutEpoch = 1,
			.requestId = requestId,
			.width = 2,
			.height = 2,
			.pitch = 8,
			.pixels = std::make_shared<const std::vector<std::uint8_t>>(
				std::vector<std::uint8_t>(16, static_cast<std::uint8_t>(requestId))),
		};
	};
	EXPECT_TRUE(runtime.SubmitNativeSurfaceFrame(makeFrame(1)).Accepted());
	const auto secondSubmission = runtime.SubmitNativeSurfaceFrame(makeFrame(2));
	ASSERT_TRUE(secondSubmission.Accepted());
	// The owner is concurrent with the producer. If it has not dequeued frame 1,
	// frame 2 replaces that pending payload; otherwise both accepted frames are
	// presented. Both schedules preserve the bounded latest-wins contract.
	const std::uint64_t expectedPresentAttempts =
		secondSubmission.status == EFrameCoordinatorRuntimeStatus::Replaced ? 1u : 2u;

	const auto presentation = WaitForValue<FramePresentationSurfaceSnapshot>([&]()
		-> std::optional<FramePresentationSurfaceSnapshot> {
		const auto value = runtime.PresentationSurfaceSnapshot(501);
		if (value && runtime.PresentationTelemetry().PresentNotReadySkips() >= expectedPresentAttempts) {
			return value;
		}
		return std::nullopt;
	});
	EXPECT_EQ(EFramePresentationSurfaceState::SoftwareOnly, presentation.state);
	EXPECT_EQ(0u, runtime.PresentationTelemetry().NativeSurfaceUploadCalls());
	EXPECT_EQ(expectedPresentAttempts, runtime.RuntimeTelemetry().nativePresentAttempts);

	ASSERT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
}

TEST(FrameCoordinatorRuntime, FailedRegistrationFinalizesEveryLifetime)
{
	const FrameCoordinatorRuntimeOptions options{
		.presentationOwner = { .forceSoftware = true, .maximumSurfaceCount = 1 },
	};
	FrameCoordinatorRuntime runtime(options);

	// The producer admits both registrations. The second fails at the
	// native registry on the owner thread, after the model accepted it.
	for (FrameSurfaceId id : { 701u, 702u }) {
		EXPECT_TRUE(runtime.RegisterPresentedSurface(FramePresentationSurfaceSpec{
			.surfaceId = id, .surfaceLifetimeEpoch = 1, .deviceEpoch = 2, .layoutEpoch = 1,
			.width = 2, .height = 2, .visible = true,
		}).Accepted());
	}
	EXPECT_TRUE(runtime.RegisterSurface(703, 1).Accepted());
	const auto last = WaitForValue<FrameSurfaceSnapshot>([&] { return runtime.SurfaceSnapshot(703); });
	EXPECT_EQ(703u, last.surfaceId);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	const auto failed = runtime.Wait();
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Failed, failed.status);
	EXPECT_EQ(EFrameCoordinatorRuntimeState::Failed, failed.state);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Failed, runtime.Wait().status);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Closed, runtime.BeginClose().status);
	const auto snapshot = runtime.Snapshot();
	EXPECT_FALSE(snapshot.ownerThreadRunning);
	EXPECT_FALSE(snapshot.publicationPending);
	EXPECT_FALSE(snapshot.tickPending);
	EXPECT_EQ(0u, snapshot.controlQueueDepth);
	EXPECT_EQ(0u, snapshot.cpuWorkQueueDepth);
	EXPECT_EQ(EFramePresentationOwnerState::Closed, snapshot.presentationState);
	for (FrameSurfaceId id : { 701u, 702u, 703u }) {
		const auto closed = runtime.SurfaceSnapshot(id);
		ASSERT_TRUE(closed);
		EXPECT_EQ(EFrameSurfacePhase::Closed, closed->phase);
	}
	const auto native = runtime.PresentationSurfaceSnapshot(701);
	ASSERT_TRUE(native);
	EXPECT_EQ(EFramePresentationSurfaceState::Closed, native->state);
}

TEST(FrameCoordinatorRuntime, ReleasesQueuedFramesOutsideTheLockAndRejectsOwnerWait)
{
	const FrameCoordinatorRuntimeOptions options{
		.maxControlQueueDepth = 2,
		.presentationOwner = { .forceSoftware = true },
	};
	FrameCoordinatorRuntime runtime(options);

	// A final shared_ptr release can enter the runtime again. Keep the owner
	// at a known, bounded point while the producer exercises the pending queue.
	const auto frame = [](FrameSurfaceId id, std::uint64_t request, auto release) {
		const auto storage = std::make_shared<const FrameNativeSurfaceFrame>(FrameNativeSurfaceFrame{
			.surfaceId = id, .surfaceLifetimeEpoch = 1, .deviceEpoch = 2, .displayEpoch = 1,
			.layoutEpoch = 1, .requestId = request, .width = 2, .height = 2, .pitch = 8,
			.pixels = std::make_shared<const std::vector<std::uint8_t>>(16, 0),
		});
		return std::shared_ptr<const FrameNativeSurfaceFrame>(storage.get(),
			[storage, release](const FrameNativeSurfaceFrame*) { release(); });
	};
	std::promise<void> entered;
	auto started = entered.get_future();
	std::promise<void> resume;
	auto gate = resume.get_future();
	std::atomic<EFrameCoordinatorRuntimeStatus> ownerWait = EFrameCoordinatorRuntimeStatus::NotStarted;
	EXPECT_TRUE(runtime.SubmitNativeSurfaceFrame(frame(800, 1, [&] {
		entered.set_value();
		(void)gate.wait_for(5s);
		ownerWait.store(runtime.Wait().status);
	})).Accepted());
	EXPECT_EQ(std::future_status::ready, started.wait_for(2s));

	std::atomic<unsigned> released = 0;
	const auto observedRelease = [&] {
		(void)runtime.Snapshot();
		++released;
	};
	EXPECT_TRUE(runtime.SubmitNativeSurfaceFrame(frame(801, 1, observedRelease)).Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Replaced,
		runtime.SubmitNativeSurfaceFrame(frame(801, 2, observedRelease)).status);
	EXPECT_EQ(1u, released.load());
	EXPECT_TRUE(runtime.SubmitNativeSurfaceFrame(frame(802, 1, observedRelease)).Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::QueueFull, runtime.RegisterSurface(803, 1).status);
	EXPECT_TRUE(runtime.CloseSurface(801, 1).Accepted());
	EXPECT_EQ(2u, released.load());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Closed, runtime.Request(RequestFor(801, 3)).status);
	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(3u, released.load());
	resume.set_value();
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::SelfWait, ownerWait.load());
	EXPECT_EQ(0u, runtime.Snapshot().controlQueueDepth);
}

TEST(FrameCoordinatorRuntime, RecoversInjectedDeviceLossOnOwnerThreadAndReprojectsSurfaces)
{
	const FrameCoordinatorRuntimeOptions options{
		.presentationOwner = { .allowHardware = false, .allowWarp = true, .allowHardwareReprobe = false },
	};
	FrameCoordinatorRuntime runtime(options);

	const auto initialDeviceEpoch = WaitForValue<std::uint64_t>([&]()
		-> std::optional<std::uint64_t> {
		const auto snapshot = runtime.Snapshot();
		if (snapshot.state == EFrameCoordinatorRuntimeState::Running
			&& snapshot.presentationState == EFramePresentationOwnerState::WarpReady
			&& snapshot.presentationDeviceEpoch != 0) {
			return snapshot.presentationDeviceEpoch;
		}
		return std::nullopt;
	});
	ASSERT_NE(0u, initialDeviceEpoch);

	ASSERT_TRUE(runtime.RegisterPresentedSurface({
		.surfaceId = 60,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = initialDeviceEpoch,
		.layoutEpoch = 1,
		.width = 800,
		.height = 600,
		.visible = true,
	}).Accepted());
	ASSERT_TRUE(runtime.RecordGdiFallback({
		.surfaceId = 60,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = initialDeviceEpoch,
		.layoutEpoch = 2,
		.requestId = 1,
		.width = 800,
		.height = 600,
		.visible = true,
	}).Accepted());
	(void)WaitForValue<FramePresentationSurfaceSnapshot>([&]()
		-> std::optional<FramePresentationSurfaceSnapshot> {
		auto value = runtime.PresentationSurfaceSnapshot(60);
		if (value && value->state == EFramePresentationSurfaceState::GdiFallback) {
			return value;
		}
		return std::nullopt;
	});

	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Invalid,
		runtime.InjectPresentationFailure(
			static_cast<EFrameDeviceFailureBoundary>(255), -1).status);
	ASSERT_TRUE(runtime.InjectPresentationFailure(
		EFrameDeviceFailureBoundary::Present,
		static_cast<long>(DXGI_ERROR_DEVICE_REMOVED)).Accepted());

	const auto recoveredDeviceEpoch = WaitForValue<std::uint64_t>([&]()
		-> std::optional<std::uint64_t> {
		const auto snapshot = runtime.Snapshot();
		if (snapshot.processedDeviceFailures == 1
			&& snapshot.presentationDeviceEpoch > initialDeviceEpoch) {
			return snapshot.presentationDeviceEpoch;
		}
		return std::nullopt;
	});
	ASSERT_GT(recoveredDeviceEpoch, initialDeviceEpoch);
	const auto surface = runtime.PresentationSurfaceSnapshot(60);
	ASSERT_TRUE(surface.has_value());
	EXPECT_EQ(recoveredDeviceEpoch, surface->deviceEpoch);
	EXPECT_EQ(EFramePresentationSurfaceState::GdiFallback, surface->state);
	EXPECT_EQ(1u, surface->lastPresentedRequestId);
	EXPECT_TRUE(surface->hasLastGoodContent);
	EXPECT_GE(runtime.PresentationTelemetry().DeviceLossRecoveries(), 2u);
	EXPECT_GE(runtime.PresentationDeviceTelemetry().lossDetections, 2u);
	EXPECT_EQ(1u, runtime.Telemetry().deviceResets);

	EXPECT_TRUE(runtime.BeginClose().Accepted());
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, runtime.Wait().status);
}

} // namespace
} // namespace workbench::rendering
