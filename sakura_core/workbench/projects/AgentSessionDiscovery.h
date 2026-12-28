/*! @file
 * @brief Bounded, read-only discovery of agent CLI session history on disk.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <Windows.h>

#include "workbench/projects/AgentSessionHistory.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace workbench::projects {

//! Where each provider keeps its history. An empty member disables that
//! provider; discovery never guesses another location.
struct AgentSessionDiscoveryRoots final {
	std::wstring claudeConfigDirectory{};	//! %CLAUDE_CONFIG_DIR%, else %USERPROFILE%\.claude
	std::wstring codexHome{};	//! %CODEX_HOME%, else %USERPROFILE%\.codex
	std::wstring piAgentDirectory{};	//! %PI_CODING_AGENT_DIR% / %TAU_CODING_AGENT_DIR%, else %USERPROFILE%\.pi\agent
	std::wstring devinExecutable{};	//! devin.exe resolved through PATH, never the CWD
};

//! Reads the environment once. A set but relative override disables its
//! provider instead of being resolved against the editor's CWD.
[[nodiscard]] AgentSessionDiscoveryRoots ResolveAgentSessionDiscoveryRoots();

struct AgentSessionDiscoveryLimits final {
	std::size_t maximumSessionsPerProvider{ 20 };
	std::size_t maximumSessions{ 20 };
	//! #408: AgentSessionIdentity values (pinned and archived sessions) that
	//! are read before anything else and never count towards
	//! maximumSessionsPerProvider, so a marked session stays listed however
	//! many newer ones exist. maximumSessions still bounds the merged result.
	std::vector<std::wstring> requiredIdentities{};
	std::size_t headBytes{ 256u * 1024u };
	std::size_t tailBytes{ 256u * 1024u };
	//! Codex rollouts begin with a ~20 KB `session_meta` line and can grow to
	//! gigabytes, so only a head is read.
	std::size_t codexHeadBytes{ 64u * 1024u };
	std::size_t maximumFileReadsPerProvider{ 256 };
	std::size_t maximumDirectoryEntries{ 20000 };
	std::size_t maximumCodexIndexBytes{ 4u * 1024u * 1024u };
	std::uint32_t devinTimeoutMilliseconds{ 5000 };
	std::size_t devinMaximumOutputBytes{ 1024u * 1024u };
};

//! #408: the limits for a Sessions view that shows `displayCount` unmarked
//! rows next to every marked session. Any provider alone can fill the view.
[[nodiscard]] AgentSessionDiscoveryLimits AgentSessionDiscoveryLimitsFor(
	std::size_t displayCount, std::vector<std::wstring> requiredIdentities);

//! Synchronous and read-only; run it off the UI thread. Every provider is
//! independent: one that is missing or fails contributes no sessions and
//! never fails the others. Returns nullopt only when `stop` (an optional
//! manual-reset event) was signalled, in which case partial results are
//! discarded.
[[nodiscard]] std::optional<std::vector<AgentSessionRecord>> DiscoverAgentSessions(
	std::wstring_view folder, const AgentSessionDiscoveryRoots& roots,
	const AgentSessionDiscoveryLimits& limits, HANDLE stop);

//! One provider's session list. nullopt means no complete list: the provider
//! is off, its CLI failed, or `stop` was signalled. It must return promptly
//! once `stop` is set.
using AgentSessionProbe = std::function<std::optional<std::vector<AgentSessionRecord>>(HANDLE stop)>;

struct AgentSessionProviderProbe final {
	const EAgentSessionProvider provider{};
	const AgentSessionProbe run;
};

struct AgentSessionProbeAnswers final {
	const std::vector<AgentSessionRecord> sessions;	//! from the providers that answered
	const std::vector<EAgentSessionProvider> answered;	//! their list is complete
};

//! Runs every probe at once and waits at most `window` for all of them
//! together. A probe still running then is stopped and gives no answer; the
//! ones that finished keep theirs. Returns after every probe has returned.
[[nodiscard]] AgentSessionProbeAnswers RunAgentSessionProbes(
	std::span<const AgentSessionProviderProbe> probes, std::chrono::milliseconds window);

//! #448: the record path of a window close or workspace switch. Lists
//! `providers` for `folder` concurrently under one `window`, without merging
//! or truncating across providers.
[[nodiscard]] AgentSessionProbeAnswers DiscoverAgentSessionsWithin(
	std::wstring_view folder, const AgentSessionDiscoveryRoots& roots,
	const AgentSessionDiscoveryLimits& limits, std::span<const EAgentSessionProvider> providers,
	std::chrono::milliseconds window);

} // namespace workbench::projects
