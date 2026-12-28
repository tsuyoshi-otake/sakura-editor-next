/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/rendering/FrameWindowTransaction.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace workbench::rendering {

FrameWindowTransaction::FrameWindowTransaction(
	const std::size_t maximumSurfaceCount) noexcept
	: m_maximumSurfaceCount(std::max<std::size_t>(maximumSurfaceCount, 1))
{
}

FrameWindowTransactionTelemetry FrameWindowTransaction::Telemetry() const noexcept
{
	return {
		.layoutTransactions = m_layoutTransactions,
		.contentRequests = m_contentRequests,
		.deviceTransactions = m_deviceTransactions,
		.committedSurfaces = m_committedSurfaces,
		.partialTransactions = m_partialTransactions,
		.rejectedSurfaceOperations = m_rejectedSurfaceOperations,
	};
}

template<typename Operation>
FrameWindowTransactionResult FrameWindowTransaction::ApplyToOpenSurfaces(Operation operation) noexcept
{
	std::size_t accepted = 0;
	std::size_t rejected = 0;
	for (auto& surface : m_surfaces) {
		if (!surface->IsOpen()) continue;
		if (operation(*surface).Accepted()) ++accepted;
		else ++rejected;
	}
	if (rejected != 0) {
		m_rejectedSurfaceOperations += rejected;
		++m_partialTransactions;
		return { EFrameWindowTransactionStatus::Partial, accepted, rejected };
	}
	return { EFrameWindowTransactionStatus::Succeeded, accepted, 0 };
}

FrameWindowTransactionResult FrameWindowTransaction::OpenSurface(
	const FrameWindowSurfaceSpec& spec)
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	if (spec.surfaceId == 0 || spec.hostId.empty()
		|| spec.surfaceLifetimeEpoch == 0) {
		return {EFrameWindowTransactionStatus::Invalid};
	}
	if (auto* existing = Find(spec.surfaceId); existing != nullptr) {
		if (existing->IsOpen()) {
			return {EFrameWindowTransactionStatus::Invalid};
		}
		const auto reopened = existing->Open(spec.hostId, spec.visible,
			spec.surfaceLifetimeEpoch, m_layoutEpoch, m_deviceEpoch, 1);
		return SingleResult(reopened);
	}
	if (m_surfaces.size() >= m_maximumSurfaceCount) {
		return {EFrameWindowTransactionStatus::Full};
	}

	auto entry = std::make_unique<FrameSurfaceCommitState>(spec.surfaceId);
	const auto opened = entry->Open(spec.hostId, spec.visible,
		spec.surfaceLifetimeEpoch, m_layoutEpoch, m_deviceEpoch, 1);
	if (!opened.Accepted()) return SingleResult(opened);
	m_surfaces.push_back(std::move(entry));
	return {EFrameWindowTransactionStatus::Succeeded, 1, 0};
}

FrameWindowTransactionResult FrameWindowTransaction::CloseSurface(
	const FrameSurfaceId surfaceId) noexcept
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	auto* entry = Find(surfaceId);
	if (entry == nullptr) return {EFrameWindowTransactionStatus::UnknownSurface};
	return SingleResult(entry->Close());
}

FrameWindowTransactionResult FrameWindowTransaction::Close() noexcept
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	m_closed = true;
	return ApplyToOpenSurfaces([](FrameSurfaceCommitState& surface) noexcept {
		return surface.Close();
	});
}

FrameWindowTransactionResult FrameWindowTransaction::SetProjection(
	const FrameSurfaceId surfaceId, const std::string& hostId,
	const bool visible)
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	auto* entry = Find(surfaceId);
	if (entry == nullptr) return {EFrameWindowTransactionStatus::UnknownSurface};
	const auto before = entry->Snapshot();
	const auto hostResult = entry->SetHost(hostId);
	if (!hostResult.Accepted()) return SingleResult(hostResult);
	const auto visibilityResult = entry->SetVisible(visible);
	if (!visibilityResult.Accepted()) return SingleResult(visibilityResult);
	const auto after = entry->Snapshot();
	if (after.hostEpoch == before.hostEpoch
		&& after.visibilityEpoch == before.visibilityEpoch) {
		return {EFrameWindowTransactionStatus::Succeeded, 1, 0};
	}
	return SingleResult(entry->RequestCurrent());
}

FrameWindowTransactionResult FrameWindowTransaction::BeginLayout() noexcept
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	if (m_layoutEpoch == (std::numeric_limits<std::uint64_t>::max)()) {
		return {EFrameWindowTransactionStatus::Exhausted};
	}
	++m_layoutEpoch;
	++m_layoutTransactions;
	return ApplyToOpenSurfaces([this](FrameSurfaceCommitState& surface) noexcept {
		return surface.NotifyLayoutEpoch(m_layoutEpoch);
	});
}

FrameWindowTransactionResult FrameWindowTransaction::NotifyContent(
	const FrameSurfaceId surfaceId) noexcept
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	auto* entry = Find(surfaceId);
	if (entry == nullptr) return {EFrameWindowTransactionStatus::UnknownSurface};
	++m_contentRequests;
	return SingleResult(entry->NotifyContent());
}

FrameWindowTransactionResult FrameWindowTransaction::SetDeviceEpoch(
	const std::uint64_t deviceEpoch) noexcept
{
	if (m_closed) return {EFrameWindowTransactionStatus::Closed};
	if (deviceEpoch == 0) return {EFrameWindowTransactionStatus::Invalid};
	if (deviceEpoch < m_deviceEpoch) return {EFrameWindowTransactionStatus::Invalid};
	m_deviceEpoch = deviceEpoch;
	++m_deviceTransactions;
	return ApplyToOpenSurfaces([this](FrameSurfaceCommitState& surface) noexcept {
		return surface.NotifyDeviceEpoch(m_deviceEpoch);
	});
}

std::optional<FrameSurfaceAdapterSnapshot>
FrameWindowTransaction::CommitSurfaceGdi(
	const FrameSurfaceId surfaceId) noexcept
{
	auto* entry = Find(surfaceId);
	if (m_closed || entry == nullptr) return std::nullopt;
	auto committed = entry->CommitGdiFrame();
	if (committed.has_value()) ++m_committedSurfaces;
	return committed;
}

std::vector<FrameSurfaceAdapterSnapshot>
FrameWindowTransaction::CommitGdiBoundary()
{
	std::vector<FrameSurfaceAdapterSnapshot> committed;
	if (m_closed) return committed;
	committed.reserve(m_surfaces.size());
	for (auto& entry : m_surfaces) {
		auto snapshot = entry->CommitGdiFrame();
		if (!snapshot.has_value()) continue;
		committed.push_back(std::move(*snapshot));
		++m_committedSurfaces;
	}
	return committed;
}

std::optional<FrameSurfaceAdapterSnapshot>
FrameWindowTransaction::SurfaceSnapshot(const FrameSurfaceId surfaceId) const
{
	const auto* entry = Find(surfaceId);
	if (entry == nullptr) return std::nullopt;
	return entry->Snapshot();
}

std::vector<FrameSurfaceAdapterSnapshot>
FrameWindowTransaction::Snapshots() const
{
	std::vector<FrameSurfaceAdapterSnapshot> snapshots;
	snapshots.reserve(m_surfaces.size());
	for (const auto& entry : m_surfaces) {
		snapshots.push_back(entry->Snapshot());
	}
	return snapshots;
}

FrameSurfaceCommitState* FrameWindowTransaction::Find(
	const FrameSurfaceId surfaceId) noexcept
{
	const auto match = std::ranges::find_if(m_surfaces, [surfaceId](const auto& entry) {
		return entry->SurfaceId() == surfaceId;
	});
	return match != m_surfaces.end() ? match->get() : nullptr;
}

const FrameSurfaceCommitState* FrameWindowTransaction::Find(
	const FrameSurfaceId surfaceId) const noexcept
{
	const auto match = std::ranges::find_if(m_surfaces, [surfaceId](const auto& entry) {
		return entry->SurfaceId() == surfaceId;
	});
	return match != m_surfaces.end() ? match->get() : nullptr;
}

FrameWindowTransactionResult FrameWindowTransaction::SingleResult(
	const FrameSurfaceAdapterResult& result) noexcept
{
	if (result.Accepted()) {
		return {EFrameWindowTransactionStatus::Succeeded, 1, 0};
	}
	++m_rejectedSurfaceOperations;
	switch (result.status) {
	case EFrameSurfaceAdapterStatus::Closed:
		return {EFrameWindowTransactionStatus::Closed, 0, 1};
	case EFrameSurfaceAdapterStatus::Exhausted:
		return {EFrameWindowTransactionStatus::Exhausted, 0, 1};
	case EFrameSurfaceAdapterStatus::UnknownSurface:
		return {EFrameWindowTransactionStatus::UnknownSurface, 0, 1};
	default:
		return {EFrameWindowTransactionStatus::Invalid, 0, 1};
	}
}

} // namespace workbench::rendering
