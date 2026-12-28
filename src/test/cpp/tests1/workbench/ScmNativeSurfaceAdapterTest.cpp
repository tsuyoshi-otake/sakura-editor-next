/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/scm/ScmNativeSurfaceAdapter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace workbench::scm {
namespace {

class TestDib final {
public:
	TestDib(const std::uint32_t width, const std::uint32_t height)
		: m_width(width), m_height(height)
	{
		m_dc = ::CreateCompatibleDC(nullptr);
		if (m_dc == nullptr) return;
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = static_cast<LONG>(width);
		info.bmiHeader.biHeight = -static_cast<LONG>(height);
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		m_bitmap = ::CreateDIBSection(m_dc, &info, DIB_RGB_COLORS,
			&m_bits, nullptr, 0);
		if (m_bitmap == nullptr) return;
		m_oldBitmap = ::SelectObject(m_dc, m_bitmap);
	}

	~TestDib() noexcept
	{
		if (m_dc != nullptr && m_oldBitmap != nullptr) {
			(void)::SelectObject(m_dc, m_oldBitmap);
		}
		if (m_bitmap != nullptr) ::DeleteObject(m_bitmap);
		if (m_dc != nullptr) ::DeleteDC(m_dc);
	}

	TestDib(const TestDib&) = delete;
	TestDib& operator=(const TestDib&) = delete;

	[[nodiscard]] HDC Dc() const noexcept { return m_dc; }
	[[nodiscard]] bool IsValid() const noexcept
	{
		return m_dc != nullptr && m_bitmap != nullptr && m_oldBitmap != nullptr
			&& m_oldBitmap != HGDI_ERROR && m_bits != nullptr;
	}
	[[nodiscard]] std::uint8_t* Pixels() const noexcept
	{
		return static_cast<std::uint8_t*>(m_bits);
	}
	[[nodiscard]] std::uint32_t Width() const noexcept { return m_width; }

private:
	std::uint32_t m_width = 0;
	std::uint32_t m_height = 0;
	HDC m_dc = nullptr;
	HBITMAP m_bitmap = nullptr;
	HGDIOBJ m_oldBitmap = nullptr;
	void* m_bits = nullptr;
};

//! Only the bound sink records events. Failure injections wrap those same
//! callbacks so the test can observe the exact accepted lifetime afterward.
class FakeSink final {
public:
	[[nodiscard]] ScmNativeSurfaceSink Bind()
	{
		return {
			.registerSurface = [this](const ScmNativeSurfaceRegistration& registration) {
				m_registrations.push_back(registration);
				return true;
			},
			.updateSurface = [this](const ScmNativeSurfaceRegistration& registration) {
				m_updates.push_back(registration);
				return true;
			},
			.closeSurface = [this](rendering::FrameSurfaceId id, std::uint64_t lifetime) {
				m_closes.emplace_back(id, lifetime);
			},
			.submitFrame = [this](std::shared_ptr<const ScmNativeSurfaceFrame> frame) {
				m_frames.push_back(std::move(frame));
				return true;
			},
		};
	}

	[[nodiscard]] const auto& Registrations() const noexcept { return m_registrations; }
	[[nodiscard]] const auto& Updates() const noexcept { return m_updates; }
	[[nodiscard]] const auto& Closes() const noexcept { return m_closes; }
	[[nodiscard]] const auto& Frames() const noexcept { return m_frames; }

private:
	std::vector<ScmNativeSurfaceRegistration> m_registrations;
	std::vector<ScmNativeSurfaceRegistration> m_updates;
	std::vector<std::pair<rendering::FrameSurfaceId, std::uint64_t>> m_closes;
	std::vector<std::shared_ptr<const ScmNativeSurfaceFrame>> m_frames;
};

ScmNativeSurfaceTarget Target(std::uint64_t lifetime, bool visible = true)
{
	return {
		.surfaceId = 0x102,
		.surfaceLifetimeEpoch = lifetime,
		.deviceEpoch = 4,
		.layoutEpoch = 9,
		.visible = visible,
	};
}

TEST(ScmNativeSurfaceAdapter, CapturesOnlyDirtyPixelsAsImmutableBgra)
{
	TestDib source(8, 6);
	ASSERT_TRUE(source.IsValid());
	for (std::uint32_t y = 0; y < 6; ++y) {
		for (std::uint32_t x = 0; x < 8; ++x) {
			auto* pixel = source.Pixels() + (y * source.Width() + x) * 4u;
			pixel[0] = static_cast<std::uint8_t>(x + 10);
			pixel[1] = static_cast<std::uint8_t>(y + 20);
			pixel[2] = static_cast<std::uint8_t>(x + y + 30);
			pixel[3] = 0;
		}
	}

	FakeSink sink;
	ScmNativeSurfacePayloadAdapter adapter;
	adapter.SetSink(sink.Bind());
	ASSERT_TRUE(adapter.SetTarget(Target(1)));
	adapter.CaptureAndSubmit(nullptr, source.Dc(), RECT{});
	adapter.CaptureBitmap(source.Dc(), RECT{}, 8, 0);
	EXPECT_FALSE(adapter.IsRegistered());
	EXPECT_EQ(1u, adapter.NextRequestId());
	adapter.CaptureBitmap(source.Dc(), RECT{ 2, 1, 5, 3 }, 8, 6);

	ASSERT_EQ(1u, sink.Frames().size());
	const auto& frame = *sink.Frames().back();
	EXPECT_TRUE(frame.IsValid());
	EXPECT_EQ(8u, frame.width);
	EXPECT_EQ(6u, frame.height);
	EXPECT_EQ(2, frame.dirtyRect.left);
	EXPECT_EQ(1, frame.dirtyRect.top);
	EXPECT_EQ(5, frame.dirtyRect.right);
	EXPECT_EQ(3, frame.dirtyRect.bottom);
	EXPECT_EQ(3u, frame.payloadWidth);
	EXPECT_EQ(2u, frame.payloadHeight);
	EXPECT_EQ(3u * 2u * 4u, frame.pixels->size());
	EXPECT_EQ(1u, frame.surfaceLifetimeEpoch);
	EXPECT_EQ(4u, frame.deviceEpoch);
	EXPECT_EQ(9u, frame.layoutEpoch);
	EXPECT_EQ(1u, frame.requestId);
	for (std::uint32_t y = 0; y < frame.payloadHeight; ++y) {
		for (std::uint32_t x = 0; x < frame.payloadWidth; ++x) {
			const auto* pixel = frame.pixels->data() + (y * frame.payloadWidth + x) * 4u;
			EXPECT_EQ(static_cast<std::uint8_t>(x + 2 + 10), pixel[0]);
			EXPECT_EQ(static_cast<std::uint8_t>(y + 1 + 20), pixel[1]);
			EXPECT_EQ(static_cast<std::uint8_t>(x + 2 + y + 1 + 30), pixel[2]);
			EXPECT_EQ(0xff, pixel[3]);
		}
	}

	// A second dirty region replaces no pixels outside its own compact payload.
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 1, 1 }, 8, 6);
	ASSERT_EQ(2u, sink.Frames().size());
	EXPECT_EQ(1u, sink.Frames().back()->payloadWidth);
	EXPECT_EQ(1u, sink.Frames().back()->payloadHeight);
	EXPECT_EQ(4u, sink.Frames().back()->pixels->size());
	EXPECT_EQ(2u, sink.Frames().back()->requestId);

	TestDib resized(9, 6);
	ASSERT_TRUE(resized.IsValid());
	adapter.CaptureBitmap(resized.Dc(), RECT{ 1, 1, 3, 2 }, 9, 6);
	ASSERT_EQ(1u, sink.Updates().size());
	EXPECT_GT(sink.Updates().back().layoutEpoch, 9u);

	// The sink may retain the immutable payload and then fail. A nested
	// capture must neither overwrite the staging DIB nor submit another frame.
	const auto next = adapter.NextRequestId();
	int attempts = 0;
	auto uncertain = sink.Bind();
	uncertain.submitFrame = [&, record = std::move(uncertain.submitFrame)](
		std::shared_ptr<const ScmNativeSurfaceFrame> submitted) {
		EXPECT_TRUE(record(std::move(submitted)));
		if (++attempts == 1) {
			adapter.CaptureBitmap(resized.Dc(), RECT{}, 9, 6);
			throw std::runtime_error("submission outcome unknown");
		}
		return false;
	};
	adapter.SetSink(std::move(uncertain));
	adapter.CaptureBitmap(source.Dc(), RECT{ 2, 1, 3, 2 }, 8, 6);
	ASSERT_EQ(1, attempts);
	const auto retained = sink.Frames().back();
	EXPECT_EQ(next, retained->requestId);
	EXPECT_TRUE(retained->IsValid());
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 1, 1 }, 8, 6);
	EXPECT_EQ(2, attempts);
	EXPECT_EQ(next + 1, sink.Frames().back()->requestId);
	EXPECT_EQ(next + 2, adapter.NextRequestId());
	EXPECT_EQ(12, retained->pixels->at(0));
	EXPECT_EQ(10, sink.Frames().back()->pixels->at(0));
}

TEST(ScmNativeSurfaceAdapter, ClosesAndRejectsRecycledLifetime)
{
	TestDib source(2, 2);
	ASSERT_TRUE(source.IsValid());
	FakeSink sink;
	FakeSink replacement;
	ScmNativeSurfacePayloadAdapter adapter;
	adapter.SetSink(sink.Bind());
	ASSERT_TRUE(adapter.SetTarget(Target(7)));
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 2, 2 }, 2, 2);
	ASSERT_EQ(1u, sink.Frames().size());

	ASSERT_TRUE(adapter.SetTarget(Target(8)));
	EXPECT_EQ(1u, sink.Closes().size());
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 1, 1 }, 2, 2);
	ASSERT_EQ(2u, sink.Frames().size());
	EXPECT_EQ(8u, sink.Frames().back()->surfaceLifetimeEpoch);
	EXPECT_EQ(2u, sink.Registrations().size());

	EXPECT_FALSE(adapter.SetTarget(Target(7)));
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 1, 1 }, 2, 2);
	ASSERT_EQ(3u, sink.Frames().size());
	EXPECT_EQ(8u, sink.Frames().back()->surfaceLifetimeEpoch);

	adapter.ClearTarget();
	EXPECT_EQ(2u, sink.Closes().size());
	adapter.CaptureBitmap(source.Dc(), RECT{ 0, 0, 1, 1 }, 2, 2);
	EXPECT_EQ(3u, sink.Frames().size());

	// First admission fails, then the sink is replaced before it acknowledges
	// the registration. Only the old sink can close that accepted lifetime.
	auto next = replacement.Bind();
	next.closeSurface = [&, record = std::move(next.closeSurface)](
		rendering::FrameSurfaceId id, std::uint64_t lifetime) {
		record(id, lifetime);
		EXPECT_EQ(9u, lifetime);
		EXPECT_FALSE(adapter.IsRegistered());
		if (replacement.Closes().size() == 1u) adapter.ClearTarget();
		throw std::runtime_error("close failed");
	};
	int hideAttempts = 0;
	next.updateSurface = [&, record = std::move(next.updateSurface)](const ScmNativeSurfaceRegistration& registration) {
		if (!registration.visible && ++hideAttempts == 1) throw std::runtime_error("hide failed");
		return record(registration);
	};
	auto retiring = sink.Bind();
	int registrations = 0;
	retiring.registerSurface = [&, record = std::move(retiring.registerSurface)](
		const ScmNativeSurfaceRegistration& registration) {
		if (++registrations == 1) throw std::runtime_error("register failed");
		adapter.SetSink(next);
		return record(registration);
	};
	adapter.SetSink(std::move(retiring));
	ASSERT_TRUE(adapter.SetTarget(Target(9)));
	adapter.CaptureBitmap(source.Dc(), RECT{}, 2, 2);
	EXPECT_FALSE(adapter.IsRegistered());
	EXPECT_EQ(2u, sink.Closes().size());
	adapter.CaptureBitmap(source.Dc(), RECT{}, 2, 2);
	EXPECT_FALSE(adapter.IsRegistered());
	ASSERT_EQ(3u, sink.Closes().size());
	EXPECT_EQ(Target(9).surfaceId, sink.Closes().back().first);
	EXPECT_EQ(9u, sink.Closes().back().second);
	EXPECT_EQ(3u, sink.Frames().size());
	EXPECT_TRUE(replacement.Frames().empty());
	adapter.CaptureBitmap(source.Dc(), RECT{}, 2, 2);
	ASSERT_TRUE(adapter.IsRegistered());
	ASSERT_EQ(1u, replacement.Frames().size());

	// An unacknowledged hide remains retryable without recycling the lifetime.
	const auto hidden = Target(9, false);
	EXPECT_TRUE(adapter.SetTarget(hidden));
	adapter.CaptureBitmap(source.Dc(), RECT{}, 2, 2);
	EXPECT_EQ(1u, replacement.Frames().size());
	EXPECT_TRUE(adapter.SetTarget(hidden));
	EXPECT_EQ(2, hideAttempts);
	ASSERT_EQ(1u, replacement.Registrations().size());
	ASSERT_EQ(1u, replacement.Updates().size());
	EXPECT_FALSE(replacement.Updates().back().visible);
	EXPECT_TRUE(adapter.IsRegistered());
	adapter.ClearTarget();
	adapter.ClearTarget();
	EXPECT_EQ(1u, replacement.Closes().size());
	EXPECT_FALSE(adapter.HasTarget());
	EXPECT_FALSE(adapter.IsRegistered());
	EXPECT_FALSE(adapter.SetTarget(Target(9)));
}

} // namespace
} // namespace workbench::scm
