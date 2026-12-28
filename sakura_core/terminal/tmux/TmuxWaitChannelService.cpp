/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "terminal/tmux/TmuxWaitChannelService.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <optional>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace terminal::tmux {
namespace {

[[nodiscard]] bool IsSafeChannel(std::string_view channel, const TmuxWaitChannelLimits& limits) noexcept
{
	if (channel.empty() || channel.size() > limits.maximumNameBytes) return false;
	return std::ranges::all_of(channel, [](unsigned char byte) {
		return byte >= 0x20 && byte != 0x7f;
	});
}

[[nodiscard]] TmuxWaitResult Result(const TmuxWaitCode code) noexcept
{
	return TmuxWaitResult{ code };
}

} // namespace

struct TmuxWaitChannelService::State final {
	// Lookups during wake, shutdown and final waiter cleanup must not allocate
	// a temporary owning string while the channel mutex is held.
	struct ChannelHash final {
		using is_transparent = void;
		std::size_t operator()(std::string_view name) const noexcept
		{
			return std::hash<std::string_view>{}(name);
		}
	};

	class Channel final {
	public:
		// A queued locker owns one stable node throughout the wait. Granting
		// a lock transfers that node without allocating or scanning tickets.
		using Ticket = std::list<bool>::iterator;
		[[nodiscard]] bool CanEnqueueLocked() const noexcept { return m_remainingTickets != 0; }
		[[nodiscard]] Ticket EnqueueLocked()
		{
			const auto ticket = m_queued.emplace(m_queued.end(), false);
			--m_remainingTickets;
			return ticket;
		}
		void FinishLocked(Ticket ticket) noexcept
		{
			if (*ticket) m_granted.erase(ticket);
			else m_queued.erase(ticket);
		}
		void UnlockLocked() noexcept
		{
			if (m_queued.empty()) {
				locked = false;
				return;
			}
			m_queued.front() = true;
			m_granted.splice(m_granted.end(), m_queued, m_queued.begin());
		}
		[[nodiscard]] std::size_t PendingLocked() const noexcept { return m_queued.size(); }
		[[nodiscard]] bool IsIdleLocked() const noexcept
		{
			return !locked && !woken && waiters == 0 && m_queued.empty() && m_granted.empty();
		}

		bool locked{};
		bool woken{};
		std::uint64_t signalGeneration{};
		std::size_t waiters{};

	private:
		std::uint64_t m_remainingTickets{ UINT64_MAX };
		std::list<bool> m_queued;
		std::list<bool> m_granted;
	};

	explicit State(TmuxWaitChannelLimits limitsValue)
		: limits(std::move(limitsValue))
	{
		limits.maximumChannels = (std::max)(std::size_t{ 1 }, limits.maximumChannels);
		limits.maximumWaiters = (std::max)(std::size_t{ 1 }, limits.maximumWaiters);
		limits.maximumNameBytes = (std::max)(std::size_t{ 1 }, limits.maximumNameBytes);
		if (limits.maximumWait <= std::chrono::seconds::zero()) limits.maximumWait = std::chrono::seconds{ 1 };
	}

private:
	friend class TmuxWaitChannelService;
	TmuxWaitChannelLimits limits;
	std::mutex mutex;
	std::condition_variable condition;
	std::unordered_map<std::string, std::shared_ptr<Channel>, ChannelHash, std::equal_to<>> channels;
	std::size_t waiterCount{};
	bool stopping{};

	[[nodiscard]] std::shared_ptr<Channel> FindOrCreateLocked(std::string_view name)
	{
		const auto found = channels.find(name);
		if (found != channels.end()) return found->second;
		if (channels.size() >= limits.maximumChannels) return nullptr;
		const auto channel = std::make_shared<Channel>();
		channels.emplace(std::string(name), channel);
		return channel;
	}

	void CleanupLocked(std::string_view name, const std::shared_ptr<Channel>& channel) noexcept
	{
		if (!channel->IsIdleLocked()) return;
		const auto found = channels.find(name);
		if (found != channels.end() && found->second == channel) channels.erase(found);
	}

	// Shutdown wins over a simultaneous wakeup. Inspect both under the
	// reacquired lock, while the caller still owns its registration.
	template<class Ready>
	TmuxWaitResult WaitLocked(std::unique_lock<std::mutex>& lock,
		std::chrono::steady_clock::time_point deadline, Ready ready)
	{
		const bool woken = condition.wait_until(lock, deadline, [&] { return stopping || ready(); });
		if (stopping) return Result(TmuxWaitCode::Stopped);
		return Result(woken ? TmuxWaitCode::Succeeded : TmuxWaitCode::DeadlineExceeded);
	}

	//! Created and destroyed under mutex, including when wait_until throws.
	class Registration final {
	public:
		enum class Kind { Signal, Locker };

		Registration(State& state, std::string_view name, const std::shared_ptr<Channel>& channel, Kind kind)
			: m_state(state), m_name(name), m_channel(channel)
		{
			if (kind == Kind::Locker) m_ticket.emplace(channel->EnqueueLocked());
			else ++channel->waiters;
			++state.waiterCount;
		}
		Registration(const Registration&) = delete;
		Registration& operator=(const Registration&) = delete;
		~Registration()
		{
			if (m_ticket) m_channel->FinishLocked(*m_ticket);
			else --m_channel->waiters;
			--m_state.waiterCount;
			m_state.CleanupLocked(m_name, m_channel);
		}

		[[nodiscard]] bool GrantedLocked() const noexcept { return m_ticket && **m_ticket; }

	private:
		State& m_state;
		const std::string_view m_name;
		const std::shared_ptr<Channel> m_channel;
		std::optional<Channel::Ticket> m_ticket;
	};
};

TmuxWaitChannelService::TmuxWaitChannelService(TmuxWaitChannelLimits limits)
	: m_state(std::make_shared<State>(std::move(limits)))
{
}

TmuxWaitChannelService::~TmuxWaitChannelService()
{
	BeginShutdown();
}

TmuxWaitResult TmuxWaitChannelService::Wait(
	const std::string_view channelName,
	const std::chrono::steady_clock::time_point absoluteDeadline)
{
	const auto state = m_state;
	if (!state || !IsSafeChannel(channelName, state->limits)) return Result(TmuxWaitCode::InvalidRequest);
	const auto now = std::chrono::steady_clock::now();
	const auto cap = now + state->limits.maximumWait;
	const auto deadline = absoluteDeadline == std::chrono::steady_clock::time_point{}
		? cap : (absoluteDeadline < cap ? absoluteDeadline : cap);
	if (now >= deadline) {
		return Result(TmuxWaitCode::DeadlineExceeded);
	}
	std::unique_lock lock(state->mutex);
	if (state->stopping) return Result(TmuxWaitCode::Stopped);
	const auto channel = state->FindOrCreateLocked(channelName);
	if (!channel) return Result(TmuxWaitCode::ResourceExhausted);
	if (channel->woken) {
		channel->woken = false;
		state->CleanupLocked(channelName, channel);
		return Result(TmuxWaitCode::Succeeded);
	}
	// A pending signal needs no waiter slot. A genuinely blocking wait and
	// a contended lock share the same bounded pool across all channel names.
	if (state->waiterCount >= state->limits.maximumWaiters) {
		state->CleanupLocked(channelName, channel);
		return Result(TmuxWaitCode::ResourceExhausted);
	}
	const auto observedGeneration = channel->signalGeneration;
	const State::Registration registration(*state, channelName, channel, State::Registration::Kind::Signal);
	return state->WaitLocked(lock, deadline, [&] { return channel->signalGeneration != observedGeneration; });
}

TmuxWaitResult TmuxWaitChannelService::Signal(const std::string_view channelName)
{
	const auto state = m_state;
	if (!state || !IsSafeChannel(channelName, state->limits)) return Result(TmuxWaitCode::InvalidRequest);
	std::lock_guard lock(state->mutex);
	if (state->stopping) return Result(TmuxWaitCode::Stopped);
	const auto channel = state->FindOrCreateLocked(channelName);
	if (!channel) return Result(TmuxWaitCode::ResourceExhausted);
	if (channel->waiters != 0) ++channel->signalGeneration;
	else channel->woken = true;
	state->condition.notify_all();
	return Result(TmuxWaitCode::Succeeded);
}

TmuxWaitResult TmuxWaitChannelService::Lock(
	const std::string_view channelName,
	const std::chrono::steady_clock::time_point absoluteDeadline)
{
	const auto state = m_state;
	if (!state || !IsSafeChannel(channelName, state->limits)) return Result(TmuxWaitCode::InvalidRequest);
	const auto now = std::chrono::steady_clock::now();
	const auto cap = now + state->limits.maximumWait;
	const auto deadline = absoluteDeadline == std::chrono::steady_clock::time_point{}
		? cap : (absoluteDeadline < cap ? absoluteDeadline : cap);
	if (now >= deadline) {
		return Result(TmuxWaitCode::DeadlineExceeded);
	}
	std::unique_lock lock(state->mutex);
	if (state->stopping) return Result(TmuxWaitCode::Stopped);
	const auto channel = state->FindOrCreateLocked(channelName);
	if (!channel) return Result(TmuxWaitCode::ResourceExhausted);
	if (!channel->locked && channel->PendingLocked() == 0) {
		channel->locked = true;
		return Result(TmuxWaitCode::Succeeded);
	}
	if (state->waiterCount >= state->limits.maximumWaiters || !channel->CanEnqueueLocked()) {
		return Result(TmuxWaitCode::ResourceExhausted);
	}
	const State::Registration registration(*state, channelName, channel, State::Registration::Kind::Locker);
	return state->WaitLocked(lock, deadline, [&] { return registration.GrantedLocked(); });
}

TmuxWaitResult TmuxWaitChannelService::Unlock(const std::string_view channelName)
{
	const auto state = m_state;
	if (!state || !IsSafeChannel(channelName, state->limits)) return Result(TmuxWaitCode::InvalidRequest);
	std::lock_guard lock(state->mutex);
	if (state->stopping) return Result(TmuxWaitCode::Stopped);
	const auto found = state->channels.find(channelName);
	if (found == state->channels.end() || !found->second->locked) return Result(TmuxWaitCode::InvalidRequest);
	const auto& channel = found->second;
	channel->UnlockLocked();
	state->condition.notify_all();
	state->CleanupLocked(channelName, channel);
	return Result(TmuxWaitCode::Succeeded);
}

void TmuxWaitChannelService::BeginShutdown() noexcept
{
	const auto state = m_state;
	if (!state) return;
	{
		std::lock_guard lock(state->mutex);
		state->stopping = true;
	}
	state->condition.notify_all();
}

bool TmuxWaitChannelService::IsStopping() const noexcept
{
	const auto state = m_state;
	if (!state) return true;
	std::lock_guard lock(state->mutex);
	return state->stopping;
}

std::size_t TmuxWaitChannelService::PendingWaiterCountForTesting(const std::string_view channelName) const noexcept
{
	const auto state = m_state;
	if (!state) return 0;
	std::lock_guard lock(state->mutex);
	const auto found = state->channels.find(channelName);
	return found == state->channels.end() ? 0 : found->second->waiters;
}

std::size_t TmuxWaitChannelService::PendingLockerCountForTesting(const std::string_view channelName) const noexcept
{
	const auto state = m_state;
	if (!state) return 0;
	std::lock_guard lock(state->mutex);
	const auto found = state->channels.find(channelName);
	return found == state->channels.end() ? 0 : found->second->PendingLocked();
}

} // namespace terminal::tmux
