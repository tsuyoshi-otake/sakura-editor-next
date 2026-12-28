/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/ScmNativeSurfaceAdapter.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace workbench::scm {
namespace {

using platform::foundation::CallbackBoundary;

constexpr std::uint32_t kMaximumSurfaceDimension = 32768;
constexpr std::size_t kMaximumPayloadBytes = 64u * 1024u * 1024u;

[[nodiscard]] std::uint64_t NextEpoch(const std::uint64_t value) noexcept
{
	return value == (std::numeric_limits<std::uint64_t>::max)() ? value : value + 1;
}

[[nodiscard]] bool SameTarget(
	const ScmNativeSurfaceTarget& left, const ScmNativeSurfaceTarget& right) noexcept
{
	return left.surfaceId == right.surfaceId
		&& left.surfaceLifetimeEpoch == right.surfaceLifetimeEpoch
		&& left.deviceEpoch == right.deviceEpoch
		&& left.layoutEpoch == right.layoutEpoch
		&& left.targetWindow == right.targetWindow
		&& left.x == right.x && left.y == right.y
		&& left.visible == right.visible;
}

[[nodiscard]] bool SameRegistration(
	const ScmNativeSurfaceRegistration& left,
	const ScmNativeSurfaceRegistration& right) noexcept
{
	return left.surfaceId == right.surfaceId
		&& left.surfaceLifetimeEpoch == right.surfaceLifetimeEpoch
		&& left.deviceEpoch == right.deviceEpoch
		&& left.layoutEpoch == right.layoutEpoch
		&& left.width == right.width
		&& left.height == right.height
		&& left.targetWindow == right.targetWindow
		&& left.x == right.x
		&& left.y == right.y
		&& left.visible == right.visible;
}

} // namespace

bool ScmNativeSurfaceFrame::IsValid() const noexcept
{
	if (surfaceId == 0 || surfaceLifetimeEpoch == 0 || deviceEpoch == 0
		|| layoutEpoch == 0 || requestId == 0 || width == 0 || height == 0
		|| width > kMaximumSurfaceDimension || height > kMaximumSurfaceDimension
		|| !pixels || payloadWidth == 0 || payloadHeight == 0
		|| payloadWidth > kMaximumSurfaceDimension || payloadHeight > kMaximumSurfaceDimension
		|| payloadWidth > (std::numeric_limits<std::uint32_t>::max)() / 4u
		|| payloadPitch < payloadWidth * 4u) {
		return false;
	}
	const RECT full{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
	if (dirtyRect.left < full.left || dirtyRect.top < full.top
		|| dirtyRect.right > full.right || dirtyRect.bottom > full.bottom
		|| dirtyRect.left >= dirtyRect.right || dirtyRect.top >= dirtyRect.bottom) {
		return false;
	}
	if (static_cast<std::uint32_t>(dirtyRect.right - dirtyRect.left) != payloadWidth
		|| static_cast<std::uint32_t>(dirtyRect.bottom - dirtyRect.top) != payloadHeight) {
		return false;
	}
	if (payloadHeight > (std::numeric_limits<std::size_t>::max)() / payloadPitch) {
		return false;
	}
	return static_cast<std::size_t>(payloadPitch) * payloadHeight <= pixels->size()
		&& static_cast<std::size_t>(payloadPitch) * payloadHeight <= kMaximumPayloadBytes;
}

ScmNativeSurfacePayloadAdapter::~ScmNativeSurfacePayloadAdapter() noexcept
{
	ClearTarget();
	ResetStaging();
}

void ScmNativeSurfacePayloadAdapter::SetSink(ScmNativeSurfaceSink sink) noexcept
{
	Sink replacement;
	if (sink.IsUsable()) {
		// An unusable or unretainable sink leaves the normal CPU fallback active.
		replacement = CallbackBoundary::Invoke([&] {
			return std::make_shared<const ScmNativeSurfaceSink>(std::move(sink));
		}, []() noexcept { return Sink{}; });
	}
	CloseRegistered(std::exchange(m_sink, std::move(replacement)));
}

bool ScmNativeSurfacePayloadAdapter::SetTarget(
	const ScmNativeSurfaceTarget& target) noexcept
{
	if (target.surfaceId == 0 || target.surfaceLifetimeEpoch == 0) {
		ClearTarget();
		return false;
	}

	const bool sameLifetime = m_target
		&& m_target->surfaceId == target.surfaceId
		&& m_target->surfaceLifetimeEpoch == target.surfaceLifetimeEpoch;
	if (!sameLifetime && target.surfaceId == m_lastSurfaceId
		&& target.surfaceLifetimeEpoch <= m_lastLifetimeEpoch) {
		return false;
	}

	m_target.emplace(ScmNativeSurfaceTarget{
		.surfaceId = target.surfaceId, .surfaceLifetimeEpoch = target.surfaceLifetimeEpoch,
		.deviceEpoch = std::max<std::uint64_t>(1, target.deviceEpoch),
		.layoutEpoch = std::max<std::uint64_t>(1, target.layoutEpoch),
		.targetWindow = target.targetWindow, .x = target.x, .y = target.y, .visible = target.visible,
	});
	m_lastSurfaceId = m_target->surfaceId;
	m_lastLifetimeEpoch = m_target->surfaceLifetimeEpoch;
	m_layoutEpoch = std::max(m_layoutEpoch, m_target->layoutEpoch);

	// A hidden target is still registered as a logical surface, but its native
	// HWND is withdrawn by the update. This lets the presentation owner release
	// the visual without reusing a lifetime epoch.
	if (!sameLifetime) CloseRegistered(m_sink);
	else if (m_registration && m_target && !m_target->visible) HideRegisteredTarget();
	return true;
}

void ScmNativeSurfacePayloadAdapter::ClearTarget() noexcept
{
	m_target.reset();
	CloseRegistered(m_sink);
}

void ScmNativeSurfacePayloadAdapter::CloseRegistered(Sink sink) noexcept
{
	// Retire the local lifetime first. A reentrant clear must not close twice,
	// and a failed asynchronous close must not resurrect the registration.
	if (!m_registration) return;
	const auto registration = *m_registration;
	m_registration.reset();
	CloseSurface(sink, registration);
}

void ScmNativeSurfacePayloadAdapter::CloseSurface(
	const Sink& sink, const ScmNativeSurfaceRegistration& registration) noexcept
{
	const bool nested = std::exchange(m_callingSink, true);
	(void)CallbackBoundary::Try([&] {
		sink->closeSurface(registration.surfaceId, registration.surfaceLifetimeEpoch);
	});
	m_callingSink = nested;
}

void ScmNativeSurfacePayloadAdapter::HideRegisteredTarget() noexcept
{
	if (!m_registration || !m_registration->visible) return;
	const auto& previous = *m_registration;
	// Capture the identity and extent before calling the sink. On rejection
	// the visible registration remains live, so another hide can retry it.
	(void)EnsureRegistration({
		.surfaceId = previous.surfaceId, .surfaceLifetimeEpoch = previous.surfaceLifetimeEpoch,
		.deviceEpoch = previous.deviceEpoch, .layoutEpoch = previous.layoutEpoch,
		.width = previous.width, .height = previous.height,
		.targetWindow = nullptr, .x = previous.x, .y = previous.y, .visible = false,
	});
}

void ScmNativeSurfacePayloadAdapter::ResetStaging() noexcept
{
	if (m_stagingDc != nullptr && m_stagingOriginalBitmap != nullptr) {
		(void)::SelectObject(m_stagingDc, m_stagingOriginalBitmap);
	}
	if (m_stagingBitmap != nullptr) ::DeleteObject(m_stagingBitmap);
	if (m_stagingDc != nullptr) ::DeleteDC(m_stagingDc);
	m_stagingDc = nullptr;
	m_stagingBitmap = nullptr;
	m_stagingOriginalBitmap = nullptr;
	m_stagingBits = nullptr;
	m_stagingWidth = 0;
	m_stagingHeight = 0;
	m_stagingPitch = 0;
}

bool ScmNativeSurfacePayloadAdapter::EnsureStaging(
	const std::uint32_t width, const std::uint32_t height) noexcept
{
	if (width == 0 || height == 0 || width > kMaximumSurfaceDimension
		|| height > kMaximumSurfaceDimension
		|| width > (std::numeric_limits<std::uint32_t>::max)() / 4u) {
		return false;
	}
	if (m_stagingDc != nullptr && m_stagingBitmap != nullptr
		&& width <= m_stagingWidth && height <= m_stagingHeight) {
		return true;
	}

	const std::uint32_t nextWidth = std::max(width, m_stagingWidth);
	const std::uint32_t nextHeight = std::max(height, m_stagingHeight);
	if (nextHeight > (std::numeric_limits<std::size_t>::max)()
		/ (static_cast<std::size_t>(nextWidth) * 4u)) {
		return false;
	}
	HDC dc = m_stagingDc;
	if (dc == nullptr) dc = ::CreateCompatibleDC(nullptr);
	if (dc == nullptr) return false;

	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = static_cast<LONG>(nextWidth);
	info.bmiHeader.biHeight = -static_cast<LONG>(nextHeight);
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	const HBITMAP bitmap = ::CreateDIBSection(dc, &info, DIB_RGB_COLORS,
		&bits, nullptr, 0);
	if (bitmap == nullptr || bits == nullptr) {
		if (bitmap != nullptr) ::DeleteObject(bitmap);
		if (m_stagingDc == nullptr) ::DeleteDC(dc);
		return false;
	}
	const HGDIOBJ previous = ::SelectObject(dc, bitmap);
	if (previous == nullptr || previous == HGDI_ERROR) {
		::DeleteObject(bitmap);
		if (m_stagingDc == nullptr) ::DeleteDC(dc);
		return false;
	}
	if (m_stagingDc == nullptr) {
		m_stagingDc = dc;
		m_stagingOriginalBitmap = previous;
	}
	else if (m_stagingBitmap != nullptr) {
		::DeleteObject(m_stagingBitmap);
	}
	m_stagingBitmap = bitmap;
	m_stagingBits = bits;
	m_stagingWidth = nextWidth;
	m_stagingHeight = nextHeight;
	m_stagingPitch = nextWidth * 4u;
	return true;
}

//! A paint call borrows these values only until BitBlt and origin mapping
//! have completed. No callback retains the source window or its DC.
struct ScmNativeSurfacePayloadAdapter::CaptureSource final {
	CaptureSource(cxx::WindowMessage::Handle sourceWindow, HDC sourceDc,
		std::uint32_t sourceWidth, std::uint32_t sourceHeight) noexcept
		: window(sourceWindow), dc(sourceDc), width(sourceWidth), height(sourceHeight) {}

	const cxx::WindowMessage::Handle window;
	const HDC dc;
	const std::uint32_t width;
	const std::uint32_t height;

	[[nodiscard]] POINT OriginIn(cxx::WindowMessage::Handle target) const noexcept
	{
		POINT origin{};
		if (window && target && ::IsWindow(window) && ::IsWindow(target)
			&& ::MapWindowPoints(window, target, &origin, 1) != 0) return origin;
		return {};
	}
};

bool ScmNativeSurfacePayloadAdapter::ResolveDirtyRect(
	const RECT& requested, const std::uint32_t width,
	const std::uint32_t height, RECT& dirty) const noexcept
{
	const RECT full{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
	if (requested.left == 0 && requested.top == 0
		&& requested.right == 0 && requested.bottom == 0) {
		dirty = full;
		return true;
	}
	dirty.left = std::clamp(requested.left, full.left, full.right);
	dirty.top = std::clamp(requested.top, full.top, full.bottom);
	dirty.right = std::clamp(requested.right, full.left, full.right);
	dirty.bottom = std::clamp(requested.bottom, full.top, full.bottom);
	return dirty.left < dirty.right && dirty.top < dirty.bottom;
}

ScmNativeSurfaceRegistration ScmNativeSurfacePayloadAdapter::ResolveRegistration(
	const CaptureSource& source) noexcept
{
	const auto& target = *m_target;
	const auto window = target.visible ? target.targetWindow : nullptr;
	const auto origin = source.OriginIn(window);
	const auto x = target.x + origin.x;
	const auto y = target.y + origin.y;
	m_layoutEpoch = std::max(m_layoutEpoch, target.layoutEpoch);
	if (m_registration) {
		const auto& previous = *m_registration;
		const bool changed = previous.width != source.width || previous.height != source.height
			|| previous.targetWindow != window || previous.x != x || previous.y != y
			|| previous.deviceEpoch != target.deviceEpoch || previous.visible != target.visible;
		m_layoutEpoch = std::max(m_layoutEpoch, changed ? NextEpoch(previous.layoutEpoch) : previous.layoutEpoch);
	}
	return {
		.surfaceId = target.surfaceId, .surfaceLifetimeEpoch = target.surfaceLifetimeEpoch,
		.deviceEpoch = target.deviceEpoch, .layoutEpoch = m_layoutEpoch,
		.width = source.width, .height = source.height,
		.targetWindow = window, .x = x, .y = y, .visible = target.visible,
	};
}

bool ScmNativeSurfacePayloadAdapter::EnsureRegistration(
	const ScmNativeSurfaceRegistration& registration) noexcept
{
	if (!registration.IsValid() || !m_target || !m_sink || m_callingSink) return false;
	if (m_registration && SameRegistration(*m_registration, registration)) return true;
	const auto sink = m_sink;
	const auto target = *m_target;
	const bool creating = !m_registration;
	m_callingSink = true;
	const bool accepted = CallbackBoundary::Invoke([&] {
		return creating ? sink->registerSurface(registration) : sink->updateSurface(registration);
	}, []() noexcept { return false; });
	m_callingSink = false;

	if (sink != m_sink || !m_target || target.surfaceId != m_target->surfaceId
		|| target.surfaceLifetimeEpoch != m_target->surfaceLifetimeEpoch) {
		// Existing registrations were closed by the reentrant setter. An
		// accepted first registration was unknown to it and still needs a close.
		if (creating && accepted) CloseSurface(sink, registration);
		return false;
	}
	if (accepted) m_registration.emplace(registration);
	if (!SameTarget(target, *m_target)) {
		if (!m_target->visible && registration.visible) HideRegisteredTarget();
		return false;
	}
	return accepted;
}

void ScmNativeSurfacePayloadAdapter::CaptureAndSubmit(
	cxx::WindowMessage::Handle sourceWindow, HDC sourceDc, const RECT& dirtyRect) noexcept
{
	if (!m_target || !m_target->visible || !m_sink || m_callingSink || !sourceDc
		|| !sourceWindow || !::IsWindow(sourceWindow)) return;
	RECT client{};
	if (!::GetClientRect(sourceWindow, &client)) return;
	Capture({ sourceWindow, sourceDc,
		static_cast<std::uint32_t>(std::max<LONG>(0, client.right - client.left)),
		static_cast<std::uint32_t>(std::max<LONG>(0, client.bottom - client.top)) }, dirtyRect);
}

void ScmNativeSurfacePayloadAdapter::CaptureBitmap(
	HDC sourceDc, const RECT& dirtyRect, std::uint32_t width, std::uint32_t height) noexcept
{
	Capture({ nullptr, sourceDc, width, height }, dirtyRect);
}

void ScmNativeSurfacePayloadAdapter::Capture(const CaptureSource& source, const RECT& dirtyRect) noexcept
{
	if (!m_target || !m_target->visible || !source.dc || !m_sink || m_callingSink
		|| m_requestId == (std::numeric_limits<std::uint64_t>::max)()) return;
	const auto width = source.width;
	const auto height = source.height;
	if (!width || !height || width > kMaximumSurfaceDimension || height > kMaximumSurfaceDimension) return;
	RECT dirty{};
	if (!ResolveDirtyRect(dirtyRect, width, height, dirty)) return;
	const int dirtyWidth = dirty.right - dirty.left;
	const int dirtyHeight = dirty.bottom - dirty.top;
	if (dirtyWidth <= 0 || dirtyHeight <= 0
		|| static_cast<std::size_t>(dirtyWidth) > kMaximumPayloadBytes
		/ (static_cast<std::size_t>(dirtyHeight) * 4u)) return;
	if (!EnsureStaging(width, height)) return;
	if (!::BitBlt(m_stagingDc, dirty.left, dirty.top, dirtyWidth, dirtyHeight,
		source.dc, dirty.left, dirty.top, SRCCOPY)) return;

	const auto registration = ResolveRegistration(source);
	if (!EnsureRegistration(registration)) return;

	const std::uint32_t payloadWidth = static_cast<std::uint32_t>(dirtyWidth);
	const std::uint32_t payloadHeight = static_cast<std::uint32_t>(dirtyHeight);
	const std::uint32_t payloadPitch = payloadWidth * 4u;
	const std::size_t payloadBytes = static_cast<std::size_t>(payloadPitch) * payloadHeight;
	// Finish the immutable payload before consuming a request id. A rejected
	// or throwing submit may already have retained it, so never replay that id.
	const auto frame = CallbackBoundary::Invoke([&] {
		auto payload = std::make_shared<std::vector<std::uint8_t>>(payloadBytes);
		const auto* sourcePixels = static_cast<const std::uint8_t*>(m_stagingBits);
		for (std::uint32_t row = 0; row < payloadHeight; ++row) {
			const auto* rowSource = sourcePixels
				+ static_cast<std::size_t>(dirty.top + static_cast<LONG>(row)) * m_stagingPitch
				+ static_cast<std::size_t>(dirty.left) * 4u;
			auto* destination = payload->data() + static_cast<std::size_t>(row) * payloadPitch;
			std::copy_n(rowSource, payloadPitch, destination);
			for (std::uint32_t pixel = 0; pixel < payloadWidth; ++pixel) {
				destination[pixel * 4u + 3u] = 0xff;
			}
		}
		return std::make_shared<const ScmNativeSurfaceFrame>(ScmNativeSurfaceFrame{
			.surfaceId = registration.surfaceId,
			.surfaceLifetimeEpoch = registration.surfaceLifetimeEpoch,
			.deviceEpoch = registration.deviceEpoch,
			.layoutEpoch = registration.layoutEpoch,
			.requestId = m_requestId + 1,
			.width = width,
			.height = height,
			.dirtyRect = dirty,
			.payloadWidth = payloadWidth,
			.payloadHeight = payloadHeight,
			.payloadPitch = payloadPitch,
			.pixels = std::move(payload),
		});
	}, []() noexcept { return std::shared_ptr<const ScmNativeSurfaceFrame>{}; });
	if (!frame || !frame->IsValid()) return;
	const auto sink = m_sink;
	m_requestId = frame->requestId;
	m_callingSink = true;
	(void)CallbackBoundary::Try([&] { (void)sink->submitFrame(frame); });
	m_callingSink = false;
	if (m_registration && m_target && !m_target->visible) HideRegisteredTarget();
}

} // namespace workbench::scm
