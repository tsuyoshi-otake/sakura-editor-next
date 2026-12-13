/*! @file
    Copyright (C) 2026, Sakura Editor Organization
    SPDX-License-Identifier: Zlib
*/
#pragma once

#include "env/CAppNodeManager.h"
#include <algorithm>
#include <span>
#include <vector>

namespace workbench::window {

// Zero is also the reply from a window that does not implement the message.
enum class SaveReply : LRESULT { Failed = 0, SavedOrClean, Cancelled };

struct SaveTarget {
	const HWND window;
	const int group;
	const DWORD processId;
};

[[nodiscard]] inline bool MatchesSaveTarget(const EditNode* node, int group, DWORD processId) noexcept
{
	return node && group > 0 && node->m_nGroup == group && processId == ::GetCurrentProcessId() && !node->m_bClosing;
}

// Each merged tab has its own editor process. Freeze membership before a Save As
// dialog can pump messages. GetOpenedWindowArr returns an array offset in
// m_nIndex, so use the owning process to guard against a recycled HWND.
template<class Owner, class Save>
[[nodiscard]] SaveReply SaveMergedTabs(std::span<const EditNode> nodes, HWND current, Owner owner, Save save)
{
	const auto origin = std::ranges::find(nodes, current, &EditNode::m_hWnd);
	if (origin == nodes.end() || origin->m_nGroup <= 0 || origin->m_bClosing) return SaveReply::Failed;
	std::vector<SaveTarget> targets{ { current, origin->m_nGroup, ::GetCurrentProcessId() } };
	for (const auto& node : nodes) {
		if (node.m_nGroup != origin->m_nGroup || node.m_hWnd == current) continue;
		if (node.m_bClosing) return SaveReply::Failed;
		const auto processId = owner(node.m_hWnd);
		if (!processId) return SaveReply::Failed;
		targets.push_back({ node.m_hWnd, node.m_nGroup, processId });
	}
	for (const auto& target : targets) {
		const auto reply = save(target);
		if (reply != SaveReply::SavedOrClean) return reply;
	}
	return SaveReply::SavedOrClean;
}

} // namespace workbench::window
