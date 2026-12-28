/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/rendering/FrameCadenceSource.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>
#include <string_view>
#include <vector>

namespace workbench::rendering {
namespace {

constexpr UINT kDisplayConfigQueryFlags = QDC_ONLY_ACTIVE_PATHS;

template<std::size_t Capacity>
[[nodiscard]] std::wstring_view DeviceName(const wchar_t (&buffer)[Capacity]) noexcept
{
	const auto end = std::find(std::begin(buffer), std::end(buffer), L'\0');
	if (end == std::end(buffer)) return {};
	return { buffer, static_cast<std::size_t>(end - buffer) };
}

[[nodiscard]] bool SameRateOrUnknown(
	const std::uint32_t previous, const std::uint32_t current) noexcept
{
	// A transient query failure must not manufacture a new epoch or throw away
	// a known clock. A real changed non-zero rate is an epoch boundary.
	return current == 0 || previous == current;
}

[[nodiscard]] std::uint64_t QueryQpc() noexcept
{
	LARGE_INTEGER value{};
	return ::QueryPerformanceCounter(&value)
		? static_cast<std::uint64_t>(value.QuadPart) : 0;
}

} // namespace

std::uint32_t FrameCadenceSource::RationalToRefreshRate(
	const std::uint32_t numerator, const std::uint32_t denominator) noexcept
{
	if (numerator == 0 || denominator == 0) return 0;
	const auto rate = static_cast<long double>(numerator)
		/ static_cast<long double>(denominator);
	if (!(rate > 0.0L)
		|| rate > static_cast<long double>((std::numeric_limits<std::uint32_t>::max)())) {
		return 0;
	}
	return static_cast<std::uint32_t>(std::llround(rate));
}

bool FrameCadenceSource::ReadMonitorDeviceName(
	const HMONITOR monitor, std::wstring& deviceName) noexcept
{
	deviceName.clear();
	if (monitor == nullptr) return false;
	MONITORINFOEXW info{};
	info.cbSize = sizeof(info);
	if (!::GetMonitorInfoW(monitor, &info)) return false;
	const auto name = DeviceName(info.szDevice);
	if (name.empty()) return false;
	try {
		deviceName.assign(name);
		return true;
	} catch (const std::bad_alloc&) {
		return false;
	}
}

std::uint32_t FrameCadenceSource::ReadDisplayRefreshRate(
	const std::wstring_view deviceName) noexcept
{
	if (deviceName.empty()) return 0;
	try {
		// A topology change can invalidate both buffer sizes. Give each
		// attempt fresh counts and storage, with at most one retry.
		for (int attempt = 0; attempt != 2; ++attempt) {
			UINT pathCount = 0;
			UINT modeCount = 0;
			if (::GetDisplayConfigBufferSizes(kDisplayConfigQueryFlags,
				&pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0) {
				return 0;
			}
			std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
			std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
			const LONG result = ::QueryDisplayConfig(kDisplayConfigQueryFlags,
				&pathCount, paths.data(), &modeCount, modes.data(), nullptr);
			if (result == ERROR_INSUFFICIENT_BUFFER) continue;
			if (result != ERROR_SUCCESS || pathCount > paths.size() || modeCount > modes.size()) return 0;

			for (UINT index = 0; index < pathCount; ++index) {
				const auto& path = paths[index];
				DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
				source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				source.header.size = sizeof(source);
				source.header.adapterId = path.sourceInfo.adapterId;
				source.header.id = path.sourceInfo.id;
				if (::DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
				if (deviceName != DeviceName(source.viewGdiDeviceName)) continue;
				// The active path carries the desktop presentation rate directly.
				// DISPLAYCONFIG_TARGET_MODE contains the richer signal details, but
				// its mode record is not guaranteed to be present for every active
				// path.  The path refresh rate is the stable acquisition contract.
				return RationalToRefreshRate(
					path.targetInfo.refreshRate.Numerator,
					path.targetInfo.refreshRate.Denominator);
			}
			return 0;
		}
		return 0;
	} catch (const std::bad_alloc&) {
		return 0;
	} catch (const std::length_error&) {
		return 0;
	}
}

std::uint32_t FrameCadenceSource::ReadCompositorRefreshRate(
	const cxx::WindowMessage::Handle window, std::uint64_t& observedQpc) noexcept
{
	observedQpc = QueryQpc();
	if (window == nullptr || !::IsWindow(window)) return 0;
	DWM_TIMING_INFO timing{};
	timing.cbSize = sizeof(timing);
	if (FAILED(::DwmGetCompositionTimingInfo(window, &timing))
		|| timing.qpcRefreshPeriod <= 0) {
		return 0;
	}
	LARGE_INTEGER frequency{};
	if (!::QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
		return 0;
	}
	const auto period = static_cast<long double>(timing.qpcRefreshPeriod);
	const auto qpcFrequency = static_cast<long double>(frequency.QuadPart);
	const auto rate = qpcFrequency / period;
	if (!(rate > 0.0L)
		|| rate > static_cast<long double>((std::numeric_limits<std::uint32_t>::max)())) return 0;
	return static_cast<std::uint32_t>(std::llround(rate));
}

FrameCadenceObservation FrameCadenceSource::Observe(const cxx::WindowMessage::Handle window) noexcept
{
	// Each optional query accounts for its own failures. Commit a complete
	// observation once so a missing display rate cannot discard a usable
	// compositor clock, the previous monitor, or the last known rates.
	std::wstring monitorDeviceName;
	const auto monitor = window != nullptr && ::IsWindow(window)
		? ::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
	const bool monitorObserved = ReadMonitorDeviceName(monitor, monitorDeviceName);
	std::uint64_t observedQpc = 0;
	const auto displayRate = monitorObserved
		? ReadDisplayRefreshRate(monitorDeviceName) : 0;
	const auto compositorRate = ReadCompositorRefreshRate(window, observedQpc);

	const bool monitorChanged = monitorObserved
		&& monitorDeviceName != m_monitorDeviceName;
	const bool displayChanged = !SameRateOrUnknown(
		m_lastDisplayRefreshRateHz, displayRate);
	const bool compositorChanged = !SameRateOrUnknown(
		m_lastCompositorRefreshRateHz, compositorRate);
	if (m_displayEpoch == 0 || monitorChanged || displayChanged || compositorChanged) {
		m_displayEpoch = m_displayEpoch == (std::numeric_limits<std::uint64_t>::max)()
			? m_displayEpoch : m_displayEpoch + 1;
	}
	if (monitorObserved) m_monitorDeviceName = std::move(monitorDeviceName);
	if (displayRate != 0) m_lastDisplayRefreshRateHz = displayRate;
	if (compositorRate != 0) m_lastCompositorRefreshRateHz = compositorRate;

	return {
		.input = {
			.displayEpoch = m_displayEpoch,
			.displayRefreshRateHz = m_lastDisplayRefreshRateHz,
			.compositorRefreshRateHz = m_lastCompositorRefreshRateHz,
		},
		.observedQpc = observedQpc,
		.displayRateObserved = displayRate != 0,
		.compositorRateObserved = compositorRate != 0,
		.monitorObserved = monitorObserved,
	};
}

void FrameCadenceSource::Invalidate() noexcept
{
	m_monitorDeviceName.clear();
	m_lastDisplayRefreshRateHz = 0;
	m_lastCompositorRefreshRateHz = 0;
	if (m_displayEpoch == (std::numeric_limits<std::uint64_t>::max)()) return;
	++m_displayEpoch;
}

} // namespace workbench::rendering
