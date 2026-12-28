/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstdint>

namespace workbench::rendering {

enum class EFrameFaultBoundary : std::uint8_t {
	Present,
	Resize,
	CompositionCommit,
};

enum class EFrameFaultState : std::uint8_t {
	Ready,
	DeviceLost,
	Recovering,
	WarpReady,
	SoftwareOnly,
	Closed,
	Failed,
};

enum class EFrameFaultStatus : std::uint8_t {
	Accepted,
	AlreadyApplied,
	Invalid,
	Closed,
	Failed,
};

struct FrameFaultResult final {
	const EFrameFaultStatus status = EFrameFaultStatus::Invalid;
	const EFrameFaultState state = EFrameFaultState::Failed;
	const std::uint64_t deviceEpoch = 1;

	[[nodiscard]] bool Accepted() const noexcept
	{
		return status == EFrameFaultStatus::Accepted
			|| status == EFrameFaultStatus::AlreadyApplied;
	}
};

struct FrameFaultSnapshot final {
	const EFrameFaultState state = EFrameFaultState::Ready;
	const std::uint64_t deviceEpoch = 1;
	const std::uint64_t injectedFailures = 0;
	const std::uint64_t recoveries = 0;
	const std::uint64_t softwareFallbacks = 0;
	const EFrameFaultBoundary lastBoundary = EFrameFaultBoundary::Present;
	const long lastFailureCode = 0;
};

//! Deterministic owner-thread fault transition model for C8 harnesses.
//!
//! It models the terminal outcome of a device-loss injection without touching
//! a native device. The production FrameDeviceDomainModel remains the source
//! of native recovery; this type makes fault gates repeatable in pure tests.
class FrameFaultModel final {
public:
	explicit FrameFaultModel(std::uint64_t initialDeviceEpoch = 1) noexcept;

	[[nodiscard]] FrameFaultResult Inject(
		EFrameFaultBoundary boundary, long failureCode) noexcept;
	[[nodiscard]] FrameFaultResult Recover(
		bool hardwareAvailable, bool warpAvailable) noexcept;
	[[nodiscard]] FrameFaultResult Close() noexcept;
	[[nodiscard]] FrameFaultSnapshot Snapshot() const noexcept;

private:
	EFrameFaultState m_state = EFrameFaultState::Ready;
	std::uint64_t m_deviceEpoch = 1;
	std::uint64_t m_injectedFailures = 0;
	std::uint64_t m_recoveries = 0;
	std::uint64_t m_softwareFallbacks = 0;
	EFrameFaultBoundary m_lastBoundary = EFrameFaultBoundary::Present;
	long m_lastFailureCode = 0;
};

} // namespace workbench::rendering
