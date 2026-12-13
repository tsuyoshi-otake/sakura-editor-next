/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/ports/PortTunnel.h"

#include "cxx/ResourceHolder.hpp"
#include "platform/process/BoundedProcessRunner.h"
#include "remote/session/RemoteProcess.h"
#include <winsock.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <map>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

namespace workbench::ports {

bool PortConnection::IsValid() const
{
	if (!epoch || !identity || identity->options.target != target) return false;
	if (transport != Transport::Wsl && transport != Transport::Ssh) return false;
	const auto kind = transport == Transport::Wsl ? remote::RemoteKind::Wsl : remote::RemoteKind::Ssh;
	return identity->options.kind == kind && remote::IsValidRemoteProjectIdentity(*identity);
}

namespace {

using Handle = cxx::ResourceHolder<&::CloseHandle>;
constexpr std::size_t kStreams = 16;
constexpr std::size_t kBlock = 16384;
constexpr std::size_t kQueue = 1024 * 1024;
constexpr std::size_t kHeader = 7;
constexpr std::string_view kReady = "PORTS1\n";

// Import the session agent definitions, without entering its RPC loop. This
// very process must pin the workspace and prove its identity before receiving
// even the destination port. An earlier, separate client cannot prove this.
constexpr std::string_view kBinding = R"PY(
__name__ = '__main__'
account = host_info()
root = sys.stdin.buffer.readline(4098)
if not root.endswith(b'\n'):
    raise EOFError
workspace = Workspace(root[:-1].decode('utf-8'))
description = workspace.describe()
binding = {key: account[key] for key in ('user', 'uid', 'machineId')}
binding.update({key: description[key] for key in ('device', 'inode')})
sys.stdout.buffer.write(json.dumps(binding).encode('ascii') + b'\n')
sys.stdout.buffer.flush()
)PY";

// One isolated interpreter per mapping, no remote install or temporary file.
// The frame header is a tag, a monotonically increasing uint32 stream ID and
// a uint16 payload size in network order. O=open D=data H=half-close X=reset.
constexpr std::string_view kRelay = R"PY(import os, socket, struct, sys, threading
address = ('127.0.0.1', int(sys.stdin.buffer.readline(7)))
streams = {}
lock = threading.Lock()
def exact(n):
    data = bytearray()
    while len(data) < n:
        part = os.read(0, n - len(data))
        if not part:
            raise EOFError
        data.extend(part)
    return data
def send(tag, channel, chunk=b''):
    frame = struct.pack('!cIH', tag, channel, len(chunk)) + chunk
    with lock:
        while frame:
            n = os.write(1, frame)
            if n <= 0:
                os._exit(1)
            frame = frame[n:]
def close(channel):
    stream = streams.pop(channel, None)
    if stream is not None:
        try:
            stream.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        stream.close()
def read(channel, stream):
    try:
        while True:
            try:
                chunk = stream.recv(16384)
            except socket.timeout:
                continue
            if not chunk:
                send(b'H', channel)
                return
            send(b'D', channel, chunk)
    except OSError:
        send(b'X', channel)
try:
    with socket.create_connection(address, 5):
        pass
    sys.stdout.buffer.write(b'PORTS1\n')
    sys.stdout.buffer.flush()
    last = 0
    while True:
        tag, channel, size = struct.unpack('!cIH', exact(7))
        if size > 16384 or (tag != b'D' and size):
            break
        payload = exact(size)
        try:
            if tag == b'O':
                if channel <= last or len(streams) >= 16:
                    break
                last = channel
                stream = socket.create_connection(address, 5)
                streams[channel] = stream
                threading.Thread(target=read, args=(channel, stream), daemon=True).start()
            elif tag == b'X':
                close(channel)
            elif channel in streams:
                if tag == b'H':
                    streams[channel].shutdown(socket.SHUT_WR)
                elif tag == b'D':
                    streams[channel].sendall(payload)
                else:
                    break
        except OSError:
            close(channel)
            send(b'X', channel)
except EOFError:
    pass
finally:
    for channel in list(streams):
        close(channel)
)PY";

class HandleList final {
public:
	~HandleList() { if (m_list) ::DeleteProcThreadAttributeList(m_list); }
	PPROC_THREAD_ATTRIBUTE_LIST Create(std::array<HANDLE, 3>& handles)
	{
		SIZE_T size = 0;
		(void)::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
		if (!size) return nullptr;
		m_storage.resize(size);
		auto list = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(m_storage.data());
		if (!::InitializeProcThreadAttributeList(list, 1, 0, &size)) return nullptr;
		m_list = list;
		return ::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
			sizeof(HANDLE) * handles.size(), nullptr, nullptr) ? list : nullptr;
	}

private:
	std::vector<unsigned char> m_storage;
	PPROC_THREAD_ATTRIBUTE_LIST m_list = nullptr;
};

// Anonymous stdout supports PeekNamedPipe. The stdin end uses an overlapped
// writer so a stalled remote cannot block cancellation or stdout draining.
class Relay final {
public:
	~Relay()
	{
		if (m_job) (void)::TerminateJobObject(m_job.get(), 1);
		if (m_pending) {
			(void)::CancelIoEx(m_input.get(), &m_write);
			DWORD ignored{};
			(void)::GetOverlappedResult(m_input.get(), &m_write, &ignored, TRUE);
		}
		if (m_process) (void)::WaitForSingleObject(m_process.get(), 1500);
	}

	bool Start(const detail::RelayLaunch& launch, std::uint16_t remotePort)
	{
		wchar_t system[MAX_PATH]{};
		const auto length = ::GetSystemDirectoryW(system, MAX_PATH);
		if (!length || length >= MAX_PATH) return false;
		using platform::process::QuoteWindowsArgument;
		auto command = QuoteWindowsArgument(launch.executable);
		for (const auto& argument : launch.arguments) command += L" " + QuoteWindowsArgument(argument);
		if (launch.identity) {
			const auto agent = remote::RemoteAgentSource();
			if (agent.empty()) return false;
			std::string source = "__name__ = 'sakura_remote'\n" + agent;
			source.append(kBinding);
			source.append(kRelay);
			if (source.size() > remote::kRemoteFrameBytes) return false;
			const auto& root = launch.identity->options.workspace;
			std::array<char, 4096> path{};
			const int bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, root.data(),
				static_cast<int>(root.size()), path.data(), static_cast<int>(path.size()), nullptr, nullptr);
			if (bytes <= 0) return false;
			m_queue = std::to_string(source.size()) + "\n" + source;
			m_queue.append(path.data(), static_cast<std::size_t>(bytes));
			m_queue.push_back('\n');
		} else {
			// Windows-only loopback test interpreter, never a WSL or SSH command.
			const auto script = L"import sys;exec(sys.stdin.buffer.read(" + std::to_wstring(kRelay.size()) + L"))";
			command += L" -I -S -u -c " + QuoteWindowsArgument(script);
			m_queue.assign(kRelay);
			m_queue += std::to_string(remotePort) + "\n";
		}

		SECURITY_ATTRIBUTES inherit{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
		Handle input(nullptr), output(nullptr), error(nullptr);
		if (!PrepareInput(inherit, input)) return false;
		HANDLE reader = nullptr, writer = nullptr;
		if (!::CreatePipe(&reader, &writer, &inherit, 65536)) return false;
		m_output.reset(reader);
		output.reset(writer);
		if (!::SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) return false;
		auto nullDevice = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			&inherit, OPEN_EXISTING, 0, nullptr);
		if (nullDevice == INVALID_HANDLE_VALUE) return false;
		error.reset(nullDevice);
		m_job.reset(::CreateJobObjectW(nullptr, nullptr));
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!m_job || !::SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation,
			&limits, sizeof(limits))) return false;

		std::array<HANDLE, 3> handles{ input.get(), output.get(), error.get() };
		HandleList list;
		STARTUPINFOEXW info{};
		info.StartupInfo.cb = sizeof(info);
		info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		info.StartupInfo.hStdInput = input.get();
		info.StartupInfo.hStdOutput = output.get();
		info.StartupInfo.hStdError = error.get();
		info.lpAttributeList = list.Create(handles);
		if (!info.lpAttributeList) return false;
		PROCESS_INFORMATION process{};
		auto environment = remote::RemoteClientEnvironment(system);
		if (environment.empty()) return false;
		if (!::CreateProcessW(launch.executable.c_str(), command.data(), nullptr, nullptr, TRUE,
			EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
			environment.data(), system, &info.StartupInfo, &process)) return false;
		m_process.reset(process.hProcess);
		Handle thread(process.hThread);
		if (!::AssignProcessToJobObject(m_job.get(), m_process.get())) {
			(void)::TerminateProcess(m_process.get(), 1);
			return false;
		}
		if (::ResumeThread(thread.get()) == DWORD(-1)) return false;
		return true;
	}

	// A single bounded response. The worker still owns the pre-listen socket.
	bool Authorize(const remote::RemoteProjectIdentity& expected, std::uint16_t remotePort)
	{
		if (m_received.empty() || m_received.find('\n') != m_received.size() - 1) return false;
		const auto parsed = platform::serialization::CJsoncDocument::Parse(m_received);
		if (!parsed.Succeeded()) return false;
		const auto* proof = std::get_if<remote::RemoteObject>(&parsed.value->Value());
		const auto uri = remote::RemoteFileUri(expected.options);
		if (!proof || !uri || remote::RestoreRemoteProjectIdentity(*uri, *proof) != expected) return false;
		m_received.clear();
		m_queue += std::to_string(remotePort) + "\n";
		return true;
	}

	bool Pump()
	{
		m_activity = false;
		if (::WaitForSingleObject(m_process.get(), 0) != WAIT_TIMEOUT || m_queue.size() > kQueue) return false;
		DWORD count = 0;
		if (m_pending) {
			if (::GetOverlappedResult(m_input.get(), &m_write, &count, FALSE)) {
				m_pending = false;
				m_activity = true;
				if (count != m_active.size()) return false;
				m_active.clear();
			} else if (::GetLastError() != ERROR_IO_INCOMPLETE || ::GetTickCount64() - m_since > 30000) return false;
		}
		if (!m_pending && !m_queue.empty()) {
			m_activity = true;
			m_active.swap(m_queue);
			::ResetEvent(m_event.get());
			m_write = {};
			m_write.hEvent = m_event.get();
			if (::WriteFile(m_input.get(), m_active.data(), static_cast<DWORD>(m_active.size()), &count, &m_write)) {
				if (count != m_active.size()) return false;
				m_active.clear();
			} else {
				if (::GetLastError() != ERROR_IO_PENDING) return false;
				m_pending = true;
				m_since = ::GetTickCount64();
			}
		}
		DWORD available = 0;
		if (!::PeekNamedPipe(m_output.get(), nullptr, 0, nullptr, &available, nullptr)) return false;
		if (available) {
			m_activity = true;
			std::array<char, 65536> bytes;
			if (!::ReadFile(m_output.get(), bytes.data(), (std::min)(static_cast<DWORD>(bytes.size()), available),
				&count, nullptr) || count == 0) return false;
			m_received.append(bytes.data(), count);
		}
		return m_received.size() <= kQueue;
	}

	void Queue(char tag, std::uint32_t channel, std::string_view data = {})
	{
		m_activity = true;
		m_queue.push_back(tag);
		for (int shift = 24; shift >= 0; shift -= 8) m_queue.push_back(static_cast<char>(channel >> shift));
		m_queue.push_back(static_cast<char>(data.size() >> 8));
		m_queue.push_back(static_cast<char>(data.size()));
		m_queue.append(data);
	}
	[[nodiscard]] bool CanWrite() const noexcept { return m_queue.size() + kBlock + kHeader < kQueue; }
	[[nodiscard]] bool MadeProgress() const noexcept { return m_activity; }
	[[nodiscard]] std::string& Received() noexcept { return m_received; }

private:
	bool PrepareInput(SECURITY_ATTRIBUTES& inherit, Handle& child)
	{
		GUID guid{};
		wchar_t suffix[40]{};
		if (FAILED(::CoCreateGuid(&guid)) || !::StringFromGUID2(guid, suffix, 40)) return false;
		const auto name = std::wstring(L"\\\\.\\pipe\\SakuraEditor.Ports.") + suffix;
		const auto server = ::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED |
			FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 0, 0, nullptr);
		if (server == INVALID_HANDLE_VALUE) return false;
		m_input.reset(server);
		const auto client = ::CreateFileW(name.c_str(), GENERIC_READ, 0, &inherit, OPEN_EXISTING, 0, nullptr);
		if (client == INVALID_HANDLE_VALUE) return false;
		child.reset(client);
		m_event.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
		return m_event.get() != nullptr;
	}

	Handle m_job{ nullptr }, m_process{ nullptr }, m_input{ nullptr }, m_output{ nullptr }, m_event{ nullptr };
	OVERLAPPED m_write{};
	bool m_pending = false;
	bool m_activity = false;
	ULONGLONG m_since = 0;
	std::string m_active, m_queue, m_received;
};

class Socket final {
public:
	explicit Socket(SOCKET value) : m_value(value) {}
	~Socket() { if (m_value != INVALID_SOCKET) ::closesocket(m_value); }
	Socket(const Socket&) = delete;
	Socket& operator=(const Socket&) = delete;
	Socket(Socket&& other) noexcept : m_value(std::exchange(other.m_value, INVALID_SOCKET)) {}
	[[nodiscard]] SOCKET Get() const noexcept { return m_value; }
	[[nodiscard]] bool Configure() const noexcept
	{
		u_long nonblocking = 1;
		return m_value != INVALID_SOCKET &&
			::SetHandleInformation(reinterpret_cast<HANDLE>(m_value), HANDLE_FLAG_INHERIT, 0) &&
			::ioctlsocket(m_value, FIONBIO, &nonblocking) == 0;
	}

private:
	SOCKET m_value;
};

class ForwardListener final {
public:
	bool Bind(std::uint16_t port)
	{
		if (!m_socket.Configure()) return false;
		const BOOL exclusive = TRUE;
		// Windows.h includes the original Winsock header in the shared PCH.
		// Winsock 2's SO_EXCLUSIVEADDRUSE has the value ~SO_REUSEADDR.
		if (::setsockopt(m_socket.Get(), SOL_SOCKET, ~SO_REUSEADDR,
			reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR) return false;
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
		address.sin_port = ::htons(port);
		return ::bind(m_socket.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
	}

	[[nodiscard]] bool Listen() const { return ::listen(m_socket.Get(), static_cast<int>(kStreams)) == 0; }
	bool Pump(Relay& relay)
	{
		if (!ReadFrames(relay.Received())) return false;
		if (m_clients.size() < kStreams) {
			Socket socket(::accept(m_socket.Get(), nullptr, nullptr));
			if (socket.Get() != INVALID_SOCKET) {
				if (!socket.Configure() || m_last == (std::numeric_limits<std::uint32_t>::max)()) return false;
				m_clients.try_emplace(++m_last, std::move(socket));
				relay.Queue('O', m_last);
			} else if (::WSAGetLastError() != WSAEWOULDBLOCK) return false;
		}
		for (auto it = m_clients.begin(); it != m_clients.end();) {
			if (it->second.Pump(relay, it->first)) ++it;
			else {
				relay.Queue('X', it->first);
				it = m_clients.erase(it);
			}
		}
		return true;
	}

private:
	struct Client {
		explicit Client(Socket value) : socket(std::move(value)) {}
		Socket socket;
		std::string pending;
		bool inputClosed = false;
		bool remoteClosed = false;
		bool outputClosed = false;
		bool reset = false;

		bool Pump(Relay& relay, std::uint32_t channel)
		{
			if (reset) return false;
			if (!pending.empty()) {
				const int sent = ::send(socket.Get(), pending.data(), static_cast<int>(pending.size()), 0);
				if (sent > 0) pending.erase(0, sent);
				else if (sent == 0 || ::WSAGetLastError() != WSAEWOULDBLOCK) return false;
			}
			if (remoteClosed && !outputClosed && pending.empty()) {
				(void)::shutdown(socket.Get(), 1);
				outputClosed = true;
			}
			if (!inputClosed && relay.CanWrite()) {
				std::array<char, kBlock> buffer;
				const int count = ::recv(socket.Get(), buffer.data(), static_cast<int>(buffer.size()), 0);
				if (count > 0) relay.Queue('D', channel, { buffer.data(), static_cast<std::size_t>(count) });
				else if (count == 0) {
					inputClosed = true;
					relay.Queue('H', channel);
				} else if (::WSAGetLastError() != WSAEWOULDBLOCK) return false;
			}
			return !inputClosed || !outputClosed;
		}
	};

	bool ReadFrames(std::string& bytes)
	{
		std::size_t offset = 0;
		while (bytes.size() - offset >= kHeader) {
			const auto* header = reinterpret_cast<const unsigned char*>(bytes.data() + offset);
			const auto tag = header[0];
			const auto channel = (std::uint32_t(header[1]) << 24) | (std::uint32_t(header[2]) << 16) |
				(std::uint32_t(header[3]) << 8) | header[4];
			const auto length = (std::size_t(header[5]) << 8) | header[6];
			if (channel == 0 || channel > m_last || length > kBlock ||
				(tag != 'D' && tag != 'H' && tag != 'X') || (tag != 'D' && length)) return false;
			if (bytes.size() - offset < kHeader + length) break;
			if (const auto it = m_clients.find(channel); it != m_clients.end()) {
				auto& client = it->second;
				if (tag == 'X') client.reset = true;
				else if (tag == 'H') client.remoteClosed = true;
				else if (client.remoteClosed || client.pending.size() + length > kQueue) client.reset = true;
				else client.pending.append(bytes.data() + offset + kHeader, length);
			}
			offset += kHeader + length;
		}
		bytes.erase(0, offset);
		return true;
	}

	Socket m_socket{ ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
	std::map<std::uint32_t, Client> m_clients;
	std::uint32_t m_last = 0;
};

class PortTunnel final : public IPortTunnel {
public:
	PortTunnel(detail::RelayLaunch launch, std::uint16_t remotePort, std::uint16_t localPort)
		: m_worker([this, launch = std::move(launch), remotePort, localPort](std::stop_token stop) {
			WSADATA startup{};
			if (::WSAStartup(MAKEWORD(2, 2), &startup)) {
				m_state.store(PortTunnelState::ConnectionFailed);
				return;
			}
			try {
				Run(stop, launch, remotePort, localPort);
			} catch (const std::exception&) {
				m_state.store(PortTunnelState::ConnectionFailed);
			}
			::WSACleanup();
		}) {}

	PortTunnelState State() const noexcept override { return m_state.load(); }

private:
	void Run(std::stop_token stop, const detail::RelayLaunch& launch, std::uint16_t remotePort, std::uint16_t localPort)
	{
		Relay relay;
		ForwardListener listener;
		if (!listener.Bind(localPort)) {
			m_state.store(PortTunnelState::AddressUnavailable);
			return;
		}
		const auto since = ::GetTickCount64();
		if (!stop.stop_requested() && relay.Start(launch, remotePort)) {
			bool awaitingProof = launch.identity.has_value();
			int delayMs = 1;
			while (!stop.stop_requested() && relay.Pump()) {
				if (State() == PortTunnelState::Starting) {
					if (::GetTickCount64() - since >= 15000) break;
					auto& bytes = relay.Received();
					if (awaitingProof) {
						if (bytes.size() > 32768) break;
						if (bytes.find('\n') != std::string::npos) {
							if (!relay.Authorize(*launch.identity, remotePort)) break;
							awaitingProof = false;
						}
					} else if (bytes.size() >= kReady.size()) {
						if (!bytes.starts_with(kReady)) break;
						bytes.erase(0, kReady.size());
						if (!listener.Listen()) {
							m_state.store(PortTunnelState::AddressUnavailable);
							return;
						}
						m_state.store(PortTunnelState::Ready);
					}
				}
				if (State() == PortTunnelState::Ready && !listener.Pump(relay)) break;
				// Keep idle forwarded ports cheap, including idle HTTP keep-alive
				// streams. Active traffic resets the bounded polling backoff.
				delayMs = relay.MadeProgress() ? 1 : (std::min)(delayMs * 2, 64);
				std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
			}
		}
		m_state.store(PortTunnelState::ConnectionFailed);
	}

	std::atomic<PortTunnelState> m_state = PortTunnelState::Starting;
	// Joined before m_state is destroyed. The worker owns the entire handle tree.
	std::jthread m_worker;
};

} // namespace

std::unique_ptr<IPortTunnel> detail::StartRelay(
	RelayLaunch launch, std::uint16_t remotePort, std::uint16_t localPort)
{
	const auto& path = launch.executable;
	if (path.size() < 4 || path[1] != L':' || path[2] != L'\\' ||
		path.find(L'\0') != std::wstring::npos || !remotePort || !localPort) return {};
	if (launch.arguments.empty() != !launch.identity ||
		(launch.identity && !remote::IsValidRemoteProjectIdentity(*launch.identity))) return {};
	return std::make_unique<PortTunnel>(std::move(launch), remotePort, localPort);
}

std::optional<detail::RelayLaunch> detail::BuildRelayLaunch(const PortConnection& connection)
{
	if (!connection.IsValid()) return std::nullopt;
	wchar_t system[MAX_PATH]{};
	const auto length = ::GetSystemDirectoryW(system, MAX_PATH);
	if (!length || length >= MAX_PATH) return std::nullopt;
	const auto executable = std::wstring(system) + (connection.transport == PortConnection::Transport::Ssh
		? L"\\OpenSSH\\ssh.exe" : L"\\wsl.exe");
	const auto attributes = ::GetFileAttributesW(executable.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
		return std::nullopt;
	}
	auto arguments = remote::RemoteProcessArguments(connection.identity->options.kind, connection.target);
	if (arguments.empty()) return std::nullopt;
	return RelayLaunch{
		.executable = executable,
		.arguments = std::move(arguments),
		.identity = connection.identity,
	};
}

std::unique_ptr<IPortTunnel> StartPortTunnel(
	const PortConnection& connection, std::uint16_t remotePort, std::uint16_t localPort)
{
	auto launch = detail::BuildRelayLaunch(connection);
	if (!launch) return {};
	return detail::StartRelay(std::move(*launch), remotePort, localPort);
}

} // namespace workbench::ports
