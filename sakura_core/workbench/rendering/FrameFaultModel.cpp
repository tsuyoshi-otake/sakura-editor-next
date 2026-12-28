#include "StdAfx.h"
#include "workbench/rendering/FrameFaultModel.h"

#include <limits>

namespace workbench::rendering {

FrameFaultModel::FrameFaultModel(const std::uint64_t initialDeviceEpoch) noexcept
	: m_deviceEpoch(initialDeviceEpoch == 0 ? 1 : initialDeviceEpoch)
{
}

FrameFaultSnapshot FrameFaultModel::Snapshot() const noexcept
{
	return {
		.state = m_state,
		.deviceEpoch = m_deviceEpoch,
		.injectedFailures = m_injectedFailures,
		.recoveries = m_recoveries,
		.softwareFallbacks = m_softwareFallbacks,
		.lastBoundary = m_lastBoundary,
		.lastFailureCode = m_lastFailureCode,
	};
}

FrameFaultResult FrameFaultModel::Inject(
	const EFrameFaultBoundary boundary, const long failureCode) noexcept
{
	if (m_state == EFrameFaultState::Closed) {
		return { EFrameFaultStatus::Closed, m_state, m_deviceEpoch };
	}
	if (m_state == EFrameFaultState::DeviceLost
		|| m_state == EFrameFaultState::Recovering) {
		return { EFrameFaultStatus::AlreadyApplied, m_state, m_deviceEpoch };
	}
	if (m_state != EFrameFaultState::Ready
		&& m_state != EFrameFaultState::WarpReady
		&& m_state != EFrameFaultState::SoftwareOnly) {
		return { EFrameFaultStatus::Failed, m_state, m_deviceEpoch };
	}
	++m_injectedFailures;
	m_lastBoundary = boundary;
	m_lastFailureCode = failureCode;
	m_state = EFrameFaultState::DeviceLost;
	return { EFrameFaultStatus::Accepted, m_state, m_deviceEpoch };
}

FrameFaultResult FrameFaultModel::Recover(
	const bool hardwareAvailable, const bool warpAvailable) noexcept
{
	if (m_state == EFrameFaultState::Closed) {
		return { EFrameFaultStatus::Closed, m_state, m_deviceEpoch };
	}
	if (m_state != EFrameFaultState::DeviceLost) {
		return { EFrameFaultStatus::AlreadyApplied, m_state, m_deviceEpoch };
	}
	if (m_deviceEpoch == (std::numeric_limits<std::uint64_t>::max)()) {
		m_state = EFrameFaultState::Failed;
		return { EFrameFaultStatus::Failed, m_state, m_deviceEpoch };
	}
	++m_deviceEpoch;
	++m_recoveries;
	if (hardwareAvailable) {
		m_state = EFrameFaultState::Ready;
	} else if (warpAvailable) {
		m_state = EFrameFaultState::WarpReady;
	} else {
		m_state = EFrameFaultState::SoftwareOnly;
		++m_softwareFallbacks;
	}
	return { EFrameFaultStatus::Accepted, m_state, m_deviceEpoch };
}

FrameFaultResult FrameFaultModel::Close() noexcept
{
	if (m_state == EFrameFaultState::Closed) {
		return { EFrameFaultStatus::AlreadyApplied, m_state, m_deviceEpoch };
	}
	m_state = EFrameFaultState::Closed;
	return { EFrameFaultStatus::Accepted, m_state, m_deviceEpoch };
}

} // namespace workbench::rendering
