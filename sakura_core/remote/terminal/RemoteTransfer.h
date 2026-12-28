/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace remote {

class IRemoteTransport;
class RemoteTerminalBackend;

inline constexpr std::size_t kMaximumTransferFiles = 16;
inline constexpr std::size_t kMaximumTransferBytes = 64U << 20;
inline constexpr std::size_t kMaximumTransferNameBytes = 240;
[[nodiscard]] bool ValidTransferLeafName(std::wstring_view name) noexcept;

struct RemoteTransferFile {
	std::wstring name{};
	std::vector<std::uint8_t> bytes{};
};

//! Move the captured, unaliased bytes into Begin. The worker keeps immutable
//! ownership until publication or cancellation. Never reopen the clipboard.
struct RemoteTransferRequest {
	std::vector<RemoteTransferFile> files{};
};

enum class RemoteTransferPhase {
	Idle, Transferring, PastePending, Submitting, InputAccepted,
	InputOutcomeUnknown, TransferFailed, Cancelled, Expired, Cancelling
};

struct RemoteTransferStamp {
	std::uint64_t epoch{};
	std::uint64_t inputGeneration{};
	std::uint64_t receiver{};
	[[nodiscard]] bool Available() const noexcept { return epoch && receiver && inputGeneration; }
	friend bool operator==(const RemoteTransferStamp&, const RemoteTransferStamp&) noexcept = default;
};

struct RemoteTransferSnapshot {
	RemoteTransferPhase phase{ RemoteTransferPhase::Idle };
	std::string transferId{};
	std::vector<std::wstring> paths{};
	std::size_t completedBytes{};
	std::size_t totalBytes{};
	std::wstring errorCode{};
	std::uint64_t epoch{};
	std::uint64_t inputGeneration{};
	bool cleanupConfirmed{};
};

//! UI-facing transfer gate for one bound terminal. No transport calls from
//! the UI. A published batch waits for fresh, explicit confirmation. Input
//! acceptance is not acknowledgement that an application opened a file.
class RemoteTransfer final {
public:
	RemoteTransfer();
	~RemoteTransfer();
	RemoteTransfer(const RemoteTransfer&) = delete;
	RemoteTransfer& operator=(const RemoteTransfer&) = delete;

	[[nodiscard]] RemoteTransferStamp Capture() const noexcept;
	[[nodiscard]] RemoteTransferSnapshot Snapshot() const;
	[[nodiscard]] bool Begin(RemoteTransferStamp stamp, RemoteTransferRequest request);
	[[nodiscard]] bool ConfirmPaste(RemoteTransferStamp stamp, std::string_view transferId);
	[[nodiscard]] bool Cancel(std::string_view transferId);
	//! Fence undispatched keys, IME state and pane switches at the UI owner.
	void FenceInput() noexcept;

private:
	friend class RemoteTerminalBackend;
	struct Impl;
	std::unique_ptr<Impl> m_impl;
	void Bind(std::uint64_t epoch, std::uint32_t uid) noexcept;
	void Disconnect() noexcept;
	void Writing(bool active) noexcept;
	[[nodiscard]] bool Active() const noexcept;
	[[nodiscard]] bool Advance(IRemoteTransport& transport, std::stop_token stop, std::uint64_t& nextId);
};

} // namespace remote
