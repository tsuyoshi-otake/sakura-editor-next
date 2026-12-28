/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace workbench::viewcontainer {

//! VS Code paneview.ts / paneview.css at e6aeab60511647b9b00f0bf2f0f02b15f278abb5.
//! A pane header is not the physical host's ViewContainer title bar.
inline constexpr int kViewPaneHeaderDip = 22;
inline constexpr int kViewPaneHeaderIconInsetDip = 2;
inline constexpr int kViewPaneIconDip = 16;
inline constexpr int kViewPaneHeaderTextGapDip = 2;
inline constexpr int kViewPaneRowDip = 22;
inline constexpr int kViewPaneRowInsetDip = 10;
inline constexpr int kViewPaneSashDip = 4;
inline constexpr int kViewPaneMinimumBodyDip = 120;
inline constexpr int kViewPaneActionPaddingDip = 2;
inline constexpr int kViewPaneActionGapDip = 4;
inline constexpr int kViewPaneActionTrailingDip = 8;
inline constexpr std::size_t kMaximumViewPanes = 64;

class ViewPaneSize final {
public:
	constexpr ViewPaneSize() noexcept = default;
	constexpr ViewPaneSize(bool collapsed, int preferredBody, int minimumBody) noexcept
		: m_collapsed(collapsed), m_preferredBody(preferredBody), m_minimumBody(minimumBody) {}

	[[nodiscard]] constexpr bool Valid() const noexcept
	{
		return m_preferredBody >= 0 && m_preferredBody <= 1000000
			&& m_minimumBody >= 0 && m_minimumBody <= 1000000;
	}
	[[nodiscard]] constexpr int MinimumBody() const noexcept { return m_collapsed ? 0 : m_minimumBody; }
	[[nodiscard]] constexpr int GrowthWeight() const noexcept
	{
		return m_collapsed ? 0 : (std::max)(1, m_preferredBody - m_minimumBody);
	}

private:
	bool m_collapsed{};
	int m_preferredBody{};
	int m_minimumBody{};
};

class ViewPaneBounds final {
public:
	constexpr ViewPaneBounds() noexcept = default;
	[[nodiscard]] constexpr int Top() const noexcept { return m_top; }
	[[nodiscard]] constexpr int HeaderBottom() const noexcept { return m_headerBottom; }
	[[nodiscard]] constexpr int Bottom() const noexcept { return m_bottom; }
	[[nodiscard]] constexpr int Height() const noexcept { return m_bottom - m_top; }
	[[nodiscard]] constexpr int BodyHeight() const noexcept { return m_bottom - m_headerBottom; }

private:
	friend class ViewPaneStackLayout;
	friend constexpr bool operator==(const ViewPaneBounds&, const ViewPaneBounds&) noexcept = default;
	constexpr ViewPaneBounds(int top, int headerHeight, int bodyHeight) noexcept
		: m_top(top), m_headerBottom(top + headerHeight), m_bottom(m_headerBottom + bodyHeight) {}

	int m_top{};
	int m_headerBottom{};
	int m_bottom{};
};

class ViewPaneStackLayout final {
public:
	[[nodiscard]] constexpr bool Valid() const noexcept { return m_valid; }
	[[nodiscard]] constexpr int ContentHeight() const noexcept { return m_contentHeight; }
	[[nodiscard]] constexpr std::span<const ViewPaneBounds> Panes() const noexcept
	{
		return { m_panes.data(), m_count };
	}

private:
	friend constexpr ViewPaneStackLayout BuildViewPaneStackLayout(
		std::span<const ViewPaneSize>, int, int) noexcept;

	// Only validated sizes reach this point. Consecutive bounds share an edge,
	// and unused array slots are never exposed to callers.
	constexpr void Append(int headerHeight, int bodyHeight) noexcept
	{
		auto& pane = m_panes[m_count++];
		pane = ViewPaneBounds(m_contentHeight, headerHeight, bodyHeight);
		m_contentHeight = pane.Bottom();
	}

	std::array<ViewPaneBounds, kMaximumViewPanes> m_panes{};
	std::size_t m_count{};
	int m_contentHeight{};
	bool m_valid{};
};

//! O(N), allocation-free vertical SplitView projection in physical pixels.
//! Minimum extents cause outer scrolling instead of clipping later headers.
//! Expanded bodies share surplus proportionally; collapsed bodies use no space.
[[nodiscard]] constexpr ViewPaneStackLayout BuildViewPaneStackLayout(
	const std::span<const ViewPaneSize> sizes, const int viewportHeight, const int headerHeight) noexcept
{
	ViewPaneStackLayout result;
	if (sizes.size() > kMaximumViewPanes || viewportHeight < 0 || viewportHeight > 1000000
		|| headerHeight < 1 || headerHeight > 1024) return result;
	std::int64_t minimum = static_cast<std::int64_t>(sizes.size()) * headerHeight;
	std::int64_t weight{};
	for (const auto& size : sizes) {
		if (!size.Valid()) return result;
		minimum += size.MinimumBody();
		weight += size.GrowthWeight();
	}
	const auto extra = std::max<std::int64_t>(0, viewportHeight - minimum);
	std::int64_t accumulatedWeight{}, assignedExtra{};
	for (const auto& size : sizes) {
		accumulatedWeight += size.GrowthWeight();
		const auto cumulative = weight == 0 ? 0 : extra * accumulatedWeight / weight;
		result.Append(headerHeight, size.MinimumBody() + static_cast<int>(cumulative - assignedExtra));
		assignedExtra = cumulative;
	}
	result.m_valid = true;
	return result;
}

} // namespace workbench::viewcontainer
