/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/console/DebugConsoleModel.h"
#include "debug/dap/ILocalDebugAdapter.h"
#include "debug/runtime/LocalDebugLaunch.h"
#include "debug/runtime/LocalDebugService.h"

#include <map>
#include <set>

namespace debug::runtime {

using DebugBreakpoints = std::map<std::wstring, std::set<int>>;

//! One launch, one wire, one console generation. Retain terminal snapshots for
//! inspection without retaining live processes. No view or timer dependency.
class LocalDebugSession final {
public:
	LocalDebugSession(std::uint64_t id, LocalDebugLaunch launch, std::unique_ptr<dap::ILocalDebugAdapter> adapter,
		const DebugBreakpoints& breakpoints);
	~LocalDebugSession();

	bool Start();
	bool Poll();
	bool Stop();
	void Shutdown() noexcept;
	bool SelectFrame(std::int64_t frame);
	bool Continue();
	bool Evaluate(std::wstring expression);
	void UpdateBreakpoints(const std::wstring& path);
	[[nodiscard]] const LocalDebugSessionInfo& Info() const noexcept { return m_info; }
	[[nodiscard]] const LocalDebugLaunch& Launch() const noexcept { return m_launch; }
	[[nodiscard]] bool Terminal() const noexcept;
	void Project(LocalDebugSnapshot& target) const;

private:
	struct RequestContext {
		std::uint64_t epoch{};
		std::uint64_t evaluation{};
		std::wstring source{};
		std::wstring scope{};
	};
	bool Request(std::string command, std::string arguments, RequestContext context, std::uint64_t timeoutMs = 15'000);
	void Notice(const dap::DapSessionNotification& notice);
	void Event(const dap::DapEvent& event);
	void Response(const dap::DapResponse& response, RequestContext context);
	void Finish(LocalDebugState state, std::wstring reason);
	void Report(std::wstring message);
	void Output(std::string_view text, console::EDebugConsoleOutputCategory category);
	void ConfigureIfReady();
	void ResetFrames();
	void Expire(std::uint64_t sequence);
	void CompleteEvaluation(std::uint64_t id, bool success, std::wstring result);

	LocalDebugSessionInfo m_info;
	const LocalDebugLaunch m_launch;
	const DebugBreakpoints& m_breakpoints;
	std::unique_ptr<dap::ILocalDebugAdapter> m_adapter;
	dap::CDapSession m_protocol;
	dap::DapSessionSubscription m_notices;
	console::CDebugConsoleModel m_console;
	std::map<std::uint64_t, RequestContext> m_requests;
	std::map<std::wstring, std::uint64_t> m_pendingBreakpoints;
	DebugBreakpoints m_verified;
	std::uint64_t m_nextBreakpointUpdate{};
	std::uint64_t m_nextEvaluation{};
	std::uint64_t m_frameEpoch{ 1 };
	std::uint64_t m_startDeadline{};
	std::uint64_t m_exitDeadline{};
	std::int64_t m_thread{};
	std::int64_t m_frame{ -1 };
	std::wstring m_diagnostic;
	std::vector<LocalDebugFrame> m_frames;
	std::vector<LocalDebugVariable> m_variables;
	bool m_launchSent{};
	bool m_initialized{};
	bool m_configureSent{};
	bool m_configured{};
	bool m_launched{};
	bool m_continuing{};
	bool m_changed{};
};

} // namespace debug::runtime
