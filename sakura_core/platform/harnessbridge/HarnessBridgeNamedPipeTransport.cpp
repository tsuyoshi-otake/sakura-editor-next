/*! @file */
#include <sakura/harnessbridge/HarnessBridgeTransport.h>

#include <sakura/harnessbridge/HarnessBridgeSecurity.h>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <thread>
#include <utility>

namespace platform::harnessbridge {
namespace {

HarnessBridgeTransportResult Failure(const EHarnessBridgeDisconnectReason reason, const DWORD error = 0) noexcept
{
	return { false, reason, error };
}

bool DeadlineReached(const std::chrono::steady_clock::time_point deadline) noexcept
{
	return deadline != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= deadline;
}

//! One outstanding operation. A stop signal remains observable even if it
//! arrives between the worker's last state check and the I/O submission.
//! The operation and its buffers outlive cancellation and kernel completion.
class PipeOperation final {
	OVERLAPPED operation{};

public:
	PipeOperation() { operation.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr); }
	PipeOperation(const PipeOperation&) = delete;
	PipeOperation& operator=(const PipeOperation&) = delete;
	~PipeOperation() { if (operation.hEvent) ::CloseHandle(operation.hEvent); }

	template<class Submit>
	DWORD Run(HANDLE pipe, HANDLE stopEvent, std::chrono::steady_clock::time_point deadline,
		DWORD& transferred, Submit submit)
	{
		if (!operation.hEvent) return ERROR_NOT_ENOUGH_MEMORY;
		if (::WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) return ERROR_OPERATION_ABORTED;
		if (!submit(&operation)) {
			const DWORD error = ::GetLastError();
			if (error != ERROR_IO_PENDING) return error;

			DWORD timeout = INFINITE;
			if (deadline != std::chrono::steady_clock::time_point{}) {
				const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
					deadline - std::chrono::steady_clock::now()).count();
				timeout = static_cast<DWORD>(std::clamp<std::int64_t>(remaining, 0, INFINITE - 1));
			}
			const HANDLE events[]{ stopEvent, operation.hEvent };
			const DWORD wait = ::WaitForMultipleObjects(2, events, FALSE, timeout);
			if (wait != WAIT_OBJECT_0 + 1) {
				const DWORD reason = wait == WAIT_TIMEOUT ? ERROR_SEM_TIMEOUT
					: wait == WAIT_OBJECT_0 ? ERROR_OPERATION_ABORTED : ::GetLastError();
				// Completion may race cancellation. Drain this operation only.
				(void)::CancelIoEx(pipe, &operation);
				(void)::GetOverlappedResult(pipe, &operation, &transferred, TRUE);
				return reason;
			}
		}
		return ::GetOverlappedResult(pipe, &operation, &transferred, FALSE) ? ERROR_SUCCESS : ::GetLastError();
	}
};

HarnessBridgeTransportResult TransferFailure(DWORD error) noexcept
{
	switch (error) {
	case ERROR_OPERATION_ABORTED: return Failure(EHarnessBridgeDisconnectReason::Stopped, error);
	case ERROR_SEM_TIMEOUT: return Failure(EHarnessBridgeDisconnectReason::DeadlineExceeded, error);
	case ERROR_BROKEN_PIPE: return Failure(EHarnessBridgeDisconnectReason::PeerClosed, error);
	default: return Failure(EHarnessBridgeDisconnectReason::IoError, error);
	}
}

HarnessBridgeTransportResult ReadExact(HANDLE pipe, HANDLE stopEvent, std::vector<std::uint8_t>& destination,
	const std::size_t offset, const std::size_t count, const std::chrono::steady_clock::time_point deadline)
{
	std::size_t readTotal = 0;
	while (readTotal < count) {
		if (DeadlineReached(deadline)) return Failure(EHarnessBridgeDisconnectReason::DeadlineExceeded, ERROR_SEM_TIMEOUT);
		DWORD read = 0;
		const auto requested = static_cast<DWORD>((std::min)(count - readTotal, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
		const auto error = PipeOperation{}.Run(pipe, stopEvent, deadline, read, [&](OVERLAPPED* operation) {
			return ::ReadFile(pipe, destination.data() + offset + readTotal, requested, nullptr, operation);
		});
		if (error != ERROR_SUCCESS) return TransferFailure(error);
		if (read == 0) return Failure(EHarnessBridgeDisconnectReason::PeerClosed, ERROR_BROKEN_PIPE);
		readTotal += read;
	}
	return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
}

HarnessBridgeTransportResult ReadFrame(HANDLE pipe, HANDLE stopEvent, const std::size_t maximumFrameBytes,
	HarnessBridgeFrame& frame, const std::chrono::steady_clock::time_point deadline)
{
	std::vector<std::uint8_t> prefix(4);
	const auto header = ReadExact(pipe, stopEvent, prefix, 0, prefix.size(), deadline);
	if (!header.success) return header;
	const std::uint32_t frameBytes = static_cast<std::uint32_t>(prefix[0])
		| (static_cast<std::uint32_t>(prefix[1]) << 8)
		| (static_cast<std::uint32_t>(prefix[2]) << 16)
		| (static_cast<std::uint32_t>(prefix[3]) << 24);
	if (frameBytes < kHarnessBridgeHeaderBytes || frameBytes > maximumFrameBytes) return Failure(EHarnessBridgeDisconnectReason::ProtocolError, ERROR_BAD_LENGTH);
	std::vector<std::uint8_t> encoded(4 + frameBytes);
	std::copy(prefix.begin(), prefix.end(), encoded.begin());
	const auto result = ReadExact(pipe, stopEvent, encoded, 4, frameBytes, deadline);
	if (!result.success) return result;
	CHarnessBridgeFrameDecoder decoder(maximumFrameBytes);
	if (!decoder.Feed(encoded).TakeSingle(frame))
		return Failure(EHarnessBridgeDisconnectReason::ProtocolError, ERROR_INVALID_DATA);
	return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
}

HarnessBridgeTransportResult WriteFrame(HANDLE pipe, HANDLE stopEvent, const HarnessBridgeFrame& frame,
	const std::chrono::steady_clock::time_point deadline)
{
	const auto encoded = EncodeHarnessBridgeFrame(frame);
	if (encoded.outcome != EHarnessBridgeEncodeOutcome::Encoded) return Failure(EHarnessBridgeDisconnectReason::ProtocolError, ERROR_INVALID_DATA);
	std::size_t offset = 0;
	while (offset < encoded.bytes.size()) {
		if (DeadlineReached(deadline)) return Failure(EHarnessBridgeDisconnectReason::DeadlineExceeded, ERROR_SEM_TIMEOUT);
		DWORD written = 0;
		const DWORD count = static_cast<DWORD>((std::min)(encoded.bytes.size() - offset, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
		const auto error = PipeOperation{}.Run(pipe, stopEvent, deadline, written, [&](OVERLAPPED* operation) {
			return ::WriteFile(pipe, encoded.bytes.data() + offset, count, nullptr, operation);
		});
		if (error != ERROR_SUCCESS) return TransferFailure(error);
		if (written == 0) return Failure(EHarnessBridgeDisconnectReason::PeerClosed, ERROR_BROKEN_PIPE);
		offset += written;
	}
	return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
}

} // namespace

class CHarnessBridgeNamedPipeServer::Impl final {
public:
	explicit Impl(std::shared_ptr<IHarnessBridgeSessionFactory> factory)
		: factory(std::move(factory)) {}
	~Impl() { Stop(); }

private:
	friend class CHarnessBridgeNamedPipeServer;
	struct CloseHandle final {
		void operator()(HANDLE value) const noexcept
		{
			if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value);
		}
	};
	using OwnedHandle = std::unique_ptr<void, CloseHandle>;

	// Own the pipe until the worker has exited. Only the accept loop can
	// publish sessions, and only a non-session caller can join the loop.
	class Session final {
		friend class Impl;
		OwnedHandle pipe;
		std::atomic<bool> finished{ false };
		std::optional<std::jthread> worker;
	public:
		[[nodiscard]] bool Finished() const noexcept { return finished.load(std::memory_order_acquire); }
	};

	std::shared_ptr<IHarnessBridgeSessionFactory> factory;
	// Immutable from server start until the accept loop and all sessions join.
	std::optional<HarnessBridgeTransportOptions> options;
	OwnedHandle stopEvent;
	std::mutex lifecycleMutex;
	std::mutex mutex;
	std::vector<std::unique_ptr<Session>> sessions;
	std::atomic<std::uint64_t> nextSession{ 1 };
	std::atomic<bool> stopping{ false };
	std::atomic<bool> running{ false };
	std::optional<std::jthread> acceptThread;
	inline static thread_local const Impl* callingSession = nullptr;

	void RequestCancellation() noexcept
	{
		running.store(false, std::memory_order_release);
		stopping.store(true, std::memory_order_release);
		if (stopEvent) ::SetEvent(stopEvent.get());
	}

	void Stop() noexcept
	{
		// A session may request cancellation while an external Stop is
		// waiting for it. Never acquire the lifecycle lock or join from it.
		if (callingSession == this) {
			RequestCancellation();
			return;
		}
		std::lock_guard lifecycle(lifecycleMutex);
		if (!stopEvent && !acceptThread) return;
		RequestCancellation();
		acceptThread.reset();
		std::vector<std::unique_ptr<Session>> owned;
		{
			std::lock_guard lock(mutex);
			owned.swap(sessions);
		}
		for (const auto& session : owned) session->worker.reset();
		owned.clear();
		stopEvent.reset();
		options.reset();
	}

	HANDLE CreatePipe(const bool firstInstance) const
	{
		HarnessBridgeSecurityAttributes security;
		std::wstring ignored;
		if (!security.Initialize(ignored)) return INVALID_HANDLE_VALUE;
		return ::CreateNamedPipeW(options->pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (firstInstance ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
			static_cast<DWORD>(options->maximumSessions),
			static_cast<DWORD>((std::min)(options->maximumQueuedBytes, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)()))),
			static_cast<DWORD>((std::min)(options->maximumQueuedBytes, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)()))),
			0, security.Attributes());
	}

	void RunSession(Session& session, const HarnessBridgeSessionContext context,
		HarnessBridgeFrame first) noexcept
	{
		callingSession = this;
		// Release handler and buffers before publishing completion. A failed
		// connection must wake its peer even when there is no subsequent accept
		// to reap the worker. The registry still owns the handle and the join.
		const auto result = foundation::CallbackBoundary::Invoke([&] {
			return Serve(session, context, std::move(first));
		}, []() noexcept { return Failure(EHarnessBridgeDisconnectReason::CallbackFailed); });
		if (!result.success) ::DisconnectNamedPipe(session.pipe.get());
		callingSession = nullptr;
		session.finished.store(true, std::memory_order_release);
	}

	HarnessBridgeTransportResult Serve(Session& session, const HarnessBridgeSessionContext& context,
		HarnessBridgeFrame first)
	{
		auto handler = factory->CreateSession(context, first);
		if (!handler) return Failure(EHarnessBridgeDisconnectReason::CallbackFailed);
		HarnessBridgeFrame current = std::move(first);
		while (!stopping.load(std::memory_order_acquire)) {
			std::vector<HarnessBridgeFrame> responses;
			const auto handled = handler->HandleFrame(context, current, responses);
			if (!handled.success) return handled;
			if (responses.size() > 64) return Failure(EHarnessBridgeDisconnectReason::ResourceExhausted);
			std::size_t total = 0;
			bool terminalSeen = false;
			for (const auto& response : responses) {
				if (response.Header().RequestId() != current.Header().RequestId()
					|| (response.Header().Flags() & EHarnessBridgeFrameFlags::Request) != EHarnessBridgeFrameFlags::None
					|| (terminalSeen && (response.Header().Flags() & EHarnessBridgeFrameFlags::Terminal) != EHarnessBridgeFrameFlags::None)) {
					return Failure(EHarnessBridgeDisconnectReason::ProtocolError);
				}
				if ((response.Header().Flags() & EHarnessBridgeFrameFlags::Terminal) != EHarnessBridgeFrameFlags::None) terminalSeen = true;
				const auto encoded = EncodeHarnessBridgeFrame(response);
				if (encoded.outcome != EHarnessBridgeEncodeOutcome::Encoded || encoded.bytes.size() > options->maximumQueuedBytes - total) {
					return Failure(EHarnessBridgeDisconnectReason::ResourceExhausted);
				}
				total += encoded.bytes.size();
				const auto written = WriteFrame(session.pipe.get(), stopEvent.get(), response,
					std::chrono::steady_clock::now() + options->ioTimeout);
				if (!written.success) return written;
			}
			const auto read = ReadFrame(session.pipe.get(), stopEvent.get(), options->maximumQueuedBytes, current,
				std::chrono::steady_clock::now() + options->ioTimeout);
			if (!read.success) return read;
		}
		return { true, EHarnessBridgeDisconnectReason::Stopped, ERROR_SUCCESS };
	}

	void ReapFinished()
	{
		std::vector<std::unique_ptr<Session>> finished;
		{
			std::lock_guard lock(mutex);
			const auto first = std::partition(sessions.begin(), sessions.end(), [](const auto& session) {
				return !session->Finished();
			});
			finished.assign(std::make_move_iterator(first), std::make_move_iterator(sessions.end()));
			sessions.erase(first, sessions.end());
		}
		for (const auto& session : finished) session->worker.reset();
	}

	void AcceptLoop(OwnedHandle initialPipe) noexcept
	try {
		while (!stopping.load(std::memory_order_acquire)) {
			ReapFinished();
			auto pipe = std::move(initialPipe);
			if (!pipe) pipe.reset(CreatePipe(false));
			if (pipe.get() == INVALID_HANDLE_VALUE) break;
			DWORD ignored = 0;
			const auto error = PipeOperation{}.Run(pipe.get(), stopEvent.get(), {}, ignored, [&](OVERLAPPED* operation) {
				return ::ConnectNamedPipe(pipe.get(), operation);
			});
			if (error != ERROR_SUCCESS && error != ERROR_PIPE_CONNECTED) {
				if (error == ERROR_NO_DATA && !stopping.load()) continue;
				break;
			}
			if (stopping.load()) { ::DisconnectNamedPipe(pipe.get()); break; }
			std::uint32_t clientPid = 0;
			if (!::GetNamedPipeClientProcessId(pipe.get(), reinterpret_cast<PULONG>(&clientPid)) || clientPid == 0) {
				::DisconnectNamedPipe(pipe.get());
				continue;
			}
			HarnessBridgeFrame first;
			std::wstring securityDiagnostic;
			if (!ReadFrame(pipe.get(), stopEvent.get(), options->maximumQueuedBytes, first, std::chrono::steady_clock::now() + options->ioTimeout).success
				|| !VerifyHarnessNamedPipeClientCurrentUser(pipe.get(), securityDiagnostic)) {
				::DisconnectNamedPipe(pipe.get());
				continue;
			}
			std::lock_guard lock(mutex);
			if (stopping.load() || sessions.size() >= options->maximumSessions) {
				::DisconnectNamedPipe(pipe.get());
				continue;
			}
			const HarnessBridgeSessionContext context{ nextSession.fetch_add(1), clientPid };
			// Finish every potentially allocating registry operation before
			// launching a worker. On launch failure the idle slot owns the pipe.
			sessions.push_back(std::make_unique<Session>());
			auto& session = *sessions.back();
			session.pipe = std::move(pipe);
			try {
				session.worker.emplace(&Impl::RunSession, this, std::ref(session), context, std::move(first));
			} catch (const std::exception&) {
				::DisconnectNamedPipe(session.pipe.get());
				sessions.pop_back();
			}
		}
		running.store(false, std::memory_order_release);
	} catch (const std::exception&) {
		// A failed accept cannot admit more work. Stop still owns joining
		// the loop and draining any sessions already published.
		RequestCancellation();
	}
};

CHarnessBridgeNamedPipeServer::CHarnessBridgeNamedPipeServer(std::shared_ptr<IHarnessBridgeSessionFactory> factory)
	: m_impl(std::make_unique<Impl>(std::move(factory))) {}
CHarnessBridgeNamedPipeServer::~CHarnessBridgeNamedPipeServer() = default;

HarnessBridgeTransportResult CHarnessBridgeNamedPipeServer::Start(const HarnessBridgeTransportOptions& options)
{
	if (!m_impl->factory || !IsSafeHarnessPipeName(options.pipeName) || options.maximumSessions == 0 || options.maximumSessions > 63
		|| options.maximumQueuedBytes < kHarnessBridgeHeaderBytes || options.maximumQueuedBytes > kHarnessBridgeMaximumFrameBytes
		|| options.readBufferBytes == 0 || options.ioTimeout.count() <= 0) return Failure(EHarnessBridgeDisconnectReason::IoError, ERROR_INVALID_PARAMETER);
	std::lock_guard lifecycle(m_impl->lifecycleMutex);
	if (m_impl->acceptThread) return Failure(EHarnessBridgeDisconnectReason::ResourceExhausted, ERROR_ALREADY_INITIALIZED);
	const auto started = foundation::CallbackBoundary::Invoke([&]() -> HarnessBridgeTransportResult {
		m_impl->options.emplace(options);
		m_impl->stopEvent.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
		if (!m_impl->stopEvent) return Failure(EHarnessBridgeDisconnectReason::IoError, ::GetLastError());
		Impl::OwnedHandle initialPipe(m_impl->CreatePipe(true));
		if (initialPipe.get() == INVALID_HANDLE_VALUE) {
			return Failure(EHarnessBridgeDisconnectReason::IoError, ::GetLastError());
		}
		m_impl->stopping.store(false, std::memory_order_release);
		m_impl->running.store(true, std::memory_order_release);
		m_impl->acceptThread.emplace(&Impl::AcceptLoop, m_impl.get(), std::move(initialPipe));
		return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
	}, []() noexcept { return Failure(EHarnessBridgeDisconnectReason::IoError, ERROR_NOT_ENOUGH_MEMORY); });
	if (!started.success) {
		m_impl->RequestCancellation();
		m_impl->stopEvent.reset();
		m_impl->options.reset();
	}
	return started;
}

void CHarnessBridgeNamedPipeServer::Stop() noexcept { m_impl->Stop(); }
bool CHarnessBridgeNamedPipeServer::OnSessionThread() const noexcept
{
	return Impl::callingSession == m_impl.get();
}
bool CHarnessBridgeNamedPipeServer::IsRunning() const noexcept { return m_impl->running.load(std::memory_order_acquire); }
std::size_t CHarnessBridgeNamedPipeServer::ActiveSessionCount() const noexcept
{
	std::lock_guard lock(m_impl->mutex);
	// Finished() samples an atomic flag. Preserve the order of those
	// observations while the lock keeps the session owners alive.
	return std::accumulate(m_impl->sessions.cbegin(), m_impl->sessions.cend(), std::size_t{},
		[](std::size_t count, const auto& session) noexcept {
			return session->Finished() ? count : count + 1;
		});
}

class CHarnessBridgeNamedPipeClient::Impl final {
	friend class CHarnessBridgeNamedPipeClient;
	HANDLE pipe = INVALID_HANDLE_VALUE;
	HANDLE stopEvent = nullptr;
	std::mutex mutex;
	void Close() noexcept
	{
		if (stopEvent) ::SetEvent(stopEvent);
		if (pipe != INVALID_HANDLE_VALUE) ::CloseHandle(pipe);
		if (stopEvent) ::CloseHandle(stopEvent);
		pipe = INVALID_HANDLE_VALUE;
		stopEvent = nullptr;
	}
};

CHarnessBridgeNamedPipeClient::CHarnessBridgeNamedPipeClient() : m_impl(std::make_unique<Impl>()) {}
CHarnessBridgeNamedPipeClient::~CHarnessBridgeNamedPipeClient() { Close(); }

HarnessBridgeTransportResult CHarnessBridgeNamedPipeClient::Connect(std::wstring pipeName,
	const std::uint32_t expectedServerProcessId, const std::chrono::milliseconds deadline)
{
	std::lock_guard lock(m_impl->mutex);
	if (!IsSafeHarnessPipeName(pipeName) || expectedServerProcessId == 0 || deadline.count() <= 0) return Failure(EHarnessBridgeDisconnectReason::ConnectFailed, ERROR_INVALID_PARAMETER);
	m_impl->Close();
	m_impl->stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!m_impl->stopEvent) return Failure(EHarnessBridgeDisconnectReason::IoError, ::GetLastError());
	const auto end = std::chrono::steady_clock::now() + deadline;
	while (!DeadlineReached(end)) {
		m_impl->pipe = ::CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		if (m_impl->pipe != INVALID_HANDLE_VALUE) break;
		const auto error = ::GetLastError();
		if (error != ERROR_PIPE_BUSY) { m_impl->Close(); return Failure(error == ERROR_ACCESS_DENIED ? EHarnessBridgeDisconnectReason::AccessDenied : EHarnessBridgeDisconnectReason::ConnectFailed, error); }
		::WaitNamedPipeW(pipeName.c_str(), 10);
	}
	if (m_impl->pipe == INVALID_HANDLE_VALUE) { m_impl->Close(); return Failure(EHarnessBridgeDisconnectReason::DeadlineExceeded, ERROR_SEM_TIMEOUT); }
	std::wstring diagnostic;
	if (!VerifyHarnessCurrentUserOnlyDacl(m_impl->pipe, diagnostic)) { m_impl->Close(); return Failure(EHarnessBridgeDisconnectReason::AccessDenied, ERROR_ACCESS_DENIED); }
	DWORD actualServer = 0;
	if (!::GetNamedPipeServerProcessId(m_impl->pipe, reinterpret_cast<PULONG>(&actualServer)) || actualServer != expectedServerProcessId) { m_impl->Close(); return Failure(EHarnessBridgeDisconnectReason::AccessDenied, ERROR_ACCESS_DENIED); }
	DWORD mode = PIPE_READMODE_BYTE;
	if (!::SetNamedPipeHandleState(m_impl->pipe, &mode, nullptr, nullptr)) { m_impl->Close(); return Failure(EHarnessBridgeDisconnectReason::IoError, ::GetLastError()); }
	return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
}

HarnessBridgeTransportResult CHarnessBridgeNamedPipeClient::Exchange(const HarnessBridgeFrame& request,
	std::vector<HarnessBridgeFrame>& responses, const std::chrono::milliseconds deadline)
{
	std::lock_guard lock(m_impl->mutex);
	responses.clear();
	if (m_impl->pipe == INVALID_HANDLE_VALUE) return Failure(EHarnessBridgeDisconnectReason::ConnectFailed, ERROR_INVALID_HANDLE);
	const auto end = std::chrono::steady_clock::now() + deadline;
	const auto write = WriteFrame(m_impl->pipe, m_impl->stopEvent, request, end);
	if (!write.success) { m_impl->Close(); return write; }
	while (!DeadlineReached(end)) {
		HarnessBridgeFrame response;
		const auto result = ReadFrame(m_impl->pipe, m_impl->stopEvent, kHarnessBridgeMaximumFrameBytes, response, end);
		if (!result.success) { m_impl->Close(); return result; }
		if (response.Header().RequestId() != request.Header().RequestId() || (response.Header().Flags() & EHarnessBridgeFrameFlags::Request) != EHarnessBridgeFrameFlags::None) {
			m_impl->Close(); return Failure(EHarnessBridgeDisconnectReason::ProtocolError, ERROR_INVALID_DATA);
		}
		responses.push_back(std::move(response));
		const auto& last = responses.back();
		// Challenge and Ready are complete handshake turns even though they are
		// not terminal operation frames. Waiting for Terminal here would prevent
		// the client from sending Authenticate and deadlock the handshake.
		if ((last.Header().Flags() & EHarnessBridgeFrameFlags::Terminal) != EHarnessBridgeFrameFlags::None
			|| last.Header().Kind() == EHarnessBridgeFrameKind::Challenge
			|| last.Header().Kind() == EHarnessBridgeFrameKind::Ready) {
			return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
		}
	}
	m_impl->Close();
	return Failure(EHarnessBridgeDisconnectReason::DeadlineExceeded, ERROR_SEM_TIMEOUT);
}

void CHarnessBridgeNamedPipeClient::Close() noexcept
{
	if (!m_impl) return;
	std::lock_guard lock(m_impl->mutex);
	m_impl->Close();
}

bool CHarnessBridgeNamedPipeClient::IsConnected() const noexcept
{
	std::lock_guard lock(m_impl->mutex);
	return m_impl->pipe != INVALID_HANDLE_VALUE;
}

} // namespace platform::harnessbridge
