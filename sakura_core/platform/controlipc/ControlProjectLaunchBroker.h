/*! @file
	@brief One-use project selection between observed editor processes.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/controlipc/ControlProjectLaunchRpc.h"
#include <sakura/controlipc/ControlIpcTransport.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace platform::controlipc {

//! A live, non-inheritable OS handle to the same native executable as Control.
//! Never derive any of these properties from request or project data.
class IProjectLaunchProcess {
public:
	virtual ~IProjectLaunchProcess() = default;
	[[nodiscard]] virtual std::uint32_t Pid() const noexcept = 0;
	[[nodiscard]] virtual std::uint64_t CreationTicks() const noexcept = 0;
	[[nodiscard]] virtual bool Alive() const noexcept = 0;
	[[nodiscard]] virtual bool DirectChildOf(std::uint32_t parentPid) const noexcept = 0;
};

//! Control injects the Windows implementation. Tests supply process lifetimes
//! and clocks without creating processes. A timer either rejects the callback
//! or owns one deferred invocation. Never invoke inline.
class IProjectLaunchEnvironment {
public:
	using Clock = std::chrono::steady_clock;
	virtual ~IProjectLaunchEnvironment() = default;
	[[nodiscard]] virtual std::unique_ptr<IProjectLaunchProcess> PinEditor(std::uint32_t pid) = 0;
	[[nodiscard]] virtual Clock::time_point Now() const noexcept = 0;
	[[nodiscard]] virtual std::uint64_t FileTimeTicks() const noexcept = 0;
	[[nodiscard]] virtual bool Schedule(std::chrono::milliseconds delay, std::function<void()> expire) = 0;
};

//! One instance per authenticated Control authority and generation. Keep the
//! OS pin from pipe admission, dispatch only after that connection's Hello.
//! No paths, process handles or identifiers from the payload identify the caller.
class CControlProjectLaunchBroker final {
	struct State;
public:
	class Session final {
	public:
		// Only Open owns a State reference. The session pins its lifetime
		// even when the transport winds down after the broker has stopped.
		Session(State& state, ControlIpcSessionContext context);
		~Session();
		Session(const Session&) = delete;
		Session& operator=(const Session&) = delete;
		[[nodiscard]] ProjectLaunchResponse Process(const ProjectLaunchRequest& request);

	private:
		const std::shared_ptr<State> m_state;
		const ControlIpcSessionContext m_context;
	};

	CControlProjectLaunchBroker();
	explicit CControlProjectLaunchBroker(std::shared_ptr<IProjectLaunchEnvironment> environment);
	~CControlProjectLaunchBroker();
	CControlProjectLaunchBroker(const CControlProjectLaunchBroker&) = delete;
	CControlProjectLaunchBroker& operator=(const CControlProjectLaunchBroker&) = delete;

	//! A refused pin leaves unrelated ports available, never retries on this pipe.
	[[nodiscard]] std::unique_ptr<Session> Open(const ControlIpcSessionContext& context) noexcept;
	void Stop() noexcept;

private:
	const std::shared_ptr<State> m_state;
};

} // namespace platform::controlipc
