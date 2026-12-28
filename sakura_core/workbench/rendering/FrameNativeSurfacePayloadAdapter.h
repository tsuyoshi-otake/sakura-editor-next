/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/rendering/FramePresentationOwner.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"

#include <Windows.h>

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace workbench::rendering {

//! Terminal outcomes for a retained-paint native surface hook.
enum class EFrameNativeSurfacePayloadStatus : std::uint8_t {
	Registered,
	Updated,
	Captured,
	Submitted,
	Closed,
	AlreadyClosed,
	Hidden,
	Minimized,
	ZeroSized,
	Invalid,
	Stale,
	NotRegistered,
	NoSource,
	NoDirtyPixels,
	NoPending,
	SinkRejected,
	CaptureFailed,
	PayloadTooLarge,
	RequestExhausted,
};

struct FrameNativeSurfacePayloadResult final {
	// A completed operation keeps its own outcome even across a reentrant
	// replacement of the registration or the pending payload.
	const EFrameNativeSurfacePayloadStatus status = EFrameNativeSurfacePayloadStatus::Invalid;

	[[nodiscard]] constexpr bool Accepted() const noexcept
	{
		return status == EFrameNativeSurfacePayloadStatus::Registered
			|| status == EFrameNativeSurfacePayloadStatus::Updated
			|| status == EFrameNativeSurfacePayloadStatus::Captured
			|| status == EFrameNativeSurfacePayloadStatus::Submitted
			|| status == EFrameNativeSurfacePayloadStatus::Closed
			|| status == EFrameNativeSurfacePayloadStatus::AlreadyClosed
			|| status == EFrameNativeSurfacePayloadStatus::Hidden
			|| status == EFrameNativeSurfacePayloadStatus::Minimized
			|| status == EFrameNativeSurfacePayloadStatus::ZeroSized;
	}
};

//! UI-owned projection metadata for one retained paint surface.
//!
//! The target HWND is borrowed and may be null for a fallback-only sink. A
//! zero-sized target is represented explicitly and never reaches the native
//! registration sink. `displayEpoch` fences payloads against a newer display
//! or compositor observation supplied by the caller.
struct FrameNativeSurfacePayloadTarget final {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const std::uint64_t displayEpoch = 0;
	const std::uint64_t layoutEpoch = 0;
	const std::uint32_t width = 0;
	const std::uint32_t height = 0;
	const cxx::WindowMessage::Handle targetWindow = nullptr;
	const LONG x = 0;
	const LONG y = 0;
	const bool visible = false;
	const bool minimized = false;

	[[nodiscard]] FramePresentationSurfaceSpec Presentation() const noexcept;
	[[nodiscard]] bool IsValidIdentity() const noexcept;

	//! Clock and visual offsets may change without reflowing a retained surface.
	[[nodiscard]] bool SharesLayout(const FrameNativeSurfacePayloadTarget& other) const noexcept;
	[[nodiscard]] bool SameProjection(const FrameNativeSurfacePayloadTarget& other) const noexcept;
	[[nodiscard]] FrameNativeSurfacePayloadTarget WithVisibility(
		bool isVisible, bool isMinimized) const noexcept;
	//! A changed extent advances the layout fence once. Exhaustion leaves
	//! the last valid projection and its pending frame intact.
	[[nodiscard]] std::optional<FrameNativeSurfacePayloadTarget> Resized(
		std::uint32_t newWidth, std::uint32_t newHeight) const noexcept;
	[[nodiscard]] std::optional<FrameNativeSurfacePayloadTarget> NextLayout() const noexcept;
};

//! Asynchronous presentation callbacks. They must enqueue and return; the
//! retained-paint adapter never calls a GPU API, waits, joins, or owns HWNDs.
struct FrameNativeSurfacePayloadSink final {
	std::function<bool(const FrameNativeSurfaceRegistration&)> registerSurface;
	std::function<bool(const FrameNativeSurfaceRegistration&)> updateSurface;
	std::function<void(FrameSurfaceId, std::uint64_t)> closeSurface;
	std::function<bool(std::shared_ptr<const FrameNativeSurfaceFrame>)> submitFrame;

	[[nodiscard]] bool IsUsable() const noexcept
	{
		return static_cast<bool>(registerSurface)
			&& static_cast<bool>(updateSurface)
			&& static_cast<bool>(closeSurface)
			&& static_cast<bool>(submitFrame);
	}
};

//! Extracts one dirty rectangle from a retained GDI paint boundary.
//!
//! The adapter is UI-thread-owned. It reuses one staging DIB across paints,
//! BitBlt-captures only the requested rectangle, and allocates an immutable
//! compact BGRA vector whose size is O(dirty pixels), not O(surface pixels).
//! CapturePending replaces one unpublished payload at most; PublishPending is
//! the only operation that calls the nonblocking sink. All epoch and visibility
//! checks are local and synchronous; the sink is the only external boundary.
class FrameNativeSurfacePayloadAdapter final {
public:
	FrameNativeSurfacePayloadAdapter() = default;
	explicit FrameNativeSurfacePayloadAdapter(FrameSurfaceId surfaceId) noexcept
		: m_lastSurfaceId(surfaceId)
	{
	}
	~FrameNativeSurfacePayloadAdapter() noexcept;
	FrameNativeSurfacePayloadAdapter(const FrameNativeSurfacePayloadAdapter&) = delete;
	FrameNativeSurfacePayloadAdapter& operator=(const FrameNativeSurfacePayloadAdapter&) = delete;
	FrameNativeSurfacePayloadAdapter(FrameNativeSurfacePayloadAdapter&&) = delete;
	FrameNativeSurfacePayloadAdapter& operator=(FrameNativeSurfacePayloadAdapter&&) = delete;

	void SetSink(FrameNativeSurfacePayloadSink sink) noexcept;
	[[nodiscard]] FrameNativeSurfacePayloadResult Register(
		const FrameNativeSurfacePayloadTarget& target) noexcept;
	[[nodiscard]] FrameNativeSurfacePayloadResult Update(
		const FrameNativeSurfacePayloadTarget& target) noexcept;
	//! Captures one dirty rectangle into the bounded latest-wins mailbox.
	//! No sink callback is made by this method.
	[[nodiscard]] FrameNativeSurfacePayloadResult CapturePending(
		HDC sourceDc, const RECT& dirtyRect) noexcept;
	//! Publishes the most recently captured immutable payload. The sink must be
	//! nonblocking. A rejected payload remains available for a later retry
	//! unless a reentrant capture, discard or close has superseded it.
	[[nodiscard]] FrameNativeSurfacePayloadResult PublishPending() noexcept;
	[[nodiscard]] FrameNativeSurfacePayloadResult Submit(
		HDC sourceDc, const RECT& dirtyRect) noexcept;
	//! Detach before notification. If the sink throws, the return status is
	//! SinkRejected and the retired registration still stays closed locally.
	[[nodiscard]] FrameNativeSurfacePayloadResult Close() noexcept;
	//! Discards the currently captured payload without calling the sink.
	void DiscardPending() noexcept;
	[[nodiscard]] bool HasPending() const noexcept;

	[[nodiscard]] bool HasTarget() const noexcept { return m_target.has_value(); }
	[[nodiscard]] bool IsRegistered() const noexcept;
	[[nodiscard]] std::uint64_t NextRequestId() const noexcept
	{
		return m_requestId == (std::numeric_limits<std::uint64_t>::max)()
			? m_requestId : m_requestId + 1;
	}

private:
	static constexpr std::uint32_t kMaximumSurfaceDimension =
		kFrameMaximumNativeSurfaceDimension;
	static constexpr std::size_t kMaximumPayloadBytes = 64u * 1024u * 1024u;

	class SinkBinding;
	[[nodiscard]] bool EnsureStaging(std::uint32_t width, std::uint32_t height) noexcept;
	[[nodiscard]] bool ResolveDirtyRect(const RECT& requested,
		std::uint32_t width, std::uint32_t height, RECT& dirty) const noexcept;
	[[nodiscard]] FrameNativeSurfaceRegistration MakeRegistration(
		const FrameNativeSurfacePayloadTarget& target) const noexcept;
	[[nodiscard]] static bool SameRegistration(
		const FrameNativeSurfaceRegistration& left,
		const FrameNativeSurfaceRegistration& right) noexcept;
	[[nodiscard]] static EFrameNativeSurfacePayloadStatus VisibilityStatus(
		const FrameNativeSurfacePayloadTarget& target,
		EFrameNativeSurfacePayloadStatus visibleStatus) noexcept;

	std::shared_ptr<SinkBinding> m_binding;
	std::optional<FrameNativeSurfacePayloadTarget> m_target;
	bool m_destroying = false;
	FrameSurfaceId m_lastSurfaceId = 0;
	std::uint64_t m_lastLifetimeEpoch = 0;
	std::uint64_t m_requestId = 0;
	// Reverse destruction restores the selected object before deleting the DIB.
	cxx::ResourceHolder<&::DeleteDC> m_stagingDc;
	cxx::ResourceHolder<&::DeleteObject, HBITMAP> m_stagingBitmap;
	cxx::ResourceHolder<&::SelectObject> m_stagingOriginalBitmap{ nullptr };
	std::span<const std::uint8_t> m_stagingPixels;
	std::uint32_t m_stagingWidth = 0;
	std::uint32_t m_stagingHeight = 0;
	std::uint32_t m_stagingPitch = 0;
};

} // namespace workbench::rendering
