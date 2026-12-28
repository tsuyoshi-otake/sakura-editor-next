/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/rendering/FrameCoordinatorModel.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace workbench::rendering {

// One entry represents one independently paced composition island. A window
// may own many entries; this registry deliberately does not collapse them
// into one giant framebuffer or one global backpressure bit.
enum class EFramePresentationSurfaceState : std::uint8_t {
	Closed,
	Ready,
	Backpressured,
	DeviceLost,
	GdiFallback,
	SoftwareOnly,
	Failed,
};

struct FramePresentationSurfaceSpec final {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const std::uint64_t layoutEpoch = 1;
	const std::uint32_t width = 0;
	const std::uint32_t height = 0;
	const bool visible = false;

	//! A hidden target can have no extent. Registration also needs a
	//! non-empty surface, independently of the native owner's size limit.
	[[nodiscard]] bool HasIdentity() const noexcept;
	[[nodiscard]] bool IsValid() const noexcept;
	//! Both submission and readback belong to a specific display and request.
	[[nodiscard]] bool IsValidPublication(std::uint64_t displayEpoch, std::uint64_t requestId) const noexcept;
	[[nodiscard]] bool SameGeometry(const FramePresentationSurfaceSpec& other) const noexcept;
};

struct FramePresentationSurfaceSnapshot final {
	const FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const std::uint64_t layoutEpoch = 1;
	const std::uint32_t width = 0;
	const std::uint32_t height = 0;
	const EFramePresentationSurfaceState state = EFramePresentationSurfaceState::Closed;
	const std::uint64_t lastPresentedRequestId = 0;
	const bool visible = false;
	const bool hasLastGoodContent = false;
};

enum class EFramePresentationSurfaceStatus : std::uint8_t {
	Succeeded,
	Stale,
	Invalid,
	UnknownSurface,
	Busy,
	Closed,
	Exhausted,
	Full,
};

struct FramePresentationSurfaceResult final {
	const EFramePresentationSurfaceStatus status = EFramePresentationSurfaceStatus::Invalid;
	const EFramePresentationSurfaceState state = EFramePresentationSurfaceState::Closed;

	[[nodiscard]] bool Accepted() const noexcept
	{
		return status == EFramePresentationSurfaceStatus::Succeeded;
	}
};

//! Owner-thread-only surface registry for per-island DComp/swapchain state.
//!
//! This is a native-resource-free boundary: FramePresentationOwner uses it to
//! keep stable surface identity, lifetime/device fencing, visibility, and
//! last-good state independent for every island. The registry has no HWND,
//! mutex, callback, wait, or worker. A later implementation can attach one
//! swapchain/visual to each entry without changing the epoch contract.
class FramePresentationSurfaceRegistry final {
public:
	explicit FramePresentationSurfaceRegistry(std::size_t maximumSurfaceCount = 256) noexcept;

	[[nodiscard]] FramePresentationSurfaceResult Register(
		const FramePresentationSurfaceSpec& spec);
	[[nodiscard]] FramePresentationSurfaceResult Close(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult Resize(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint32_t width, std::uint32_t height) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult MarkPresented(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch, std::uint64_t requestId) noexcept;
	//! Layout-aware presentation fence used by the native owner. The legacy
	//! overload above remains for adapters whose layout epoch is unchanged.
	[[nodiscard]] FramePresentationSurfaceResult MarkPresented(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch, std::uint64_t layoutEpoch,
		std::uint64_t requestId) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult MarkBackpressure(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult MarkDeviceLost(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult MarkSoftwareOnly(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch) noexcept;
	//! Reprojects one live island after the window device domain was replaced.
	//! GDI-authoritative pixels remain valid; GPU islands return to Ready or the
	//! coherent software fallback without discarding their last-good metadata.
	[[nodiscard]] FramePresentationSurfaceResult ReprojectDevice(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch, bool softwareOnly) noexcept;
	//! Records a frame already committed by the UI-owned GDI back buffer.
	//!
	//! This is intentionally distinct from SoftwareOnly: the presentation owner
	//! does not own or copy the GDI pixels, but it still fences the committed
	//! request by lifetime, device, and layout epoch.
	[[nodiscard]] FramePresentationSurfaceResult MarkGdiFallback(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		std::uint64_t deviceEpoch, std::uint64_t layoutEpoch,
		std::uint64_t requestId, bool visible) noexcept;
	[[nodiscard]] FramePresentationSurfaceResult MarkFailed(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch) noexcept;

	[[nodiscard]] std::optional<FramePresentationSurfaceSnapshot> Snapshot(
		FrameSurfaceId surfaceId) const;
	[[nodiscard]] std::size_t Size() const noexcept { return m_surfaces.size(); }
	[[nodiscard]] std::size_t MaximumSurfaceCount() const noexcept
	{
		return m_maximumSurfaceCount;
	}

private:
	//! The map key owns the stable identity. Reopening a lifetime replaces
	//! the entire entry, including the presentation fence and last-good bit.
	class Surface final {
		friend class FramePresentationSurfaceRegistry;
	public:
		explicit Surface(const FramePresentationSurfaceSpec& spec) noexcept;

	private:
		[[nodiscard]] FramePresentationSurfaceSnapshot Snapshot(FrameSurfaceId id) const noexcept;
		[[nodiscard]] FramePresentationSurfaceResult Present(
			std::uint64_t device, std::uint64_t layout, std::uint64_t request,
			std::optional<bool> gdiVisibility) noexcept;

		std::uint64_t surfaceLifetimeEpoch;
		std::uint64_t deviceEpoch;
		std::uint64_t layoutEpoch;
		std::uint32_t width;
		std::uint32_t height;
		EFramePresentationSurfaceState state = EFramePresentationSurfaceState::Ready;
		std::uint64_t lastPresentedRequestId = 0;
		bool visible;
		bool hasLastGoodContent = false;
	};

	[[nodiscard]] FramePresentationSurfaceResult Result(
		EFramePresentationSurfaceStatus status,
		EFramePresentationSurfaceState state) const noexcept;
	[[nodiscard]] FramePresentationSurfaceResult FindCurrent(
		FrameSurfaceId surfaceId, std::uint64_t surfaceLifetimeEpoch,
		Surface*& snapshot) noexcept;

	std::size_t m_maximumSurfaceCount = 1;
	std::unordered_map<FrameSurfaceId, Surface> m_surfaces;
};

} // namespace workbench::rendering
