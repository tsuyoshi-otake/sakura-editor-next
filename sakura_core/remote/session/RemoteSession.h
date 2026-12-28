/*! @file
 * @brief One window's explicitly opened Linux workspace connection.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <sakura/serialization/JsoncDocument.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace remote {

enum class RemoteKind { Wsl, Ssh };
enum class RemoteSessionState { Disconnected, Connecting, Bootstrapping, Ready, Closing, Failed };

[[nodiscard]] bool IsRemoteWorkspaceValid(std::wstring_view workspace) noexcept;

struct RemoteConnectionOptions {
	RemoteKind kind{ RemoteKind::Wsl };
	std::wstring target{};
	std::wstring workspace{};
};

using RemoteObject = platform::serialization::JsoncValue::Object;

struct RemoteSessionSnapshot {
	RemoteSessionState state{ RemoteSessionState::Disconnected };
	std::uint64_t epoch{};
	RemoteConnectionOptions options{};
	std::wstring canonicalPath{};
	std::wstring sessionId{};
	std::wstring errorCode{};
	std::wstring diagnostic{};
	RemoteObject hello{};
	RemoteObject folder{};
	//! This only describes the Windows transport. It cannot prove remote exit.
	bool localCleanupConfirmed{ true };
	//! Ready while browsing grants only list. It is not an open workspace.
	bool browsing{};
};

struct RemoteReply {
	std::uint64_t epoch{};
	std::uint64_t id{};
	RemoteObject result{};
	std::wstring errorCode{};
	std::wstring message{};
	[[nodiscard]] bool Succeeded() const noexcept { return errorCode.empty(); }
};

class IRemoteTransport;

//! Single UI-thread owner. A private worker owns all blocking child I/O.
//! No transport is created until Connect. There is no automatic reconnect.
class RemoteSession final {
public:
	using Callback = std::function<void(RemoteReply)>;
	using TransportFactory = std::function<std::unique_ptr<IRemoteTransport>()>;

	RemoteSession();
	explicit RemoteSession(TransportFactory factory);
	~RemoteSession();
	RemoteSession(const RemoteSession&) = delete;
	RemoteSession& operator=(const RemoteSession&) = delete;

	//! False while another connection is active or closing, or on invalid input.
	[[nodiscard]] bool Connect(RemoteConnectionOptions options);
	//! Explicit directory picker. Only list is admitted until a single
	//! workspace selection succeeds. The supplied workspace is ignored.
	[[nodiscard]] bool BeginBrowse(RemoteConnectionOptions options);
	[[nodiscard]] bool OpenBrowsedFolder(std::wstring absolute);
	//! Run on the owning thread until Disconnected or Failed. True on progress.
	bool Poll();
	//! Fence the epoch immediately and complete outstanding callbacks. Continue
	//! polling Closing until the local cleanup result becomes available.
	void Disconnect();
	[[nodiscard]] bool IsConnected() const noexcept;
	//! Negotiated operation and current scope. Queue admission is checked by Send.
	[[nodiscard]] bool CanSend(std::wstring_view method) const noexcept;
	[[nodiscard]] const RemoteSessionSnapshot& Snapshot() const noexcept;
	//! Only negotiated v1 operations. Native Git requires the typed
	//! RemoteDevelopment authorization path. False retains no callback.
	//! Accepted callbacks complete once on Poll or explicit Disconnect. Owners
	//! must Disconnect before destruction if they need pending outcomes.
	[[nodiscard]] bool Send(std::wstring method, RemoteObject params, Callback callback);

private:
	friend class RemoteDevelopment;
	[[nodiscard]] bool SendGit(std::wstring method, RemoteObject params, Callback callback);
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace remote
