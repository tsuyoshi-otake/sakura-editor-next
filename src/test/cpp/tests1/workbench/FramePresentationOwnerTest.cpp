/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/rendering/FramePresentationOwner.h"
#include "cxx/ResourceHolder.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace workbench::rendering {
namespace {

TEST(FramePresentationOwner, DirtyDestinationRequiresTheDeclaredSourceLayout)
{
	const auto frame = [](bool compact, std::uint32_t pitch, std::size_t bytes) {
		return FrameNativeSurfaceFrame{
			.surfaceId = 1, .surfaceLifetimeEpoch = 1, .deviceEpoch = 1, .displayEpoch = 1,
			.layoutEpoch = 1, .requestId = 1, .width = 4, .height = 3, .pitch = pitch,
			.dirtyRect = RECT{ 1, 1, 3, 3 }, .compactDirtyPayload = compact,
			.pixels = std::make_shared<const std::vector<std::uint8_t>>(bytes),
		};
	};
	const auto full = frame(false, 16, 48);
	EXPECT_TRUE(full.IsValid());
	EXPECT_EQ(48u, full.PayloadBytes());
	EXPECT_FALSE(frame(false, 16, 47).IsValid());
	EXPECT_FALSE(frame(false, 8, 48).IsValid());

	const auto compact = frame(true, 8, 16);
	EXPECT_TRUE(compact.IsValid());
	EXPECT_EQ(16u, compact.PayloadBytes());
	EXPECT_FALSE(frame(true, 8, 15).IsValid());
	EXPECT_FALSE(frame(true, 4, 16).IsValid());
}

TEST(FramePresentationOwner, ForcedSoftwarePublishesBoundedImmutableFrame)
{
	const FramePresentationOwnerOptions options{
		.allowHardware = false,
		.allowWarp = false,
		.forceSoftware = true,
		.maximumSoftwareBytes = 64,
	};
	FramePresentationOwner owner(options);

	ASSERT_TRUE(owner.Initialize().Accepted());
	EXPECT_EQ(EFramePresentationOwnerState::SoftwareOnly, owner.State());
	EXPECT_EQ(EFrameDeviceState::SoftwareOnly, owner.DeviceState());
	EXPECT_FALSE(owner.SubmissionAllowed());
	EXPECT_EQ(2u, owner.DeviceEpoch());
	EXPECT_FALSE(owner.HasD2DResources());
	EXPECT_EQ(EFramePresentationOwnerStatus::Invalid,
		owner.Resize(kFrameMaximumNativeSurfaceDimension + 1u, 2).status);
	EXPECT_EQ(E_INVALIDARG, owner.LastHresult());
	EXPECT_EQ(0u, owner.Telemetry().ResizeCalls());
	ASSERT_TRUE(owner.Resize(2, 2).Accepted());
	EXPECT_EQ(S_OK, owner.LastHresult());
	EXPECT_EQ(1u, owner.Telemetry().ResizeCalls());

	const std::array<std::uint8_t, 16> pixels{
		0, 1, 2, 3, 4, 5, 6, 7,
		8, 9, 10, 11, 12, 13, 14, 15,
	};
	const auto publish = owner.PublishSoftwareFrame(2, 2, 8, pixels);
	EXPECT_EQ(EFramePresentationOwnerStatus::Succeeded, publish.status);
	const auto publication = owner.TakeSoftwarePublication();
	ASSERT_TRUE(publication);
	EXPECT_EQ(2u, publication->width);
	EXPECT_EQ(2u, publication->height);
	EXPECT_EQ(8u, publication->pitch);
	EXPECT_EQ(16u, publication->pixels.size());
	const auto retained = owner.LastSoftwarePublication();
	ASSERT_EQ(publication, retained);
	EXPECT_EQ(pixels.size(), retained->pixels.size());

	const std::array<std::uint8_t, 4> replacement{ 91, 92, 93, 94 };
	ASSERT_TRUE(owner.PublishSoftwareFrame(1, 1, 4, replacement).Accepted());
	EXPECT_EQ(EFramePresentationOwnerStatus::Invalid,
		owner.PublishSoftwareFrame(0, 2, 8, pixels).status);
	EXPECT_EQ(EFramePresentationOwnerStatus::Invalid,
		owner.PublishSoftwareFrame(2, 2, 8, std::span<const std::uint8_t>{pixels.data(), 8}).status);
	EXPECT_EQ(EFramePresentationOwnerStatus::Invalid,
		owner.PublishSoftwareFrame(1, 2, (std::numeric_limits<std::uint32_t>::max)() / 2 + 1,
			pixels).status);
	EXPECT_EQ(2u, owner.Telemetry().SoftwarePublications());
	const auto latest = owner.TakeSoftwarePublication();
	ASSERT_TRUE(latest);
	EXPECT_FALSE(owner.TakeSoftwarePublication());
	EXPECT_EQ(owner.LastSoftwarePublication(), latest);
	EXPECT_NE(retained, latest);
	EXPECT_EQ(publication, retained);
	EXPECT_EQ((std::vector<std::uint8_t>(replacement.begin(), replacement.end())), latest->pixels);
	EXPECT_EQ((std::vector<std::uint8_t>(pixels.begin(), pixels.end())), publication->pixels);
	EXPECT_EQ(EFramePresentationOwnerStatus::NotReady, owner.Present().status);
	EXPECT_EQ(EFramePresentationOwnerStatus::NotReady, owner.CommitComposition().status);

	EXPECT_TRUE(owner.Close().Accepted());
	EXPECT_EQ(EFramePresentationOwnerState::Closed, owner.State());
	EXPECT_EQ(EFramePresentationOwnerStatus::Closed, owner.Close().status);
}

TEST(FramePresentationOwner, HardwareAndWarpFaultsReachSoftwareTerminal)
{
	const FramePresentationOwnerOptions options{
		.failHardwareCreation = true,
		.failWarpCreation = true,
	};
	FramePresentationOwner owner(options);

	const auto initialized = owner.Initialize();
	ASSERT_TRUE(initialized.Accepted());
	EXPECT_EQ(EFramePresentationOwnerState::SoftwareOnly, owner.State());
	EXPECT_EQ(EFrameDeviceState::SoftwareOnly, owner.DeviceState());
	EXPECT_FALSE(owner.SubmissionAllowed());
	EXPECT_GE(owner.Telemetry().HardwareCreationFailures(), 2u);
	EXPECT_GE(owner.Telemetry().WarpCreationFailures(), 1u);
	EXPECT_EQ(owner.Telemetry().HardwareCreationAttempts(), owner.Telemetry().HardwareCreationFailures());
	EXPECT_EQ(owner.Telemetry().WarpCreationAttempts(), owner.Telemetry().WarpCreationFailures());
	EXPECT_EQ(1u, owner.DeviceTelemetry().lossDetections);
	EXPECT_EQ(1u, owner.DeviceTelemetry().softwareFallbacks);
	EXPECT_EQ(0u, owner.Telemetry().FailedTransitions());

	EXPECT_EQ(EFramePresentationOwnerStatus::Backoff, owner.Tick(999).status);
	const auto reprobe = owner.Tick(1000);
	EXPECT_EQ(EFramePresentationOwnerStatus::Succeeded, reprobe.status);
	EXPECT_EQ(EFramePresentationOwnerState::SoftwareOnly, owner.State());
	EXPECT_GE(owner.DeviceTelemetry().hardwareProbeAttempts, 1u);
	EXPECT_EQ(EFramePresentationOwnerStatus::Backoff, owner.Tick(1001).status);

	EXPECT_TRUE(owner.Close().Accepted());
}

TEST(FramePresentationOwner, OwnerThreadIsStableAndCloseIsTerminal)
{
	const FramePresentationOwnerOptions options{
		.allowHardware = false,
		.allowWarp = false,
		.forceSoftware = true,
	};
	FramePresentationOwner owner(options);
	ASSERT_TRUE(owner.Initialize().Accepted());

	auto result = std::async(std::launch::async, [&] { return owner.Tick(0).status; });
	EXPECT_EQ(EFramePresentationOwnerStatus::WrongThread, result.get());

	EXPECT_TRUE(owner.BeginClose().Accepted());
	EXPECT_EQ(EFramePresentationOwnerState::Closed, owner.State());
	const std::array<std::uint8_t, 4> pixels{};
	EXPECT_EQ(EFramePresentationOwnerStatus::Closed, owner.PublishSoftwareFrame(
		1, 1, 4, pixels).status);
}

TEST(FramePresentationOwner, RejectedAdmissionAndLateUpdateCannotResurrectAClosedSurface)
{
	using Status = EFramePresentationOwnerStatus;
	const FramePresentationOwnerOptions options{
		.allowWarp = false,
		.forceSoftware = true,
		.maximumSurfaceCount = 1,
	};
	FramePresentationOwner owner(options);
	ASSERT_TRUE(owner.Initialize().Accepted());
	const auto registrationFor = [&](FrameSurfaceId id, std::uint64_t lifetime, std::uint32_t width) {
		return FrameNativeSurfaceRegistration{
			.presentation = {
				.surfaceId = id, .surfaceLifetimeEpoch = lifetime,
				.deviceEpoch = owner.DeviceEpoch(), .layoutEpoch = 1,
				.width = width, .height = 2, .visible = true,
			},
		};
	};
	EXPECT_EQ(options.maximumSurfaceCount, owner.SurfaceRegistry().MaximumSurfaceCount());
	const auto registration = registrationFor(41, 1, 2);
	EXPECT_FALSE(registration.HasLiveTarget());
	EXPECT_FALSE(registration.CanReuseVisual(registration));
	ASSERT_TRUE(owner.RegisterNativeSurface(registration).Accepted());
	const FrameNativeSurfaceFrame frame{
		.surfaceId = 41, .surfaceLifetimeEpoch = 1, .deviceEpoch = owner.DeviceEpoch(),
		.displayEpoch = 1, .layoutEpoch = 1, .requestId = 1, .width = 2, .height = 2, .pitch = 8,
		.pixels = std::make_shared<const std::vector<std::uint8_t>>(16u),
	};
	EXPECT_EQ(Status::NotReady, owner.PresentNativeSurface(frame).status);
	EXPECT_EQ(1u, owner.Telemetry().NativeUnavailableFallbacks());
	EXPECT_EQ(0u, owner.Telemetry().PresentCalls());
	EXPECT_EQ(0u, owner.Telemetry().NativeSurfaceResourceFailures());
	const auto readback = [&](std::uint64_t lifetime, std::uint64_t display, std::uint64_t request) {
		return owner.ObserveReadback(FrameReadbackObservation{
			.surfaceId = 41, .surfaceLifetimeEpoch = lifetime, .deviceEpoch = owner.DeviceEpoch(),
			.displayEpoch = display, .layoutEpoch = 1, .requestId = request, .width = 2, .height = 2,
			.byteCount = 16, .completed = true,
		}).status;
	};
	EXPECT_EQ(Status::Invalid, readback(1, 0, 1));
	EXPECT_EQ(Status::Invalid, readback(1, 1, 0));
	EXPECT_EQ(Status::Invalid, readback(2, 1, 2));
	EXPECT_EQ(0u, owner.Telemetry().ReadbackObservations());
	EXPECT_EQ(Status::Succeeded, readback(1, 1, 9));
	EXPECT_EQ(1u, owner.Telemetry().ReadbackObservations());
	EXPECT_EQ(1u, owner.Telemetry().ReadbackCompletions());
	EXPECT_EQ(16u, owner.Telemetry().ReadbackBytes());
	EXPECT_EQ(9u, owner.Telemetry().LastReadbackRequestId());
	EXPECT_EQ(Status::Failed, owner.RegisterNativeSurface(registrationFor(41, 1, 3)).status);
	EXPECT_EQ(Status::Failed, owner.RegisterNativeSurface(registrationFor(42, 1, 3)).status);
	EXPECT_EQ(1u, owner.NativeSurfaceCount());
	EXPECT_EQ(1u, owner.Telemetry().NativeSurfaceRegistrations());
	ASSERT_TRUE(owner.SurfaceRegistry().Snapshot(41));
	EXPECT_EQ(2u, owner.SurfaceRegistry().Snapshot(41)->width);
	EXPECT_FALSE(owner.SurfaceRegistry().Snapshot(42));
	ASSERT_TRUE(owner.CloseNativeSurface(41, 1).Accepted());
	EXPECT_EQ(Status::Invalid, owner.UpdateNativeSurface(registration).status);
	EXPECT_EQ(Status::Invalid, owner.RegisterNativeSurface(registration).status);
	EXPECT_EQ(0u, owner.NativeSurfaceCount());
	EXPECT_EQ(EFramePresentationSurfaceState::Closed, owner.SurfaceRegistry().Snapshot(41)->state);
	ASSERT_TRUE(owner.RegisterNativeSurface(registrationFor(41, 2, 2)).Accepted());
	EXPECT_EQ(Status::Invalid, owner.CloseNativeSurface(41, 1).status);
	EXPECT_EQ(1u, owner.NativeSurfaceCount());
	ASSERT_TRUE(owner.Close().Accepted());
	EXPECT_EQ(0u, owner.NativeSurfaceCount());
	EXPECT_EQ(EFramePresentationSurfaceState::Closed, owner.SurfaceRegistry().Snapshot(41)->state);
}

TEST(FramePresentationOwner, NativeSurfaceUploadUsesExplicitTargetAndDirtyRect)
{
	// A native target is intentionally opt-in. The owner must not create a
	// global composition swapchain before a stable surface has supplied its HWND.
	const auto instance = ::GetModuleHandleW(nullptr);
	static constexpr wchar_t kClassName[] = L"SakuraFrameNativeSurfaceTest";
	static std::once_flag registerOnce;
	std::call_once(registerOnce, [&] {
		WNDCLASSW windowClass{};
		windowClass.hInstance = instance;
		windowClass.lpfnWndProc = &::DefWindowProcW;
		windowClass.lpszClassName = kClassName;
		(void)::RegisterClassW(&windowClass);
	});
	const cxx::ResourceHolder<&::DestroyWindow> target(::CreateWindowExW(
		WS_EX_TOOLWINDOW, kClassName, L"", WS_POPUP,
		-32000, -32000, 2, 2, nullptr, nullptr, instance, nullptr));
	if (!target) {
		GTEST_SKIP() << "hidden test HWND could not be created";
	}
	::ShowWindow(target, SW_SHOWNOACTIVATE);
	FramePresentationOwner owner;
	ASSERT_TRUE(owner.Initialize().Accepted());
	EXPECT_FALSE(owner.NativePresentationAvailable());

	const auto registration = FrameNativeSurfaceRegistration{
		.presentation = FramePresentationSurfaceSpec{
			.surfaceId = 701,
			.surfaceLifetimeEpoch = 1,
			.deviceEpoch = owner.DeviceEpoch(),
			.layoutEpoch = 1,
			.width = 2,
			.height = 2,
			.visible = true,
		},
		.targetWindow = target.get(),
		.x = 0,
		.y = 0,
	};
	ASSERT_TRUE(owner.RegisterNativeSurface(registration).Accepted());
	if (!owner.NativeSurfaceResourceAvailable(701)) {
		GTEST_SKIP() << "D3D/DComp native surface unavailable on this machine";
	}
	const auto secondRegistration = FrameNativeSurfaceRegistration{
		.presentation = FramePresentationSurfaceSpec{
			.surfaceId = 702,
			.surfaceLifetimeEpoch = 1,
			.deviceEpoch = owner.DeviceEpoch(),
			.layoutEpoch = 1,
			.width = 2,
			.height = 2,
			.visible = true,
		},
		.targetWindow = target.get(),
		.x = 1,
		.y = 1,
	};
	EXPECT_TRUE(registration.HasLiveTarget());
	EXPECT_TRUE(registration.CanReuseVisual(registration));
	EXPECT_FALSE(registration.CanReuseVisual(secondRegistration));
	ASSERT_TRUE(owner.RegisterNativeSurface(secondRegistration).Accepted());
	EXPECT_TRUE(owner.NativeSurfaceResourceAvailable(702));
	EXPECT_EQ(2u, owner.Telemetry().NativeSurfaceResourceCreations());
	EXPECT_EQ(0u, owner.Telemetry().NativeSurfaceResourceFailures());

	const auto pixels = std::make_shared<const std::vector<std::uint8_t>>(
		std::vector<std::uint8_t>{
			0, 0, 255, 255, 0, 0, 0, 0,
			0, 0, 0, 0, 0, 0, 0, 0,
		});
	const auto frame = FrameNativeSurfaceFrame{
		.surfaceId = 701,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = owner.DeviceEpoch(),
		.displayEpoch = 1,
		.layoutEpoch = 1,
		.requestId = 1,
		.width = 2,
		.height = 2,
		.pitch = 8,
		.dirtyRect = RECT{ 0, 0, 1, 1 },
		.pixels = pixels,
	};
	const auto present = owner.PresentNativeSurface(frame);
	EXPECT_TRUE(present.status == EFramePresentationOwnerStatus::Succeeded
		|| present.status == EFramePresentationOwnerStatus::SkippedBackpressure
		|| present.status == EFramePresentationOwnerStatus::DeviceLost);
	EXPECT_EQ(1u, owner.Telemetry().NativeSurfaceUploadCalls());
	EXPECT_GE(owner.Telemetry().PresentCalls(), 1u);
	EXPECT_EQ(1u, owner.Telemetry().NativeSurfaceDirtyRectUpdates());
	EXPECT_EQ(frame.pitch, owner.Telemetry().NativeSurfaceUploadBytes());
	const auto& metrics = owner.Telemetry();
	EXPECT_GE(metrics.MaximumPresentDurationMicroseconds(), metrics.LastPresentDurationMicroseconds());
	EXPECT_EQ(0u, metrics.PresentFailures());
	if (present.status == EFramePresentationOwnerStatus::Succeeded) {
		EXPECT_GE(metrics.LastPresentResult(), 0);
		EXPECT_EQ(1u, metrics.PresentSuccesses());
		EXPECT_EQ(1u, metrics.CompositionCommits());
		EXPECT_EQ(0u, metrics.PresentDeviceLosses());
	} else if (present.status == EFramePresentationOwnerStatus::SkippedBackpressure) {
		EXPECT_EQ(1u, metrics.PresentBackpressureSkips());
		EXPECT_EQ(0u, metrics.CompositionCommits());
		EXPECT_EQ(0u, metrics.PresentSuccesses());
	}

	EXPECT_TRUE(owner.CloseNativeSurface(702, 1).Accepted());
	if (present.status != EFramePresentationOwnerStatus::DeviceLost) {
		EXPECT_TRUE(owner.NativeSurfaceResourceAvailable(701));
		EXPECT_TRUE(owner.NativePresentationAvailable());
	}
	EXPECT_TRUE(owner.CloseNativeSurface(701, 1).Accepted());
	EXPECT_FALSE(owner.NativePresentationAvailable());
	EXPECT_TRUE(::IsWindow(target));
	EXPECT_TRUE(owner.Close().Accepted());
}

TEST(FramePresentationSurfaceRegistry, KeepsIslandsAndLifetimesIndependent)
{
	FramePresentationSurfaceRegistry registry(2);
	const FramePresentationSurfaceSpec first{
		.surfaceId = 1,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 1,
		.width = 100,
		.height = 80,
		.visible = true,
	};
	const FramePresentationSurfaceSpec second{
		.surfaceId = 2,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 1,
		.width = 50,
		.height = 40,
		.visible = true,
	};
	ASSERT_TRUE(registry.Register(first).Accepted());
	ASSERT_TRUE(registry.Register(second).Accepted());
	EXPECT_EQ(EFramePresentationSurfaceStatus::Full, registry.Register({
		.surfaceId = 3,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 1,
		.width = 10,
		.height = 10,
	}).status);

	ASSERT_TRUE(registry.MarkBackpressure(1, 1).Accepted());
	EXPECT_EQ(EFramePresentationSurfaceState::Backpressured,
		registry.Snapshot(1)->state);
	EXPECT_EQ(EFramePresentationSurfaceState::Ready,
		registry.Snapshot(2)->state);
	ASSERT_TRUE(registry.MarkPresented(1, 1, 1, 7).Accepted());
	EXPECT_TRUE(registry.Snapshot(1)->hasLastGoodContent);
	EXPECT_EQ(EFramePresentationSurfaceStatus::Stale,
		registry.MarkPresented(1, 1, 1, 6).status);

	const auto lastGood = registry.Snapshot(1);
	ASSERT_TRUE(lastGood);
	ASSERT_TRUE(registry.Close(1, 1).Accepted());
	EXPECT_EQ(EFramePresentationSurfaceStatus::Closed, registry.Close(1, 1).status);
	ASSERT_TRUE(registry.Register({
		.surfaceId = 1,
		.surfaceLifetimeEpoch = 2,
		.deviceEpoch = 2,
		.width = 120,
		.height = 90,
	}).Accepted());
	EXPECT_EQ(EFramePresentationSurfaceStatus::Stale,
		registry.MarkPresented(1, 1, 1, 8).status);
	EXPECT_EQ(7u, lastGood->lastPresentedRequestId);
	EXPECT_TRUE(lastGood->hasLastGoodContent);
	EXPECT_EQ(0u, registry.Snapshot(1)->lastPresentedRequestId);
	EXPECT_FALSE(registry.Snapshot(1)->hasLastGoodContent);
	EXPECT_EQ(EFramePresentationSurfaceState::Ready,
		registry.Snapshot(1)->state);
}

TEST(FramePresentationSurfaceRegistry, ReprojectsDeviceWithoutDiscardingLastGoodPixels)
{
	FramePresentationSurfaceRegistry registry;
	ASSERT_TRUE(registry.Register({
		.surfaceId = 11,
		.surfaceLifetimeEpoch = 4,
		.deviceEpoch = 7,
		.layoutEpoch = 3,
		.width = 640,
		.height = 480,
		.visible = true,
	}).Accepted());
	ASSERT_TRUE(registry.MarkGdiFallback(11, 4, 7, 5, 9, true).Accepted());

	ASSERT_TRUE(registry.ReprojectDevice(11, 4, 8, false).Accepted());
	const auto gdi = registry.Snapshot(11);
	ASSERT_TRUE(gdi.has_value());
	EXPECT_EQ(8u, gdi->deviceEpoch);
	EXPECT_EQ(EFramePresentationSurfaceState::GdiFallback, gdi->state);
	EXPECT_EQ(5u, gdi->layoutEpoch);
	EXPECT_EQ(9u, gdi->lastPresentedRequestId);
	EXPECT_TRUE(gdi->hasLastGoodContent);
	EXPECT_EQ(EFramePresentationSurfaceStatus::Stale,
		registry.ReprojectDevice(11, 4, 8, false).status);
	EXPECT_EQ(EFramePresentationSurfaceStatus::Stale,
		registry.MarkGdiFallback(11, 4, 7, 6, 10, true).status);

	ASSERT_TRUE(registry.Register({
		.surfaceId = 12,
		.surfaceLifetimeEpoch = 1,
		.deviceEpoch = 7,
		.layoutEpoch = 1,
		.width = 320,
		.height = 200,
	}).Accepted());
	ASSERT_TRUE(registry.MarkBackpressure(12, 1).Accepted());
	ASSERT_TRUE(registry.ReprojectDevice(12, 1, 8, true).Accepted());
	EXPECT_EQ(EFramePresentationSurfaceState::SoftwareOnly,
		registry.Snapshot(12)->state);
}

} // namespace
} // namespace workbench::rendering
