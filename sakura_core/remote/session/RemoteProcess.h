/*! @file
 * @brief Private transport contract of the Linux remote session worker.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteSession.h"

#include <chrono>
#include <stop_token>
#include <string_view>
#include <vector>

namespace remote {

inline constexpr std::size_t kRemoteFrameBytes = 1024U * 1024U; // Includes the LF.
using RemoteDeadline = std::chrono::steady_clock::time_point;

struct RemoteTransportResult {
	std::wstring errorCode{};
	std::wstring message{};
	std::string frame{};
};

//! A fresh instance per epoch. Only the worker calls these methods. One
//! bounded request and one reply per Exchange. Unexpected bytes are fatal.
class IRemoteTransport {
public:
	virtual ~IRemoteTransport() = default;
	virtual RemoteTransportResult Open(const RemoteConnectionOptions& options,
		std::stop_token stop, RemoteDeadline deadline) = 0;
	virtual RemoteTransportResult Exchange(std::string_view frame,
		std::stop_token stop, RemoteDeadline deadline) = 0;
	virtual RemoteTransportResult CheckIdle() = 0;
	virtual bool Close() noexcept = 0;
};

//! Arguments exclude argv[0]. Empty means invalid input. Only the target is
//! used here, the workspace is always sent as data after version negotiation.
[[nodiscard]] std::vector<std::wstring> RemoteProcessArguments(RemoteKind kind, std::wstring_view target);
//! Dedicated relay processes reuse the same trusted resource and Windows
//! client environment. Empty source means the module has no usable agent.
[[nodiscard]] std::string RemoteAgentSource();
[[nodiscard]] std::wstring RemoteClientEnvironment(const std::wstring& system);
[[nodiscard]] std::unique_ptr<IRemoteTransport> CreateRemoteProcess();
//! For explicitly provisioned loopback fixtures only. The production factory
//! never reads test environment variables or accepts a workspace SSH config.
[[nodiscard]] std::unique_ptr<IRemoteTransport> CreateRemoteTestProcess(std::wstring sshConfig);
//! Independent process, job and RPC stream. Only this factory includes the
//! terminal service in the embedded agent. The optional config is test-only.
[[nodiscard]] std::unique_ptr<IRemoteTransport> CreateRemoteTerminalProcess(std::wstring testConfig = {});

//! Worker-only protocol primitives for a dedicated transport that already
//! owns its own pump (the PTY). After Open, handshake first, check the hello
//! capabilities, then use fresh monotone reply.id values starting at 3. Any
//! transport error invalidates the connection; it never authorizes replay.
[[nodiscard]] RemoteTransportResult RemoteHandshake(IRemoteTransport& transport, std::stop_token stop,
	RemoteDeadline deadline, RemoteSessionSnapshot& snapshot);
[[nodiscard]] RemoteTransportResult RemoteExchange(IRemoteTransport& transport, std::stop_token stop,
	RemoteDeadline deadline, std::wstring_view method, const RemoteObject& params, RemoteReply& reply);

} // namespace remote
