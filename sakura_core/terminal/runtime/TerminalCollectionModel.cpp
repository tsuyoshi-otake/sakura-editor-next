/*! @file @brief HWND-free logical terminal topology model. */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "terminal/runtime/TerminalCollectionModel.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace terminal::runtime::topology {
namespace {

template <typename T>
T NonZeroLimit(T value) noexcept
{
	return value == 0 ? T{ 1 } : value;
}

bool IsValidUtf8(const std::string& value) noexcept
{
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80U) {
			if (first < 0x20U || first == 0x7fU) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2U && first <= 0xdfU) {
			continuationCount = 1;
			codePoint = first & 0x1fU;
		} else if (first >= 0xe0U && first <= 0xefU) {
			continuationCount = 2;
			codePoint = first & 0x0fU;
		} else if (first >= 0xf0U && first <= 0xf4U) {
			continuationCount = 3;
			codePoint = first & 0x07U;
		} else {
			return false;
		}
		if (continuationCount >= value.size() - index) return false;
		for (std::size_t offset = 1; offset <= continuationCount; ++offset) {
			const auto continuation = static_cast<unsigned char>(value[index + offset]);
			if ((continuation & 0xc0U) != 0x80U) return false;
			codePoint = (codePoint << 6U) | (continuation & 0x3fU);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffffU
			|| (codePoint >= 0xd800U && codePoint <= 0xdfffU)
			|| (codePoint >= 0x80U && codePoint <= 0x9fU)) return false;
		index += continuationCount + 1;
	}
	return true;
}

template <typename TId>
bool Contains(const std::vector<TId>& ids, const TId id) noexcept
{
	return std::find(ids.begin(), ids.end(), id) != ids.end();
}

bool IsZeroWeight(const std::uint16_t weight) noexcept
{
	return weight == 0;
}

} // namespace

TerminalLayoutNode TerminalLayoutNode::Leaf(const TerminalPaneId paneId, const TerminalInstanceId instanceId) noexcept
{
	TerminalLayoutNode node;
	node.m_kind = TerminalLayoutNodeKind::Pane;
	node.m_paneId = paneId;
	node.m_instanceId = instanceId;
	return node;
}

TerminalLayoutNode TerminalLayoutNode::Split(const TerminalPaneOrientation orientation,
	std::vector<TerminalLayoutNode> children, std::vector<std::uint16_t> weights)
{
	TerminalLayoutNode node;
	node.m_kind = TerminalLayoutNodeKind::Split;
	node.m_orientation = orientation;
	node.m_children = std::move(children);
	if (weights.size() != node.m_children.size() || std::any_of(weights.begin(), weights.end(), IsZeroWeight)) {
		weights.assign(node.m_children.size(), 1);
	}
	node.m_weights = std::move(weights);
	return node;
}

//! Reserved IDs stay spent if insertion throws. Until publication the new
//! records must not become an orphaned window, pane or session.
class TerminalCollectionModel::PendingCreation final {
public:
	PendingCreation(TerminalCollectionModel& owner, TerminalSessionId session,
		TerminalWindowId window, TerminalPaneId pane) noexcept
		: m_owner(&owner), m_session(session), m_window(window), m_pane(pane) {}
	PendingCreation(const PendingCreation&) = delete;
	PendingCreation& operator=(const PendingCreation&) = delete;
	~PendingCreation()
	{
		if (!m_owner) return;
		if (m_pane) m_owner->m_panes.erase(m_pane);
		if (m_window) m_owner->m_windows.erase(m_window);
		if (m_session) m_owner->m_sessions.erase(m_session);
	}
	void Commit() noexcept { m_owner = nullptr; }

private:
	TerminalCollectionModel* m_owner;
	const TerminalSessionId m_session;
	const TerminalWindowId m_window;
	const TerminalPaneId m_pane;
};

void TerminalCollectionModel::SessionState::Add(TerminalWindowId window, bool detached)
{
	m_order.push_back(window);
	if (!detached || !m_activeWindow) m_activeWindow = window;
}

void TerminalCollectionModel::SessionState::Remove(TerminalWindowId window) noexcept
{
	const auto found = std::find(m_order.begin(), m_order.end(), window);
	if (found == m_order.end()) return;
	const auto next = m_order.erase(found);
	if (m_activeWindow != window) return;
	m_activeWindow = m_order.empty() ? TerminalWindowId{} : next == m_order.end() ? m_order.back() : *next;
}

bool TerminalCollectionModel::WindowState::RemovePane(const std::vector<std::size_t>& path,
	TerminalPaneId pane, TerminalPaneId fallback)
{
	if (!RemoveAtPath(m_root, path, 0)) return false;
	if (m_activePane == pane) m_activePane = fallback;
	return true;
}

TerminalCollectionModel::TerminalCollectionModel()
	: TerminalCollectionModel(TerminalCollectionLimits{})
{
}

TerminalCollectionModel::TerminalCollectionModel(TerminalCollectionLimits limits)
	: m_limits(std::move(limits))
{
	m_limits.maximumSessions = NonZeroLimit(m_limits.maximumSessions);
	m_limits.maximumWindows = NonZeroLimit(m_limits.maximumWindows);
	m_limits.maximumPanes = NonZeroLimit(m_limits.maximumPanes);
	m_limits.maximumNameBytes = NonZeroLimit(m_limits.maximumNameBytes);
	m_limits.maximumSessionId = NonZeroLimit(m_limits.maximumSessionId);
	m_limits.maximumWindowId = NonZeroLimit(m_limits.maximumWindowId);
	m_limits.maximumPaneId = NonZeroLimit(m_limits.maximumPaneId);
	m_limits.maximumInstanceId = NonZeroLimit(m_limits.maximumInstanceId);
	m_limits.maximumTopologyRevision = NonZeroLimit(m_limits.maximumTopologyRevision);
}

TerminalTopologyResult TerminalCollectionModel::BaseResult(const ETerminalTopologyResultCode code) const noexcept
{
	return { code, m_revision };
}

TerminalTopologyResult TerminalCollectionModel::CheckMutation(
	const std::optional<TerminalTopologyRevision> expected) const noexcept
{
	if (expected && *expected != m_revision) return BaseResult(ETerminalTopologyResultCode::StaleRevision);
	return BaseResult(ETerminalTopologyResultCode::Succeeded);
}

bool TerminalCollectionModel::CanAdvanceRevision() const noexcept
{
	return m_revision.value != m_limits.maximumTopologyRevision;
}

void TerminalCollectionModel::AdvanceRevision() noexcept
{
	if (CanAdvanceRevision()) ++m_revision.value;
}

bool TerminalCollectionModel::IsNameAvailable(const std::string& name,
	const std::optional<TerminalSessionId> except) const noexcept
{
	return std::ranges::none_of(m_order, [&](const auto id) {
		if (except && id == *except) return false;
		const auto it = m_sessions.find(id);
		return it != m_sessions.end() && it->second.name == name;
	});
}

bool TerminalCollectionModel::IsWindowNameAvailable(const SessionState& session, const std::string& name,
	const std::optional<TerminalWindowId> except) const noexcept
{
	return std::ranges::none_of(session.Order(), [&](const auto id) {
		if (except && id == *except) return false;
		const auto it = m_windows.find(id);
		return it != m_windows.end() && it->second.name == name;
	});
}

bool TerminalCollectionModel::AllocateSessionId(TerminalSessionId& id) noexcept
{
	if (m_nextSessionId == 0 || m_nextSessionId > m_limits.maximumSessionId) return false;
	id = { m_nextSessionId };
	m_nextSessionId = m_nextSessionId == m_limits.maximumSessionId ? 0 : m_nextSessionId + 1;
	return true;
}

bool TerminalCollectionModel::AllocateWindowId(TerminalWindowId& id) noexcept
{
	if (m_nextWindowId == 0 || m_nextWindowId > m_limits.maximumWindowId) return false;
	id = { m_nextWindowId };
	m_nextWindowId = m_nextWindowId == m_limits.maximumWindowId ? 0 : m_nextWindowId + 1;
	return true;
}

bool TerminalCollectionModel::AllocatePaneId(TerminalPaneId& id) noexcept
{
	if (m_nextPaneId == 0 || m_nextPaneId > m_limits.maximumPaneId) return false;
	id = { m_nextPaneId };
	m_nextPaneId = m_nextPaneId == m_limits.maximumPaneId ? 0 : m_nextPaneId + 1;
	return true;
}

bool TerminalCollectionModel::AllocateInstanceId(TerminalInstanceId& id) noexcept
{
	if (m_nextInstanceId == 0 || m_nextInstanceId > m_limits.maximumInstanceId) return false;
	id = { m_nextInstanceId };
	m_nextInstanceId = m_nextInstanceId == m_limits.maximumInstanceId ? 0 : m_nextInstanceId + 1;
	return true;
}

bool TerminalCollectionModel::IsValidOrientation(const TerminalPaneOrientation orientation) noexcept
{
	return orientation == TerminalPaneOrientation::Horizontal || orientation == TerminalPaneOrientation::Vertical;
}

bool TerminalCollectionModel::IsValidName(const std::string& value, const std::size_t maximumBytes) noexcept
{
	return !value.empty() && value.size() <= maximumBytes && IsValidUtf8(value);
}

bool TerminalCollectionModel::HasPane(const TerminalLayoutNode& node, const TerminalPaneId id) const noexcept
{
	if (node.IsLeaf()) return node.m_paneId == id;
	return std::any_of(node.m_children.begin(), node.m_children.end(), [this, id](const auto& child) {
		return HasPane(child, id);
	});
}

bool TerminalCollectionModel::FindPanePath(const TerminalLayoutNode& node, const TerminalPaneId id,
	std::vector<std::size_t>& path) const
{
	if (node.IsLeaf()) return node.m_paneId == id;
	for (std::size_t index = 0; index < node.m_children.size(); ++index) {
		path.push_back(index);
		if (FindPanePath(node.m_children[index], id, path)) return true;
		path.pop_back();
	}
	return false;
}

std::vector<TerminalPaneId> TerminalCollectionModel::Leaves(const TerminalLayoutNode& node)
{
	std::vector<TerminalPaneId> result;
	const auto collect = [&](const auto& self, const TerminalLayoutNode& current) -> void {
		if (current.IsLeaf()) result.push_back(current.PaneId());
		else for (const auto& child : current.Children()) self(self, child);
	};
	collect(collect, node);
	return result;
}

void TerminalCollectionModel::ErasePaneRecords(const TerminalLayoutNode& node) noexcept
{
	if (node.IsLeaf()) m_panes.erase(node.PaneId());
	else for (const auto& child : node.Children()) ErasePaneRecords(child);
}

bool TerminalCollectionModel::RemoveAtPath(TerminalLayoutNode& node, const std::vector<std::size_t>& path,
	const std::size_t depth)
{
	if (node.IsLeaf() || depth >= path.size()) return false;
	const auto childIndex = path[depth];
	if (childIndex >= node.m_children.size()) return false;
	if (depth + 1 == path.size()) {
		node.m_children.erase(node.m_children.begin() + static_cast<std::ptrdiff_t>(childIndex));
		if (node.m_children.size() == 1) {
			TerminalLayoutNode replacement = std::move(node.m_children.front());
			node = std::move(replacement);
		} else if (!node.m_children.empty()) {
			node.m_weights.erase(node.m_weights.begin() + static_cast<std::ptrdiff_t>(childIndex));
		}
		return true;
	}
	return RemoveAtPath(node.m_children[childIndex], path, depth + 1);
}

bool TerminalCollectionModel::SplitAtPath(TerminalLayoutNode& node, const std::vector<std::size_t>& path,
	const std::size_t depth, const TerminalPaneOrientation orientation, const TerminalLayoutNode& newLeaf)
{
	if (depth == path.size()) return false;
	if (node.IsLeaf()) return false;
	const auto childIndex = path[depth];
	if (childIndex >= node.m_children.size()) return false;
	if (depth + 1 == path.size()) {
		if (!node.m_children[childIndex].IsLeaf()) return false;
		if (node.m_orientation == orientation) {
			node.m_children.insert(node.m_children.begin() + static_cast<std::ptrdiff_t>(childIndex + 1), newLeaf);
			node.m_weights.assign(node.m_children.size(), 1);
		} else {
			std::vector<TerminalLayoutNode> children;
			children.push_back(node.m_children[childIndex]);
			children.push_back(newLeaf);
			node.m_children[childIndex] = TerminalLayoutNode::Split(orientation, std::move(children), { 1, 1 });
		}
		return true;
	}
	return SplitAtPath(node.m_children[childIndex], path, depth + 1, orientation, newLeaf);
}

TerminalTopologyResult TerminalCollectionModel::CreateSession(const TerminalSessionCreateRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	if (m_order.size() >= m_limits.maximumSessions || !CanAdvanceRevision()) {
		return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	}
	if (!request.name.empty() && !IsValidName(request.name, m_limits.maximumNameBytes)) {
		return BaseResult(ETerminalTopologyResultCode::InvalidRequest);
	}
	if (!request.initialWindowName.empty() && !IsValidName(request.initialWindowName, m_limits.maximumNameBytes)) {
		return BaseResult(ETerminalTopologyResultCode::InvalidRequest);
	}
	if (!request.name.empty() && !IsNameAvailable(request.name)) {
		return BaseResult(ETerminalTopologyResultCode::NameConflict);
	}
	if (request.createInitialWindow
		&& (m_windows.size() >= m_limits.maximumWindows || m_panes.size() >= m_limits.maximumPanes)) {
		return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	}

	TerminalSessionId sessionId;
	if (!AllocateSessionId(sessionId)) return BaseResult(ETerminalTopologyResultCode::IdentityExhausted);
	TerminalWindowId windowId;
	TerminalPaneId paneId;
	TerminalInstanceId instanceId;
	if (request.createInitialWindow
		&& (!AllocateWindowId(windowId) || !AllocatePaneId(paneId) || !AllocateInstanceId(instanceId))) {
		return BaseResult(ETerminalTopologyResultCode::IdentityExhausted);
	}

	const auto sessionName = request.name.empty() ? std::to_string(sessionId.value) : request.name;
	if (!IsValidName(sessionName, m_limits.maximumNameBytes) || !IsNameAvailable(sessionName)) {
		return BaseResult(ETerminalTopologyResultCode::NameConflict);
	}
	SessionState session{ sessionId, sessionName };
	PendingCreation staged(*this, sessionId, windowId, paneId);
	if (request.createInitialWindow) {
		const auto windowName = request.initialWindowName.empty() ? std::to_string(windowId.value) : request.initialWindowName;
		if (!IsValidName(windowName, m_limits.maximumNameBytes)
			|| !IsWindowNameAvailable(session, windowName)) return BaseResult(ETerminalTopologyResultCode::NameConflict);
		session.Add(windowId, false);
		m_windows.emplace(windowId, WindowState{ windowId, windowName, TerminalLayoutNode::Leaf(paneId, instanceId), paneId });
		m_panes.emplace(paneId, PaneState{ paneId, instanceId, sessionId, windowId });
	}
	m_sessions.emplace(sessionId, std::move(session));
	m_order.push_back(sessionId);
	staged.Commit();
	m_activeSession = sessionId;
	AdvanceRevision();
	if (!request.createInitialWindow) return { ETerminalTopologyResultCode::Succeeded, m_revision, sessionId, {}, {}, {}, true };
	return { ETerminalTopologyResultCode::Succeeded, m_revision, sessionId, windowId, paneId, instanceId, true };
}

TerminalTopologyResult TerminalCollectionModel::CreateTerminalWindow(const TerminalWindowCreateRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	const auto sessionIt = m_sessions.find(request.sessionId);
	if (sessionIt == m_sessions.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	if (m_windows.size() >= m_limits.maximumWindows || m_panes.size() >= m_limits.maximumPanes || !CanAdvanceRevision()) {
		return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	}
	if (!request.name.empty() && !IsValidName(request.name, m_limits.maximumNameBytes)) {
		return BaseResult(ETerminalTopologyResultCode::InvalidRequest);
	}
	if (!request.name.empty() && !IsWindowNameAvailable(sessionIt->second, request.name)) {
		return BaseResult(ETerminalTopologyResultCode::NameConflict);
	}
	TerminalWindowId windowId;
	TerminalPaneId paneId;
	TerminalInstanceId instanceId;
	if (!AllocateWindowId(windowId) || !AllocatePaneId(paneId) || !AllocateInstanceId(instanceId)) {
		return BaseResult(ETerminalTopologyResultCode::IdentityExhausted);
	}
	const auto windowName = request.name.empty() ? std::to_string(windowId.value) : request.name;
	if (!IsValidName(windowName, m_limits.maximumNameBytes)
		|| !IsWindowNameAvailable(sessionIt->second, windowName)) {
		return BaseResult(ETerminalTopologyResultCode::NameConflict);
	}
	PendingCreation staged(*this, {}, windowId, paneId);
	m_windows.emplace(windowId, WindowState{ windowId, windowName, TerminalLayoutNode::Leaf(paneId, instanceId), paneId });
	m_panes.emplace(paneId, PaneState{ paneId, instanceId, request.sessionId, windowId });
	sessionIt->second.Add(windowId, request.detached);
	staged.Commit();
	if (!request.detached || !m_activeSession) m_activeSession = request.sessionId;
	AdvanceRevision();
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, windowId, paneId, instanceId, true };
}

TerminalTopologyResult TerminalCollectionModel::SplitPane(const TerminalPaneSplitRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	if (!IsValidOrientation(request.orientation)) return BaseResult(ETerminalTopologyResultCode::InvalidRequest);
	const auto sessionIt = m_sessions.find(request.sessionId);
	const auto windowIt = m_windows.find(request.windowId);
	const auto paneIt = m_panes.find(request.paneId);
	if (sessionIt == m_sessions.end() || windowIt == m_windows.end() || paneIt == m_panes.end()
		|| paneIt->second.sessionId != request.sessionId || paneIt->second.windowId != request.windowId
		|| !Contains(sessionIt->second.Order(), request.windowId) || !HasPane(windowIt->second.Root(), request.paneId)) {
		return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	}
	if (m_panes.size() >= m_limits.maximumPanes || !CanAdvanceRevision()) {
		return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	}
	std::vector<std::size_t> path;
	if (!FindPanePath(windowIt->second.Root(), request.paneId, path)) {
		return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	}
	TerminalPaneId newPaneId;
	TerminalInstanceId newInstanceId;
	if (!AllocatePaneId(newPaneId) || !AllocateInstanceId(newInstanceId)) {
		return BaseResult(ETerminalTopologyResultCode::IdentityExhausted);
	}
	const auto newLeaf = TerminalLayoutNode::Leaf(newPaneId, newInstanceId);
	TerminalLayoutNode replacement = windowIt->second.Root();
	if (path.empty()) {
		std::vector<TerminalLayoutNode> children;
		children.push_back(replacement);
		children.push_back(newLeaf);
		replacement = TerminalLayoutNode::Split(request.orientation, std::move(children), { 1, 1 });
	} else if (!SplitAtPath(replacement, path, 0, request.orientation, newLeaf)) {
		return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	}
	m_panes.emplace(newPaneId, PaneState{ newPaneId, newInstanceId, request.sessionId, request.windowId });
	windowIt->second.CommitLayout(std::move(replacement), request.detached ? windowIt->second.ActivePane() : newPaneId);
	if (!request.detached) {
		sessionIt->second.Select(request.windowId);
		m_activeSession = request.sessionId;
	}
	AdvanceRevision();
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, request.windowId, newPaneId, newInstanceId, true };
}

TerminalTopologyResult TerminalCollectionModel::SelectSession(const TerminalSessionSelectRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	if (m_sessions.find(request.sessionId) == m_sessions.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	const bool changed = !m_activeSession || *m_activeSession != request.sessionId;
	if (changed) {
		if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
		m_activeSession = request.sessionId;
		AdvanceRevision();
	}
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, {}, {}, {}, changed };
}

TerminalTopologyResult TerminalCollectionModel::SelectWindow(const TerminalWindowSelectRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	const auto sessionIt = m_sessions.find(request.sessionId);
	const auto windowIt = m_windows.find(request.windowId);
	if (sessionIt == m_sessions.end() || windowIt == m_windows.end() || !Contains(sessionIt->second.Order(), request.windowId)) {
		return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	}
	const bool changed = !m_activeSession || *m_activeSession != request.sessionId || sessionIt->second.ActiveWindow() != request.windowId;
	if (changed) {
		if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
		m_activeSession = request.sessionId;
		sessionIt->second.Select(request.windowId);
		AdvanceRevision();
	}
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, request.windowId, {}, {}, changed };
}

TerminalTopologyResult TerminalCollectionModel::SelectPane(const TerminalPaneSelectRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	const auto paneIt = m_panes.find(request.paneId);
	if (paneIt == m_panes.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	if (request.sessionId && *request.sessionId != paneIt->second.sessionId) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	if (request.windowId && *request.windowId != paneIt->second.windowId) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	const auto sessionIt = m_sessions.find(paneIt->second.sessionId);
	const auto windowIt = m_windows.find(paneIt->second.windowId);
	if (sessionIt == m_sessions.end() || windowIt == m_windows.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	const bool changed = !m_activeSession || *m_activeSession != paneIt->second.sessionId
		|| sessionIt->second.ActiveWindow() != paneIt->second.windowId || windowIt->second.ActivePane() != request.paneId;
	if (changed) {
		if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
		m_activeSession = paneIt->second.sessionId;
		sessionIt->second.Select(paneIt->second.windowId);
		windowIt->second.Select(request.paneId);
		AdvanceRevision();
	}
	return { ETerminalTopologyResultCode::Succeeded, m_revision, paneIt->second.sessionId, paneIt->second.windowId, request.paneId, {}, changed };
}

void TerminalCollectionModel::RemoveWindowRecords(const TerminalSessionId sessionId, const TerminalWindowId windowId)
{
	const auto sessionIt = m_sessions.find(sessionId);
	const auto windowIt = m_windows.find(windowId);
	if (sessionIt == m_sessions.end() || windowIt == m_windows.end()) return;
	ErasePaneRecords(windowIt->second.Root());
	sessionIt->second.Remove(windowId);
	m_windows.erase(windowIt);
	if (sessionIt->second.Order().empty()) RemoveSessionRecords(sessionId);
}

void TerminalCollectionModel::RemoveSessionRecords(const TerminalSessionId sessionId)
{
	const auto sessionIt = m_sessions.find(sessionId);
	if (sessionIt == m_sessions.end()) return;
	for (const auto windowId : sessionIt->second.Order()) {
		const auto windowIt = m_windows.find(windowId);
		if (windowIt == m_windows.end()) continue;
		ErasePaneRecords(windowIt->second.Root());
		m_windows.erase(windowIt);
	}
	m_sessions.erase(sessionIt);
	const auto removedIt = std::find(m_order.begin(), m_order.end(), sessionId);
	if (removedIt == m_order.end()) return;
	const auto removedIndex = static_cast<std::size_t>(std::distance(m_order.begin(), removedIt));
	m_order.erase(removedIt);
	if (m_activeSession && *m_activeSession == sessionId) {
		if (m_order.empty()) m_activeSession.reset();
		else m_activeSession = m_order[std::min(removedIndex, m_order.size() - 1)];
	}
}

TerminalTopologyResult TerminalCollectionModel::ClosePane(const TerminalPaneCloseRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	const auto paneIt = m_panes.find(request.paneId);
	const auto sessionIt = m_sessions.find(request.sessionId);
	const auto windowIt = m_windows.find(request.windowId);
	if (paneIt == m_panes.end() || sessionIt == m_sessions.end() || windowIt == m_windows.end()
		|| paneIt->second.sessionId != request.sessionId || paneIt->second.windowId != request.windowId
		|| !Contains(sessionIt->second.Order(), request.windowId) || !HasPane(windowIt->second.Root(), request.paneId)) {
		return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	}
	if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	const auto leaves = Leaves(windowIt->second.Root());
	const auto targetIt = std::find(leaves.begin(), leaves.end(), request.paneId);
	if (targetIt == leaves.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	const auto targetIndex = static_cast<std::size_t>(std::distance(leaves.begin(), targetIt));
	if (leaves.size() == 1) {
		RemoveWindowRecords(request.sessionId, request.windowId);
	} else {
		std::vector<std::size_t> path;
		const auto fallback = leaves[targetIndex + 1 < leaves.size() ? targetIndex + 1 : targetIndex - 1];
		if (!FindPanePath(windowIt->second.Root(), request.paneId, path) || path.empty()
			|| !windowIt->second.RemovePane(path, request.paneId, fallback)) {
			return BaseResult(ETerminalTopologyResultCode::TargetMissing);
		}
		m_panes.erase(request.paneId);
		sessionIt->second.Select(request.windowId);
		m_activeSession = request.sessionId;
	}
	AdvanceRevision();
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, request.windowId, request.paneId, {}, true };
}

TerminalTopologyResult TerminalCollectionModel::CloseWindow(const TerminalWindowCloseRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	const auto sessionIt = m_sessions.find(request.sessionId);
	if (sessionIt == m_sessions.end() || m_windows.find(request.windowId) == m_windows.end()
		|| !Contains(sessionIt->second.Order(), request.windowId)) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	RemoveWindowRecords(request.sessionId, request.windowId);
	AdvanceRevision();
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, request.windowId, {}, {}, true };
}

TerminalTopologyResult TerminalCollectionModel::CloseSession(const TerminalSessionCloseRequest& request)
{
	const auto result = CheckMutation(request.expectedRevision);
	if (!result.Succeeded()) return result;
	if (m_sessions.find(request.sessionId) == m_sessions.end()) return BaseResult(ETerminalTopologyResultCode::TargetMissing);
	if (!CanAdvanceRevision()) return BaseResult(ETerminalTopologyResultCode::ResourceExhausted);
	RemoveSessionRecords(request.sessionId);
	AdvanceRevision();
	return { ETerminalTopologyResultCode::Succeeded, m_revision, request.sessionId, {}, {}, {}, true };
}

TerminalWindowSnapshot TerminalCollectionModel::MakeWindowSnapshot(const TerminalSessionId sessionId,
	const WindowState& window) const
{
	std::vector<TerminalPaneSnapshot> panes;
	for (const auto paneId : Leaves(window.Root())) {
		const auto paneIt = m_panes.find(paneId);
		if (paneIt != m_panes.end()) {
			panes.push_back({ paneIt->second.id, paneIt->second.instanceId, sessionId, window.id });
		}
	}
	return { window.id, window.name, window.Root(), window.ActivePane(), std::move(panes) };
}

TerminalSessionSnapshot TerminalCollectionModel::MakeSessionSnapshot(const SessionState& session) const
{
	std::vector<TerminalWindowSnapshot> windows;
	windows.reserve(session.Order().size());
	for (const auto windowId : session.Order()) {
		const auto windowIt = m_windows.find(windowId);
		if (windowIt != m_windows.end()) windows.push_back(MakeWindowSnapshot(session.id, windowIt->second));
	}
	return { session.id, session.name, session.Order(), session.ActiveWindow(), std::move(windows) };
}

TerminalCollectionSnapshot TerminalCollectionModel::Snapshot() const
{
	std::vector<TerminalSessionSnapshot> sessions;
	sessions.reserve(m_order.size());
	for (const auto sessionId : m_order) {
		const auto sessionIt = m_sessions.find(sessionId);
		if (sessionIt != m_sessions.end()) sessions.push_back(MakeSessionSnapshot(sessionIt->second));
	}
	return { m_revision, m_activeSession, m_order, std::move(sessions) };
}

std::optional<TerminalSessionSnapshot> TerminalCollectionModel::FindSession(const TerminalSessionId id) const
{
	const auto it = m_sessions.find(id);
	if (it == m_sessions.end()) return std::nullopt;
	return MakeSessionSnapshot(it->second);
}

std::optional<TerminalWindowSnapshot> TerminalCollectionModel::FindWindow(const TerminalSessionId sessionId,
	const TerminalWindowId id) const
{
	const auto sessionIt = m_sessions.find(sessionId);
	const auto windowIt = m_windows.find(id);
	if (sessionIt == m_sessions.end() || windowIt == m_windows.end() || !Contains(sessionIt->second.Order(), id)) {
		return std::nullopt;
	}
	return MakeWindowSnapshot(sessionId, windowIt->second);
}

std::optional<TerminalPaneSnapshot> TerminalCollectionModel::FindPane(const TerminalPaneId id) const
{
	const auto it = m_panes.find(id);
	if (it == m_panes.end()) return std::nullopt;
	return TerminalPaneSnapshot{ it->second.id, it->second.instanceId, it->second.sessionId, it->second.windowId };
}

bool TerminalCollectionModel::ValidateInvariants() const noexcept
try {
	if (m_order.size() != m_sessions.size() || m_sessions.size() > m_limits.maximumSessions
		|| m_windows.size() > m_limits.maximumWindows || m_panes.size() > m_limits.maximumPanes) return false;
	if (m_activeSession && !Contains(m_order, *m_activeSession)) return false;
	std::unordered_set<TerminalSessionId, IdHash<TerminalSessionId>> seenSessions;
	std::unordered_set<TerminalWindowId, IdHash<TerminalWindowId>> seenWindows;
	std::unordered_set<TerminalPaneId, IdHash<TerminalPaneId>> seenPanes;
	for (const auto sessionId : m_order) {
		const auto sessionIt = m_sessions.find(sessionId);
		if (sessionIt == m_sessions.end() || !sessionId.IsValid()
			|| !seenSessions.insert(sessionId).second || !IsValidName(sessionIt->second.name, m_limits.maximumNameBytes)) return false;

		for (std::size_t i = 0; i < sessionIt->second.Order().size(); ++i) {
			const auto windowId = sessionIt->second.Order()[i];
			if (!windowId.IsValid() || !seenWindows.insert(windowId).second
				|| m_windows.find(windowId) == m_windows.end()) return false;

		}
		if (sessionIt->second.Order().empty()) {
			if (sessionIt->second.ActiveWindow().IsValid()) return false;
		} else if (!Contains(sessionIt->second.Order(), sessionIt->second.ActiveWindow())) return false;
		for (const auto windowId : sessionIt->second.Order()) {
			const auto windowIt = m_windows.find(windowId);
			if (windowIt == m_windows.end() || !IsValidName(windowIt->second.name, m_limits.maximumNameBytes)) return false;
			const auto leaves = Leaves(windowIt->second.Root());
			if (leaves.empty() || !Contains(leaves, windowIt->second.ActivePane())) return false;
			for (const auto paneId : leaves) {
				if (!paneId.IsValid() || !seenPanes.insert(paneId).second) return false;
				const auto paneIt = m_panes.find(paneId);
				if (paneIt == m_panes.end() || paneIt->second.sessionId != sessionId || paneIt->second.windowId != windowId
					|| paneIt->second.instanceId.value == 0) return false;

			}
		}
	}
	if (seenWindows.size() != m_windows.size() || seenPanes.size() != m_panes.size()) return false;
	for (const auto& [id, window] : m_windows) {
		if (!id.IsValid() || window.Root().IsLeaf() && (!window.Root().m_paneId.IsValid() || window.Root().m_instanceId.value == 0)) return false;
		const auto validateNode = [](const auto& self, const TerminalLayoutNode& node) -> bool {
			if (node.IsLeaf()) return node.m_children.empty() && node.m_weights.empty() && node.m_paneId.IsValid()
				&& node.m_instanceId.IsValid();
			if (!TerminalCollectionModel::IsValidOrientation(node.m_orientation) || node.m_children.size() < 2
				|| node.m_weights.size() != node.m_children.size()) return false;
			for (std::size_t i = 0; i < node.m_children.size(); ++i) {
				if (node.m_weights[i] == 0 || !self(self, node.m_children[i])) return false;
			}
			return true;
		};
		if (!validateNode(validateNode, window.Root())) return false;
	}
	return true;
} catch (const std::bad_alloc&) {
	return false;
} catch (const std::length_error&) {
	return false;
}

} // namespace terminal::runtime::topology
