/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "platform/process/ChildProcessLaunch.h"
#include "debug/dap/DebugAdapterProcess.h"

#include "cxx/ResourceHolder.hpp"
#include "platform/process/WindowsExecutableResolver.h"
#include <sakura/security/CurrentUserSecurityAttributes.h>

#include <algorithm>
#include <array>
#include <deque>
#include <exception>
#include <utility>
#include <vector>

namespace debug::dap {
namespace {

using Handle = cxx::ResourceHolder<&::CloseHandle>;
constexpr DWORD kPipeSize = 64U * 1024U;
constexpr std::size_t kMaxFrame = DapProtocolCodecLimits::kDefaultMaximumBodyBytes +
	DapProtocolCodecLimits::kDefaultMaximumHeaderBytes;
constexpr std::size_t kMaxQueue = 4 * kMaxFrame;
constexpr ULONGLONG kWriteTimeoutMs = 10000;

bool IsPython(const std::wstring& path)
{
	if (!platform::IsAbsoluteWindowsPath(path) || path.size() < 3 || path[1] != L':' ||
		path.find_first_of(L"\"\r\n") != std::wstring::npos || path.find(L'\0') != std::wstring::npos) return false;
	const auto* name = path.c_str() + path.find_last_of(L"\\/") + 1;
	if (::_wcsicmp(name, L"python.exe") && ::_wcsicmp(name, L"python3.exe")) return false;
	const DWORD attributes = ::GetFileAttributesW(path.c_str());
	// Do not start the Windows Store installer via an app execution alias.
	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool OutputPipe(Handle& parent, Handle& child)
{
	HANDLE read = nullptr;
	HANDLE write = nullptr;
	if (!::CreatePipe(&read, &write, nullptr, kPipeSize)) return false;
	parent.reset(read);
	child.reset(write);
	return ::SetHandleInformation(write, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) != FALSE;
}

//! A single reader takes at most the available bytes, never waiting for the
//! next record or assuming that a pipe chunk contains a complete DAP frame.
bool Drain(HANDLE handle, std::string& bytes)
{
	bytes.clear();
	DWORD available{};
	if (!::PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) return false;
	if (!available) return true;
	bytes.resize((std::min)(available, kPipeSize));
	DWORD received{};
	if (!::ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &received, nullptr) || !received) {
		bytes.clear();
		return false;
	}
	bytes.resize(received);
	return true;
}

//! Overlapped stdin prevents a blocked adapter from stalling the session
//! pump. The outstanding write owns the front frame until completion.
class AdapterInput final {
public:
	~AdapterInput()
	{
		if (m_pending) {
			(void)::CancelIoEx(m_pipe.get(), &m_write);
			DWORD ignored{};
			// The owner closes the job before destroying this pipe. Drain the
			// cancellation before releasing the buffer and OVERLAPPED storage.
			(void)::GetOverlappedResult(m_pipe.get(), &m_write, &ignored, TRUE);
		}
	}

	bool Open(Handle& child)
	{
		GUID guid{};
		std::array<wchar_t, 40> id{};
		if (FAILED(::CoCreateGuid(&guid)) || !::StringFromGUID2(guid, id.data(), static_cast<int>(id.size()))) return false;
		const auto name = L"\\\\.\\pipe\\sakura-dap-" + std::wstring(id.data());
		platform::security::CurrentUserSecurityAttributes protection;
		std::wstring diagnostic;
		if (!protection.Initialize(diagnostic)) return false;
		const HANDLE pipe = ::CreateNamedPipeW(name.c_str(),
			PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
			PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeSize, 0, 0, protection.Attributes());
		if (pipe == INVALID_HANDLE_VALUE) return false;
		m_pipe.reset(pipe);
		m_event.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
		if (!m_event) return false;
		SECURITY_ATTRIBUTES inheritance{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
		const HANDLE input = ::CreateFileW(name.c_str(), GENERIC_READ, 0, &inheritance, OPEN_EXISTING, 0, nullptr);
		if (input == INVALID_HANDLE_VALUE) return false;
		child.reset(input);
		// CreateFileW synchronously connected the sole local client.
		m_write.hEvent = m_event.get();
		if (::ConnectNamedPipe(pipe, &m_write)) return true;
		const auto error = ::GetLastError();
		m_pending = error == ERROR_IO_PENDING;
		return error == ERROR_PIPE_CONNECTED;
	}

	bool Push(std::string_view frame)
	{
		if (frame.empty() || frame.size() > kMaxFrame || m_frames.size() >= 256 ||
			frame.size() > kMaxQueue - m_bytes) return false;
		m_frames.emplace_back(frame);
		m_bytes += frame.size();
		return Pump();
	}

	bool Pump() noexcept
	{
		for (unsigned issued = 0; issued < 8 && !m_frames.empty(); ++issued) {
			const auto& frame = m_frames.front();
			DWORD sent{};
			if (m_pending) {
				if (!::GetOverlappedResult(m_pipe.get(), &m_write, &sent, FALSE)) {
					if (::GetLastError() == ERROR_IO_INCOMPLETE) {
						return ::GetTickCount64() - m_started < kWriteTimeoutMs;
					}
					m_pending = false;
					return false;
				}
				m_pending = false;
			}
			else {
				m_write = {};
				m_write.hEvent = m_event.get();
				if (!::ResetEvent(m_write.hEvent)) return false;
				if (!::WriteFile(m_pipe.get(), frame.data(), static_cast<DWORD>(frame.size()), &sent, &m_write)) {
					if (::GetLastError() != ERROR_IO_PENDING) return false;
					m_pending = true;
					m_started = ::GetTickCount64();
					return true;
				}
			}
			if (sent != frame.size()) return false;
			m_bytes -= frame.size();
			m_frames.pop_front();
		}
		return true;
	}

private:
	Handle m_pipe{ nullptr };
	Handle m_event{ nullptr };
	OVERLAPPED m_write{};
	bool m_pending = false;
	ULONGLONG m_started = 0;
	std::deque<std::string> m_frames;
	std::size_t m_bytes = 0;
};

} // namespace

class DebugAdapterProcess::Connection final {
public:
	~Connection() { (void)StopTree(); }

	bool StopTree() noexcept
	{
		if (!m_job) return true;
		// Exiting the adapter alone does not release a debuggee's working directory.
		// Keep the job observable until all descendants have exited, with the same
		// one-second close budget. Kill-on-close remains the last resort.
		const auto deadline = ::GetTickCount64() + 1000;
		bool empty = !m_process;
		if (m_process && ::TerminateJobObject(m_job.get(), 1)) {
			DWORD delay = 1;
			for (;;) {
				JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
				if (!::QueryInformationJobObject(m_job.get(), JobObjectBasicAccountingInformation,
					&info, sizeof(info), nullptr)) break;
				if (info.ActiveProcesses == 0) {
					empty = true;
					break;
				}
				const auto now = ::GetTickCount64();
				if (now >= deadline) break;
				const DWORD jitter = ::GetCurrentThreadId() % 3;
				::Sleep(std::min<DWORD>(delay + jitter, static_cast<DWORD>(deadline - now)));
				delay = std::min<DWORD>(32, delay * 2);
			}
		}
		m_job.reset(nullptr);
		return empty;
	}

	bool Launch(const std::wstring& python)
	{
		Handle input{ nullptr }, output{ nullptr }, error{ nullptr };
		if (!m_input.Open(input) || !OutputPipe(m_output, output) || !OutputPipe(m_error, error)) return false;
		m_job.reset(::CreateJobObjectW(nullptr, nullptr));
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!m_job || !::SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;

		// Apply the handle AND job lists at process creation. There is no gap
		// between starting a process and placing it under tree ownership.
		SIZE_T size{};
		(void)::InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
		if (!size) return false;
		std::vector<std::byte> storage(size);
		auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
		if (!::InitializeProcThreadAttributeList(list, 2, 0, &size)) return false;
		cxx::ResourceHolder<&::DeleteProcThreadAttributeList> guard{ list };
		std::array<HANDLE, 3> inherited{ input.get(), output.get(), error.get() };
		HANDLE job = m_job.get();
		if (!::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
			inherited.data(), sizeof(inherited), nullptr, nullptr) ||
			!::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job), nullptr, nullptr)) return false;
		STARTUPINFOEXW startup{};
		startup.StartupInfo.cb = sizeof(startup);
		startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		startup.StartupInfo.hStdInput = input.get();
		startup.StartupInfo.hStdOutput = output.get();
		startup.StartupInfo.hStdError = error.get();
		startup.lpAttributeList = list;
		auto command = L"\"" + python + L"\" -I -m debugpy.adapter";
		const auto directory = python.substr(0, python.find_last_of(L"\\/") + 1);
		return platform::process::ChildProcessLaunch::Redirected(m_process,
			python.c_str(), command.data(), startup, directory.c_str(), nullptr);
	}

	bool Send(std::string_view bytes) { return m_input.Push(bytes); }

	const wchar_t* Poll(std::string& bytes)
	{
		// Drain stderr independently. Only a bounded diagnostic prefix is
		// inspected, never mixed into DAP or echoed into the user's console.
		if (m_error) {
			std::string chunk;
			if (!Drain(m_error.get(), chunk)) m_error.reset(nullptr);
			m_diagnostic.append(chunk, 0, 4096 - m_diagnostic.size());
		}
		const bool exited = ::WaitForSingleObject(m_process.get(), 0) != WAIT_TIMEOUT;
		if (!Drain(m_output.get(), bytes) || (exited && bytes.empty())) {
			if (m_diagnostic.find("No module named") != std::string::npos)
				return L"Python could not load debugpy.adapter. Check the Python environment and debugpy installation.";
			return L"The Python debug adapter disconnected.";
		}
		if (!exited && !m_input.Pump()) return L"The Python debug adapter stopped reading requests.";
		return nullptr;
	}

private:
	AdapterInput m_input;
	Handle m_output{ nullptr };
	Handle m_error{ nullptr };
	Handle m_job{ nullptr };
	Handle m_process{ nullptr };
	std::string m_diagnostic;
};

DebugAdapterProcess::DebugAdapterProcess(std::wstring pythonPath) : m_pythonPath(std::move(pythonPath)) {}
DebugAdapterProcess::~DebugAdapterProcess() = default;

bool DebugAdapterProcess::Start()
{
	if (!m_pythonPath.empty()) return Start(m_pythonPath);
	std::scoped_lock lock(m_mutex);
	if (m_connection) return false;
	try {
		const auto python = platform::ResolveWindowsExecutable(L"python.exe");
		if (python && IsPython(*python)) return StartLocked(*python);
		return StartLocked(platform::ResolveWindowsExecutable(L"python3.exe").value_or(L""));
	} catch (const std::exception&) {
		return Fail(L"Could not resolve Python on PATH.");
	}
}

bool DebugAdapterProcess::Start(const std::wstring& absolutePythonPath)
{
	std::scoped_lock lock(m_mutex);
	if (m_connection) return false;
	try {
		return StartLocked(absolutePythonPath);
	} catch (const std::exception&) {
		return Fail(L"Could not prepare the Python debug adapter.");
	}
}

bool DebugAdapterProcess::StartLocked(const std::wstring& path)
{
	if (!IsPython(path)) return Fail(L"Python was not found. Select a Python environment with debugpy on PATH.");
	auto connection = std::make_unique<Connection>();
	if (!connection->Launch(path)) return Fail(L"Could not start the Python debug adapter process.");
	m_connection = std::move(connection);
	m_error = L"";
	return true;
}

bool DebugAdapterProcess::Fail(const wchar_t* reason) noexcept
{
	m_connection.reset();
	m_error.store(reason);
	return false;
}

bool DebugAdapterProcess::Send(std::string_view bytes) noexcept
{
	std::scoped_lock lock(m_mutex);
	if (!m_connection) return false;
	try {
		if (m_connection->Send(bytes)) return true;
	} catch (const std::exception&) {
		return Fail(L"Could not buffer a Python debug adapter request.");
	}
	return Fail(L"The Python debug adapter request queue is full or unavailable.");
}

bool DebugAdapterProcess::Poll(std::string& bytes)
{
	std::scoped_lock lock(m_mutex);
	bytes.clear();
	if (!m_connection) return false;
	try {
		const auto* failure = m_connection->Poll(bytes);
		if (!failure) return true;
		bytes.clear();
		return Fail(failure);
	} catch (const std::exception&) {
		bytes.clear();
		return Fail(L"Could not receive the Python debug adapter response.");
	}
}

void DebugAdapterProcess::Close() noexcept
{
	std::scoped_lock lock(m_mutex);
	if (m_connection && !m_connection->StopTree()) {
		m_error.store(L"Could not confirm shutdown of the Python debug process tree.");
	}
	m_connection.reset();
}

std::wstring DebugAdapterProcess::Error() const
{
	return m_error.load();
}

} // namespace debug::dap
