/*! @file
 * @brief HWND-free model of the terminal panel's ordered groups and split trees.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "TerminalPaneLayout.h"
#include "terminal/runtime/TerminalRuntimeTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace terminal {

//! One terminal group of the panel layout: the leaf tab ids in depth-first
//! order plus the recursive split tree that produces that order. Node indices
//! inside `nodes` are local to the group; `root` is the tree entry point.
//! Unreachable nodes may remain in `nodes` after a collapse; only the tree
//! reachable from `root` defines the layout. Kept free of native handles so
//! the model can be exercised without a window.
struct TerminalPaneGroup final {
	std::vector<std::uint64_t> tabIds{};
	std::vector<TerminalPaneLayoutTreeNode> nodes{};
	std::size_t root{};
};

//! Whether a layout operation committed a change.
enum class TerminalLayoutEdit : std::uint8_t { Unchanged, Changed };

//! Where a terminal sits inside its group's leaf order (#415 Phase 4). The
//! terminal list paints the matching tree glyph inside the row label, as
//! upstream terminalTabsList.ts composes it: U+250C for the first leaf,
//! U+251C for interior leaves, U+2514 for the last. A single-terminal group,
//! or a tab in no group at all, carries no glyph.
enum class TerminalSplitPosition : std::uint8_t {
	None,
	First,
	Middle,
	Last,
};

//! The tree-glyph label prefix for `position`: U+250C/U+251C/U+2514 plus a
//! space, matching the strings upstream terminalTabsList.ts builds. Empty
//! for None.
[[nodiscard]] constexpr const wchar_t* TerminalSplitPrefix( TerminalSplitPosition position ) noexcept
{
	switch( position ) {
	case TerminalSplitPosition::First: return L"\u250C ";
	case TerminalSplitPosition::Middle: return L"\u251C ";
	case TerminalSplitPosition::Last: return L"\u2514 ";
	default: return L"";
	}
}

//! Which side of the drop target the moved terminal ends on (#415 Phase 6).
enum class TerminalDropSide : std::uint8_t { Before, After };

//! Pure model of the terminal panel's group list. A terminal session belongs
//! to exactly one group, and only the selected group owns native viewport
//! HWNDs at a time; this type owns neither the renderers nor the sessions,
//! only the ordered groups, each group's recursive split tree (orientation,
//! weights, leaves as tab ids), and the optional active group index.
//!
//! The group keeps a recursive split tree so an orthogonal split affects only
//! the focused pane, e.g. a full height left pane beside two stacked panes on
//! the right. Invariants maintained by every mutation: a tab id appears in at
//! most one group, no group outlives its last tab (the emptied group is
//! erased and the active index adjusted), a reachable split node has at least
//! two children whose weights are positive, and `tabIds` always equals the
//! depth-first leaf order of `root`.
class TerminalGroupLayout final {
public:
	TerminalGroupLayout() = default;

	[[nodiscard]] std::size_t GroupCount() const noexcept;
	[[nodiscard]] const TerminalPaneGroup* GroupAt( std::size_t index ) const noexcept;
	//! The ordered groups, for projections that export the layout as plain
	//! data (#415 Phase 3). The reference is invalidated by any mutation.
	[[nodiscard]] const std::vector<TerminalPaneGroup>& Groups() const noexcept;
	[[nodiscard]] std::optional<std::size_t> ActiveGroupIndex() const noexcept;
	[[nodiscard]] const TerminalPaneGroup* ActiveGroup() const noexcept;
	//! Visit the active group's panes in display order. Native creation may
	//! reenter the layout, so no group reference can span a call. A rejection
	//! or a stale projection ends the visit; the caller owns any built prefix.
	template<class Visit>
	[[nodiscard]] bool VisitActivePanes( Visit&& visit ) const
	{
		const auto* group = ActiveGroup();
		if( !group ) return true;
		const auto order = group->tabIds;
		for( std::size_t index = 0; index < order.size(); ++index ) {
			if( !ActivePanesMatch(order, index) ) return false;
			if( !visit(order[index]) ) return false;
		}
		return ActivePanesMatch(order, std::nullopt);
	}
	[[nodiscard]] std::optional<std::size_t> FindGroup( std::uint64_t tabId ) const noexcept;
	//! The group index `direction` steps away from the active one, wrapping
	//! around; the active index itself is never changed. Absent when empty.
	[[nodiscard]] std::optional<std::size_t> RelativeGroupIndex( int direction ) const noexcept;
	//! The terminal list's row order (#415 Phase 4): every group in order,
	//! each contributing its leaf tab ids in depth-first order (upstream
	//! terminalTabsList.ts' `instances`).
	[[nodiscard]] std::vector<std::uint64_t> InstancesInOrder() const;
	//! `tabId`'s position inside its group's leaf order. None when the tab
	//! is in no group or its group holds a single terminal.
	[[nodiscard]] TerminalSplitPosition SplitPositionOf( std::uint64_t tabId ) const noexcept;
	[[nodiscard]] std::optional<TerminalPaneOrientation> NodeOrientation( std::size_t groupIndex,
		std::size_t nodeIndex ) const noexcept;
	//! The orientation of the split node that directly contains `tabId`'s
	//! leaf; Horizontal when the leaf has no parent or the tab is unknown.
	[[nodiscard]] TerminalPaneOrientation PaneOrientationForTab( std::size_t groupIndex,
		std::uint64_t tabId ) const noexcept;

	//! Appends a new single-leaf group holding `tabId` at the end. The active
	//! group is not changed. Returns the new group's index.
	std::size_t AppendGroup( std::uint64_t tabId );
	//! Returns the group already containing `tabId` when there is one.
	//! Otherwise appends a new single-leaf group and makes it active.
	std::size_t EnsureGroupForTab( std::uint64_t tabId );
	//! Stores the active index as given; validity is enforced lazily by
	//! ActiveGroup()/NormalizeActiveGroup().
	void SetActiveGroup( std::optional<std::size_t> index ) noexcept;
	//! Repairs the active index after external changes: drops it when it is
	//! out of range, and selects the first group when none is active.
	void NormalizeActiveGroup() noexcept;
	//! Removes `tabId`'s leaf from its group and collapses any split left
	//! with a single child. An emptied group is erased and the active index
	//! adjusted. Returns false when no group contained the tab.
	[[nodiscard]] bool RemoveTab( std::uint64_t tabId );
	//! Moves a split leaf to a new last group without activating that group.
	[[nodiscard]] TerminalLayoutEdit Unsplit( std::uint64_t tabId );
	//! Joins known distinct tabs atomically and activates the first one's group.
	[[nodiscard]] TerminalLayoutEdit Join( const std::vector<std::uint64_t>& tabIds );
	//! Exchanges leaf identities without changing positions or their weights.
	[[nodiscard]] TerminalLayoutEdit Swap( std::uint64_t first, std::uint64_t second );
	//! Previous or next leaf in this group, wrapping; absent for a lone leaf.
	[[nodiscard]] std::optional<std::uint64_t> RelativeLeaf( std::uint64_t tabId, int direction ) const;
	//! Moves `sourceId`'s leaf beside `targetId`'s leaf (upstream TerminalGroupService.moveInstance).
	[[nodiscard]] TerminalLayoutEdit MoveInstance( std::uint64_t sourceId, std::uint64_t targetId,
		TerminalPaneOrientation orientation, TerminalDropSide side );
	//! Upstream TerminalGroupService.moveGroup, for a drop on a terminal list row.
	[[nodiscard]] TerminalLayoutEdit MoveGroup( std::uint64_t sourceId, std::uint64_t targetId );
	//! Upstream moveGroupToEnd, for a drop on the list's empty area.
	[[nodiscard]] TerminalLayoutEdit MoveGroupToEnd( std::uint64_t sourceId );
	//! Splits `primaryId`'s leaf in `groupIndex`'s tree on `orientation`.
	//! When the leaf's parent already splits on that axis the new leaf is
	//! inserted beside it and the row/column is equalized; otherwise the leaf
	//! is wrapped in a new two-child split. Returns false when `primaryId`
	//! is not in the group.
	[[nodiscard]] bool InsertPaneSplit( std::size_t groupIndex, std::uint64_t primaryId,
		std::uint64_t newId, TerminalPaneOrientation orientation );
	//! Recomputes the two weights beside a dragged divider so `firstExtent`
	//! out of `combinedExtent` pixels becomes their share of the combined
	//! weight. Returns false when the node or child position is invalid.
	[[nodiscard]] bool ApplyDividerResize( std::size_t groupIndex, std::size_t nodeIndex,
		std::size_t childPosition, int firstExtent, int combinedExtent );
	//! Validates `group` and appends it (#415 Phase 3 restore): the tree must
	//! be non-empty, `root` in range, every reachable leaf id non-zero, used
	//! once within the tree and not already in another group, every reachable
	//! split must own at least two children with a matching positive weight
	//! each, child indices must stay in range and acyclic, and `tabIds` must
	//! equal the depth-first leaf order. Unreachable nodes are dead data and
	//! ignored. Returns the new group's index; a rejected group changes
	//! nothing and returns nullopt.
	[[nodiscard]] std::optional<std::size_t> InstallGroup( TerminalPaneGroup group );
	//! Repairs `groupIndex`'s tree in place: malformed weight lists are reset
	//! to equal 1000 weights and `tabIds` is rebuilt in depth-first order.
	void NormalizeGroup( std::size_t groupIndex );
	//! Replaces a whole group record, used to roll a failed split back.
	void ReplaceGroup( std::size_t index, TerminalPaneGroup group );
	void Clear() noexcept;

private:
	struct PaneLocation final {
		std::size_t nodeIndex{};
		std::optional<std::size_t> parentIndex{};
		std::size_t childPosition{};
	};

	struct RemovePaneResult final {
		bool removed{};
		std::optional<std::size_t> replacement{};
	};

	static void CollectTabIds( const TerminalPaneGroup& group, std::size_t nodeIndex,
		std::vector<std::uint64_t>& tabIds );
	[[nodiscard]] static bool ValidateGroupTree( const TerminalPaneGroup& group );
	static void NormalizeNode( TerminalPaneGroup& group, std::size_t nodeIndex ) noexcept;
	static void NormalizeGroupTree( TerminalPaneGroup& group );
	static std::optional<PaneLocation> FindPaneLocation( const TerminalPaneGroup& group,
		std::size_t nodeIndex, std::uint64_t tabId ) noexcept;
	static RemovePaneResult RemovePaneFromNode( TerminalPaneGroup& group, std::size_t nodeIndex,
		std::uint64_t tabId ) noexcept;
	//! Depth-first structural equality of two nodes and their subtrees;
	//! leaf ids, orientations and weights must all match.
	[[nodiscard]] static bool NodesEquivalent( const TerminalPaneGroup& left, std::size_t leftNode,
		const TerminalPaneGroup& right, std::size_t rightNode ) noexcept;
	//! Reachable-tree equality of two groups; dead nodes are ignored.
	[[nodiscard]] static bool GroupsEquivalent( const TerminalPaneGroup& left,
		const TerminalPaneGroup& right ) noexcept;
	//! Whether the ordered groups' reachable trees and the active index
	//! all equal `other`'s.
	[[nodiscard]] bool EquivalentState( const TerminalGroupLayout& other ) const noexcept;
	//! The leaf identifying the active group when the index is in range.
	[[nodiscard]] std::optional<std::uint64_t> ActiveLeaf() const noexcept;
	//! Repoints the active index at `activeTab`'s group after a whole-group
	//! reorder; absent or unresolvable leaves the stored index alone.
	void RestoreActiveGroup( std::optional<std::uint64_t> activeTab ) noexcept;
	//! Re-read the live group before each pane, then check the whole order
	//! once at the end so that visiting all panes stays linear.
	[[nodiscard]] bool ActivePanesMatch( const std::vector<std::uint64_t>& order,
		std::optional<std::size_t> index ) const noexcept;
	[[nodiscard]] TerminalPaneGroup* MutableGroupAt( std::size_t index ) noexcept;

	std::vector<TerminalPaneGroup> m_groups;
	std::optional<std::size_t> m_activeGroup;
};

} // namespace terminal
