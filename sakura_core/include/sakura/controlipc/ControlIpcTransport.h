/*! @file
	@brief Bounded current-user named-pipe frame transport for control IPC.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/controlipc/ControlIpcProtocol.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platform::controlipc {

//! Transport-local final states. These deliberately do not encode storage/RPC outcomes.
enum class EControlIpcTransportDisconnectReason : std::uint8_t {
	None,
	Stopped,
	PeerClosed,
	ConnectFailed,
	AccessDenied,
	DeadlineExceeded,
	ProtocolError,
	CallbackFailed,
	ResourceExhausted,
	IoError,
};

class ControlIpcNamedPipeOptions final {
public:
	ControlIpcNamedPipeOptions() : ControlIpcNamedPipeOptions(std::wstring{}) {}
	explicit ControlIpcNamedPipeOptions(std::wstring pipeName)
		: ControlIpcNamedPipeOptions(std::move(pipeName), 4) {}
	ControlIpcNamedPipeOptions(std::wstring pipeName, std::size_t maximumSessions,
		std::size_t maximumQueuedBytes = kControlIpcMaximumFrameBytes, std::size_t readBufferBytes = 16 * 1024,
		std::chrono::milliseconds ioTimeout = std::chrono::seconds(5))
		: m_pipeName(std::move(pipeName)), m_maximumSessions(maximumSessions),
		  m_maximumQueuedBytes(maximumQueuedBytes), m_readBufferBytes(readBufferBytes), m_ioTimeout(ioTimeout) {}

	[[nodiscard]] const std::wstring& PipeName() const noexcept { return m_pipeName; }
	[[nodiscard]] std::size_t MaximumSessions() const noexcept { return m_maximumSessions; }
	[[nodiscard]] std::size_t MaximumQueuedBytes() const noexcept { return m_maximumQueuedBytes; }
	[[nodiscard]] std::size_t ReadBufferBytes() const noexcept { return m_readBufferBytes; }
	[[nodiscard]] std::chrono::milliseconds IoTimeout() const noexcept { return m_ioTimeout; }

	//! Host preflight and transport admission apply the same bounds. The final pipe name
	//! is bound only after the control endpoint has been published.
	[[nodiscard]] std::wstring_view LimitError() const noexcept;
	[[nodiscard]] ControlIpcNamedPipeOptions ForEndpoint(std::wstring pipeName) const
	{
		return { std::move(pipeName), m_maximumSessions, m_maximumQueuedBytes, m_readBufferBytes, m_ioTimeout };
	}

private:
	std::wstring m_pipeName;
	std::size_t m_maximumSessions;
	std::size_t m_maximumQueuedBytes;
	std::size_t m_readBufferBytes;
	std::chrono::milliseconds m_ioTimeout;
};

class ControlIpcTransportResult final {
public:
	ControlIpcTransportResult() : ControlIpcTransportResult(false) {}
	explicit ControlIpcTransportResult(bool success)
		: ControlIpcTransportResult(success, EControlIpcTransportDisconnectReason::None) {}
	ControlIpcTransportResult(bool success,
		EControlIpcTransportDisconnectReason reason,
		std::uint32_t errorCode = 0, std::wstring diagnostic = {})
		: m_success(success), m_reason(reason), m_errorCode(errorCode), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] bool Succeeded() const noexcept { return m_success; }
	[[nodiscard]] EControlIpcTransportDisconnectReason Reason() const noexcept { return m_reason; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return m_errorCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] std::wstring TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

private:
	bool m_success;
	EControlIpcTransportDisconnectReason m_reason;
	std::uint32_t m_errorCode;
	std::wstring m_diagnostic;
};

//! Identity captured by the transport. A zero component cannot authenticate a peer.
class ControlIpcSessionContext final {
public:
	constexpr ControlIpcSessionContext() noexcept : ControlIpcSessionContext(0) {}
	explicit constexpr ControlIpcSessionContext(std::uint64_t sessionId) noexcept
		: ControlIpcSessionContext(sessionId, 0) {}
	constexpr ControlIpcSessionContext(std::uint64_t sessionId, std::uint32_t clientProcessId) noexcept
		: m_sessionId(sessionId), m_clientProcessId(clientProcessId) {}

	[[nodiscard]] constexpr std::uint64_t SessionId() const noexcept { return m_sessionId; }
	[[nodiscard]] constexpr std::uint32_t ClientProcessId() const noexcept { return m_clientProcessId; }
	[[nodiscard]] constexpr bool IsObserved() const noexcept { return m_sessionId != 0 && m_clientProcessId != 0; }
	friend constexpr bool operator==(const ControlIpcSessionContext&, const ControlIpcSessionContext&) = default;

private:
	std::uint64_t m_sessionId;
	std::uint32_t m_clientProcessId;
};

enum class EControlIpcSessionDecision : std::uint8_t {
	KeepOpen,
	Close,
};

//! Responses are sent synchronously and their total encoded size is bounded by the server options.
class ControlIpcFrameDispatchResult final {
public:
	ControlIpcFrameDispatchResult() : ControlIpcFrameDispatchResult(std::vector<ControlIpcFrame>{}) {}
	explicit ControlIpcFrameDispatchResult(std::vector<ControlIpcFrame> responseFrames)
		: ControlIpcFrameDispatchResult(std::move(responseFrames), EControlIpcSessionDecision::KeepOpen) {}
	ControlIpcFrameDispatchResult(std::vector<ControlIpcFrame> responseFrames,
		EControlIpcSessionDecision decision)
		: m_responseFrames(std::move(responseFrames)), m_decision(decision) {}

	[[nodiscard]] const std::vector<ControlIpcFrame>& ResponseFrames() const noexcept { return m_responseFrames; }
	[[nodiscard]] EControlIpcSessionDecision Decision() const noexcept { return m_decision; }

	[[nodiscard]] std::vector<ControlIpcFrame> TakeResponseFrames() && noexcept { return std::move(m_responseFrames); }

	//! A single reply is the common RPC path. Transfer its payload directly into the response batch.
	[[nodiscard]] static ControlIpcFrameDispatchResult Reply(ControlIpcFrame frame, EControlIpcSessionDecision decision)
	{
		std::vector<ControlIpcFrame> frames;
		frames.push_back(std::move(frame));
		return { std::move(frames), decision };
	}

private:
	std::vector<ControlIpcFrame> m_responseFrames;
	EControlIpcSessionDecision m_decision;
};

//! A per-connection callback object. Calls are serial for this instance; separate sessions may run concurrently.
//! Its unique_ptr lifetime is the session lifecycle and ends exactly once when that session settles.
class IControlIpcSessionHandler {
public:
	virtual ~IControlIpcSessionHandler() = default;
	virtual ControlIpcFrameDispatchResult HandleFrame(
		const ControlIpcSessionContext& session, const ControlIpcFrame& frame) = 0;
};

//! The server owns this shared factory until Stop() joins all session workers.
//! CreateSession is called only after a bounded client read and current-user SID verification.
//! It may run concurrently for different connections; factory implementations must synchronize shared state.
class IControlIpcFrameHandler {
public:
	virtual ~IControlIpcFrameHandler() = default;
	virtual std::unique_ptr<IControlIpcSessionHandler> CreateSession(const ControlIpcSessionContext& session) = 0;
};

class CControlIpcNamedPipeServer final {
public:
	explicit CControlIpcNamedPipeServer(std::shared_ptr<IControlIpcFrameHandler> handler);
	~CControlIpcNamedPipeServer();
	CControlIpcNamedPipeServer(const CControlIpcNamedPipeServer&) = delete;
	CControlIpcNamedPipeServer& operator=(const CControlIpcNamedPipeServer&) = delete;

	//! Starts exactly one bounded accept loop. It fails without binding if options/name are unsafe.
	[[nodiscard]] ControlIpcTransportResult Start(const ControlIpcNamedPipeOptions& options);
	//! Safe to repeat. It cancels accept and session I/O and joins every worker before returning.
	//! A handler may request Stop(), but must not destroy this server from its own callback.
	void Stop() noexcept;
	[[nodiscard]] bool IsRunning() const noexcept;
	[[nodiscard]] std::size_t ActiveSessionCount() const noexcept;
	[[nodiscard]] std::size_t RejectedSessionCount() const noexcept;
	[[nodiscard]] std::vector<ControlIpcTransportResult> CompletedSessions() const;

private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

class CControlIpcNamedPipeClient final {
public:
	CControlIpcNamedPipeClient();
	~CControlIpcNamedPipeClient();
	CControlIpcNamedPipeClient(const CControlIpcNamedPipeClient&) = delete;
	CControlIpcNamedPipeClient& operator=(const CControlIpcNamedPipeClient&) = delete;

	//! Connects once (with a bounded wait only while the exact pipe is busy), then verifies DACL and PID.
	[[nodiscard]] ControlIpcTransportResult Connect(std::wstring pipeName,
		std::uint32_t expectedServerProcessId, std::chrono::milliseconds deadline);
	[[nodiscard]] ControlIpcTransportResult Send(const ControlIpcFrame& frame,
		std::chrono::milliseconds deadline);
	//! Returns all frames completed by one bounded read. Calls are serialized with Send/Close.
	[[nodiscard]] ControlIpcTransportResult Receive(std::vector<ControlIpcFrame>& frames,
		std::chrono::milliseconds deadline);
	//! Atomic request/terminal-response exchange. P0 intentionally rejects unsolicited or different-request frames.
	[[nodiscard]] ControlIpcTransportResult Exchange(const ControlIpcFrame& request,
		std::vector<ControlIpcFrame>& responses, std::chrono::milliseconds deadline);
	void Close() noexcept;
	[[nodiscard]] bool IsConnected() const noexcept;

private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace platform::controlipc
