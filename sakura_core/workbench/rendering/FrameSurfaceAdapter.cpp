/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/rendering/FrameSurfaceAdapter.h"

#include <limits>
#include <new>
#include <stdexcept>

namespace workbench::rendering {
namespace {

[[nodiscard]] bool IsValidEpochs(
	std::uint64_t surfaceLifetimeEpoch, std::uint64_t contentGeneration,
	std::uint64_t layoutEpoch, std::uint64_t deviceEpoch ) noexcept
{
	return surfaceLifetimeEpoch != 0 && contentGeneration != 0
		&& layoutEpoch != 0 && deviceEpoch != 0;
}

[[nodiscard]] FrameSurfaceAdapterResult Result(
	EFrameSurfaceAdapterStatus status, EFrameSurfaceAdapterPhase phase ) noexcept
{
	return { .status = status, .phase = phase };
}

} // namespace

bool FrameSurfaceAdapterRequest::IsValid() const noexcept
{
	return surfaceId != 0 && !hostId.empty()
		&& surfaceLifetimeEpoch != 0 && requestId != 0
		&& contentGeneration != 0 && layoutEpoch != 0 && deviceEpoch != 0
		&& hostEpoch != 0 && visibilityEpoch != 0;
}

bool FrameSurfaceAdapterTicket::SameSubmission(const FrameSurfaceAdapterTicket& other) const noexcept
{
	const auto& rhs = other.request;
	return IsValid() && request.surfaceId == rhs.surfaceId && request.hostId == rhs.hostId
		&& request.surfaceLifetimeEpoch == rhs.surfaceLifetimeEpoch && request.requestId == rhs.requestId
		&& request.contentGeneration == rhs.contentGeneration && request.layoutEpoch == rhs.layoutEpoch
		&& request.deviceEpoch == rhs.deviceEpoch && request.workClass == rhs.workClass
		&& request.visible == rhs.visible && request.hostEpoch == rhs.hostEpoch
		&& request.visibilityEpoch == rhs.visibilityEpoch;
}

FrameSurfaceAdapter::FrameSurfaceAdapter( FrameSurfaceId stableSurfaceId ) noexcept
	: m_surfaceId(stableSurfaceId)
{
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::Open(
	std::string_view hostId, bool visible,
	std::uint64_t surfaceLifetimeEpoch, std::uint64_t layoutEpoch,
	std::uint64_t deviceEpoch, std::uint64_t contentGeneration ) noexcept
{
	if( m_surfaceId == 0 || hostId.empty()
		|| !IsValidEpochs(surfaceLifetimeEpoch, contentGeneration, layoutEpoch, deviceEpoch) ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( m_phase != EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Busy, m_phase);
	}
	if( surfaceLifetimeEpoch <= m_lastLifetimeEpoch ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}

	if( !TrySetHost(hostId) ) return Result(EFrameSurfaceAdapterStatus::Exhausted, m_phase);
	m_visible = visible;
	m_surfaceLifetimeEpoch = surfaceLifetimeEpoch;
	m_lastLifetimeEpoch = surfaceLifetimeEpoch;
	m_layoutEpoch = layoutEpoch;
	m_deviceEpoch = deviceEpoch;
	m_contentGeneration = contentGeneration;
	m_newestRequestId = 0;
	m_committedRequestId = 0;
	m_hostEpoch = 1;
	m_visibilityEpoch = 1;
	m_hasLastGoodContent = false;
	m_phase = EFrameSurfaceAdapterPhase::Idle;
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::Close(
	std::uint64_t surfaceLifetimeEpoch ) noexcept
{
	if( surfaceLifetimeEpoch == 0 ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( surfaceLifetimeEpoch != m_surfaceLifetimeEpoch ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}

	m_hostId = {};
	m_visible = false;
	m_hasLastGoodContent = false;
	m_phase = EFrameSurfaceAdapterPhase::Closed;
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::SetHost( std::string_view hostId ) noexcept
{
	if( hostId.empty() ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}
	if( m_hostId == hostId ) {
		return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
	}
	if( m_hostEpoch == (std::numeric_limits<std::uint64_t>::max)() ) {
		return Result(EFrameSurfaceAdapterStatus::Exhausted, m_phase);
	}

	if( !TrySetHost(hostId) ) return Result(EFrameSurfaceAdapterStatus::Exhausted, m_phase);
	++m_hostEpoch;
	WithdrawRequest();
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::SetVisible( bool visible ) noexcept
{
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}
	if( m_visible == visible ) {
		return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
	}
	if( m_visibilityEpoch == (std::numeric_limits<std::uint64_t>::max)() ) {
		return Result(EFrameSurfaceAdapterStatus::Exhausted, m_phase);
	}

	m_visible = visible;
	++m_visibilityEpoch;
	WithdrawRequest();
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::UpdateEpochs(
	std::uint64_t contentGeneration, std::uint64_t layoutEpoch,
	std::uint64_t deviceEpoch ) noexcept
{
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}
	if( !IsValidEpochs(m_surfaceLifetimeEpoch, contentGeneration, layoutEpoch, deviceEpoch) ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( contentGeneration < m_contentGeneration || layoutEpoch < m_layoutEpoch
		|| deviceEpoch < m_deviceEpoch ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}
	if( contentGeneration == m_contentGeneration && layoutEpoch == m_layoutEpoch
		&& deviceEpoch == m_deviceEpoch ) {
		return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
	}

	m_contentGeneration = contentGeneration;
	m_layoutEpoch = layoutEpoch;
	m_deviceEpoch = deviceEpoch;
	WithdrawRequest();
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::Request(
	const FrameSurfaceAdapterRequest& request ) noexcept
{
	if( request.surfaceId != m_surfaceId ) {
		return Result(EFrameSurfaceAdapterStatus::UnknownSurface, m_phase);
	}
	if( !request.IsValid() ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}
	if( m_newestRequestId == (std::numeric_limits<std::uint64_t>::max)() ) {
		return Result(EFrameSurfaceAdapterStatus::Exhausted, m_phase);
	}
	if( !MatchesCurrentProjection(request) ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}
	if( request.requestId <= m_newestRequestId ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}

	// Every other field is already owned by the current projection. Its
	// epoch-changing operations withdraw the request before another commit.
	const bool replaced = m_phase == EFrameSurfaceAdapterPhase::Requested;
	m_requestedWorkClass = request.workClass;
	m_newestRequestId = request.requestId;
	m_phase = EFrameSurfaceAdapterPhase::Requested;
	return {
		.status = replaced ? EFrameSurfaceAdapterStatus::Replaced : EFrameSurfaceAdapterStatus::Succeeded,
		.phase = m_phase,
		.ticket = FrameSurfaceAdapterTicket{ request },
	};
}

FrameSurfaceAdapterResult FrameSurfaceAdapter::Commit(
	const FrameSurfaceAdapterTicket& ticket ) noexcept
{
	if( !ticket.IsValid() ) {
		return Result(EFrameSurfaceAdapterStatus::Invalid, m_phase);
	}
	if( ticket.request.surfaceId != m_surfaceId ) {
		return Result(EFrameSurfaceAdapterStatus::UnknownSurface, m_phase);
	}
	if( m_phase == EFrameSurfaceAdapterPhase::Closed ) {
		return Result(EFrameSurfaceAdapterStatus::Closed, m_phase);
	}
	if( !IsCurrent(ticket) ) {
		return Result(EFrameSurfaceAdapterStatus::Stale, m_phase);
	}

	m_committedRequestId = ticket.request.requestId;
	m_hasLastGoodContent = true;
	m_phase = EFrameSurfaceAdapterPhase::Committed;
	return Result(EFrameSurfaceAdapterStatus::Succeeded, m_phase);
}

bool FrameSurfaceAdapter::IsCurrent(
	const FrameSurfaceAdapterTicket& ticket ) const noexcept
{
	const auto& request = ticket.request;
	return m_phase == EFrameSurfaceAdapterPhase::Requested
		&& request.surfaceId == m_surfaceId && request.requestId == m_newestRequestId
		&& request.workClass == m_requestedWorkClass && MatchesCurrentProjection(request);
}

FrameSurfaceAdapterSnapshot FrameSurfaceAdapter::Snapshot() const noexcept
{
	return {
		.surfaceId = m_surfaceId,
		.hostId = m_hostId,
		.phase = m_phase,
		.surfaceLifetimeEpoch = m_surfaceLifetimeEpoch,
		.layoutEpoch = m_layoutEpoch,
		.deviceEpoch = m_deviceEpoch,
		.contentGeneration = m_contentGeneration,
		.newestRequestId = m_newestRequestId,
		.committedRequestId = m_committedRequestId,
		.visible = m_visible,
		.hasLastGoodContent = m_hasLastGoodContent,
		.hostEpoch = m_hostEpoch,
		.visibilityEpoch = m_visibilityEpoch,
	};
}

bool FrameSurfaceAdapter::TrySetHost(std::string_view hostId) noexcept
{
	// Allocation is the only fallible step. Keep the previous projection
	// and its pending work intact if we cannot retain the new identity.
	try {
		m_hostId = FrameSurfaceHostId(hostId);
		return true;
	} catch (const std::bad_alloc&) {
		return false;
	} catch (const std::length_error&) {
		return false;
	}
}

bool FrameSurfaceAdapter::MatchesCurrentProjection(
	const FrameSurfaceAdapterRequest& request ) const noexcept
{
	return request.surfaceLifetimeEpoch == m_surfaceLifetimeEpoch
		&& request.contentGeneration == m_contentGeneration
		&& request.layoutEpoch == m_layoutEpoch
		&& request.deviceEpoch == m_deviceEpoch
		&& request.hostId == m_hostId
		&& request.hostEpoch == m_hostEpoch
		&& request.visible == m_visible
		&& request.visibilityEpoch == m_visibilityEpoch;
}

void FrameSurfaceAdapter::WithdrawRequest() noexcept
{
	m_phase = m_hasLastGoodContent
		? EFrameSurfaceAdapterPhase::Committed
		: EFrameSurfaceAdapterPhase::Idle;
}

} // namespace workbench::rendering
