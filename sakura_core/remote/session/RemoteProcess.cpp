/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/session/RemoteProcess.h"

#include "cxx/ResourceHolder.hpp"
#include "platform/process/BoundedProcessRunner.h"
#include "remote/identity/RemoteIdentity.h"
#include "sakura_rc.h"
#include <sakura/security/CurrentUserSecurityAttributes.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace remote {
namespace {

using Handle = cxx::ResourceHolder<&::CloseHandle>;
using Clock = std::chrono::steady_clock;
constexpr DWORD kPipeCapacity = 64 * 1024;

// The SSH server evaluates only this fixed POSIX command. Neither the target
// nor a path, setting or command from the workspace enters the bootstrap.
constexpr wchar_t kBootstrap[] =
	L"import sys;b=sys.stdin.buffer;n=int(b.readline(12));s=b.read(n);"
	L"assert len(s)==n;exec(compile(s,\"<sakura-remote>\",\"exec\"))";

std::string ResourceBytes(int id)
{
	const auto module = ::GetModuleHandleW(nullptr);
	const auto resource = ::FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
	if (!resource) return {};
	const auto length = ::SizeofResource(module, resource);
	if (!length || length > kRemoteFrameBytes) return {};
	const auto loaded = ::LoadResource(module, resource);
	const auto* bytes = loaded ? static_cast<const char*>(::LockResource(loaded)) : nullptr;
	return bytes ? std::string(bytes, length) : std::string();
}

std::string EmbeddedAgent(bool terminal)
{
	auto script = RemoteAgentSource();
	if (script.empty()) return {};
	if (terminal) {
		const auto pty = ResourceBytes(IDR_SAKURA_REMOTE_PTY);
		if (pty.empty()) return {};
		// Import the core definitions without invoking their stdio loop.
		// Only the dedicated PTY entry point owns this connection.
		script = "__name__ = 'sakura_remote'\n" + script + "\n__name__ = '__main__'\n" + pty;
	}
	if (script.size() > kRemoteFrameBytes) return {};
	return std::to_string(script.size()) + "\n" + script;
}

} // namespace

std::string RemoteAgentSource()
{
	return ResourceBytes(IDR_SAKURA_REMOTE_AGENT);
}

// Do not pass WSLENV, credentials, askpass programs or a workspace PATH to
// the client. OpenSSH still reads the user's own configuration and agent.
std::wstring RemoteClientEnvironment(const std::wstring& system)
{
	std::wstring block;
	for (const auto* name : { L"ALLUSERSPROFILE", L"APPDATA", L"HOMEDRIVE", L"HOMEPATH", L"LOCALAPPDATA",
		L"PATH", L"ProgramData", L"SSH_ASKPASS_REQUIRE", L"SystemDrive", L"SystemRoot", L"TEMP", L"TMP",
		L"USERDOMAIN", L"USERNAME", L"USERPROFILE", L"windir" }) {
		std::wstring value;
		if (std::wstring_view(name) == L"PATH") value = system + L";" + system + L"\\OpenSSH";
		else if (std::wstring_view(name) == L"SSH_ASKPASS_REQUIRE") value = L"never";
		else {
			const auto size = ::GetEnvironmentVariableW(name, nullptr, 0);
			if (!size || size > 32768) continue;
			value.resize(size);
			const auto count = ::GetEnvironmentVariableW(name, value.data(), size);
			if (!count || count >= size) continue;
			value.resize(count);
		}
		block.append(name).append(L"=").append(value).push_back(L'\0');
	}
	return block; // c_str() supplies the second NUL.
}

namespace {

bool OutputPipe(Handle& parent, Handle& child)
{
	HANDLE reader{}, writer{};
	if (!::CreatePipe(&reader, &writer, nullptr, kPipeCapacity)) return false;
	parent.reset(reader);
	child.reset(writer);
	return ::SetHandleInformation(writer, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) != FALSE;
}

// Only stdin requires overlapped writes. A child that never drains its input
// cannot block cancellation or hold the worker past an RPC deadline.
bool InputPipe(Handle& parent, Handle& child)
{
	GUID guid{};
	std::array<wchar_t, 40> id{};
	if (FAILED(::CoCreateGuid(&guid)) || !::StringFromGUID2(guid, id.data(), static_cast<int>(id.size()))) return false;
	const auto name = L"\\\\.\\pipe\\sakura-remote-" + std::wstring(id.data());
	platform::security::CurrentUserSecurityAttributes protection;
	std::wstring diagnostic;
	if (!protection.Initialize(diagnostic)) return false;
	const auto pipe = ::CreateNamedPipeW(name.c_str(),
		PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
		PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeCapacity, 0, 0, protection.Attributes());
	if (pipe == INVALID_HANDLE_VALUE) return false;
	parent.reset(pipe);
	SECURITY_ATTRIBUTES inheritance{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
	const auto input = ::CreateFileW(name.c_str(), GENERIC_READ, 0, &inheritance, OPEN_EXISTING, 0, nullptr);
	if (input == INVALID_HANDLE_VALUE) return false;
	child.reset(input);
	// The sole client is already connected synchronously by CreateFileW.
	return true;
}

RemoteTransportResult Stopped(std::stop_token stop)
{
	if (stop.stop_requested()) return { L"cancelled", L"The remote operation was cancelled.", {} };
	return { L"timeout", L"The remote operation exceeded its deadline.", {} };
}

class RemoteProcess final : public IRemoteTransport {
public:
	explicit RemoteProcess(std::wstring testConfig = {}, bool terminal = false)
		: m_testConfig(std::move(testConfig)), m_terminal(terminal) {}
	~RemoteProcess() override { Close(); }

	RemoteTransportResult Open(const RemoteConnectionOptions& options, std::stop_token stop,
		RemoteDeadline deadline) override
	{
		auto args = RemoteProcessArguments(options.kind, options.target);
		if (args.empty()) return { L"invalid_target", L"Invalid remote connection target.", {} };
		if (!m_testConfig.empty()) {
			args.insert(args.begin(), { L"-F", m_testConfig });
		}
		const auto agent = EmbeddedAgent(m_terminal);
		if (agent.empty()) return { L"missing_agent", L"The embedded Linux agent is unavailable.", {} };
		std::array<wchar_t, MAX_PATH> path{};
		const auto length = ::GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
		if (!length || length >= path.size()) return { L"system_path", L"Cannot locate the Windows system directory.", {} };
		const std::wstring system(path.data(), length);
		const auto exe = system + (options.kind == RemoteKind::Wsl ? L"\\wsl.exe" : L"\\OpenSSH\\ssh.exe");
		const auto attributes = ::GetFileAttributesW(exe.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
			return { L"client_missing", options.kind == RemoteKind::Wsl
				? L"Windows Subsystem for Linux is unavailable." : L"Windows OpenSSH Client is unavailable.", {} };
		}
		if (stop.stop_requested() || Clock::now() >= deadline) return Stopped(stop);
		if (!Launch(exe, system, args)) return { L"launch_failed", L"Cannot launch the Windows remote client.", {} };
		return Write(agent, stop, deadline);
	}

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token stop, RemoteDeadline deadline) override
	{
		auto idle = CheckIdle();
		if (!idle.errorCode.empty()) return idle;
		auto sent = Write(frame, stop, deadline);
		if (!sent.errorCode.empty()) return sent;
		std::string reply;
		while (!stop.stop_requested() && Clock::now() < deadline) {
			DrainError();
			DWORD available{};
			if (!::PeekNamedPipe(m_output.get(), nullptr, 0, nullptr, &available, nullptr)) return Disconnected();
			if (!available) {
				// Recheck stdout after process exit before rejecting a final ACK.
				if (::WaitForSingleObject(m_process.get(), 10) != WAIT_TIMEOUT &&
					(!::PeekNamedPipe(m_output.get(), nullptr, 0, nullptr, &available, nullptr) || !available))
					return Disconnected();
				continue;
			}
			const auto offset = reply.size();
			const auto size = (std::min)(available, kPipeCapacity);
			if (size > kRemoteFrameBytes - offset) return { L"frame_limit", L"Remote reply exceeded its limit.", {} };
			reply.resize(offset + size);
			DWORD received{};
			if (!::ReadFile(m_output.get(), reply.data() + offset, size, &received, nullptr) || !received)
				return Disconnected();
			reply.resize(offset + received);
			if (reply.find('\n', offset) != std::string::npos) return { {}, {}, std::move(reply) };
			if (reply.size() == kRemoteFrameBytes) return { L"frame_limit", L"Unterminated remote reply.", {} };
		}
		return Stopped(stop);
	}

	RemoteTransportResult CheckIdle() override
	{
		DrainError();
		DWORD available{};
		if (::WaitForSingleObject(m_process.get(), 0) != WAIT_TIMEOUT ||
			!::PeekNamedPipe(m_output.get(), nullptr, 0, nullptr, &available, nullptr)) return Disconnected();
		if (available) return { L"protocol_error", L"Unsolicited bytes from the remote client.", {} };
		return {};
	}

	bool Close() noexcept override
	{
		m_input.reset(nullptr); // EOF allows the agent to release uncommitted operations.
		if (!m_process) return true;
		(void)::WaitForSingleObject(m_process.get(), 150);
		(void)::TerminateJobObject(m_job.get(), ERROR_CANCELLED);
		// Only the local job is observable. Do not report Linux cleanup from
		// Windows process exit, especially on SSH loss or WSL shutdown.
		bool confirmed = false;
		for (int attempt = 0; attempt < 50; ++attempt) {
			JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
			if (!::QueryInformationJobObject(m_job.get(), JobObjectBasicAccountingInformation,
				&info, sizeof(info), nullptr)) break;
			if (info.ActiveProcesses == 0) {
				confirmed = true;
				break;
			}
			::Sleep(10);
		}
		m_job.reset(nullptr);
		m_process.reset(nullptr);
		return confirmed;
	}

private:
	bool Launch(const std::wstring& exe, const std::wstring& system, const std::vector<std::wstring>& args)
	{
		Handle input{ nullptr }, output{ nullptr }, error{ nullptr };
		if (!InputPipe(m_input, input) || !OutputPipe(m_output, output) || !OutputPipe(m_error, error)) return false;
		m_job.reset(::CreateJobObjectW(nullptr, nullptr));
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!m_job || !::SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
			return false;
		SIZE_T size{};
		(void)::InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
		if (!size) return false;
		std::vector<std::byte> storage(size);
		const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
		if (!::InitializeProcThreadAttributeList(list, 2, 0, &size)) return false;
		cxx::ResourceHolder<&::DeleteProcThreadAttributeList> guard{ list };
		std::array<HANDLE, 3> handles{ input.get(), output.get(), error.get() };
		HANDLE job = m_job.get();
		if (!::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
			handles.data(), sizeof(handles), nullptr, nullptr) ||
			!::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job), nullptr, nullptr))
			return false;
		STARTUPINFOEXW startup{};
		startup.StartupInfo.cb = sizeof(startup);
		startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		startup.StartupInfo.hStdInput = input.get();
		startup.StartupInfo.hStdOutput = output.get();
		startup.StartupInfo.hStdError = error.get();
		startup.lpAttributeList = list;
		PROCESS_INFORMATION process{};
		auto command = platform::process::QuoteWindowsArgument(exe);
		for (const auto& arg : args) command += L" " + platform::process::QuoteWindowsArgument(arg);
		auto environment = RemoteClientEnvironment(system);
		if (!::CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
			CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
			environment.data(), system.c_str(), &startup.StartupInfo, &process)) return false;
		m_process.reset(process.hProcess);
		::CloseHandle(process.hThread);
		return true;
	}

	RemoteTransportResult Write(std::string_view bytes, std::stop_token stop, RemoteDeadline deadline)
	{
		if (stop.stop_requested() || Clock::now() >= deadline) return Stopped(stop);
		Handle event{ ::CreateEventW(nullptr, TRUE, FALSE, nullptr) };
		if (!event) return { L"io_error", L"Cannot initialize remote input.", {} };
		OVERLAPPED operation{};
		operation.hEvent = event.get();
		DWORD sent{};
		if (!::WriteFile(m_input.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &sent, &operation)) {
			if (::GetLastError() != ERROR_IO_PENDING) return Disconnected();
			DWORD wait = WAIT_TIMEOUT;
			while (!stop.stop_requested() && Clock::now() < deadline) {
				wait = ::WaitForSingleObject(event.get(), 20);
				if (wait != WAIT_TIMEOUT) break;
				DrainError();
			}
			if (wait != WAIT_OBJECT_0) {
				(void)::CancelIoEx(m_input.get(), &operation);
				(void)::GetOverlappedResult(m_input.get(), &operation, &sent, TRUE);
				if (wait == WAIT_TIMEOUT) return Stopped(stop);
				return Disconnected();
			}
			if (!::GetOverlappedResult(m_input.get(), &operation, &sent, FALSE)) return Disconnected();
		}
		if (sent != bytes.size()) return Disconnected();
		return {};
	}

	// Classify a bounded prefix. Never display raw SSH banners, filenames,
	// secrets or shell output, and never parse stderr as a protocol frame.
	void DrainError() noexcept
	{
		DWORD available{};
		if (!::PeekNamedPipe(m_error.get(), nullptr, 0, nullptr, &available, nullptr) || !available) return;
		std::array<char, 8192> data{};
		DWORD count{};
		if (!::ReadFile(m_error.get(), data.data(), (std::min)(available, static_cast<DWORD>(data.size())), &count, nullptr))
			return;
		const auto size = (std::min)(static_cast<std::size_t>(count), m_prefix.size() - m_used);
		std::copy_n(data.data(), size, m_prefix.data() + m_used);
		m_used += size;
	}

	RemoteTransportResult Disconnected()
	{
		DrainError();
		const std::string_view reason(m_prefix.data(), m_used);
		if (reason.find("Host key verification failed") != reason.npos ||
			reason.find("REMOTE HOST IDENTIFICATION HAS CHANGED") != reason.npos)
			return { L"host_key", L"OpenSSH refused the host key. Verify the host outside the editor.", {} };
		if (reason.find("Permission denied") != reason.npos)
			return { L"authentication", L"OpenSSH could not authenticate without prompting.", {} };
		if (reason.find("python3") != reason.npos)
			return { L"bootstrap", L"Cannot start Python 3 on the Linux host.", {} };
		return { L"disconnected", L"The remote client closed the connection.", {} };
	}

	const std::wstring m_testConfig;
	const bool m_terminal;
	Handle m_input{ nullptr }, m_output{ nullptr }, m_error{ nullptr };
	Handle m_job{ nullptr }, m_process{ nullptr };
	std::array<char, 4096> m_prefix{};
	std::size_t m_used = 0;
};

} // namespace

std::vector<std::wstring> RemoteProcessArguments(RemoteKind kind, std::wstring_view target)
{
	if (!IsValidRemoteTarget(kind, target)) return {};
	if (kind == RemoteKind::Wsl) {
		return { L"--distribution", std::wstring(target), L"--cd", L"/", L"--exec", L"/usr/bin/python3",
			L"-I", L"-u", L"-c", kBootstrap };
	}
	if (kind != RemoteKind::Ssh) return {};
	return { L"-T", L"-oBatchMode=yes", L"-oStrictHostKeyChecking=yes", L"-oUpdateHostKeys=no",
		L"-oVerifyHostKeyDNS=no", L"-oPasswordAuthentication=no", L"-oKbdInteractiveAuthentication=no",
		L"-oForwardAgent=no", L"-oForwardX11=no", L"-oClearAllForwardings=yes", L"-oPermitLocalCommand=no",
		L"-oControlMaster=no", L"-oControlPath=none", L"-oConnectionAttempts=1", L"-oConnectTimeout=15",
		L"-oServerAliveInterval=15", L"-oServerAliveCountMax=2",
		L"--", std::wstring(target), L"exec /usr/bin/python3 -I -u -c '" + std::wstring(kBootstrap) + L"'" };
}

std::unique_ptr<IRemoteTransport> CreateRemoteProcess()
{
	return std::make_unique<RemoteProcess>();
}

static bool IsTestConfig(const std::wstring& sshConfig)
{
	if (sshConfig.size() < 4 || sshConfig.substr(1, 2) != L":\\" ||
		sshConfig.find_first_of(L"\"\r\n") != sshConfig.npos || sshConfig.find(L'\0') != sshConfig.npos ||
		::GetDriveTypeW(sshConfig.substr(0, 3).c_str()) != DRIVE_FIXED) return false;
	const auto attributes = ::GetFileAttributesW(sshConfig.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

std::unique_ptr<IRemoteTransport> CreateRemoteTestProcess(std::wstring sshConfig)
{
	if (!IsTestConfig(sshConfig)) return {};
	return std::make_unique<RemoteProcess>(std::move(sshConfig));
}

std::unique_ptr<IRemoteTransport> CreateRemoteTerminalProcess(std::wstring testConfig)
{
	if (!testConfig.empty() && !IsTestConfig(testConfig)) return {};
	return std::make_unique<RemoteProcess>(std::move(testConfig), true);
}

} // namespace remote
