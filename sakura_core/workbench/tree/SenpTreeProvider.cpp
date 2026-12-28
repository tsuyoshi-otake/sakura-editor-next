/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/tree/SenpTreeProvider.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace workbench::tree {
namespace {
TreeItem Item(senp::effect::TreeItem value)
{
	TreeItemCollapsibleState state;
	switch (value.collapsibleState) {
	case senp::effect::CollapsibleState::Leaf: state = TreeItemCollapsibleState::None; break;
	case senp::effect::CollapsibleState::Collapsed: state = TreeItemCollapsibleState::Collapsed; break;
	case senp::effect::CollapsibleState::Expanded: state = TreeItemCollapsibleState::Expanded; break;
	default: state = static_cast<TreeItemCollapsibleState>(255); break;
	}
	return { std::move(value.id), std::move(value.label), state, std::move(value.description),
		std::move(value.tooltip), std::move(value.icon), std::move(value.commandId), std::move(value.arguments),
		std::move(value.contextValue) };
}
}

struct SenpTreeProvider::Impl {
	struct Pending final { TreeLoadRequest request; senp::effect::OperationContext context; Time deadline; };
private:
	friend class SenpTreeProvider;
	const SenpTreeProviderOptions options;
	TreeViewModel model;
	std::map<std::uint64_t, Pending> pending;
	std::set<std::wstring, std::less<>> commands;
	ISenpTreeObserver* observer{};
	std::int64_t lastRequestGeneration{};
	enum class Delivery { Idle, Notifying, CloseRequested };
	Delivery delivery{ Delivery::Idle };
	bool visible{}, pumping{};
public:
	explicit Impl(SenpTreeProviderOptions value) : options(std::move(value))
	{
		if (!options.Runtime() || !TreeViewModel::ValidId(options.ViewId()) || options.Scope().ownerGeneration <= 0
			|| options.Scope().workspaceRevision < 0 || options.Scope().accountGeneration < 0 || options.Commands().size() > 256)
			throw std::invalid_argument("Invalid SENP tree provider options.");
		if (!std::ranges::all_of(options.Commands(), [&](const auto& command) {
			return TreeViewModel::ValidId(command) && commands.insert(command).second;
		})) throw std::invalid_argument("Invalid SENP tree command declaration.");
		std::set<std::wstring, std::less<>> actions;
		if (options.ItemActions().size() > 8) throw std::invalid_argument("Too many SENP tree item actions.");
		for (const auto& action : options.ItemActions()) {
			const auto bounded = [](const std::vector<std::wstring>& values) {
				return values.size() <= 8 && std::all_of(values.begin(), values.end(), [](const auto& v) { return !v.empty() && v.size() <= 1024; });
			};
			if (!commands.contains(action.CommandId()) || !actions.insert(action.CommandId()).second || action.Icon().empty()
				|| action.Title().size() > 1024 || !bounded(action.Contains()) || !bounded(action.Equals()))
				throw std::invalid_argument("Invalid SENP tree item action.");
		}
	}
	static bool Matches(const SenpTreeItemAction& action, std::wstring_view contextValue) noexcept
	{
		// VS Code's `=~` is an unanchored regular expression; the manifest admits
		// only a literal token there, so it is a substring test.
		return std::all_of(action.Contains().begin(), action.Contains().end(), [&](const auto& token) { return contextValue.find(token) != std::wstring_view::npos; })
			&& std::all_of(action.Equals().begin(), action.Equals().end(), [&](const auto& value) { return contextValue == value; });
	}
	bool Current() const noexcept { return !model.IsClosed() && options.Runtime()->IsCurrent(); }
	bool Scope(const senp::effect::OperationContext& context) const noexcept
	{
		return context.ownerGeneration == options.Scope().ownerGeneration && context.workspaceRevision == options.Scope().workspaceRevision
			&& context.accountGeneration == options.Scope().accountGeneration && context.requestGeneration > 0;
	}
	void Changed(std::wstring_view parentId) noexcept
	{
		if (!observer) return;
		// A failed native post can revoke the observer and request shutdown.
		// Finish the borrowed notification before releasing model or runtime state.
		struct Borrow final {
			Impl& owner;
			const bool outermost;
			explicit Borrow(Impl& provider) noexcept
				: owner(provider), outermost(provider.delivery == Delivery::Idle) {
				if (outermost) owner.delivery = Delivery::Notifying;
			}
			~Borrow() {
				if (outermost && std::exchange(owner.delivery, Delivery::Idle) == Delivery::CloseRequested) owner.Close();
			}
		} borrow{ *this };
		observer->TreeChanged(parentId);
	}
	void CancelTickets(const std::vector<std::uint64_t>& tickets) noexcept
	{
		for (const auto ticket : tickets) if (const auto it = pending.find(ticket); it != pending.end()) {
			options.Runtime()->Cancel(it->second.context); pending.erase(it);
		}
	}
	void Close() noexcept
	{
		if (model.IsClosed()) return;
		if (delivery != Delivery::Idle) { delivery = Delivery::CloseRequested; return; }
		visible = false;
		// Cancel transport subscribers before freeing their context; the runtime
		// owns physical cleanup even after this projection's authority is revoked.
		for (const auto& [ticket, request] : pending) options.Runtime()->Cancel(request.context);
		pending.clear();
		(void)model.Close();
		Changed(L"");
	}
	TreeResult Load(std::wstring_view parentId, TreeLoadKind kind, Time now)
	{
		if (!Current() || !visible) return TreeResult::Unavailable;
		auto admission = model.Begin(parentId, kind);
		if (!admission.request) return admission.result;
		const auto ticket = admission.request->Ticket();
		// Keep the immutable admission until the provider owns a transport
		// slot. A failed allocation must settle the model's pending load too.
		auto it = pending.end();
		auto submitted = platform::foundation::CallbackBoundary::Invoke([&] {
			auto [entry, inserted] = pending.emplace(ticket, Pending{ *admission.request, {}, now + kLoadLifetime });
			if (!inserted) return SenpTreeAdmission{};
			it = entry;
			return options.Runtime()->Submit({ options.ViewId(), admission.request->ParentId(), admission.request->Cursor() },
				now + senp::CSenpRuntimeSession::kMaximumLifetime);
		}, [] { return SenpTreeAdmission{}; });
		if (submitted.status != senp::AdmissionStatus::Accepted) {
			(void)model.Fail(*admission.request, submitted.status == senp::AdmissionStatus::Busy
				? TreeFailureReason::ProviderBusy : TreeFailureReason::ProviderUnavailable);
			if (it != pending.end()) pending.erase(it);
			Changed(parentId);
			return submitted.status == senp::AdmissionStatus::Busy ? TreeResult::Busy : TreeResult::Unavailable;
		}
		auto& request = it->second;
		if (!Scope(submitted.Context()) || !TreeViewModel::ValidId(submitted.Context().operationId) || submitted.Context().operationId.size() > 96
			|| submitted.Context().requestGeneration <= lastRequestGeneration) {
			options.Runtime()->Cancel(submitted.Context());
			(void)model.Fail(request.request, TreeFailureReason::InvalidRequestIdentity);
			pending.erase(it); Changed(parentId); return TreeResult::Invalid;
		}
		lastRequestGeneration = submitted.Context().requestGeneration;
		request.context = std::move(submitted.MutableContext());
		Changed(parentId); return TreeResult::Accepted;
	}
	std::map<std::uint64_t, Pending>::iterator Find(const senp::effect::OperationContext& context)
	{
		if (!Current() || !Scope(context)) return pending.end();
		return std::find_if(pending.begin(), pending.end(), [&](const auto& entry) { return entry.second.context.requestGeneration == context.requestGeneration; });
	}
};

SenpTreeProvider::SenpTreeProvider(SenpTreeProviderOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
SenpTreeProvider::~SenpTreeProvider() { m_impl->observer = nullptr; m_impl->Close(); }
bool SenpTreeProvider::Observe(ISenpTreeObserver& observer) noexcept
{
	if (m_impl->observer && m_impl->observer != &observer) return false;
	m_impl->observer = &observer; return true;
}
void SenpTreeProvider::Unobserve(ISenpTreeObserver& observer) noexcept { if (m_impl->observer == &observer) m_impl->observer = nullptr; }
void SenpTreeProvider::SetVisible(bool visible, Time now)
{
	// Native panes are parked hidden while the owner is still being prepared.
	// Reasserting that state is not a request and cannot establish revocation.
	if (m_impl->model.IsClosed() || (!visible && !m_impl->visible)) return;
	if (!m_impl->Current()) { Close(); return; }
	m_impl->visible = visible;
	if (!visible) { m_impl->CancelTickets(m_impl->model.CancelAll()); m_impl->Changed(L""); }
	else Pump(now);
}
void SenpTreeProvider::Pump(Time now)
{
	auto& state = *m_impl;
	if (state.pumping || state.model.IsClosed()) return;
	if (!state.Current()) { Close(); return; }
	for (auto it = state.pending.begin(); it != state.pending.end();) {
		if (now < it->second.deadline) { ++it; continue; }
		auto timedOut = state.pending.extract(it++);
		const auto& expired = timedOut.mapped();
		(void)state.model.Fail(expired.request, TreeFailureReason::RequestTimedOut);
		state.options.Runtime()->Cancel(expired.context);
		state.Changed(expired.request.ParentId());
		if (state.model.IsClosed()) return; // Close retired the remaining iterators.
	}
	// While the runtime delivers results, demand stays queued in the model; the
	// owner pumps every subscriber again once delivery returns.
	if (!state.visible || !state.options.Runtime()->CanSubmit()) return;
	// One pass admits at most eight visible demands. Failed admissions are terminal,
	// never put back into an immediate retry loop by paint, timer or other results.
	struct DispatchGuard final { bool& flag; explicit DispatchGuard(bool& value) : flag(value) { flag = true; } ~DispatchGuard() { flag = false; } } guard(state.pumping);
	for (const auto& parent : state.model.Demand()) {
		if (state.pending.size() == kMaximumTreeLoads) break;
		(void)state.Load(parent, TreeLoadKind::Initial, now);
	}
}
TreeResult SenpTreeProvider::SetExpanded(std::wstring_view id, bool expanded, Time now)
{
	if (!m_impl->Current()) { Close(); return TreeResult::Unavailable; }
	const auto changed = m_impl->model.SetExpanded(id, expanded);
	m_impl->CancelTickets(changed.Cancelled()); m_impl->Changed(id); Pump(now);
	return changed.result;
}
TreeResult SenpTreeProvider::LoadNext(std::wstring_view parentId, Time now) { return m_impl->Load(parentId, TreeLoadKind::NextPage, now); }
TreeResult SenpTreeProvider::Retry(std::wstring_view parentId, Time now)
{
	const auto* node = m_impl->model.Inspect(parentId);
	if (!node || node->State() != TreeChildrenState::Failed) return TreeResult::Invalid;
	return m_impl->Load(parentId, node->RetryKind(), now);
}
void SenpTreeProvider::Refresh(Time now)
{
	if (!m_impl->Current()) { Close(); return; }
	m_impl->CancelTickets(m_impl->model.Invalidate()); m_impl->Changed(L""); Pump(now);
}
bool SenpTreeProvider::Select(std::wstring_view id)
{
	if (!m_impl->Current()) { Close(); return false; }
	return m_impl->model.Select(id);
}
bool SenpTreeProvider::Execute(std::wstring_view id)
{
	auto& state = *m_impl;
	if (!state.Current() || !state.visible) return false;
	const auto* node = state.model.Inspect(id);
	if (!node || node->Item().CommandId().empty() || !state.commands.contains(node->Item().CommandId()) || !state.model.Select(id)) return false;
	return state.options.Runtime()->Execute({ node->Item().CommandId(), node->Item().Arguments() });
}
bool SenpTreeProvider::ExecuteViewCommand(std::wstring_view commandId)
{
	auto& state = *m_impl;
	if (!state.Current() || !state.commands.contains(commandId)) return false;
	return state.options.Runtime()->Execute({ std::wstring(commandId), {} });
}
std::vector<SenpTreeItemAction> SenpTreeProvider::ItemActions(std::wstring_view id) const
{
	std::vector<SenpTreeItemAction> result;
	const auto* node = m_impl->model.Inspect(id);
	if (!node || id.empty()) return result;
	for (const auto& action : m_impl->options.ItemActions())
		if (Impl::Matches(action, node->Item().ContextValue())) result.push_back(action);
	return result;
}
bool SenpTreeProvider::ExecuteItemAction(std::wstring_view id, std::wstring_view commandId)
{
	auto& state = *m_impl;
	if (!state.Current() || !state.visible || id.empty()) return false;
	const auto* node = state.model.Inspect(id);
	if (!node) return false;
	const auto action = std::find_if(state.options.ItemActions().begin(), state.options.ItemActions().end(),
		[&](const auto& value) { return value.CommandId() == commandId; });
	if (action == state.options.ItemActions().end() || !Impl::Matches(*action, node->Item().ContextValue())) return false;
	std::wstring itemId(id);
	if (!state.model.Select(itemId)) return false;
	return state.options.Runtime()->Execute({ std::wstring(commandId), { std::move(itemId) } });
}
TreeResult SenpTreeProvider::Apply(const senp::effect::OperationContext& context, senp::effect::PublishTreePage page, Time now)
{
	auto& state = *m_impl;
	Pump(now);
	const auto it = state.Find(context); if (it == state.pending.end()) return TreeResult::Stale;
	// The detached slot keeps the immutable request and its parent alive
	// while projection or observer delivery can retire the remaining loads.
	auto completed = state.pending.extract(it);
	const auto& load = completed.mapped();
	const auto reject = [&]() {
		(void)state.model.Fail(load.request, TreeFailureReason::InvalidPage);
		state.options.Runtime()->Cancel(load.context);
		state.Changed(load.request.ParentId());
		return TreeResult::Invalid;
	};
	if (page.viewId != state.options.ViewId() || page.revision < 0 || page.items.size() > kMaximumTreePageItems) return reject();
	TreePageState pageState;
	switch (page.status) {
	case senp::effect::PageStatus::Complete: pageState = TreePageState::Complete; break;
	case senp::effect::PageStatus::Partial: pageState = TreePageState::Partial; break;
	case senp::effect::PageStatus::Empty: pageState = TreePageState::Empty; break;
	case senp::effect::PageStatus::Failed: pageState = TreePageState::Failed; break;
	default: return reject();
	}
	for (const auto& item : page.items) {
		if (!item.commandId.empty() && !state.commands.contains(item.commandId)) return reject();
	}
	const auto changed = platform::foundation::CallbackBoundary::Invoke([&] {
		std::vector<TreeItem> items;
		items.reserve(page.items.size());
		for (auto& item : page.items) items.push_back(Item(std::move(item)));
		return state.model.Apply(load.request, { std::move(page.parentId), std::move(items),
			static_cast<std::uint64_t>(page.revision), pageState, std::move(page.nextCursor), std::move(page.message) });
	}, [&] {
		(void)state.model.Fail(load.request, TreeFailureReason::LoadFailed);
		return TreeChange{ TreeResult::Unavailable, {} };
	});
	if (changed.result != TreeResult::Applied) state.options.Runtime()->Cancel(load.context);
	state.CancelTickets(changed.Cancelled());
	state.Changed(load.request.ParentId());
	Pump(now);
	return changed.result;
}
TreeResult SenpTreeProvider::Failed(const senp::effect::OperationContext& context, senp::InvocationStatus status, Time now)
{
	Pump(now);
	const auto it = m_impl->Find(context); if (it == m_impl->pending.end()) return TreeResult::Stale;
	if (status == senp::InvocationStatus::EffectsReady) return TreeResult::Invalid;
	auto failed = m_impl->pending.extract(it);
	const auto& load = failed.mapped();
	(void)m_impl->model.Fail(load.request, status == senp::InvocationStatus::TimedOut ? TreeFailureReason::ProviderTimedOut
		: status == senp::InvocationStatus::Cancelled ? TreeFailureReason::Cancelled : TreeFailureReason::LoadFailed);
	m_impl->options.Runtime()->Cancel(load.context);
	m_impl->Changed(load.request.ParentId());
	Pump(now);
	return TreeResult::Applied;
}
void SenpTreeProvider::Close() noexcept { m_impl->Close(); }
const TreeViewModel& SenpTreeProvider::Model() const noexcept { return m_impl->model; }
std::optional<SenpTreeProvider::Time> SenpTreeProvider::NextDeadline() const noexcept
{
	std::optional<Time> result;
	for (const auto& [ticket, pending] : m_impl->pending) if (!result || pending.deadline < *result) result = pending.deadline;
	return result;
}
bool SenpTreeProvider::IsVisible() const noexcept { return m_impl->visible; }
std::wstring_view SenpTreeProvider::ViewId() const noexcept { return m_impl->options.ViewId(); }

} // namespace workbench::tree
