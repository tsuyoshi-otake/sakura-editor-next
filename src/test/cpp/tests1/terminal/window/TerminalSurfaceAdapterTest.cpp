/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"

#include "terminal/model/TerminalModel.h"
#include "terminal/parser/TerminalParser.h"
#include "terminal/presentation/CTerminalWnd.h"
#include "terminal/presentation/TerminalNativeFrameBridge.h"
#include "terminal/presentation/TerminalRenderMapping.h"
#include "terminal/presentation/TerminalSurfaceAdapter.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace terminal {
namespace {

using workbench::rendering::EFrameSurfaceAdapterStatus;

TEST(TerminalNativeFrameBridge, ClosingOnePanePreservesTheOtherUntilRuntimeShutdown)
{
	using Delivery = TerminalNativeFrameBridge::Delivery;
	using SurfaceId = workbench::rendering::FrameSurfaceId;
	const auto instance = ::GetModuleHandleW(nullptr);
	const cxx::ResourceHolder<&::DestroyWindow> parent(::CreateWindowExW(
		WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
		0, 0, 480, 240, nullptr, nullptr, instance, nullptr));
	ASSERT_TRUE(parent);
	std::vector<SurfaceId> registered;
	std::vector<SurfaceId> updated;
	std::vector<SurfaceId> retired;
	auto bridge = std::make_shared<TerminalNativeFrameBridge>(
		[&](const auto& registration) { registered.push_back(registration.presentation.surfaceId); },
		[&](const auto& registration) { updated.push_back(registration.presentation.surfaceId); },
		[&](const SurfaceId id, const std::uint64_t lifetime) {
			EXPECT_EQ(1u, lifetime);
			retired.push_back(id);
		}, nullptr);
	CTerminalWnd first(TerminalSurfaceIdForTab(1));
	CTerminalWnd second(TerminalSurfaceIdForTab(2));
	ASSERT_TRUE(first.Create(parent.get(), instance));
	ASSERT_TRUE(second.Create(parent.get(), instance));
	first.SetNativeFrameBridge(bridge);
	second.SetNativeFrameBridge(bridge);
	second.SetNativeFrameBridge(bridge);
	const std::vector<SurfaceId> identities{ first.StableSurfaceId(), second.StableSurfaceId() };
	EXPECT_EQ(identities, registered);

	first.Close();
	first.Close();
	ASSERT_EQ(1u, retired.size());
	EXPECT_EQ(identities.front(), retired.front());
	ASSERT_TRUE(second.NotifyFrameLayout().Accepted());
	ASSERT_FALSE(updated.empty());
	EXPECT_EQ(identities.back(), updated.back());
	ASSERT_TRUE(::DestroyWindow(second.GetHwnd()));
	second.Close();
	EXPECT_EQ(identities, retired);

	bridge->Close();
	bridge->Close();
	EXPECT_EQ(Delivery::Closed, bridge->CloseSurface(identities.back(), 1));
	EXPECT_EQ(identities, retired);
}

TEST(TerminalNativeFrameBridge, ReentrantCloseReleasesCapturesAfterTheActiveDispatch)
{
	using Delivery = TerminalNativeFrameBridge::Delivery;
	workbench::rendering::FrameNativeSurfaceRegistration registration;
	auto token = std::make_shared<int>(7);
	const std::weak_ptr<int> lifetime = token;
	TerminalNativeFrameBridgePtr bridge;
	bridge = std::make_shared<TerminalNativeFrameBridge>(
		[&, active = std::move(token)](const auto&) {
			bridge->Close();
			EXPECT_FALSE(lifetime.expired());
			EXPECT_EQ(7, *active);
			EXPECT_EQ(Delivery::Closed, bridge->Update(registration));
		}, nullptr, nullptr, nullptr);
	EXPECT_EQ(Delivery::Unbound, bridge->Update(registration));
	EXPECT_EQ(Delivery::Delivered, bridge->Register(registration));
	EXPECT_TRUE(lifetime.expired());
	EXPECT_EQ(Delivery::Closed, bridge->Register(registration));
}

TEST(TerminalNativeFrameBridge, CallbackFailuresStayLocalAndDoNotDisableLaterDelivery)
{
	using Delivery = TerminalNativeFrameBridge::Delivery;
	bool reject = true;
	TerminalNativeFrameBridge bridge(
		[](const auto&) { throw 1; },
		[](const auto&) { throw 2; },
		[](auto, auto) { throw 3; },
		[&](auto) {
			if (std::exchange(reject, false)) throw 4;
		});
	const workbench::rendering::FrameNativeSurfaceRegistration registration{
		.presentation = {
			.surfaceId = 1, .surfaceLifetimeEpoch = 1, .deviceEpoch = 1,
			.layoutEpoch = 1, .width = 1, .height = 1, .visible = true,
		},
	};
	const auto frame = std::make_shared<const CTerminalWnd::NativeFrame>(CTerminalWnd::NativeFrame{
		.surfaceId = 1, .surfaceLifetimeEpoch = 1, .deviceEpoch = 1, .displayEpoch = 1,
		.layoutEpoch = 1, .requestId = 1, .width = 1, .height = 1, .pitch = 4,
		.pixels = std::make_shared<const std::vector<std::uint8_t>>(4u),
	});
	ASSERT_TRUE(frame->IsValid());
	EXPECT_EQ(Delivery::CallbackFailed, bridge.Register(registration));
	EXPECT_EQ(Delivery::CallbackFailed, bridge.Update(registration));
	EXPECT_EQ(Delivery::CallbackFailed, bridge.CloseSurface(1, 1));
	EXPECT_EQ(Delivery::InvalidFrame, bridge.Submit({}));
	EXPECT_EQ(Delivery::CallbackFailed, bridge.Submit(frame));
	EXPECT_EQ(Delivery::Delivered, bridge.Submit(frame));
	bridge.Close();
	EXPECT_EQ(Delivery::Closed, bridge.Submit(frame));
}

TEST(TerminalSurfaceAdapter, StreamingRowsPublishNativePixelsWithoutAnotherParentLayout)
{
	// Completely off-screen children can receive empty PAINTSTRUCT clips.
	// A transparent, nonactivating parent keeps a drawable client area.
	const auto instance = ::GetModuleHandleW(nullptr);
	struct Parent {
		const cxx::WindowMessage::Handle hwnd;
		~Parent() { if (hwnd) ::DestroyWindow(hwnd); }
	} parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
		L"STATIC", L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0,
		480, 240, nullptr, nullptr, instance, nullptr) };
	ASSERT_NE(nullptr, parent.hwnd);
	ASSERT_TRUE(::SetLayeredWindowAttributes(parent.hwnd, 0, 0, LWA_ALPHA));
	::ShowWindow(parent.hwnd, SW_SHOWNOACTIVATE);

	std::shared_ptr<const CTerminalWnd::NativeFrame> frame;
	auto bridge = std::make_shared<TerminalNativeFrameBridge>(nullptr, nullptr, nullptr,
		[&](auto pixels) { frame = std::move(pixels); });
	TerminalModel model(32, 8);
	TerminalParser parser(model);
	parser.Feed("START\r\nshown-1\r\n");
	static_cast<void>(model.ConsumeDirtyRows());
	CTerminalWnd pane;
	ASSERT_TRUE(pane.Create(parent.hwnd, instance));
	pane.SetNativeFrameBridge(bridge);
	pane.SetNativeFrameReadySink([&] { bridge->Submit(pane.TakeNativeFrame()); });
	pane.SetModel(&model);
	pane.Layout(RECT{ 0, 0, 480, 240 }, 96);
	const auto awaitFrame = [&](std::uint64_t previous) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while (std::chrono::steady_clock::now() < deadline) {
			MSG message{};
			if (::PeekMessageW(&message, pane.GetHwnd(), WM_APP, 0xBFFF, PM_REMOVE)) {
				::DispatchMessageW(&message);
			} else {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			if (frame && frame->requestId > previous) return true;
		}
		return false;
	};
	// The panel's first synchronous layout commits the initial complete DIB.
	ASSERT_TRUE(::RedrawWindow(parent.hwnd, nullptr, nullptr, RDW_ALLCHILDREN | RDW_INVALIDATE | RDW_UPDATENOW));
	ASSERT_TRUE(::GdiFlush());
	ASSERT_TRUE(pane.CommitGdiFrame());
	ASSERT_TRUE(awaitFrame(0));
	const auto first = frame;
	ASSERT_TRUE(first->IsValid());
	ASSERT_EQ(first->width * 4, first->pitch);
	ASSERT_EQ(static_cast<LONG>(first->height), first->dirtyRect.bottom);

	// Subsequent task lines invalidate only their row. No parent resize,
	// focus change or explicit CommitGdiFrame may be needed to see them.
	for (const auto* line : { "shown-2\r\n", "shown-3\r\n" }) {
		const auto previous = frame->requestId;
		parser.Feed(line);
		ASSERT_TRUE(pane.NotifyFrameContent().Accepted());
		pane.InvalidateDirtyRows(model.ConsumeDirtyRows());
		ASSERT_TRUE(::UpdateWindow(pane.GetHwnd()));
		ASSERT_TRUE(awaitFrame(previous));
		ASSERT_TRUE(frame->IsValid());
		EXPECT_EQ(first->layoutEpoch, frame->layoutEpoch);
		EXPECT_GT(frame->dirtyRect.top, 0);
		EXPECT_LT(frame->dirtyRect.bottom, static_cast<LONG>(first->height));
		bool changed = false;
		for (LONG y = frame->dirtyRect.top; y < frame->dirtyRect.bottom; ++y) {
			const auto original = static_cast<std::size_t>(y) * first->pitch + frame->dirtyRect.left * 4;
			const auto current = static_cast<std::size_t>(y - frame->dirtyRect.top) * frame->pitch;
			if (std::memcmp(first->pixels->data() + original, frame->pixels->data() + current, frame->pitch) != 0) {
				changed = true;
				break;
			}
		}
		EXPECT_TRUE(changed);
		EXPECT_FALSE(pane.HasPendingFrame());
	}
}

TEST(TerminalSurfaceAdapter, DirtyRowsStayLimitedToTheVisibleViewport)
{
	TerminalModel model(8, 4);
	const auto viewport = CalculateTerminalViewport(model, 2, 0);
	const auto mapped = MapDirtyRowsToViewport(model, viewport, { 0, 1, 2, 3 });

	// The projection receives only damage that can be painted in the current
	// viewport; offscreen model rows do not expand the paint work.
	ASSERT_EQ(2u, mapped.size());
	EXPECT_EQ(0u, mapped[0]);
	EXPECT_EQ(1u, mapped[1]);
}

TEST(TerminalSurfaceAdapter, RepeatedModelDrainsPublishOnlyTheNewestGeneration)
{
	TerminalSurfaceAdapter adapter(101);
	ASSERT_TRUE(adapter.Open("workbench.parts.panel", true, 7, 10, 20, 30).Accepted());

	for( std::size_t index = 0; index < 1024; ++index ) {
		ASSERT_TRUE(adapter.NotifyContent().Accepted());
	}
	EXPECT_TRUE(adapter.HasPendingFrame());
	EXPECT_EQ(1054u, adapter.Snapshot().contentGeneration);
	EXPECT_EQ(0u, adapter.Snapshot().committedRequestId);

	const auto committed = adapter.CommitGdiFrame();
	ASSERT_TRUE(committed.has_value());
	EXPECT_EQ(1054u, committed->contentGeneration);
	EXPECT_EQ(1024u, committed->committedRequestId);
	EXPECT_FALSE(adapter.HasPendingFrame());
	EXPECT_FALSE(adapter.CommitGdiFrame().has_value());
}

TEST(TerminalSurfaceAdapter, LayoutAndDeviceEpochsRetainTheLastGoodDib)
{
	TerminalSurfaceAdapter adapter(102);
	ASSERT_TRUE(adapter.Open("workbench.parts.panel", true, 11, 12, 13, 14).Accepted());
	ASSERT_TRUE(adapter.RequestCurrent().Accepted());
	ASSERT_TRUE(adapter.CommitGdiFrame().has_value());
	ASSERT_TRUE(adapter.Snapshot().hasLastGoodContent);

	ASSERT_TRUE(adapter.NotifyLayout().Accepted());
	EXPECT_TRUE(adapter.Snapshot().hasLastGoodContent);
	EXPECT_EQ(13u, adapter.Snapshot().layoutEpoch);
	ASSERT_TRUE(adapter.CommitGdiFrame().has_value());

	ASSERT_TRUE(adapter.NotifyDeviceEpoch(14).Accepted());
	EXPECT_TRUE(adapter.Snapshot().hasLastGoodContent);
	const auto device = adapter.CommitGdiFrame();
	ASSERT_TRUE(device.has_value());
	EXPECT_EQ(14u, device->deviceEpoch);
	EXPECT_TRUE(device->hasLastGoodContent);
	EXPECT_EQ(EFrameSurfaceAdapterStatus::Stale,
		adapter.NotifyDeviceEpoch(13).status);
}

TEST(TerminalSurfaceAdapter, HostVisibilityAndLifetimeFenceLateProjection)
{
	TerminalSurfaceAdapter adapter(103);
	ASSERT_TRUE(adapter.Open("workbench.parts.panel", true, 21, 1, 1, 1).Accepted());
	ASSERT_TRUE(adapter.NotifyContent().Accepted());
	ASSERT_TRUE(adapter.SetHost("workbench.parts.auxiliarybar").Accepted());
	ASSERT_TRUE(adapter.SetVisible(false).Accepted());
	EXPECT_EQ(2u, adapter.Snapshot().hostEpoch);
	EXPECT_EQ(2u, adapter.Snapshot().visibilityEpoch);
	EXPECT_FALSE(adapter.Snapshot().visible);
	EXPECT_EQ("workbench.parts.auxiliarybar", adapter.Snapshot().hostId);
	ASSERT_TRUE(adapter.CommitGdiFrame().has_value());

	ASSERT_TRUE(adapter.Close().Accepted());
	EXPECT_EQ(EFrameSurfaceAdapterStatus::Closed, adapter.NotifyContent().status);
	EXPECT_EQ(EFrameSurfaceAdapterStatus::Stale,
		adapter.Open("workbench.parts.panel", true, 21, 1, 1, 1).status);
	ASSERT_TRUE(adapter.Open("workbench.parts.panel", true, 22, 1, 1, 1).Accepted());
	EXPECT_EQ(22u, adapter.Snapshot().surfaceLifetimeEpoch);
}

} // namespace
} // namespace terminal
