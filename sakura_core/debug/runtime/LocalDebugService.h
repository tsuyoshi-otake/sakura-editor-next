/*! @file
 * @brief Local DAP sessions owned by the workbench, independent of view lifetime.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/launch/LaunchConfigurationCatalog.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace debug::dap { class ILocalDebugAdapter; }

namespace debug::runtime {

enum class LocalDebugState : std::uint8_t { Idle, Starting, Running, Paused, Stopping, Ended, Failed };

struct LocalDebugSessionInfo {
	std::uint64_t id{};
	std::wstring name{};
	LocalDebugState state{ LocalDebugState::Idle };
};

struct LocalDebugFrame {
	std::int64_t id{};
	std::wstring name{};
	std::wstring path{};
	int line{}; // One-based, zero when no source is available.
};

struct LocalDebugVariable {
	std::wstring scope{};
	std::wstring name{};
	std::wstring value{};
};

struct LocalDebugBreakpoint {
	std::wstring path{};
	int line{};
	bool verified{};
};

struct LocalDebugSnapshot {
	std::vector<LocalDebugSessionInfo> sessions{};
	std::uint64_t activeSessionId{};
	LocalDebugState state{ LocalDebugState::Idle };
	std::wstring diagnostic{};
	std::vector<LocalDebugBreakpoint> breakpoints{};
	std::vector<LocalDebugFrame> frames{};
	std::int64_t activeFrameId{ -1 };
	std::vector<LocalDebugVariable> variables{};
	std::wstring transcript{};
	std::vector<std::wstring> history{};
	std::size_t pendingEvaluations{};
};

//! Single-owner API. Poll from the workbench event loop even when both views are hidden.
//! Commands report acceptance. Subsequent adapter errors appear in Snapshot().
class LocalDebugService final {
public:
	LocalDebugService();
	//! A trusted absolute interpreter selected by the host, never by a workspace.
	explicit LocalDebugService(std::wstring pythonPath);
	using AdapterFactory = std::function<std::unique_ptr<dap::ILocalDebugAdapter>()>;
	explicit LocalDebugService(AdapterFactory createAdapter);
	~LocalDebugService();
	LocalDebugService(const LocalDebugService&) = delete;
	LocalDebugService& operator=(const LocalDebugService&) = delete;

	bool Start(const launch::LaunchConfiguration& configuration, std::wstring workspaceFolder, std::wstring activeFile);
	bool Poll();
	[[nodiscard]] bool NeedsPolling() const noexcept;
	[[nodiscard]] LocalDebugState State() const noexcept;
	bool ToggleBreakpoint(std::wstring path, int line);
	bool SelectSession(std::uint64_t id);
	bool SelectFrame(std::int64_t id);
	bool Continue();
	bool Stop();
	bool Restart();
	bool Evaluate(std::wstring expression);
	void Shutdown() noexcept;
	[[nodiscard]] LocalDebugSnapshot Snapshot() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace debug::runtime
