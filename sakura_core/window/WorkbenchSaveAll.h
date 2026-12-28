/*! @file
    Copyright (C) 2026, Sakura Editor Organization
    SPDX-License-Identifier: Zlib
*/
#pragma once

#include "env/CAppNodeManager.h"
#include "cxx/WindowMessage.hpp"
#include <algorithm>
#include <span>
#include <vector>

namespace workbench::window {

// Zero is also the reply from a window that does not implement the message.
enum class SaveReply : LRESULT { Failed = 0, SavedOrClean, Cancelled };

struct SaveTarget {
	constexpr SaveTarget(cxx::WindowMessage::Handle target, int groupId, DWORD ownerProcessId) noexcept
		: window(target), group(groupId), processId(ownerProcessId) {}
	const cxx::WindowMessage::Handle window;
	const int group;
	const DWORD processId;
};

[[nodiscard]] inline bool MatchesSaveTarget(const EditNode* node, int group, DWORD processId) noexcept
{
	return node && group > 0 && node->GroupId() == group && processId == ::GetCurrentProcessId() && !node->IsClosing();
}

// Each merged tab has its own editor process. Freeze membership before a Save As
// dialog can pump messages. GetOpenedWindowArr returns an array offset in
// m_nIndex, so use the owning process to guard against a recycled HWND.
template<class Owner, class Save>
[[nodiscard]] SaveReply SaveMergedTabs(std::span<const EditNode> nodes, cxx::WindowMessage::Handle current, Owner owner, Save save)
{
	const auto origin = std::ranges::find(nodes, current, &EditNode::GetHwnd);
	if (origin == nodes.end() || origin->GroupId() <= 0 || origin->IsClosing()) return SaveReply::Failed;
	std::vector<SaveTarget> targets{ { current, origin->GroupId(), ::GetCurrentProcessId() } };
	for (const auto& node : nodes) {
		if (node.GroupId() != origin->GroupId() || node.GetHwnd() == current) continue;
		if (node.IsClosing()) return SaveReply::Failed;
		const auto processId = owner(node.GetHwnd());
		if (!processId) return SaveReply::Failed;
		targets.push_back({ node.GetHwnd(), node.GroupId(), processId });
	}
	for (const auto& target : targets) {
		const auto reply = save(target);
		if (reply != SaveReply::SavedOrClean) return reply;
	}
	return SaveReply::SavedOrClean;
}

} // namespace workbench::window
