/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <windows.h>
#include <utility>

#include "cxx/ResourceHolder.hpp"
#include "platform/process/InheritedHandleList.h"

namespace platform::process {

//! Own both handles returned by one successful launch. Closing these handles
//! does not stop the child. The caller decides whether to wait, terminate,
//! or transfer ownership (including the resume duty for suspended launches).
class ChildProcessLaunch final {
public:
	using Handle = cxx::ResourceHolder<&::CloseHandle>;
	using Create = decltype(&::CreateProcessW);

	ChildProcessLaunch() = default;
	ChildProcessLaunch(const ChildProcessLaunch&) = delete;
	ChildProcessLaunch& operator=(const ChildProcessLaunch&) = delete;
	~ChildProcessLaunch() { Close(); }

	[[nodiscard]] const PROCESS_INFORMATION& Info() const noexcept { return m_child; }
	[[nodiscard]] HANDLE ReleaseProcess() noexcept { return std::exchange(m_child.hProcess, nullptr); }
	[[nodiscard]] PROCESS_INFORMATION Release() noexcept { return std::exchange(m_child, PROCESS_INFORMATION{}); }

	void Close() noexcept
	{
		const auto child = Release();
		if (child.hThread) ::CloseHandle(child.hThread);
		if (child.hProcess) ::CloseHandle(child.hProcess);
	}

	//! Ordinary launches never inherit an ambient handle.
	[[nodiscard]] DWORD Start(const wchar_t* executable, wchar_t* command, STARTUPINFOW& startup,
		DWORD flags, const wchar_t* directory = nullptr, const Create create = ::CreateProcessW) noexcept
	{
		if (flags & EXTENDED_STARTUPINFO_PRESENT) return ERROR_INVALID_PARAMETER;
		return StartImpl(executable, command, startup, FALSE, flags, directory, nullptr, create);
	}

	//! Prepare the handle list once and reuse it on a command interpreter fallback.
	[[nodiscard]] DWORD Start(const wchar_t* executable, wchar_t* command, InheritedHandleList& handles,
		DWORD flags, const wchar_t* directory, const Create create = ::CreateProcessW) noexcept
	{
		return StartImpl(executable, command, *handles.LaunchStartupInfo(), handles.InheritHandles(),
			flags | handles.AdditionalCreationFlags(), directory, nullptr, create);
	}

	//! The caller owns the attributes and their backing storage through this call.
	//! Inheritance requires a prepared PROC_THREAD_ATTRIBUTE_HANDLE_LIST. A job
	//! or pseudoconsole attribute on its own never enables inheritance.
	[[nodiscard]] DWORD Start(const wchar_t* executable, wchar_t* command, STARTUPINFOEXW& startup,
		DWORD flags, BOOL inherit, const wchar_t* directory, void* environment,
		const Create create = ::CreateProcessW) noexcept
	{
		if (startup.lpAttributeList) flags |= EXTENDED_STARTUPINFO_PRESENT;
		else if (inherit || (flags & EXTENDED_STARTUPINFO_PRESENT)) return ERROR_INVALID_PARAMETER;
		return StartImpl(executable, command, startup.StartupInfo, inherit, flags, directory, environment, create);
	}

	//! A control process outlives its launcher and must not inherit any handles.
	static DWORD Control(Handle& process, DWORD& id, const wchar_t* executable,
		wchar_t* command, STARTUPINFOW& startup, const Create create = ::CreateProcessW) noexcept
	{
		id = 0;
		if (process) return ERROR_INVALID_PARAMETER;
		ChildProcessLaunch child;
		const auto error = child.Start(executable, command, startup, CREATE_DEFAULT_ERROR_MODE, nullptr, create);
		if (error != ERROR_SUCCESS) return error;
		id = child.Info().dwProcessId;
		process.reset(child.ReleaseProcess());
		return ERROR_SUCCESS;
	}

	//! The caller prepares a restricted handle list and either includes its job
	//! in that list of startup attributes or requests suspended job assignment.
	[[nodiscard]] static bool Redirected(Handle& process, const wchar_t* executable,
		wchar_t* command, STARTUPINFOEXW& startup, const wchar_t* directory,
		wchar_t* environment, HANDLE suspendedJob = nullptr, const Create create = ::CreateProcessW) noexcept
	{
		if (process || startup.StartupInfo.cb != sizeof(startup) || !startup.lpAttributeList ||
			!(startup.StartupInfo.dwFlags & STARTF_USESTDHANDLES)) return false;
		DWORD flags = CREATE_NO_WINDOW;
		if (environment) flags |= CREATE_UNICODE_ENVIRONMENT;
		if (suspendedJob) flags |= CREATE_SUSPENDED;
		ChildProcessLaunch child;
		if (child.Start(executable, command, startup, flags, TRUE, directory, environment, create)
			!= ERROR_SUCCESS) return false;
		if (suspendedJob && (!::AssignProcessToJobObject(suspendedJob, child.Info().hProcess) ||
			::ResumeThread(child.Info().hThread) == DWORD(-1))) {
			(void)::TerminateProcess(child.Info().hProcess, 1);
			return false;
		}
		process.reset(child.ReleaseProcess());
		return true;
	}

private:
	//! Never replace live handles or publish partial output on failure. Capture
	//! the API error before logging, dropping attributes, or closing any pipes.
	DWORD StartImpl(const wchar_t* executable, wchar_t* command, STARTUPINFOW& startup,
		BOOL inherit, DWORD flags, const wchar_t* directory, void* environment, const Create create) noexcept
	{
		const bool extended = (flags & EXTENDED_STARTUPINFO_PRESENT) != 0;
		if (m_child.hProcess || m_child.hThread || !create ||
			startup.cb != (extended ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW))) {
			return ERROR_INVALID_PARAMETER;
		}
		PROCESS_INFORMATION child{};
		if (!create(executable, command, nullptr, nullptr, inherit, flags, environment, directory, &startup, &child)) {
			const auto error = ::GetLastError();
			return error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE;
		}
		m_child = child;
		return ERROR_SUCCESS;
	}

	PROCESS_INFORMATION m_child{};
};

} // namespace platform::process
