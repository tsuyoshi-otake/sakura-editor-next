#include "StdAfx.h"
#include "workbench/rendering/FramePresentationSurfaceRegistry.h"

#include <limits>

namespace workbench::rendering {

FramePresentationSurfaceRegistry::FramePresentationSurfaceRegistry(
	const std::size_t maximumSurfaceCount) noexcept
	: m_maximumSurfaceCount(maximumSurfaceCount == 0 ? 1 : maximumSurfaceCount)
{
}

FramePresentationSurfaceRegistry::Surface::Surface(const FramePresentationSurfaceSpec& spec) noexcept
	: surfaceLifetimeEpoch(spec.surfaceLifetimeEpoch), deviceEpoch(spec.deviceEpoch),
	  layoutEpoch(spec.layoutEpoch), width(spec.width), height(spec.height), visible(spec.visible)
{
}

FramePresentationSurfaceSnapshot FramePresentationSurfaceRegistry::Surface::Snapshot(
	FrameSurfaceId id) const noexcept
{
	return {
		.surfaceId = id, .surfaceLifetimeEpoch = surfaceLifetimeEpoch,
		.deviceEpoch = deviceEpoch, .layoutEpoch = layoutEpoch,
		.width = width, .height = height, .state = state,
		.lastPresentedRequestId = lastPresentedRequestId,
		.visible = visible, .hasLastGoodContent = hasLastGoodContent,
	};
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::Surface::Present(
	std::uint64_t device, std::uint64_t layout, std::uint64_t request,
	std::optional<bool> gdiVisibility) noexcept
{
	if (device != deviceEpoch || layout < layoutEpoch || request <= lastPresentedRequestId) {
		return { EFramePresentationSurfaceStatus::Stale, state };
	}
	layoutEpoch = layout;
	lastPresentedRequestId = request;
	if (gdiVisibility.has_value()) {
		visible = *gdiVisibility;
		state = EFramePresentationSurfaceState::GdiFallback;
	} else {
		state = EFramePresentationSurfaceState::Ready;
	}
	hasLastGoodContent = true;
	return { EFramePresentationSurfaceStatus::Succeeded, state };
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::Register(
	const FramePresentationSurfaceSpec& spec)
{
	if (!spec.IsValid()) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	const auto iterator = m_surfaces.find(spec.surfaceId);
	if (iterator == m_surfaces.end()) {
		if (m_surfaces.size() >= m_maximumSurfaceCount) return Result(
			EFramePresentationSurfaceStatus::Full,
			EFramePresentationSurfaceState::Closed);
		m_surfaces.try_emplace(spec.surfaceId, spec);
		return Result(EFramePresentationSurfaceStatus::Succeeded,
			EFramePresentationSurfaceState::Ready);
	}

	auto& snapshot = iterator->second;
	if (snapshot.surfaceLifetimeEpoch == spec.surfaceLifetimeEpoch) {
		if (snapshot.state != EFramePresentationSurfaceState::Closed) return Result(
			EFramePresentationSurfaceStatus::Busy, snapshot.state);
		return Result(EFramePresentationSurfaceStatus::Stale, snapshot.state);
	}
	if (spec.surfaceLifetimeEpoch < snapshot.surfaceLifetimeEpoch) return Result(
		EFramePresentationSurfaceStatus::Stale, snapshot.state);
	snapshot = Surface(spec);
	return Result(EFramePresentationSurfaceStatus::Succeeded,
		EFramePresentationSurfaceState::Ready);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::Close(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch) noexcept
{
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	snapshot->state = EFramePresentationSurfaceState::Closed;
	snapshot->visible = false;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::Resize(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint32_t width, const std::uint32_t height) noexcept
{
	if (width == 0 || height == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	snapshot->width = width;
	snapshot->height = height;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkPresented(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch, const std::uint64_t requestId) noexcept
{
	Surface* snapshot = nullptr;
	const auto current = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!current.Accepted()) return current;
	return MarkPresented(surfaceId, surfaceLifetimeEpoch, deviceEpoch,
		snapshot->layoutEpoch, requestId);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkPresented(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch, const std::uint64_t layoutEpoch,
	const std::uint64_t requestId) noexcept
{
	if (deviceEpoch == 0 || layoutEpoch == 0 || requestId == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	return snapshot->Present(deviceEpoch, layoutEpoch, requestId, std::nullopt);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkBackpressure(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch) noexcept
{
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	snapshot->state = EFramePresentationSurfaceState::Backpressured;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkDeviceLost(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch) noexcept
{
	if (deviceEpoch == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	if (deviceEpoch < snapshot->deviceEpoch) return Result(
		EFramePresentationSurfaceStatus::Stale, snapshot->state);
	snapshot->deviceEpoch = deviceEpoch;
	snapshot->state = EFramePresentationSurfaceState::DeviceLost;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkSoftwareOnly(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch) noexcept
{
	if (deviceEpoch == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	if (deviceEpoch < snapshot->deviceEpoch) return Result(
		EFramePresentationSurfaceStatus::Stale, snapshot->state);
	snapshot->deviceEpoch = deviceEpoch;
	snapshot->state = EFramePresentationSurfaceState::SoftwareOnly;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::ReprojectDevice(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch, const bool softwareOnly) noexcept
{
	if (deviceEpoch == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	if (deviceEpoch <= snapshot->deviceEpoch) return Result(
		EFramePresentationSurfaceStatus::Stale, snapshot->state);
	snapshot->deviceEpoch = deviceEpoch;
	if (snapshot->state != EFramePresentationSurfaceState::GdiFallback) {
		snapshot->state = softwareOnly
			? EFramePresentationSurfaceState::SoftwareOnly
			: EFramePresentationSurfaceState::Ready;
	}
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkGdiFallback(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	const std::uint64_t deviceEpoch, const std::uint64_t layoutEpoch,
	const std::uint64_t requestId, const bool visible) noexcept
{
	if (deviceEpoch == 0 || layoutEpoch == 0 || requestId == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	return snapshot->Present(deviceEpoch, layoutEpoch, requestId, visible);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::MarkFailed(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch) noexcept
{
	Surface* snapshot = nullptr;
	const auto result = FindCurrent(surfaceId, surfaceLifetimeEpoch, snapshot);
	if (!result.Accepted()) return result;
	snapshot->state = EFramePresentationSurfaceState::Failed;
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

std::optional<FramePresentationSurfaceSnapshot> FramePresentationSurfaceRegistry::Snapshot(
	const FrameSurfaceId surfaceId) const
{
	const auto iterator = m_surfaces.find(surfaceId);
	if (iterator == m_surfaces.end()) return std::nullopt;
	return iterator->second.Snapshot(surfaceId);
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::Result(
	const EFramePresentationSurfaceStatus status,
	const EFramePresentationSurfaceState state) const noexcept
{
	return { .status = status, .state = state };
}

FramePresentationSurfaceResult FramePresentationSurfaceRegistry::FindCurrent(
	const FrameSurfaceId surfaceId, const std::uint64_t surfaceLifetimeEpoch,
	Surface*& snapshot) noexcept
{
	if (surfaceId == 0 || surfaceLifetimeEpoch == 0) return Result(
		EFramePresentationSurfaceStatus::Invalid,
		EFramePresentationSurfaceState::Closed);
	const auto iterator = m_surfaces.find(surfaceId);
	if (iterator == m_surfaces.end()) return Result(
		EFramePresentationSurfaceStatus::UnknownSurface,
		EFramePresentationSurfaceState::Closed);
	snapshot = &iterator->second;
	if (snapshot->surfaceLifetimeEpoch != surfaceLifetimeEpoch) return Result(
		EFramePresentationSurfaceStatus::Stale, snapshot->state);
	if (snapshot->state == EFramePresentationSurfaceState::Closed) return Result(
		EFramePresentationSurfaceStatus::Closed, snapshot->state);
	return Result(EFramePresentationSurfaceStatus::Succeeded, snapshot->state);
}

bool FramePresentationSurfaceSpec::HasIdentity() const noexcept
{
	return surfaceId != 0 && surfaceLifetimeEpoch != 0 && deviceEpoch != 0 && layoutEpoch != 0;
}

bool FramePresentationSurfaceSpec::IsValid() const noexcept
{
	return HasIdentity() && width != 0 && height != 0;
}

bool FramePresentationSurfaceSpec::IsValidPublication(
	std::uint64_t displayEpoch, std::uint64_t requestId) const noexcept
{
	return IsValid() && displayEpoch != 0 && requestId != 0;
}

bool FramePresentationSurfaceSpec::SameGeometry(const FramePresentationSurfaceSpec& other) const noexcept
{
	return surfaceId == other.surfaceId && surfaceLifetimeEpoch == other.surfaceLifetimeEpoch
		&& width == other.width && height == other.height;
}

} // namespace workbench::rendering
