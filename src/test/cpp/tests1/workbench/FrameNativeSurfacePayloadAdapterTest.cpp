/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"
#include "cxx/ResourceHolder.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace workbench::rendering {
namespace {

class TestDib final {
public:
	TestDib(const std::uint32_t width, const std::uint32_t height)
		: m_width(width), m_dc(::CreateCompatibleDC(nullptr)), m_oldBitmap(m_dc.get())
	{
		if (!m_dc) return;
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = static_cast<LONG>(width);
		info.bmiHeader.biHeight = -static_cast<LONG>(height);
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		void* bits = nullptr;
		m_bitmap = ::CreateDIBSection(m_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (!m_bitmap || !bits) return;
		const auto previous = ::SelectObject(m_dc, m_bitmap);
		if (!previous || previous == HGDI_ERROR) return;
		m_oldBitmap = previous;
		m_pixels = { static_cast<std::uint8_t*>(bits), static_cast<std::size_t>(width) * height * 4u };
	}

	TestDib(const TestDib&) = delete;
	TestDib& operator=(const TestDib&) = delete;

	[[nodiscard]] HDC Dc() const noexcept { return m_dc; }
	[[nodiscard]] bool IsValid() const noexcept { return !m_pixels.empty(); }
	[[nodiscard]] auto Pixel(const std::uint32_t x, const std::uint32_t y) const noexcept
	{
		return m_pixels.subspan((static_cast<std::size_t>(y) * m_width + x) * 4u, 4u);
	}

private:
	std::uint32_t m_width = 0;
	cxx::ResourceHolder<&::DeleteDC> m_dc;
	cxx::ResourceHolder<&::DeleteObject, HBITMAP> m_bitmap;
	cxx::ResourceHolder<&::SelectObject> m_oldBitmap;
	std::span<std::uint8_t> m_pixels;
};

class FakeSink final {
	int updateCount = 0;
	int closeCount = 0;
	std::vector<std::shared_ptr<const FrameNativeSurfaceFrame>> frames;

public:
	[[nodiscard]] int UpdateCount() const noexcept { return updateCount; }
	[[nodiscard]] int CloseCount() const noexcept { return closeCount; }
	[[nodiscard]] const auto& Frames() const noexcept { return frames; }

	[[nodiscard]] FrameNativeSurfacePayloadSink Bind()
	{
		return {
			.registerSurface = [](const FrameNativeSurfaceRegistration&) { return true; },
			.updateSurface = [this](const FrameNativeSurfaceRegistration&) {
				++updateCount;
				return true;
			},
			.closeSurface = [this](FrameSurfaceId, std::uint64_t) { ++closeCount; },
			.submitFrame = [this](std::shared_ptr<const FrameNativeSurfaceFrame> frame) {
				frames.push_back(std::move(frame));
				return true;
			},
		};
	}
};

FrameNativeSurfacePayloadTarget Target(const std::uint64_t lifetime)
{
	return {
		.surfaceId = 0x102,
		.surfaceLifetimeEpoch = lifetime,
		.deviceEpoch = 4,
		.displayEpoch = 7,
		.layoutEpoch = 9,
		.width = 8,
		.height = 6,
		.visible = true,
	};
}

TEST(FrameNativeSurfacePayloadAdapter, LayoutEpochAdvancesOnceAndExhaustionPreservesTheTarget)
{
	const auto original = Target(1);
	const auto unchanged = original.Resized(original.width, original.height);
	ASSERT_TRUE(unchanged);
	EXPECT_TRUE(original.SameProjection(*unchanged));
	const FrameNativeSurfacePayloadTarget displayChanged{
		.surfaceId = 0x102, .surfaceLifetimeEpoch = 1, .deviceEpoch = 4, .displayEpoch = 8,
		.layoutEpoch = 9, .width = 8, .height = 6, .visible = true,
	};
	EXPECT_TRUE(original.SharesLayout(displayChanged));
	EXPECT_FALSE(original.SameProjection(displayChanged));
	EXPECT_FALSE(original.SharesLayout(original.WithVisibility(false, false)));
	const auto resized = original.Resized(24, 16);
	ASSERT_TRUE(resized);
	EXPECT_FALSE(original.SharesLayout(*resized));
	EXPECT_EQ(24u, resized->width);
	EXPECT_EQ(16u, resized->height);
	EXPECT_EQ(original.layoutEpoch + 1, resized->layoutEpoch);
	EXPECT_EQ(original.surfaceLifetimeEpoch, resized->surfaceLifetimeEpoch);

	const FrameNativeSurfacePayloadTarget exhausted{
		.surfaceId = 0x102, .surfaceLifetimeEpoch = 7, .deviceEpoch = 5, .displayEpoch = 8,
		.layoutEpoch = (std::numeric_limits<std::uint64_t>::max)(),
		.width = 8, .height = 6, .visible = true,
	};
	EXPECT_FALSE(exhausted.NextLayout());
	EXPECT_FALSE(exhausted.Resized(8, 7));
	EXPECT_TRUE(exhausted.Resized(8, 6));
}

TEST(FrameNativeSurfacePayloadAdapter, CapturesOnlyDirtyPixelsAsImmutableBgra)
{
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	for (std::uint32_t y = 0; y < 6; ++y) {
		for (std::uint32_t x = 0; x < 8; ++x) {
			auto pixel = source.Pixel(x, y);
			pixel[0] = static_cast<std::uint8_t>(x + 10);
			pixel[1] = static_cast<std::uint8_t>(y + 20);
			pixel[2] = static_cast<std::uint8_t>(x + y + 30);
			pixel[3] = 0;
		}
	}

	FakeSink sink;
	FrameNativeSurfacePayloadAdapter adapter;
	adapter.SetSink(sink.Bind());
	ASSERT_EQ(EFrameNativeSurfacePayloadStatus::Registered,
		adapter.Register(Target(1)).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Submitted,
		adapter.Submit(source.Dc(), RECT{ 2, 1, 5, 3 }).status);

	ASSERT_EQ(1u, sink.Frames().size());
	const auto first = sink.Frames().back();
	ASSERT_TRUE(first->IsValid());
	EXPECT_TRUE(first->compactDirtyPayload);
	EXPECT_EQ(8u, first->width);
	EXPECT_EQ(6u, first->height);
	EXPECT_EQ(2, first->dirtyRect.left);
	EXPECT_EQ(1, first->dirtyRect.top);
	EXPECT_EQ(5, first->dirtyRect.right);
	EXPECT_EQ(3, first->dirtyRect.bottom);
	EXPECT_EQ(3u * 2u * 4u, first->pixels->size());
	EXPECT_EQ(1u, first->surfaceLifetimeEpoch);
	EXPECT_EQ(4u, first->deviceEpoch);
	EXPECT_EQ(7u, first->displayEpoch);
	EXPECT_EQ(9u, first->layoutEpoch);
	EXPECT_EQ(1u, first->requestId);
	for (std::uint32_t y = 0; y < 2; ++y) {
		for (std::uint32_t x = 0; x < 3; ++x) {
			const auto* pixel = first->pixels->data() + (y * 3u + x) * 4u;
			EXPECT_EQ(static_cast<std::uint8_t>(x + 2 + 10), pixel[0]);
			EXPECT_EQ(static_cast<std::uint8_t>(y + 1 + 20), pixel[1]);
			EXPECT_EQ(static_cast<std::uint8_t>(x + 2 + y + 1 + 30), pixel[2]);
			EXPECT_EQ(0xff, pixel[3]);
		}
	}

	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::NoDirtyPixels,
		adapter.Submit(source.Dc(), RECT{}).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Submitted,
		adapter.Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	ASSERT_EQ(2u, sink.Frames().size());
	EXPECT_EQ(4u, sink.Frames().back()->pixels->size());
	EXPECT_EQ(2u, sink.Frames().back()->requestId);
	EXPECT_EQ(1u, first->requestId);
	EXPECT_EQ(24u, first->pixels->size());
}

TEST(FrameNativeSurfacePayloadAdapter, CaptureAndPublishAreSeparateLatestWinsOperations)
{
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	for (std::uint32_t y = 0; y < 6; ++y) {
		for (std::uint32_t x = 0; x < 8; ++x) {
			auto pixel = source.Pixel(x, y);
			pixel[0] = static_cast<std::uint8_t>(x + 1);
			pixel[1] = static_cast<std::uint8_t>(y + 2);
			pixel[2] = 3;
			pixel[3] = 0;
		}
	}

	FakeSink sink;
	FrameNativeSurfacePayloadAdapter adapter;
	adapter.SetSink(sink.Bind());
	ASSERT_EQ(EFrameNativeSurfacePayloadStatus::Registered,
		adapter.Register(Target(11)).status);

	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Captured,
		adapter.CapturePending(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	EXPECT_TRUE(adapter.HasPending());
	EXPECT_TRUE(sink.Frames().empty());
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Captured,
		adapter.CapturePending(source.Dc(), RECT{ 4, 2, 6, 4 }).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Submitted,
		adapter.PublishPending().status);
	ASSERT_EQ(1u, sink.Frames().size());
	EXPECT_EQ(4, sink.Frames().back()->dirtyRect.left);
	EXPECT_EQ(2, sink.Frames().back()->dirtyRect.top);
	EXPECT_EQ(6, sink.Frames().back()->dirtyRect.right);
	EXPECT_EQ(4, sink.Frames().back()->dirtyRect.bottom);
	EXPECT_EQ(2u, sink.Frames().back()->requestId);
	EXPECT_FALSE(adapter.HasPending());
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::NoPending,
		adapter.PublishPending().status);

	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Captured,
		adapter.CapturePending(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	adapter.DiscardPending();
	EXPECT_FALSE(adapter.HasPending());
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::NoPending,
		adapter.PublishPending().status);
}

TEST(FrameNativeSurfacePayloadAdapter, FencesEpochsVisibilityAndLifetime)
{
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	FakeSink sink;
	FrameNativeSurfacePayloadAdapter adapter;
	adapter.SetSink(sink.Bind());
	ASSERT_EQ(EFrameNativeSurfacePayloadStatus::Registered,
		adapter.Register(Target(7)).status);

	const auto hidden = Target(7).WithVisibility(false, false);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Hidden, adapter.Update(hidden).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Hidden,
		adapter.Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);

	const auto minimized = hidden.WithVisibility(false, true);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Minimized, adapter.Update(minimized).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Minimized,
		adapter.Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);

	const auto atDisplay = [](std::uint64_t displayEpoch) {
		return FrameNativeSurfacePayloadTarget{
			.surfaceId = 0x102, .surfaceLifetimeEpoch = 7,
			.deviceEpoch = 5, .displayEpoch = displayEpoch, .layoutEpoch = 10,
			.width = 8, .height = 6, .visible = true,
		};
	};
	const auto advanced = atDisplay(8);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Updated, adapter.Update(advanced).status);
	// Withdrawing the hidden target and restoring it at the advanced epochs are
	// distinct physical registration updates.
	EXPECT_EQ(2, sink.UpdateCount());
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Submitted,
		adapter.Submit(source.Dc(), RECT{ 1, 1, 3, 2 }).status);
	ASSERT_EQ(1u, sink.Frames().size());
	EXPECT_EQ(5u, sink.Frames().back()->deviceEpoch);
	EXPECT_EQ(8u, sink.Frames().back()->displayEpoch);
	EXPECT_EQ(10u, sink.Frames().back()->layoutEpoch);

	const auto stale = atDisplay(7);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Stale, adapter.Update(stale).status);

	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::ZeroSized,
		adapter.Update(FrameNativeSurfacePayloadTarget{
			.surfaceId = 0x102, .surfaceLifetimeEpoch = 7,
			.deviceEpoch = 5, .displayEpoch = 8, .layoutEpoch = 10,
			.width = 0, .height = 0, .visible = true }).status);
	EXPECT_FALSE(adapter.IsRegistered());
	EXPECT_EQ(1, sink.CloseCount());

	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Stale,
		adapter.Register(Target(7)).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Stale,
		adapter.Update(advanced).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Registered,
		adapter.Register(Target(8)).status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Closed, adapter.Close().status);
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::AlreadyClosed, adapter.Close().status);
}

TEST(FrameNativeSurfacePayloadAdapter, FaultsRetainOnlyTheAcceptedTargetAndRetryableFrame)
{
	using Status = EFrameNativeSurfacePayloadStatus;
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	FakeSink sink;
	FrameNativeSurfacePayloadAdapter adapter;
	auto callbacks = sink.Bind();
	bool rejectInitial = true;
	callbacks.registerSurface = [&](const auto&) {
		if (std::exchange(rejectInitial, false)) throw 1;
		return true;
	};
	callbacks.updateSurface = [](const auto&) -> bool { throw 2; };
	std::shared_ptr<const FrameNativeSurfaceFrame> first;
	callbacks.submitFrame = [&](const auto& frame) {
		if (!first) {
			first = frame;
			throw 3;
		}
		EXPECT_EQ(first, frame);
		return true;
	};
	callbacks.closeSurface = [&, record = std::move(callbacks.closeSurface)](FrameSurfaceId id, std::uint64_t epoch) {
		record(id, epoch);
		EXPECT_FALSE(adapter.HasTarget());
		EXPECT_FALSE(adapter.IsRegistered());
		EXPECT_EQ(Status::AlreadyClosed, adapter.Close().status);
		throw 4;
	};
	adapter.SetSink(std::move(callbacks));
	EXPECT_EQ(Status::SinkRejected, adapter.Register(Target(1)).status);
	EXPECT_FALSE(adapter.IsRegistered());
	ASSERT_TRUE(adapter.Register(Target(1)).Accepted());
	const auto changed = Target(1).NextLayout();
	ASSERT_TRUE(changed);
	EXPECT_EQ(Status::SinkRejected, adapter.Update(*changed).status);
	EXPECT_EQ(Status::SinkRejected, adapter.Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	ASSERT_TRUE(first);
	EXPECT_EQ(Target(1).layoutEpoch, first->layoutEpoch);
	EXPECT_TRUE(adapter.HasPending());
	EXPECT_EQ(Status::Submitted, adapter.PublishPending().status);
	EXPECT_FALSE(adapter.HasPending());
	EXPECT_EQ(Status::SinkRejected, adapter.Close().status);
	EXPECT_EQ(Status::AlreadyClosed, adapter.Close().status);
	EXPECT_EQ(1, sink.CloseCount());
}

TEST(FrameNativeSurfacePayloadAdapter, ReentrantCaptureSupersedesOnlyTheSubmittedFrame)
{
	using Status = EFrameNativeSurfacePayloadStatus;
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	FakeSink sink;
	FrameNativeSurfacePayloadAdapter adapter;
	auto callbacks = sink.Bind();
	callbacks.submitFrame = [&, record = std::move(callbacks.submitFrame)](const auto& frame) {
		if (!record(frame)) return false;
		if (sink.Frames().size() == 1) {
			EXPECT_EQ(Status::SinkRejected, adapter.PublishPending().status);
			EXPECT_EQ(Status::Captured, adapter.CapturePending(
				source.Dc(), RECT{ 1, 0, 2, 1 }).status);
		}
		return true;
	};
	adapter.SetSink(std::move(callbacks));
	ASSERT_TRUE(adapter.Register(Target(1)).Accepted());
	EXPECT_EQ(Status::Submitted, adapter.Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	ASSERT_TRUE(adapter.HasPending());
	EXPECT_EQ(Status::Submitted, adapter.PublishPending().status);
	ASSERT_EQ(2u, sink.Frames().size());
	EXPECT_EQ(1u, sink.Frames().front()->requestId);
	EXPECT_EQ(2u, sink.Frames().back()->requestId);
	EXPECT_EQ(1, sink.Frames().back()->dirtyRect.left);
	EXPECT_FALSE(adapter.HasPending());
}

TEST(FrameNativeSurfacePayloadAdapter, SinkReplacementRetiresLateAdmissionOnOriginalSink)
{
	using Status = EFrameNativeSurfacePayloadStatus;
	FakeSink original;
	FakeSink replacement;
	FrameNativeSurfacePayloadAdapter adapter;
	auto callbacks = original.Bind();
	callbacks.registerSurface = [&](const auto&) {
		adapter.SetSink(replacement.Bind());
		EXPECT_EQ(Status::Registered, adapter.Register(Target(2)).status);
		return true;
	};
	adapter.SetSink(std::move(callbacks));
	EXPECT_EQ(Status::SinkRejected, adapter.Register(Target(1)).status);
	EXPECT_EQ(1, original.CloseCount());
	EXPECT_EQ(0, replacement.CloseCount());
	EXPECT_TRUE(adapter.IsRegistered());
	EXPECT_EQ(Status::Updated, adapter.Update(Target(2)).status);
	EXPECT_EQ(Status::Closed, adapter.Close().status);
	EXPECT_EQ(1, replacement.CloseCount());
}

TEST(FrameNativeSurfacePayloadAdapter, OwnerDestructionDuringSubmissionClosesExactlyOnce)
{
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	FakeSink sink;
	auto adapter = std::make_unique<FrameNativeSurfacePayloadAdapter>();
	auto callbacks = sink.Bind();
	callbacks.closeSurface = [owner = adapter.get(), &sink, record = std::move(callbacks.closeSurface)](
		FrameSurfaceId id, std::uint64_t epoch) {
		record(id, epoch);
		owner->SetSink(sink.Bind());
		EXPECT_EQ(EFrameNativeSurfacePayloadStatus::SinkRejected, owner->Register(Target(2)).status);
		EXPECT_FALSE(owner->HasTarget());
	};
	callbacks.submitFrame = [&](const auto& frame) {
		adapter.reset();
		EXPECT_TRUE(frame->IsValid());
		EXPECT_EQ(1, sink.CloseCount());
		return true;
	};
	adapter->SetSink(std::move(callbacks));
	ASSERT_TRUE(adapter->Register(Target(1)).Accepted());
	EXPECT_EQ(EFrameNativeSurfacePayloadStatus::Submitted,
		adapter->Submit(source.Dc(), RECT{ 0, 0, 1, 1 }).status);
	EXPECT_FALSE(adapter);
	EXPECT_EQ(1, sink.CloseCount());
}

} // namespace
} // namespace workbench::rendering
