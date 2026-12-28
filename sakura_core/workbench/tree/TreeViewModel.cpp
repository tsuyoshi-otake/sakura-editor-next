/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/tree/TreeViewModel.h"
#include <span>
#include <numeric>
#include <iterator>
#include <algorithm>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace workbench::tree {
namespace {
bool Text(std::wstring_view text, std::size_t maximum) noexcept
{
	if (text.size() > maximum) return false;
	for (std::size_t i = 0; i < text.size(); ++i) {
		const auto c = static_cast<std::uint32_t>(text[i]);
		if (!c || c > 0xffff || (c >= 0xdc00 && c <= 0xdfff)) return false;
		if (c >= 0xd800 && c <= 0xdbff && (++i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff)) return false;
	}
	return true;
}
std::size_t TextBytes(std::span<const std::wstring> values) noexcept
{
	const auto units = std::accumulate(values.begin(), values.end(), std::size_t{},
		[](std::size_t size, const auto& value) { return size + value.size(); });
	return units * sizeof(wchar_t);
}
std::size_t Bytes(const TreeItem& item) noexcept
{
	const std::size_t units = item.Id().size() + item.Label().size() + item.Description().size() + item.Tooltip().size()
		+ item.Icon().size() + item.CommandId().size() + item.ContextValue().size();
	return units * sizeof(wchar_t) + TextBytes(item.Arguments());
}
std::size_t Bytes(const TreeNodeSnapshot& node) noexcept
{
	const std::size_t units = node.ParentId().size() + node.NextCursor().size() + node.Message().size();
	return Bytes(node.Item()) + units * sizeof(wchar_t) + TextBytes(node.Children());
}
}

struct TreeViewModel::Impl {
	struct Node final { TreeNodeSnapshot value; std::uint64_t pending{}; };
	struct Pending final { TreeLoadRequest request; TreeLoadKind kind{}; TreeChildrenState previous{}; };
private:
	friend class TreeViewModel;
	Node root;
	std::map<std::wstring, Node, std::less<>> nodes;
	std::unordered_map<std::uint64_t, Pending> pending;
	// Close is also the provider's low-memory failure path. Reserve the bounded
	// cancellation report before admission, while construction can still fail.
	std::vector<std::uint64_t> closingTickets;
	std::wstring selection;
	std::uint64_t generation{ 1 }, nextTicket{ 1 };
	std::size_t bytes{};
	bool closed{};
public:
	Impl() { closingTickets.reserve(kMaximumTreeLoads); root.value.expanded = true; }
	Node* Find(std::wstring_view id) { if (id.empty()) return &root; const auto it = nodes.find(id); return it == nodes.end() ? nullptr : &it->second; }
	const Node* Find(std::wstring_view id) const
	{
		if (id.empty()) return &root;
		const auto it = nodes.find(id);
		return it == nodes.end() ? nullptr : &it->second;
	}
	bool Descendant(std::wstring_view id, std::wstring_view ancestor) const
	{
		for (std::size_t depth = 0; !id.empty() && depth <= kMaximumTreeDepth; ++depth) {
			if (id == ancestor) return true;
			const auto* node = Find(id); if (!node) return false;
			id = node->value.parentId;
		}
		return ancestor.empty();
	}
	bool Visible(std::wstring_view id) const
	{
		const auto* node = Find(id); if (!node) return false;
		while (!node->value.parentId.empty()) {
			node = Find(node->value.parentId);
			if (!node || !node->value.expanded) return false;
		}
		return true;
	}
	Pending* Match(const TreeLoadRequest& request)
	{
		const auto found = pending.find(request.Ticket());
		if (closed || request.Generation() != generation || found == pending.end()) return nullptr;
		return found->second.request == request ? &found->second : nullptr;
	}
	void CancelTicket(std::uint64_t ticket, std::vector<std::uint64_t>& cancelled)
	{
		if (!ticket) return;
		const auto it = pending.find(ticket); if (it == pending.end()) return;
		if (auto* node = Find(it->second.request.ParentId())) { node->pending = 0; node->value.state = it->second.previous; }
		cancelled.push_back(ticket); pending.erase(it);
	}
	void Remove(std::wstring_view id, std::vector<std::uint64_t>& cancelled)
	{
		const auto it = nodes.find(id); if (it == nodes.end()) return;
		// Depth is validated at admission, so recursive teardown is bounded to 16.
		for (const auto& child : it->second.value.children) Remove(child, cancelled);
		CancelTicket(it->second.pending, cancelled);
		if (selection == id) selection.clear();
		bytes -= Bytes(it->second.value); nodes.erase(it);
	}
};

TreeViewModel::TreeViewModel() : m_impl(std::make_unique<Impl>()) {}
TreeViewModel::~TreeViewModel() = default;
bool TreeViewModel::ValidId(std::wstring_view id) noexcept
{
	return !id.empty() && id.size() <= 256 && std::all_of(id.begin(), id.end(), [](wchar_t c) {
		return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')
			|| c == L'.' || c == L'-' || c == L'_' || c == L':' || c == L'/';
	});
}
bool TreeViewModel::ValidItem(const TreeItem& item) noexcept
{
	return ValidId(item.Id()) && !item.Label().empty() && Text(item.Label(), 1024) && Text(item.Description(), 1024)
		&& Text(item.Tooltip(), 4096) && Text(item.ContextValue(), 1024) && (item.Icon().empty() || ValidId(item.Icon())) && (item.CommandId().empty() || ValidId(item.CommandId()))
		&& (!item.CommandId().empty() || item.Arguments().empty())
		&& item.Arguments().size() <= 16 && std::all_of(item.Arguments().begin(), item.Arguments().end(), [](const auto& v) { return Text(v, 4096); })
		&& (item.CollapsibleState() == TreeItemCollapsibleState::None || item.CollapsibleState() == TreeItemCollapsibleState::Collapsed || item.CollapsibleState() == TreeItemCollapsibleState::Expanded);
}

TreeLoadAdmission TreeViewModel::Begin(std::wstring_view parentId, TreeLoadKind kind)
{
	auto& state = *m_impl;
	if (state.closed) return { TreeResult::Unavailable, {} };
	auto* node = state.Find(parentId);
	if (!node || (!parentId.empty() && (node->value.item.CollapsibleState() == TreeItemCollapsibleState::None || !node->value.expanded || !state.Visible(parentId)))) return {};
	if (node->pending || state.pending.size() >= kMaximumTreeLoads) return { TreeResult::Busy, {} };
	if (kind == TreeLoadKind::Initial && node->value.hasSnapshot && node->value.state != TreeChildrenState::Stale) return { TreeResult::Unchanged, {} };
	if (kind == TreeLoadKind::NextPage && (node->value.nextCursor.empty() || !node->value.hasSnapshot)) return {};
	if (kind != TreeLoadKind::Initial && kind != TreeLoadKind::Refresh && kind != TreeLoadKind::NextPage) return {};
	if (state.nextTicket > static_cast<std::uint64_t>(INT64_MAX)) return { TreeResult::LimitExceeded, {} };
	TreeLoadRequest request{ state.generation, state.nextTicket, std::wstring(parentId), kind == TreeLoadKind::NextPage ? node->value.nextCursor : L"" };
	state.pending.emplace(request.Ticket(), Impl::Pending{ request, kind, node->value.state });
	++state.nextTicket;
	state.bytes -= node->value.message.size() * sizeof(wchar_t);
	node->pending = request.Ticket(); node->value.state = TreeChildrenState::Loading; node->value.message.clear();
	node->value.reason = TreeFailureReason::ProviderMessage;
	node->value.retryKind = kind;
	return { TreeResult::Accepted, std::move(request) };
}

TreeChange TreeViewModel::Apply(const TreeLoadRequest& request, TreeChildrenPage page)
{
	auto& state = *m_impl;
	const auto* pending = state.Match(request);
	if (!pending) return { TreeResult::Stale, {} };
	auto* parent = state.Find(request.ParentId());
	const bool append = pending->kind == TreeLoadKind::NextPage;
	auto reject = [&](TreeResult result, TreeFailureReason reason) {
		(void)Fail(request, reason);
		if (parent && result == TreeResult::Stale) parent->value.retryKind = TreeLoadKind::Refresh;
		return TreeChange{ result, {} };
	};
	if (!parent || page.parentId != request.ParentId() || page.items.size() > kMaximumTreePageItems
		|| page.revision > static_cast<std::uint64_t>(INT64_MAX) || !Text(page.nextCursor, 2048) || !Text(page.message, 4096)
		|| (page.state == TreePageState::Partial) != !page.nextCursor.empty()
		|| (page.state != TreePageState::Complete && page.state != TreePageState::Partial && page.state != TreePageState::Empty && page.state != TreePageState::Failed)
		|| ((page.state == TreePageState::Empty || page.state == TreePageState::Failed) && !page.items.empty()))
		return reject(TreeResult::Invalid, TreeFailureReason::InvalidPage);
	if (page.state == TreePageState::Failed) { (void)Fail(request, TreeFailureReason::ProviderMessage, std::move(page.message)); return { TreeResult::Applied, {} }; }
	if (parent->value.hasSnapshot && (page.revision < parent->value.revision || (append && page.revision != parent->value.revision)))
		return reject(TreeResult::Stale, TreeFailureReason::StaleListing);
	if (!page.nextCursor.empty() && page.nextCursor == request.Cursor()) return reject(TreeResult::Invalid, TreeFailureReason::RepeatedCursor);
	std::unordered_set<std::wstring> ids, dropped;
	std::size_t newItems{}, nextBytes = state.bytes;
	for (const auto& item : page.items) {
		if (!ValidItem(item)) return reject(TreeResult::Invalid, TreeFailureReason::InvalidPage);
		if (!ids.insert(item.Id()).second || state.Descendant(request.ParentId(), item.Id()))
			return reject(TreeResult::Invalid, TreeFailureReason::DuplicateIdentity);
		const auto* old = state.Find(item.Id());
		if (old && old->value.parentId != request.ParentId()) return reject(TreeResult::Invalid, TreeFailureReason::MovedIdentity);
		// An offset page may repeat a retained direct child when the remote list
		// shifted between the two fetches. The appended copy is dropped: the
		// retained node keeps its position, payload, subtree and expansion.
		if (old && append) { dropped.insert(item.Id()); continue; }
		if (!old) { ++newItems; nextBytes += request.ParentId().size() * sizeof(wchar_t); }
		else nextBytes -= Bytes(old->value.item);
		nextBytes += Bytes(item);
	}
	std::vector<std::wstring> removalRoots;
	if (!append) {
		std::ranges::copy_if(parent->value.children, std::back_inserter(removalRoots),
			[&](const auto& old) { return !ids.contains(old); });
	}
	for (const auto& item : page.items) if (item.CollapsibleState() == TreeItemCollapsibleState::None && !dropped.contains(item.Id())) {
		const auto* old = state.Find(item.Id());
		if (!old) continue;
		std::ranges::copy(old->value.children, std::back_inserter(removalRoots));
		nextBytes -= (old->value.nextCursor.size() + old->value.message.size()) * sizeof(wchar_t);
		nextBytes -= TextBytes(old->value.children);
	}
	std::size_t removedCount{};
	std::vector<std::wstring_view> removing(removalRoots.begin(), removalRoots.end());
	while (!removing.empty()) {
		const auto id = removing.back(); removing.pop_back();
		const auto* node = state.Find(id);
		if (!node) continue;
		++removedCount; nextBytes -= Bytes(node->value);
		std::ranges::copy(node->value.children, std::back_inserter(removing));
	}
	std::vector<std::wstring> children = append ? parent->value.children : std::vector<std::wstring>{};
	children.reserve(children.size() + page.items.size());
	for (const auto& item : page.items) if (!dropped.contains(item.Id())) children.push_back(item.Id());
	nextBytes -= TextBytes(parent->value.children);
	nextBytes += TextBytes(children);
	nextBytes -= (parent->value.nextCursor.size() + parent->value.message.size()) * sizeof(wchar_t);
	nextBytes += (page.nextCursor.size() + page.message.size()) * sizeof(wchar_t);
	if ((!page.items.empty() && parent->value.depth >= kMaximumTreeDepth)
		|| state.nodes.size() - removedCount + newItems > kMaximumTreeItems || nextBytes > kMaximumTreeBytes)
		return reject(TreeResult::LimitExceeded, TreeFailureReason::LimitReached);
	// Allocate only changed nodes and the changed sibling list. Tree-wide string
	// cloning would turn a long sequence of small pages into O(N^2) payload copies.
	// Node handles transfer preallocated map storage during the nonallocating commit.
	std::map<std::wstring, Impl::Node, std::less<>> additions;
	std::vector<std::pair<Impl::Node*, TreeItem*>> replacements;
	replacements.reserve(page.items.size() - newItems - dropped.size());
	for (auto& item : page.items) {
		if (dropped.contains(item.Id())) continue;
		if (auto* existing = state.Find(item.Id())) {
			// Retained direct children are never removal roots. Their addresses
			// stay stable while descendants and dropped siblings are erased.
			replacements.emplace_back(existing, &item);
			continue;
		}
		Impl::Node node;
		node.value.parentId = request.ParentId();
		node.value.depth = parent->value.depth + 1;
		node.value.expanded = item.CollapsibleState() == TreeItemCollapsibleState::Expanded;
		auto id = item.Id();
		node.value.item = std::move(item);
		additions.emplace(std::move(id), std::move(node));
	}
	std::vector<std::uint64_t> cancelled;
	cancelled.reserve(state.pending.size());
	for (const auto& id : removalRoots) state.Remove(id, cancelled);
	for (const auto& [existing, replacement] : replacements) {
		if (replacement->CollapsibleState() == TreeItemCollapsibleState::None) {
			state.CancelTicket(existing->pending, cancelled);
			existing->value.children.clear();
			existing->value.expanded = false;
			existing->value.state = TreeChildrenState::Unrequested;
			existing->value.hasSnapshot = false;
			existing->value.nextCursor.clear();
			existing->value.message.clear();
		} else if (existing->value.item.CollapsibleState() == TreeItemCollapsibleState::None) {
			existing->value.expanded = replacement->CollapsibleState() == TreeItemCollapsibleState::Expanded;
		}
		existing->value.item = std::move(*replacement);
	}
	while (!additions.empty()) state.nodes.insert(additions.extract(additions.begin()));
	parent->value.children = std::move(children);
	parent->value.nextCursor = std::move(page.nextCursor); parent->value.message = std::move(page.message);
	parent->value.revision = page.revision; parent->value.hasSnapshot = true;
	parent->value.state = page.state == TreePageState::Partial ? TreeChildrenState::Partial
		: parent->value.children.empty() ? TreeChildrenState::Empty : TreeChildrenState::Complete;
	parent->pending = 0; state.pending.erase(request.Ticket()); state.bytes = nextBytes;
	return { TreeResult::Applied, std::move(cancelled) };
}

TreeResult TreeViewModel::Fail(const TreeLoadRequest& request, TreeFailureReason reason, std::wstring message)
{
	auto& state = *m_impl;
	if (!state.Match(request)) return TreeResult::Stale;
	if (!Text(message, 4096)) message.clear();
	auto* node = state.Find(request.ParentId());
	state.bytes -= node->value.message.size() * sizeof(wchar_t);
	if (state.bytes + message.size() * sizeof(wchar_t) > kMaximumTreeBytes) message.clear();
	// A provider reason always names text the view can show; without any it is a plain load failure.
	if (reason == TreeFailureReason::ProviderMessage && message.empty()) reason = TreeFailureReason::LoadFailed;
	state.bytes += message.size() * sizeof(wchar_t);
	node->pending = 0; node->value.state = TreeChildrenState::Failed; node->value.reason = reason; node->value.message = std::move(message);
	state.pending.erase(request.Ticket());
	return TreeResult::Applied;
}
TreeResult TreeViewModel::Cancel(const TreeLoadRequest& request)
{
	auto& state = *m_impl;
	const auto* pending = state.Match(request); if (!pending) return TreeResult::Stale;
	auto* node = state.Find(request.ParentId());
	node->pending = 0; node->value.state = pending->previous;
	state.pending.erase(request.Ticket());
	return TreeResult::Applied;
}
TreeChange TreeViewModel::SetExpanded(std::wstring_view id, bool expanded)
{
	auto& state = *m_impl;
	if (state.closed) return { TreeResult::Unavailable, {} };
	auto* node = state.Find(id);
	if (!node || id.empty() || node->value.item.CollapsibleState() == TreeItemCollapsibleState::None) return {};
	if (node->value.expanded == expanded) return { TreeResult::Unchanged, {} };
	std::vector<std::uint64_t> cancelled;
	if (!expanded) {
		// Reserve both the report and a replacement selection before committing
		// the collapse. Erasing one pending load leaves the others' iterators valid.
		cancelled.reserve(state.pending.size());
		std::optional<std::wstring> selection;
		if (state.Descendant(state.selection, id)) selection.emplace(id);
		for (auto it = state.pending.begin(); it != state.pending.end();) {
			const auto current = it++;
			if (state.Descendant(current->second.request.ParentId(), id)) state.CancelTicket(current->first, cancelled);
		}
		if (selection) state.selection = std::move(*selection);
	}
	node->value.expanded = expanded;
	return { TreeResult::Applied, std::move(cancelled) };
}
bool TreeViewModel::Select(std::wstring_view id)
{
	if (m_impl->closed || (!id.empty() && (!m_impl->Find(id) || !m_impl->Visible(id)))) return false;
	m_impl->selection = id; return true;
}
std::wstring TreeViewModel::Selection() const { return m_impl->selection; }
std::optional<TreeNodeSnapshot> TreeViewModel::Node(std::wstring_view id) const
{
	const auto* node = m_impl->Find(id); return node ? std::optional(node->value) : std::nullopt;
}
const TreeNodeSnapshot* TreeViewModel::Inspect(std::wstring_view id) const noexcept
{
	const auto* node = m_impl->Find(id); return node ? &node->value : nullptr;
}
std::vector<std::wstring> TreeViewModel::Demand() const
{
	std::vector<std::wstring> result;
	if (m_impl->closed) return result;
	std::vector<std::wstring> stack{ L"" };
	while (!stack.empty() && result.size() < kMaximumTreeLoads) {
		const auto id = std::move(stack.back()); stack.pop_back();
		const auto* node = m_impl->Find(id); if (!node || !node->value.expanded) continue;
		if (node->value.state == TreeChildrenState::Unrequested || node->value.state == TreeChildrenState::Stale) { result.push_back(id); continue; }
		if (node->value.state == TreeChildrenState::Loading || node->value.state == TreeChildrenState::Failed) continue;
		for (auto it = node->value.children.rbegin(); it != node->value.children.rend(); ++it) {
			const auto* child = m_impl->Find(*it);
			if (child && child->value.item.CollapsibleState() != TreeItemCollapsibleState::None) stack.push_back(*it);
		}
	}
	return result;
}
std::vector<std::uint64_t> TreeViewModel::CancelAll()
{
	std::vector<std::uint64_t> result; result.reserve(kMaximumTreeLoads);
	while (!m_impl->pending.empty()) m_impl->CancelTicket(m_impl->pending.begin()->first, result);
	return result;
}
std::vector<std::uint64_t> TreeViewModel::Invalidate()
{
	auto result = CancelAll();
	if (m_impl->closed) return result;
	if (m_impl->generation == static_cast<std::uint64_t>(INT64_MAX)) { (void)Close(); return result; }
	++m_impl->generation;
	m_impl->root.value.state = TreeChildrenState::Stale;
	for (auto& [id, node] : m_impl->nodes) if (node.value.item.CollapsibleState() != TreeItemCollapsibleState::None) node.value.state = TreeChildrenState::Stale;
	return result;
}
std::vector<std::uint64_t> TreeViewModel::Close()
{
	if (m_impl->closed) return {};
	auto result = std::move(m_impl->closingTickets);
	while (!m_impl->pending.empty()) m_impl->CancelTicket(m_impl->pending.begin()->first, result);
	m_impl->closed = true; m_impl->nodes.clear(); m_impl->selection.clear(); m_impl->bytes = 0;
	m_impl->root.value = {}; m_impl->root.value.state = TreeChildrenState::Stopped;
	return result;
}
std::size_t TreeViewModel::ItemCount() const noexcept { return m_impl->nodes.size(); }
std::size_t TreeViewModel::PendingCount() const noexcept { return m_impl->pending.size(); }
std::size_t TreeViewModel::RetainedBytes() const noexcept { return m_impl->bytes; }
bool TreeViewModel::IsClosed() const noexcept { return m_impl->closed; }

} // namespace workbench::tree
