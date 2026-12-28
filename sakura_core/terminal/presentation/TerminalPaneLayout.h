/*! @file */
#pragma once

#include "TerminalTabPresentation.h"
#include "terminal/runtime/TerminalRuntimeTypes.h"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace terminal {

struct TerminalPaneLayoutInput {
	RECT content{};
	unsigned int dpi{ 96 };
	std::size_t paneCount{};
	std::span<const int> paneWeights{};
	bool showTabs{};
	TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
	//! The terminal list location is a presentation policy; this layout remains
	//! the sole authority for the resulting pane/list rectangles.
	TerminalTabsLocation tabsLocation{ TerminalTabsLocation::Right };
};

//! A node in the recursive terminal split tree. A leaf has no children and
//! identifies one terminal session; an internal node lays its children out on
//! one axis. Child indices refer to the same tree vector and are intentionally
//! independent of native HWNDs or terminal-session ownership.
class TerminalPaneLayoutTreeNode final {
public:
	[[nodiscard]] static TerminalPaneLayoutTreeNode Leaf( std::uint64_t tabId )
	{
		return { tabId, {}, {}, TerminalPaneOrientation::Horizontal };
	}

	// Imported splits may have malformed weights. Installation and
	// normalization remain responsible for rejecting or repairing them.
	[[nodiscard]] static TerminalPaneLayoutTreeNode Split( TerminalPaneOrientation axis,
		std::vector<std::size_t> childIndices, std::vector<int> childWeights )
	{
		return { 0, std::move(childIndices), std::move(childWeights), axis };
	}

	[[nodiscard]] std::uint64_t LeafId() const noexcept { return leafId; }
	[[nodiscard]] const auto& Children() const noexcept { return children; }
	[[nodiscard]] const auto& Weights() const noexcept { return weights; }
	[[nodiscard]] TerminalPaneOrientation Orientation() const noexcept { return orientation; }

private:
	friend class TerminalGroupLayout;

	TerminalPaneLayoutTreeNode( std::uint64_t tabId, std::vector<std::size_t> childIndices,
		std::vector<int> childWeights, TerminalPaneOrientation axis )
		: leafId(tabId), children(std::move(childIndices)), weights(std::move(childWeights)), orientation(axis) {}

	std::uint64_t leafId;
	std::vector<std::size_t> children;
	std::vector<int> weights;
	TerminalPaneOrientation orientation;
};

struct TerminalPaneTreeLayoutInput {
	RECT content{};
	unsigned int dpi{ 96 };
	std::span<const TerminalPaneLayoutTreeNode> nodes{};
	std::size_t root{};
	bool showTabs{};
	TerminalTabsLocation tabsLocation{ TerminalTabsLocation::Right };
};

struct TerminalPaneDragTarget final {
	const std::size_t nodeIndex{};
	const std::size_t childPosition{};
	const RECT firstPane;
	const RECT secondPane;
};

//! A flat divider can be painted but cannot resize a recursive split.
struct TerminalPaneDivider final {
	const RECT bounds;
	const std::optional<TerminalPaneDragTarget> target;
};

class TerminalPaneLayoutResult final {
public:
	[[nodiscard]] const RECT& PanesBounds() const noexcept { return panesBounds; }
	[[nodiscard]] const RECT& TabsBounds() const noexcept { return tabsBounds; }
	[[nodiscard]] const RECT& TabsDivider() const noexcept { return tabsDivider; }
	[[nodiscard]] const auto& Panes() const noexcept { return panes; }
	[[nodiscard]] const auto& PaneDividers() const noexcept { return paneDividers; }
	[[nodiscard]] TerminalPaneOrientation Orientation() const noexcept { return orientation; }
	[[nodiscard]] const TerminalPaneDragTarget* DragTarget( std::size_t index ) const noexcept
	{
		if( index >= paneDividers.size() || !paneDividers[index].target ) return nullptr;
		return &*paneDividers[index].target;
	}

private:
	friend TerminalPaneLayoutResult CalculateTerminalPaneLayout( const TerminalPaneLayoutInput& input ) noexcept;
	friend TerminalPaneLayoutResult CalculateTerminalPaneTreeLayout( const TerminalPaneTreeLayoutInput& input ) noexcept;

	RECT panesBounds{};
	RECT tabsBounds{};
	RECT tabsDivider{};
	std::vector<RECT> panes;
	std::vector<TerminalPaneDivider> paneDividers;
	TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
};

[[nodiscard]] TerminalPaneLayoutResult CalculateTerminalPaneLayout( const TerminalPaneLayoutInput& input ) noexcept;
[[nodiscard]] TerminalPaneLayoutResult CalculateTerminalPaneTreeLayout(
	const TerminalPaneTreeLayoutInput& input ) noexcept;

} // namespace terminal
