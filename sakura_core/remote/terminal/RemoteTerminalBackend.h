/*! @file
 * @brief One explicitly bound, non-persistent Linux PTY per terminal pane.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteSession.h"
#include "remote/terminal/RemoteTransfer.h"
#include "terminal/session/TerminalSession.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string_view>

namespace remote {

enum class RemoteTerminalPhase { Starting, Running, Closing, Exited, Failed };

//! Read from the UI; only the backend publishes transitions. Running follows
//! revalidation of the project and successful exec. Exit codes conventionally
//! use 128+signal, but signal preserves the distinction from an ordinary exit.
//! Local transport cleanup cannot by itself confirm remote shell termination.
struct RemoteTerminalStatus {
	RemoteTransfer transfer{};
	std::atomic<RemoteTerminalPhase> phase{ RemoteTerminalPhase::Starting };
	std::atomic_uint signal{ 0 };
	//! Win32 diagnostic on worker failure. Command arguments, environment and
	//! untrusted remote error messages are never included.
	std::atomic_uint errorCode{ 0 };
	std::atomic_bool stopConfirmed{ false };
	std::atomic_bool localCleanupConfirmed{ false };
	//! Set before Start and leave unchanged. One worker-thread notification
	//! on entering Running, outside backend locks. Post only; never close here.
	std::function<void()> onReady;
};

//! Null for browsing, unbound or disconnected projects. Start accepts only
//! executablePath="/bin/bash" and initialSize; all other launch fields empty.
//! Close the owning terminal session on loss of the parent connection epoch.
//! The optional factory is for isolated transport fixtures.
[[nodiscard]] std::unique_ptr<terminal::ITerminalBackend> CreateRemoteTerminalBackend(
	const RemoteSessionSnapshot& connected,
	std::shared_ptr<RemoteTerminalStatus> status = {},
	RemoteSession::TransportFactory factory = {});

//! Local syntax and size checks only. No I/O, trust grant or path resolution.
[[nodiscard]] bool IsValidRemoteTaskLaunch(const terminal::TerminalLaunchOptions& options, std::wstring_view root);

//! One process task in its own Linux PTY. Start requires a POSIX executable,
//! argv excluding argv[0], absolute cwd beneath the verified workspace, and
//! case-sensitive child environment overrides. No PATH prepends, file transfers,
//! implicit shell, local fallback or replay. Use a fresh status for each pane.
[[nodiscard]] std::unique_ptr<terminal::ITerminalBackend> CreateRemoteTaskBackend(
	const RemoteSessionSnapshot& connected,
	std::shared_ptr<RemoteTerminalStatus> status = {},
	RemoteSession::TransportFactory factory = {});

} // namespace remote
