/*! @file @brief Editor-process owner for the integrated terminal control plane. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/runtime/TerminalRuntimeService.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace terminal {
class CDefaultTerminalLaunchProfileService;
}

//! Immutable inputs already verified by the control/profile bootstrap.
class TerminalHarnessProcessRuntimeOptions final {
public:
	TerminalHarnessProcessRuntimeOptions(std::string profile, std::uint64_t generation,
		std::filesystem::path workingDirectory, std::filesystem::path tools)
		: m_profileId(std::move(profile)), m_profileGeneration(generation),
		  m_defaultWorkingDirectory(std::move(workingDirectory)), m_terminalToolsDirectory(std::move(tools)) {}

	[[nodiscard]] const auto& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] std::uint64_t ProfileGeneration() const noexcept { return m_profileGeneration; }
	[[nodiscard]] const auto& DefaultWorkingDirectory() const noexcept { return m_defaultWorkingDirectory; }
	[[nodiscard]] const auto& TerminalToolsDirectory() const noexcept { return m_terminalToolsDirectory; }

private:
	std::string m_profileId;
	std::uint64_t m_profileGeneration;
	std::filesystem::path m_defaultWorkingDirectory;
	std::filesystem::path m_terminalToolsDirectory;
};

//! Process-lifetime composition for terminal authority, Harness Bridge, and
//! tmux compatibility dispatch. It owns no HWND and outlives every projection.
class CTerminalHarnessProcessRuntime final {
public:
	explicit CTerminalHarnessProcessRuntime(TerminalHarnessProcessRuntimeOptions options);
	~CTerminalHarnessProcessRuntime();
	CTerminalHarnessProcessRuntime(const CTerminalHarnessProcessRuntime&) = delete;
	CTerminalHarnessProcessRuntime& operator=(const CTerminalHarnessProcessRuntime&) = delete;

	//! Starts the isolated bridge. A false result leaves the editor usable while
	//! interactive terminal creation fails closed through launch decoration.
	[[nodiscard]] bool Start(std::wstring& diagnostic) noexcept;
	void Stop() noexcept;

	[[nodiscard]] std::shared_ptr<terminal::CTerminalRuntimeService> RuntimeService() const noexcept;
	[[nodiscard]] std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> LaunchProfiles() const noexcept;
	[[nodiscard]] bool IsReady() const noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};
