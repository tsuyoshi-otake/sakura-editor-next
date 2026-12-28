/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/rendering/FrameSurfaceCommitState.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::rendering {

//! Stable singleton roles in one editor window. Dynamic editor and terminal
//! panes use caller-assigned ids outside this reserved range.
enum class EFrameWindowSurfaceRole : std::uint8_t {
	ActivityBar,
	PrimarySideBar,
	SecondarySideBar,
	Panel,
	TitleAndMenu,
	Tabs,
	StatusBar,
	Editor,
	MarkdownPreview,
	Terminal,
};

[[nodiscard]] constexpr FrameSurfaceId FrameWindowSurfaceId(
	const EFrameWindowSurfaceRole role) noexcept
{
	return 0x100u + static_cast<FrameSurfaceId>(role);
}

struct FrameWindowSurfaceSpec final {
	const FrameSurfaceId surfaceId = 0;
	const std::string hostId{};
	const bool visible = false;
	const std::uint64_t surfaceLifetimeEpoch = 1;
};

enum class EFrameWindowTransactionStatus : std::uint8_t {
	Succeeded,
	Partial,
	Invalid,
	UnknownSurface,
	Full,
	Closed,
	Exhausted,
};

struct FrameWindowTransactionResult final {
	const EFrameWindowTransactionStatus status = EFrameWindowTransactionStatus::Invalid;
	const std::size_t acceptedSurfaceCount = 0;
	const std::size_t rejectedSurfaceCount = 0;

	[[nodiscard]] bool Accepted() const noexcept
	{
		return status == EFrameWindowTransactionStatus::Succeeded;
	}
};

struct FrameWindowTransactionTelemetry final {
	const std::uint64_t layoutTransactions = 0;
	const std::uint64_t contentRequests = 0;
	const std::uint64_t deviceTransactions = 0;
	const std::uint64_t committedSurfaces = 0;
	const std::uint64_t partialTransactions = 0;
	const std::uint64_t rejectedSurfaceOperations = 0;
};

//! Pure, bounded per-window transaction boundary.
//!
//! Every surface receives the same monotonically increasing LayoutEpoch, but
//! commits remain per-surface. A missing or late surface therefore cannot hold
//! ready siblings behind a window-wide readiness barrier. Native code calls
//! CommitGdiBoundary only after child placement, synchronous invalidation, and
//! GdiFlush have completed.
class FrameWindowTransaction final {
public:
	explicit FrameWindowTransaction(std::size_t maximumSurfaceCount = 64) noexcept;

	FrameWindowTransaction(const FrameWindowTransaction&) = delete;
	FrameWindowTransaction& operator=(const FrameWindowTransaction&) = delete;
	FrameWindowTransaction(FrameWindowTransaction&&) = delete;
	FrameWindowTransaction& operator=(FrameWindowTransaction&&) = delete;

	[[nodiscard]] FrameWindowTransactionResult OpenSurface(
		const FrameWindowSurfaceSpec& spec);
	[[nodiscard]] FrameWindowTransactionResult CloseSurface(
		FrameSurfaceId surfaceId) noexcept;
	[[nodiscard]] FrameWindowTransactionResult Close() noexcept;

	[[nodiscard]] FrameWindowTransactionResult SetProjection(
		FrameSurfaceId surfaceId, const std::string& hostId,
		bool visible);
	[[nodiscard]] FrameWindowTransactionResult BeginLayout() noexcept;
	[[nodiscard]] FrameWindowTransactionResult NotifyContent(
		FrameSurfaceId surfaceId) noexcept;
	[[nodiscard]] FrameWindowTransactionResult SetDeviceEpoch(
		std::uint64_t deviceEpoch) noexcept;

	[[nodiscard]] std::optional<FrameSurfaceAdapterSnapshot> CommitSurfaceGdi(
		FrameSurfaceId surfaceId) noexcept;
	[[nodiscard]] std::vector<FrameSurfaceAdapterSnapshot>
		CommitGdiBoundary();

	[[nodiscard]] std::optional<FrameSurfaceAdapterSnapshot> SurfaceSnapshot(
		FrameSurfaceId surfaceId) const;
	[[nodiscard]] std::vector<FrameSurfaceAdapterSnapshot> Snapshots() const;
	[[nodiscard]] std::uint64_t LayoutEpoch() const noexcept { return m_layoutEpoch; }
	[[nodiscard]] std::uint64_t DeviceEpoch() const noexcept { return m_deviceEpoch; }
	[[nodiscard]] std::size_t Size() const noexcept { return m_surfaces.size(); }
	[[nodiscard]] FrameWindowTransactionTelemetry Telemetry() const noexcept;

private:
	template<typename Operation>
	[[nodiscard]] FrameWindowTransactionResult ApplyToOpenSurfaces(Operation operation) noexcept;
	[[nodiscard]] FrameSurfaceCommitState* Find(FrameSurfaceId surfaceId) noexcept;
	[[nodiscard]] const FrameSurfaceCommitState* Find(FrameSurfaceId surfaceId) const noexcept;
	[[nodiscard]] FrameWindowTransactionResult SingleResult(
		const FrameSurfaceAdapterResult& result) noexcept;

	std::size_t m_maximumSurfaceCount = 1;
	std::uint64_t m_layoutEpoch = 1;
	std::uint64_t m_deviceEpoch = 1;
	bool m_closed = false;
	std::vector<std::unique_ptr<FrameSurfaceCommitState>> m_surfaces;
	std::uint64_t m_layoutTransactions = 0;
	std::uint64_t m_contentRequests = 0;
	std::uint64_t m_deviceTransactions = 0;
	std::uint64_t m_committedSurfaces = 0;
	std::uint64_t m_partialTransactions = 0;
	std::uint64_t m_rejectedSurfaceOperations = 0;
};

} // namespace workbench::rendering
