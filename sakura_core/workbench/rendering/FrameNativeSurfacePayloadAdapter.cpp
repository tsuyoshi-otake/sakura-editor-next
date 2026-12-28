/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <limits>
#include <new>
#include <optional>
#include <utility>

namespace workbench::rendering {

FramePresentationSurfaceSpec FrameNativeSurfacePayloadTarget::Presentation() const noexcept
{
	return { surfaceId, surfaceLifetimeEpoch, deviceEpoch, layoutEpoch,
		width, height, visible && !minimized };
}

bool FrameNativeSurfacePayloadTarget::IsValidIdentity() const noexcept
{
	return displayEpoch != 0 && Presentation().HasIdentity();
}

bool FrameNativeSurfacePayloadTarget::SharesLayout(
	const FrameNativeSurfacePayloadTarget& other) const noexcept
{
	return surfaceId == other.surfaceId && surfaceLifetimeEpoch == other.surfaceLifetimeEpoch
		&& deviceEpoch == other.deviceEpoch && width == other.width && height == other.height
		&& targetWindow == other.targetWindow && visible == other.visible && minimized == other.minimized;
}

bool FrameNativeSurfacePayloadTarget::SameProjection(
	const FrameNativeSurfacePayloadTarget& other) const noexcept
{
	return SharesLayout(other) && displayEpoch == other.displayEpoch && layoutEpoch == other.layoutEpoch
		&& x == other.x && y == other.y;
}

FrameNativeSurfacePayloadTarget FrameNativeSurfacePayloadTarget::WithVisibility(
	bool isVisible, bool isMinimized) const noexcept
{
	return { surfaceId, surfaceLifetimeEpoch, deviceEpoch, displayEpoch,
		layoutEpoch, width, height, targetWindow, x, y, isVisible, isMinimized };
}

std::optional<FrameNativeSurfacePayloadTarget> FrameNativeSurfacePayloadTarget::Resized(
	std::uint32_t newWidth, std::uint32_t newHeight) const noexcept
{
	if (newWidth == width && newHeight == height) return *this;
	if (layoutEpoch == (std::numeric_limits<std::uint64_t>::max)()) return std::nullopt;
	return FrameNativeSurfacePayloadTarget{ surfaceId, surfaceLifetimeEpoch, deviceEpoch, displayEpoch,
		layoutEpoch + 1, newWidth, newHeight, targetWindow, x, y, visible, minimized };
}

std::optional<FrameNativeSurfacePayloadTarget> FrameNativeSurfacePayloadTarget::NextLayout() const noexcept
{
	if (layoutEpoch == (std::numeric_limits<std::uint64_t>::max)()) return std::nullopt;
	return FrameNativeSurfacePayloadTarget{ surfaceId, surfaceLifetimeEpoch, deviceEpoch, displayEpoch,
		layoutEpoch + 1, width, height, targetWindow, x, y, visible, minimized };
}

// A callback can synchronously replace the sink or tear down its UI owner.
// Keep the callback, its registration and its one pending frame alive together
// until the outer call returns, without pinning the window or staging DIB.
class FrameNativeSurfacePayloadAdapter::SinkBinding final {
public:
	explicit SinkBinding(FrameNativeSurfacePayloadSink sink) noexcept
		: m_sink(std::move(sink)) {}

	[[nodiscard]] bool IsRegistered() const noexcept { return m_registration.has_value(); }
	[[nodiscard]] bool IsChanging() const noexcept { return m_changing; }
	[[nodiscard]] const auto& Pending() const noexcept { return m_pending; }
	void ReplacePending(std::shared_ptr<const FrameNativeSurfaceFrame> frame) noexcept
	{
		m_pending = std::move(frame);
	}

	[[nodiscard]] bool Close() noexcept
	{
		m_cancelled = true;
		return RetireRegistration();
	}

	[[nodiscard]] bool Change(const FrameNativeSurfaceRegistration& registration,
		const bool replacing) noexcept
	{
		if (m_changing || !registration.IsValid()) return false;
		if (!replacing && m_registration && SameRegistration(*m_registration, registration)) {
			return true;
		}
		m_changing = true;
		m_cancelled = false;
		const bool ready = !replacing || RetireRegistration();
		const bool updating = IsRegistered();
		const bool accepted = ready && !m_cancelled
			&& platform::foundation::CallbackBoundary::Invoke([&] {
				return updating ? m_sink.updateSurface(registration)
					: m_sink.registerSurface(registration);
			}, []() noexcept { return false; });
		if (accepted && !m_cancelled) {
			m_registration.emplace(registration);
		}
		else if (accepted && !updating) {
			// Close during initial admission had no registration to retire.
			// Balance that late acceptance on the original sink exactly once.
			(void)NotifyClose(registration);
		}
		m_changing = false;
		return accepted && !m_cancelled;
	}

	[[nodiscard]] bool Publish() noexcept
	{
		if (m_publishing || m_changing) return false;
		const auto submitted = m_pending;
		m_publishing = true;
		const bool accepted = platform::foundation::CallbackBoundary::Invoke(
			[&] { return m_sink.submitFrame(submitted); },
			[]() noexcept { return false; });
		FinishSubmission(submitted, accepted);
		return accepted;
	}

private:
	void FinishSubmission(const std::shared_ptr<const FrameNativeSurfaceFrame>& submitted, bool accepted) noexcept
	{
		m_publishing = false;
		// A synchronous sink can discard this payload or capture its replacement.
		// Only acknowledge the frame actually delivered. Retain failures for retry.
		if (accepted && m_pending == submitted) m_pending.reset();
	}

	[[nodiscard]] bool RetireRegistration() noexcept
	{
		m_pending.reset();
		const auto retired = std::exchange(m_registration, std::nullopt);
		return !retired || NotifyClose(*retired);
	}

	[[nodiscard]] bool NotifyClose(const FrameNativeSurfaceRegistration& registration) const noexcept
	{
		return platform::foundation::CallbackBoundary::Try([&] {
			m_sink.closeSurface(registration.presentation.surfaceId,
				registration.presentation.surfaceLifetimeEpoch);
		});
	}

	FrameNativeSurfacePayloadSink m_sink;
	std::optional<FrameNativeSurfaceRegistration> m_registration;
	std::shared_ptr<const FrameNativeSurfaceFrame> m_pending;
	bool m_changing = false;
	bool m_cancelled = false;
	bool m_publishing = false;
};

FrameNativeSurfacePayloadAdapter::~FrameNativeSurfacePayloadAdapter() noexcept
{
	m_destroying = true;
	(void)Close();
}

void FrameNativeSurfacePayloadAdapter::SetSink(
	FrameNativeSurfacePayloadSink sink) noexcept
{
	if (m_destroying) return;
	std::shared_ptr<SinkBinding> replacement;
	if (sink.IsUsable()) {
		try {
			replacement = std::make_shared<SinkBinding>(std::move(sink));
		}
		catch (const std::bad_alloc&) {
			// A detached binding makes the next admission report SinkRejected.
		}
	}
	const auto retired = std::exchange(m_binding, std::move(replacement));
	if (retired) (void)retired->Close();
}

void FrameNativeSurfacePayloadAdapter::DiscardPending() noexcept
{
	if (m_binding) m_binding->ReplacePending({});
}

bool FrameNativeSurfacePayloadAdapter::HasPending() const noexcept
{
	return m_binding && m_binding->Pending() != nullptr;
}

bool FrameNativeSurfacePayloadAdapter::IsRegistered() const noexcept
{
	return m_binding && m_binding->IsRegistered();
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::Register(
	const FrameNativeSurfacePayloadTarget& target) noexcept
{
	if (m_destroying) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	if (!target.IsValidIdentity()
		|| target.width > kMaximumSurfaceDimension
		|| target.height > kMaximumSurfaceDimension) {
		return { EFrameNativeSurfacePayloadStatus::Invalid };
	}

	const bool sameLifetime = HasTarget()
		&& m_target->surfaceId == target.surfaceId
		&& m_target->surfaceLifetimeEpoch == target.surfaceLifetimeEpoch;
	if (sameLifetime) {
		// A zero-sized update is an explicit close of the physical registration.
		// Reopening it with the old lifetime would let a late payload from the
		// previous HWND/layout generation become current again.
		if (!IsRegistered() && (m_target->width == 0 || m_target->height == 0)) {
			return { EFrameNativeSurfacePayloadStatus::Stale };
		}
		return Update(target);
	}
	if (target.surfaceId == m_lastSurfaceId
		&& target.surfaceLifetimeEpoch <= m_lastLifetimeEpoch) {
		return { EFrameNativeSurfacePayloadStatus::Stale };
	}

	const auto binding = m_binding;
	if (binding && binding->IsChanging()) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	m_target.emplace(target);
	m_lastSurfaceId = target.surfaceId;
	m_lastLifetimeEpoch = target.surfaceLifetimeEpoch;
	m_requestId = 0;
	if (target.width == 0 || target.height == 0) {
		if (binding && !binding->Close()) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
		return { EFrameNativeSurfacePayloadStatus::ZeroSized };
	}
	const auto status = VisibilityStatus(target, EFrameNativeSurfacePayloadStatus::Registered);
	if (!binding || !binding->Change(MakeRegistration(target), true)) {
		return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	}
	return { status };
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::Update(
	const FrameNativeSurfacePayloadTarget& target) noexcept
{
	if (!target.IsValidIdentity()
		|| target.width > kMaximumSurfaceDimension
		|| target.height > kMaximumSurfaceDimension) {
		return { EFrameNativeSurfacePayloadStatus::Invalid };
	}
	if (!HasTarget()) return { EFrameNativeSurfacePayloadStatus::NotRegistered };
	if (target.surfaceId != m_target->surfaceId
		|| target.surfaceLifetimeEpoch != m_target->surfaceLifetimeEpoch) {
		return { EFrameNativeSurfacePayloadStatus::Stale };
	}
	if (target.deviceEpoch < m_target->deviceEpoch
		|| target.displayEpoch < m_target->displayEpoch
		|| target.layoutEpoch < m_target->layoutEpoch) {
		return { EFrameNativeSurfacePayloadStatus::Stale };
	}

	const auto binding = m_binding;
	if (binding && binding->IsChanging()) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	if (target.width == 0 || target.height == 0) {
		m_target.emplace(target);
		if (binding && !binding->Close()) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
		return { EFrameNativeSurfacePayloadStatus::ZeroSized };
	}
	if (m_target->width == 0 || m_target->height == 0) {
		return { EFrameNativeSurfacePayloadStatus::Stale };
	}
	const auto staged = target;
	if (!binding || !binding->Change(MakeRegistration(staged), false)) {
		return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	}
	m_target.emplace(staged);
	return { VisibilityStatus(staged, EFrameNativeSurfacePayloadStatus::Updated) };
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::Submit(
	const HDC sourceDc, const RECT& requestedDirtyRect) noexcept
{
	const auto capture = CapturePending(sourceDc, requestedDirtyRect);
	if (capture.status != EFrameNativeSurfacePayloadStatus::Captured) {
		return capture;
	}
	return PublishPending();
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::CapturePending(
	const HDC sourceDc, const RECT& requestedDirtyRect) noexcept
{
	// Each paint boundary supersedes the previous unpublished paint, including
	// a failed/hidden capture. Never let a stale payload cross a later boundary.
	DiscardPending();
	if (!HasTarget() || !IsRegistered()) {
		return { EFrameNativeSurfacePayloadStatus::NotRegistered };
	}
	if (m_target->minimized) return { EFrameNativeSurfacePayloadStatus::Minimized };
	if (!m_target->visible) return { EFrameNativeSurfacePayloadStatus::Hidden };
	if (m_target->width == 0 || m_target->height == 0) {
		return { EFrameNativeSurfacePayloadStatus::ZeroSized };
	}
	if (sourceDc == nullptr) return { EFrameNativeSurfacePayloadStatus::NoSource };

	RECT dirty{};
	if (!ResolveDirtyRect(requestedDirtyRect, m_target->width, m_target->height, dirty)) {
		return { EFrameNativeSurfacePayloadStatus::NoDirtyPixels };
	}
	const auto dirtyWidth = static_cast<std::uint32_t>(dirty.right - dirty.left);
	const auto dirtyHeight = static_cast<std::uint32_t>(dirty.bottom - dirty.top);
	if (dirtyWidth > (std::numeric_limits<std::uint32_t>::max)() / 4u
		|| dirtyHeight > kMaximumPayloadBytes / (static_cast<std::size_t>(dirtyWidth) * 4u)) {
		return { EFrameNativeSurfacePayloadStatus::PayloadTooLarge };
	}
	if (m_requestId == (std::numeric_limits<std::uint64_t>::max)()) {
		return { EFrameNativeSurfacePayloadStatus::RequestExhausted };
	}
	if (!EnsureStaging(m_target->width, m_target->height)) {
		return { EFrameNativeSurfacePayloadStatus::CaptureFailed };
	}
	if (::BitBlt(m_stagingDc, dirty.left, dirty.top,
		dirtyWidth, dirtyHeight, sourceDc, dirty.left, dirty.top, SRCCOPY) == FALSE) {
		return { EFrameNativeSurfacePayloadStatus::CaptureFailed };
	}

	const auto payloadPitch = dirtyWidth * 4u;
	const auto payloadBytes = static_cast<std::size_t>(payloadPitch) * dirtyHeight;
	std::shared_ptr<std::vector<std::uint8_t>> payload;
	try {
		payload = std::make_shared<std::vector<std::uint8_t>>(payloadBytes);
	}
	catch (const std::bad_alloc&) {
		return { EFrameNativeSurfacePayloadStatus::PayloadTooLarge };
	}

	for (std::uint32_t row = 0; row < dirtyHeight; ++row) {
		const auto offset = static_cast<std::size_t>(dirty.top + static_cast<LONG>(row)) * m_stagingPitch
			+ static_cast<std::size_t>(dirty.left) * 4u;
		const auto source = m_stagingPixels.subspan(offset, payloadPitch);
		auto* destination = payload->data() + static_cast<std::size_t>(row) * payloadPitch;
		std::copy(source.begin(), source.end(), destination);
		for (std::uint32_t pixel = 0; pixel < dirtyWidth; ++pixel) {
			destination[pixel * 4u + 3u] = 0xff;
		}
	}

	const FrameNativeSurfaceFrame frame{
		.surfaceId = m_target->surfaceId,
		.surfaceLifetimeEpoch = m_target->surfaceLifetimeEpoch,
		.deviceEpoch = m_target->deviceEpoch,
		.displayEpoch = m_target->displayEpoch,
		.layoutEpoch = m_target->layoutEpoch,
		.requestId = m_requestId + 1,
		.width = m_target->width,
		.height = m_target->height,
		.pitch = payloadPitch,
		.dirtyRect = dirty,
		.compactDirtyPayload = true,
		.pixels = std::move(payload),
	};
	if (!frame.IsValid()) return { EFrameNativeSurfacePayloadStatus::Invalid };

	try {
		m_binding->ReplacePending(std::make_shared<const FrameNativeSurfaceFrame>(frame));
	}
	catch (const std::bad_alloc&) {
		return { EFrameNativeSurfacePayloadStatus::PayloadTooLarge };
	}
	++m_requestId;
	return { EFrameNativeSurfacePayloadStatus::Captured };
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::PublishPending() noexcept
{
	const auto binding = m_binding;
	if (!HasTarget() || !binding || !binding->IsRegistered()) {
		return { EFrameNativeSurfacePayloadStatus::NotRegistered };
	}
	if (!binding->Pending()) {
		return { EFrameNativeSurfacePayloadStatus::NoPending };
	}
	if (m_target->minimized) {
		DiscardPending();
		return { EFrameNativeSurfacePayloadStatus::Minimized };
	}
	if (!m_target->visible) {
		DiscardPending();
		return { EFrameNativeSurfacePayloadStatus::Hidden };
	}
	const auto& frame = *binding->Pending();
	if (frame.surfaceId != m_target->surfaceId
		|| frame.surfaceLifetimeEpoch != m_target->surfaceLifetimeEpoch
		|| frame.deviceEpoch != m_target->deviceEpoch
		|| frame.displayEpoch != m_target->displayEpoch
		|| frame.layoutEpoch != m_target->layoutEpoch
		|| frame.width != m_target->width || frame.height != m_target->height) {
		DiscardPending();
		return { EFrameNativeSurfacePayloadStatus::Stale };
	}
	return { binding->Publish() ? EFrameNativeSurfacePayloadStatus::Submitted
		: EFrameNativeSurfacePayloadStatus::SinkRejected };
}

FrameNativeSurfacePayloadResult FrameNativeSurfacePayloadAdapter::Close() noexcept
{
	if (!HasTarget() && !IsRegistered()) {
		return { EFrameNativeSurfacePayloadStatus::AlreadyClosed };
	}
	const auto binding = m_binding;
	m_target.reset();
	if (binding && !binding->Close()) return { EFrameNativeSurfacePayloadStatus::SinkRejected };
	return { EFrameNativeSurfacePayloadStatus::Closed };
}

bool FrameNativeSurfacePayloadAdapter::EnsureStaging(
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

	const auto nextWidth = std::max(width, m_stagingWidth);
	const auto nextHeight = std::max(height, m_stagingHeight);
	if (nextHeight > (std::numeric_limits<std::size_t>::max)()
		/ (static_cast<std::size_t>(nextWidth) * 4u)) {
		return false;
	}
	if (!m_stagingDc) m_stagingDc = ::CreateCompatibleDC(nullptr);
	if (!m_stagingDc) return false;

	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = static_cast<LONG>(nextWidth);
	info.bmiHeader.biHeight = -static_cast<LONG>(nextHeight);
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	cxx::ResourceHolder<&::DeleteObject, HBITMAP> bitmap(
		::CreateDIBSection(m_stagingDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
	if (!bitmap || bits == nullptr) return false;
	const auto previous = ::SelectObject(m_stagingDc, bitmap);
	if (previous == nullptr || previous == HGDI_ERROR) return false;
	if (!m_stagingOriginalBitmap) {
		m_stagingOriginalBitmap.updateBound(m_stagingDc.get());
		m_stagingOriginalBitmap = previous;
	}
	m_stagingBitmap = std::move(bitmap);
	m_stagingWidth = nextWidth;
	m_stagingHeight = nextHeight;
	m_stagingPitch = nextWidth * 4u;
	m_stagingPixels = { static_cast<const std::uint8_t*>(bits),
		static_cast<std::size_t>(m_stagingPitch) * nextHeight };
	return true;
}

bool FrameNativeSurfacePayloadAdapter::ResolveDirtyRect(
	const RECT& requested, const std::uint32_t width,
	const std::uint32_t height, RECT& dirty) const noexcept
{
	if (requested.left == 0 && requested.top == 0
		&& requested.right == 0 && requested.bottom == 0) {
		return false;
	}
	const RECT full{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
	dirty.left = std::clamp(requested.left, full.left, full.right);
	dirty.top = std::clamp(requested.top, full.top, full.bottom);
	dirty.right = std::clamp(requested.right, full.left, full.right);
	dirty.bottom = std::clamp(requested.bottom, full.top, full.bottom);
	return dirty.left < dirty.right && dirty.top < dirty.bottom;
}

FrameNativeSurfaceRegistration FrameNativeSurfacePayloadAdapter::MakeRegistration(
	const FrameNativeSurfacePayloadTarget& target) const noexcept
{
	const auto presentation = target.Presentation();
	return {
		.presentation = presentation,
		.targetWindow = presentation.visible ? target.targetWindow : nullptr,
		.x = target.x,
		.y = target.y,
	};
}

bool FrameNativeSurfacePayloadAdapter::SameRegistration(
	const FrameNativeSurfaceRegistration& left,
	const FrameNativeSurfaceRegistration& right) noexcept
{
	return left.presentation.SameGeometry(right.presentation)
		&& left.presentation.deviceEpoch == right.presentation.deviceEpoch
		&& left.presentation.layoutEpoch == right.presentation.layoutEpoch
		&& left.presentation.visible == right.presentation.visible
		&& left.targetWindow == right.targetWindow
		&& left.x == right.x && left.y == right.y;
}

EFrameNativeSurfacePayloadStatus FrameNativeSurfacePayloadAdapter::VisibilityStatus(
	const FrameNativeSurfacePayloadTarget& target,
	const EFrameNativeSurfacePayloadStatus visibleStatus) noexcept
{
	if (target.minimized) return EFrameNativeSurfacePayloadStatus::Minimized;
	if (!target.visible) return EFrameNativeSurfacePayloadStatus::Hidden;
	return visibleStatus;
}

} // namespace workbench::rendering
