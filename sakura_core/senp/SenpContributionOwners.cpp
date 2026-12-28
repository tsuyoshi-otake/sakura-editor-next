/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "senp/SenpContributionOwners.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <thread>

namespace senp {
using platform::foundation::CallbackBoundary;
namespace {
using Clock = std::chrono::steady_clock;
using Time = CSenpRuntimeSession::Time;
using namespace std::chrono_literals;
constexpr std::size_t kMaximumHosts = 4;
constexpr std::size_t kMaximumTransitions = 16;
enum class Phase { Preparing, Active, Retiring, CleanupFailed };
bool IsDigest(const std::wstring_view digest) noexcept
{
	return digest.size() == 64 && std::ranges::all_of(digest, [](wchar_t c) {
		return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
	});
}
} // namespace

struct CSenpContributionOwners::Impl {
private:
	friend class CSenpContributionOwners;
	// A destructor reached from a runtime callback must leave the current slot
	// and its iterator alive until the outermost service call has unwound.
	class Call final {
	public:
		explicit Call(Impl& owner) noexcept : m_owner(owner) { owner.entered = this; }
		~Call() {
			if (m_retained && !m_owner.closed) (void)m_owner.Terminate();
			m_owner.entered = nullptr;
		}
		void Retain(std::unique_ptr<Impl> owner) noexcept { m_retained = std::move(owner); }
	private:
		Impl& m_owner;
		std::unique_ptr<Impl> m_retained;
	};
	//! One prepared/active/retiring host slot. State belongs exclusively to
	//! CSenpContributionOwners and its Impl, which together sequence
	//! preparation, activation, draining and retirement; the fields are
	//! private with those two as the sole, explicit friends rather than a
	//! public data bag any future caller could reach into.
	struct Slot {
	private:
		friend struct Impl;
		friend class ::senp::CSenpContributionOwners;

		ContributionOwnerIdentity owner;
		std::unique_ptr<ISenpEffectRuntime> runtime;
		std::unique_ptr<ISenpOwnerPublication> publication;
		std::wstring activationId;
		Phase phase{ Phase::Preparing };
		Time deadline;
		enum class JoinState { Pending, Failed, Joined };
		JoinState join{ JoinState::Pending };
	};
	EffectRuntimeFactory factory;
	std::vector<std::unique_ptr<Slot>> slots;
	std::vector<OwnerChangeResult> transitions;
	std::int64_t generation{};
	Call* entered{};
	bool closed{};
	//! This service lives on the window UI thread; every public entry except
	//! teardown refuses a call from anywhere else and mutates nothing (#339).
	const std::thread::id uiThread{ std::this_thread::get_id() };
	bool OnUiThread() const noexcept { return uiThread == std::this_thread::get_id(); }
	//! Close body callable by the destructor regardless of thread.
	bool Terminate() noexcept
	{
		closed = true;
		for (auto& slot : slots) Retire(*slot, effect::StopReason::Shutdown, OwnerChangeStatus::Cancelled, Clock::now());
		// Signal every process before joining any worker. This avoids serializing
		// four full deadlines while other owners remain callable.
		for (auto it = slots.begin(); it != slots.end();) {
			if (Collect(**it, Clock::now(), Cleanup::Shutdown)) it = slots.erase(it);
			else ++it;
		}
		return slots.empty();
	}
public:
	explicit Impl(EffectRuntimeFactory create) : factory(std::move(create))
	{
		slots.reserve(kMaximumHosts);
		transitions.reserve(kMaximumTransitions);
		if (!factory) factory = [](EffectRuntimeLaunch launch) {
			return std::make_unique<CSenpEffectRuntime>(std::move(launch));
		};
	}
private:
	Slot* Current(const std::wstring_view id) const noexcept
	{
		const auto match = std::ranges::find_if(slots, [id](const auto& slot) {
			return slot->phase == Phase::Active && slot->owner.ExtensionId() == id;
		});
		return match == slots.end() ? nullptr : match->get();
	}
	void Finish(const Slot& slot, const OwnerChangeStatus status) noexcept
	{
		for (auto& result : transitions) {
			if (result.Finish(slot.owner, status)) break;
		}
	}
	void Retire(Slot& slot, const effect::StopReason reason, const OwnerChangeStatus status, const Time now) noexcept
	{
		if (slot.phase == Phase::Retiring || slot.phase == Phase::CleanupFailed) return;
		// Remove result authority before any callback or process-stop operation.
		slot.phase = Phase::Retiring;
		slot.deadline = now + 3s;
		Finish(slot, status);
		slot.publication->Revoke(reason);
		if (!CallbackBoundary::Try([&] { slot.runtime->Stop(reason); })) slot.phase = Phase::CleanupFailed;
	}
	enum class Cleanup { Poll, Shutdown };
	static bool Collect(Slot& slot, const Time now, Cleanup mode) noexcept
	{
		// Only an explicit shutdown retries a failed Join. A successful Join
		// is never repeated while we wait for physical process confirmation.
		if (mode == Cleanup::Poll && slot.join == Slot::JoinState::Failed) return false;
		const auto failed = [&]() noexcept {
			slot.phase = Phase::CleanupFailed;
			return false;
		};
		return CallbackBoundary::Invoke([&] {
			if (mode == Cleanup::Poll) {
				const auto state = slot.runtime->Snapshot();
				if (!state.workerExited) {
					if (now >= slot.deadline) return failed();
					return false;
				}
				if (slot.join == Slot::JoinState::Joined) return state.processExitConfirmed || failed();
			}
			if (slot.join != Slot::JoinState::Joined) {
				slot.join = Slot::JoinState::Failed;
				slot.runtime->Join();
				slot.join = Slot::JoinState::Joined;
			}
			const auto exit = slot.runtime->Snapshot();
			if (!exit.workerExited || !exit.processExitConfirmed) return failed();
			return true;
		}, failed);
	}
	void Start(Slot& slot, Time now) noexcept
	{
		const bool started = CallbackBoundary::Invoke([&] {
			auto admission = slot.runtime->Start();
			if (admission.status != AdmissionStatus::Accepted) return false;
			slot.activationId = std::move(admission.operationId);
			return true;
		}, []() noexcept { return false; });
		if (!started) Retire(slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::Failed, now);
	}
	static bool Matches(const Slot& slot, const InvocationResult& result) noexcept
	{
		return result.context.ownerGeneration == slot.owner.Generation()
			&& result.context.workspaceRevision == slot.owner.WorkspaceRevision()
			&& result.context.accountGeneration == slot.owner.AccountGeneration();
	}
	void Drain(Slot& slot, const Time now)
	{
		if (slot.phase == Phase::Preparing && now >= slot.deadline) {
			Retire(slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::TimedOut, now);
			return;
		}
		const auto state = slot.runtime->Snapshot();
		if (state.phase == RuntimePhase::Stopping || state.phase == RuntimePhase::Stopped) {
			Retire(slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::Failed, now);
			return;
		}
		for (std::size_t count = 0; count < CSenpRuntimeSession::kMaximumPending; ++count) {
			auto result = slot.runtime->TakeCompleted();
			if (!result) return;
			const bool preparing = slot.phase == Phase::Preparing;
			if (!Matches(slot, *result) || result->activation != preparing
				|| (preparing && (result->context.operationId != slot.activationId
					|| result->status != InvocationStatus::EffectsReady || state.phase != RuntimePhase::Active))
				|| !slot.publication->Validate(*result)) {
				Retire(slot, effect::StopReason::ProtocolError, OwnerChangeStatus::Failed, now);
				return;
			}
			if (preparing) {
				if (!slot.publication->Commit()) {
					Retire(slot, effect::StopReason::Updated, OwnerChangeStatus::Failed, now);
					return;
				}
				if (auto* previous = Current(slot.owner.ExtensionId()))
					Retire(*previous, effect::StopReason::Updated, OwnerChangeStatus::Cancelled, now);
				slot.phase = Phase::Active;
			}
			if (!slot.publication->Apply(std::move(*result))) {
				Retire(slot, effect::StopReason::ProtocolError, OwnerChangeStatus::Failed, now);
				return;
			}
			if (preparing) Finish(slot, OwnerChangeStatus::Activated);
		}
	}
};

CSenpContributionOwners::CSenpContributionOwners(EffectRuntimeFactory factory)
	: m_impl(std::make_unique<Impl>(std::move(factory))) {}
// Teardown skips only the UI-thread check; a destructor reached from inside
// a service callback still leaves finalization to the outer call.
CSenpContributionOwners::~CSenpContributionOwners()
{
	if (auto* call = m_impl->entered) {
		call->Retain(std::move(m_impl));
		return;
	}
	Impl::Call guard(*m_impl);
	(void)m_impl->Terminate();
}

OwnerChangeResult CSenpContributionOwners::Prepare(EffectRuntimeLaunch launch, std::wstring packageDigest,
	PrepareOwnerPublication publication, const Time now)
{
	auto& s = *m_impl;
	if (!s.OnUiThread()) return OwnerChangeResult{ OwnerChangeStatus::Failed };
	if (s.closed) return OwnerChangeResult{ OwnerChangeStatus::Stopped };
	if (s.entered || s.slots.size() >= kMaximumHosts || s.transitions.size() >= kMaximumTransitions)
		return OwnerChangeResult{ OwnerChangeStatus::Busy };
	if (!publication) return OwnerChangeResult{ OwnerChangeStatus::Unsupported };
	if (!IsDigest(packageDigest) || !IsDigest(launch.moduleSha256) || launch.hostExecutable.empty()
		|| launch.modulePath.empty() || launch.hostExecutable.size() > 32767 || launch.modulePath.size() > 32767
		|| s.generation == effect::kMaximumCounter) return OwnerChangeResult{ OwnerChangeStatus::InvalidRequest };
	for (const auto& slot : s.slots) {
		if (slot->owner.ExtensionId() == launch.extensionId && slot->phase == Phase::Preparing)
			return OwnerChangeResult{ OwnerChangeStatus::Busy };
	}
	Impl::Call guard(s);
	return CallbackBoundary::Invoke([&]() -> OwnerChangeResult {
		launch.generation = ++s.generation;
		launch.context.ownerGeneration = launch.generation;
		launch.context.operationId = L"prepare";
		if (!effect::Validate({ 2, 1, launch.generation, effect::Activate{ launch.context, launch.extensionId } }))
			return OwnerChangeResult{ OwnerChangeStatus::InvalidRequest };
		auto slot = std::make_unique<Impl::Slot>();
		slot->owner = { launch.extensionId, std::move(packageDigest), launch.generation,
			launch.context.workspaceRevision, launch.context.accountGeneration };
		// A slot that has not become callable yet is waiting on a cold start, not
		// on one invocation, so it is held to the budget written for one.
		slot->deadline = now + kMaximumColdStart;
		const auto* previous = s.Current(launch.extensionId);
		slot->publication = publication(slot->owner, previous ? &previous->owner : nullptr);
		if (!slot->publication) return OwnerChangeResult{ OwnerChangeStatus::Unsupported };
		slot->runtime = s.factory(std::move(launch));
		if (!slot->runtime) return OwnerChangeResult{ OwnerChangeStatus::Failed };
		// Prepare both identity copies before admission. Both vectors already
		// have bounded capacity. After insertion Start owns exactly one receipt
		// even when the runtime throws, without copying the identity again.
		OwnerChangeResult result{ OwnerChangeStatus::Accepted, slot->owner };
		s.transitions.push_back(result);
		s.slots.push_back(std::move(slot));
		s.Start(*s.slots.back(), now);
		return result;
	}, []() noexcept { return OwnerChangeResult{ OwnerChangeStatus::Failed }; });
}

void CSenpContributionOwners::Poll(const Time now)
{
	auto& s = *m_impl;
	if (!s.OnUiThread() || s.entered) return; // The outer bounded drain retains finalization ownership.
	Impl::Call guard(s);
	for (auto it = s.slots.begin(); it != s.slots.end();) {
		auto& slot = **it;
		if (slot.phase == Phase::Preparing || slot.phase == Phase::Active) {
			if (!CallbackBoundary::Try([&] { s.Drain(slot, now); }))
				s.Retire(slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::Failed, now);
		}
		if ((slot.phase == Phase::Retiring || slot.phase == Phase::CleanupFailed) && Impl::Collect(slot, now, Impl::Cleanup::Poll))
			it = s.slots.erase(it);
		else ++it;
	}
}

bool CSenpContributionOwners::Revoke(const std::wstring_view extensionId, const effect::StopReason reason)
{
	auto& s = *m_impl;
	if (!s.OnUiThread() || s.entered) return false;
	Impl::Call guard(s);
	bool found{};
	for (auto& slot : s.slots) if (slot->owner.ExtensionId() == extensionId) {
		s.Retire(*slot, reason, OwnerChangeStatus::Cancelled, Clock::now());
		found = true;
	}
	return found;
}

InvocationAdmission CSenpContributionOwners::Submit(const ContributionOwnerIdentity& owner, effect::Event event,
	const std::int64_t requestGeneration, const Time deadline)
{
	auto& s = *m_impl;
	if (!s.OnUiThread()) return { AdmissionStatus::Unavailable };
	if (s.entered) return { AdmissionStatus::Busy };
	auto* slot = s.Current(owner.ExtensionId());
	if (s.closed || !slot || slot->owner != owner) return { AdmissionStatus::Unavailable };
	if (requestGeneration < 0) return { AdmissionStatus::InvalidRequest };
	Impl::Call guard(s);
	return CallbackBoundary::Invoke([&] {
		return slot->runtime->Submit({ {}, owner.Generation(), owner.WorkspaceRevision(), owner.AccountGeneration(), requestGeneration },
			std::move(event), deadline);
	}, [&]() noexcept {
		s.Retire(*slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::Failed, Clock::now());
		return InvocationAdmission{ AdmissionStatus::Unavailable };
	});
}

bool CSenpContributionOwners::Cancel(const ContributionOwnerIdentity& owner, const std::wstring_view operationId)
{
	auto& s = *m_impl;
	if (!s.OnUiThread() || s.entered || !IsCurrent(owner)) return false;
	Impl::Call guard(s);
	auto& slot = *s.Current(owner.ExtensionId());
	return CallbackBoundary::Invoke([&] { return slot.runtime->Cancel(operationId); }, [&]() noexcept {
		s.Retire(slot, effect::StopReason::HostUnavailable, OwnerChangeStatus::Failed, Clock::now());
		return false;
	});
}

bool CSenpContributionOwners::IsCurrent(const ContributionOwnerIdentity& owner) const noexcept
{
	const auto* current = m_impl->OnUiThread() ? m_impl->Current(owner.ExtensionId()) : nullptr;
	return !m_impl->closed && current && current->owner == owner;
}

std::optional<OwnerChangeResult> CSenpContributionOwners::TakeTransition()
{
	if (!m_impl->OnUiThread() || m_impl->entered) return std::nullopt;
	auto& values = m_impl->transitions;
	const auto found = std::ranges::find_if(values, [](const auto& result) { return result.Status() != OwnerChangeStatus::Accepted; });
	if (found == values.end()) return std::nullopt;
	OwnerChangeResult result = std::move(*found);
	values.erase(found);
	return result;
}

ContributionOwnersSnapshot CSenpContributionOwners::Snapshot() const noexcept
{
	ContributionOwnersSnapshot result{ .closed = true };
	if (!m_impl->OnUiThread()) return result;
	result.transitions = m_impl->transitions.size();
	result.closed = m_impl->closed;
	for (const auto& slot : m_impl->slots) switch (slot->phase) {
	case Phase::Preparing: ++result.preparing; break;
	case Phase::Active: ++result.active; break;
	case Phase::Retiring: ++result.retiring; break;
	case Phase::CleanupFailed: ++result.cleanupFailed; break;
	}
	return result;
}

bool CSenpContributionOwners::Close() noexcept
{
	auto& s = *m_impl;
	if (!s.OnUiThread() || s.entered) return false;
	Impl::Call guard(s);
	return s.Terminate();
}

} // namespace senp
