/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "senp/SenpOwnerRequests.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <type_traits>
#include <map>
#include <thread>

namespace senp {
namespace {
constexpr std::size_t kMaximumRequests = CSenpRuntimeSession::kMaximumPending;
constexpr std::size_t kMaximumOperationId = 96;
bool SameScope(const effect::OperationContext& left, const effect::OperationContext& right) noexcept
{
	return left.ownerGeneration == right.ownerGeneration
		&& left.workspaceRevision == right.workspaceRevision
		&& left.accountGeneration == right.accountGeneration
		&& left.requestGeneration == right.requestGeneration;
}
bool ValidOperation(const std::wstring_view id) noexcept
{
	if (id.empty() || id.size() > kMaximumOperationId) return false;
	return std::ranges::all_of(id, [](const wchar_t value) {
		return (value >= L'a' && value <= L'z') || (value >= L'A' && value <= L'Z')
			|| (value >= L'0' && value <= L'9') || value == L'.' || value == L'-'
			|| value == L'_' || value == L':' || value == L'/';
	});
}
}

class CSenpOwnerRequests::Impl {
	class Request final {
		friend class Impl;
		friend class CSenpOwnerRequests;
		effect::OperationContext scope;
		std::vector<std::wstring> invocations;
		bool suppressed{};
	public:
		explicit Request(effect::OperationContext value) : scope(std::move(value)) {}
	};
	friend class CSenpOwnerRequests;
	CSenpContributionOwners& owners;
	ContributionOwnerIdentity owner;
	std::map<std::int64_t, Request> requests;
	std::vector<InvocationResult> completed;
	std::int64_t lastRequestGeneration{};
	bool closed{};
	//! This broker lives on the window UI thread; every public entry except
	//! teardown refuses a call from anywhere else and mutates nothing (#339).
	const std::thread::id uiThread{ std::this_thread::get_id() };
	bool OnUiThread() const noexcept { return uiThread == std::this_thread::get_id(); }
	//! Close body callable by the destructor regardless of thread.
	void Terminate() noexcept
	{
		if (closed) return;
		closed = true;
		completed.clear();
		while (!requests.empty()) {
			auto retired = requests.extract(requests.begin());
			for (const auto& operationId : retired.mapped().invocations) (void)owners.Cancel(owner, operationId);
		}
	}
	bool Scope(const effect::OperationContext& context) const noexcept
	{
		return context.ownerGeneration == owner.Generation()
			&& context.workspaceRevision == owner.WorkspaceRevision()
			&& context.accountGeneration == owner.AccountGeneration()
			&& context.requestGeneration > 0;
	}
	Request* Find(const effect::OperationContext& context) noexcept
	{
		if (closed || !Scope(context)) return nullptr;
		const auto found = requests.find(context.requestGeneration);
		return found != requests.end() && SameScope(found->second.scope, context) ? &found->second : nullptr;
	}
	std::size_t InvocationCount() const noexcept
	{
		std::size_t count{};
		for (const auto& [_, request] : requests) count += request.invocations.size();
		return count;
	}
	OwnerRequestAdmission Admit(Request& request, effect::Event event, const CSenpRuntimeSession::Time deadline) noexcept
	{
		return platform::foundation::CallbackBoundary::Invoke([&]() -> OwnerRequestAdmission {
			// Reserve every potentially allocating copy before the host can accept
			// work. Submit may synchronously close this broker and erase request.
			auto context = request.scope;
			context.operationId.reserve(kMaximumOperationId);
			request.invocations.reserve(request.invocations.size() + 1);
			auto admission = owners.Submit(owner, std::move(event), context.requestGeneration, deadline);
			if (admission.status != AdmissionStatus::Accepted) return { admission.status };
			auto* current = Find(context);
			if (!current || current->suppressed || !owners.IsCurrent(owner)) {
				(void)owners.Cancel(owner, admission.operationId);
				return { AdmissionStatus::Unavailable };
			}
			if (!ValidOperation(admission.operationId)
				|| std::ranges::any_of(requests, [&](const auto& entry) {
					return std::ranges::find(entry.second.invocations, admission.operationId) != entry.second.invocations.end();
				})) {
				(void)owners.Cancel(owner, admission.operationId);
				Terminate();
				return { AdmissionStatus::Unavailable };
			}
			context.operationId.assign(admission.operationId);
			current->invocations.push_back(std::move(admission.operationId));
			return { AdmissionStatus::Accepted, std::move(context) };
		}, [&]() noexcept {
			Terminate();
			return OwnerRequestAdmission{ AdmissionStatus::Unavailable };
		});
	}
public:
	Impl(CSenpContributionOwners& source, ContributionOwnerIdentity identity)
		: owners(source), owner(std::move(identity))
	{
		completed.reserve(kMaximumRequests);
	}
};

CSenpOwnerRequests::CSenpOwnerRequests(CSenpContributionOwners& owners, ContributionOwnerIdentity owner)
	: m_impl(std::make_unique<Impl>(owners, std::move(owner))) {}
CSenpOwnerRequests::~CSenpOwnerRequests() { m_impl->Terminate(); }

OwnerRequestAdmission CSenpOwnerRequests::Submit(effect::Event event, const CSenpRuntimeSession::Time deadline) noexcept
{
	auto& state = *m_impl;
	if (!state.OnUiThread()) return { AdmissionStatus::Unavailable };
	if (state.closed || !state.owners.IsCurrent(state.owner)) return {};
	if (state.requests.size() >= kMaximumRequests) return { AdmissionStatus::Busy };
	// Admission reserves terminal capacity too: an admitted invocation must
	// always be publishable, so pending plus undrained completions share the
	// same bound a derived admission already applied.
	if (state.InvocationCount() + state.completed.size() >= kMaximumRequests)
		return { AdmissionStatus::Busy };
	if (state.lastRequestGeneration == effect::kMaximumCounter) return { AdmissionStatus::InvalidRequest };
	const auto generation = state.lastRequestGeneration + 1;
	effect::OperationContext scope{ {}, state.owner.Generation(), state.owner.WorkspaceRevision(),
		state.owner.AccountGeneration(), generation };
	return platform::foundation::CallbackBoundary::Invoke([&]() -> OwnerRequestAdmission {
		auto [found, inserted] = state.requests.try_emplace(generation, std::move(scope));
		if (!inserted) return { AdmissionStatus::Unavailable };
		auto result = state.Admit(found->second, std::move(event), deadline);
		if (result.Status() == AdmissionStatus::Accepted) state.lastRequestGeneration = generation;
		else state.requests.erase(generation);
		return result;
	}, []() noexcept { return OwnerRequestAdmission{ AdmissionStatus::Unavailable }; });
}

OwnerRequestAdmission CSenpOwnerRequests::SubmitDerived(const effect::OperationContext& request,
	effect::Event event, const CSenpRuntimeSession::Time deadline) noexcept
{
	auto& state = *m_impl;
	if (!state.OnUiThread()) return { AdmissionStatus::Unavailable };
	if (state.closed || !state.owners.IsCurrent(state.owner)) return {};
	auto* lineage = state.Find(request);
	if (!lineage || lineage->suppressed) return { AdmissionStatus::InvalidRequest };
	if (state.InvocationCount() + state.completed.size() >= kMaximumRequests)
		return { AdmissionStatus::Busy };
	return state.Admit(*lineage, std::move(event), deadline);
}

bool CSenpOwnerRequests::Publish(InvocationResult result) noexcept
{
	auto& state = *m_impl;
	if (!state.OnUiThread() || state.closed || result.activation || !state.Scope(result.context)) return false;
	auto* request = state.Find(result.context);
	if (!request) return false;
	const auto invocation = std::ranges::find(request->invocations, result.context.operationId);
	if (invocation == request->invocations.end()) return false;
	if (request->suppressed) {
		request->invocations.erase(invocation);
		if (request->invocations.empty()) state.requests.erase(result.context.requestGeneration);
		return true;
	}
	// Capacity is checked before anything mutates: a false answer here must
	// not leave the lineage missing the invocation it will never re-offer.
	if (state.completed.size() >= kMaximumRequests) return false;
	// The constructor reserved this slot. Publish before retiring the
	// invocation so the two collections always account for the terminal.
	static_assert(std::is_nothrow_move_constructible_v<InvocationResult>);
	state.completed.push_back(std::move(result));
	request->invocations.erase(invocation);
	return true;
}

std::optional<InvocationResult> CSenpOwnerRequests::TakeCompleted() noexcept
{
	if (!m_impl->OnUiThread()) return std::nullopt;
	auto& values = m_impl->completed;
	if (values.empty()) return std::nullopt;
	auto result = std::move(values.front());
	values.erase(values.begin());
	return result;
}

bool CSenpOwnerRequests::Finish(const effect::OperationContext& request) noexcept
{
	auto& state = *m_impl;
	if (!state.OnUiThread()) return false;
	const auto found = state.requests.find(request.requestGeneration);
	if (found == state.requests.end() || !SameScope(found->second.scope, request)
		|| !found->second.invocations.empty()
		|| std::ranges::any_of(state.completed, [&](const auto& value) { return SameScope(value.context, request); })) return false;
	state.requests.erase(found);
	return true;
}

bool CSenpOwnerRequests::Cancel(const effect::OperationContext& context) noexcept
{
	auto& state = *m_impl;
	if (!state.OnUiThread()) return false;
	auto* request = state.Find(context);
	if (!request || request->suppressed) return false;
	request->suppressed = true;
	state.completed.erase(std::remove_if(state.completed.begin(), state.completed.end(),
		[&](const auto& value) { return SameScope(value.context, context); }), state.completed.end());
	// Cancel can synchronously retire the owner. Keep the operation IDs alive
	// across the call and restore the suppressed lineage only for a live broker.
	auto cancelling = state.requests.extract(context.requestGeneration);
	for (const auto& operationId : cancelling.mapped().invocations) (void)state.owners.Cancel(state.owner, operationId);
	if (!state.closed && !cancelling.mapped().invocations.empty()) state.requests.insert(std::move(cancelling));
	return true;
}

bool CSenpOwnerRequests::IsCurrent() const noexcept
{
	return m_impl->OnUiThread() && !m_impl->closed && m_impl->owners.IsCurrent(m_impl->owner);
}

void CSenpOwnerRequests::Close() noexcept
{
	if (!m_impl->OnUiThread()) return;
	m_impl->Terminate();
}

OwnerRequestsSnapshot CSenpOwnerRequests::Snapshot() const noexcept
{
	const auto& state = *m_impl;
	if (!state.OnUiThread()) return { 0, 0, 0, 0, true };
	return { state.requests.size(), state.InvocationCount(), state.completed.size(),
		state.lastRequestGeneration, state.closed };
}

} // namespace senp
