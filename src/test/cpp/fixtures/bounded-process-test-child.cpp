/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include <windows.h>

#include <array>
#include <cstdio>
#include <string_view>

namespace {

constexpr DWORD kLifetimeMilliseconds = 10000;

//! Keep the process alive through marker delivery. A broken pipe, timeout,
//! or early return must not orphan a grandchild of the process under test.
class Grandchild final {
	PROCESS_INFORMATION process{};
	bool exited{};

public:
	using Launcher = decltype(&::CreateProcessW);

	Grandchild(const wchar_t* executable, wchar_t* command, Launcher launch = ::CreateProcessW)
	{
		STARTUPINFOW startup{ sizeof(startup) };
		PROCESS_INFORMATION started{};
		if (launch(executable, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
			nullptr, nullptr, &startup, &started)) {
			::CloseHandle(started.hThread);
			started.hThread = nullptr;
			process = started;
		}
	}
	Grandchild(const Grandchild&) = delete;
	Grandchild& operator=(const Grandchild&) = delete;
	~Grandchild()
	{
		if (!process.hProcess) return;
		if (!exited) {
			(void)::TerminateProcess(process.hProcess, ERROR_CANCELLED);
			(void)::WaitForSingleObject(process.hProcess, 1000);
		}
		::CloseHandle(process.hProcess);
	}

	[[nodiscard]] DWORD Id() const noexcept { return process.dwProcessId; }
	void Wait() noexcept
	{
		exited = ::WaitForSingleObject(process.hProcess, kLifetimeMilliseconds) == WAIT_OBJECT_0;
	}
};

int SpawnGrandchild()
{
	std::array<wchar_t, 32768> executable{};
	const DWORD length = ::GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
	if (length == 0 || length == executable.size()) return 1;

	wchar_t commandLine[] = L"bounded-process-test-child.exe --grandchild";
	Grandchild child(executable.data(), commandLine);
	if (!child.Id()) return 2;

	std::array<char, 32> marker{};
	const int count = std::snprintf(marker.data(), marker.size(), "grandchild-pid=%lu\n",
		static_cast<unsigned long>(child.Id()));
	DWORD written{};
	const bool reported = count > 0 && static_cast<std::size_t>(count) < marker.size()
		&& ::WriteFile(::GetStdHandle(STD_OUTPUT_HANDLE), marker.data(), static_cast<DWORD>(count), &written, nullptr)
		&& written == static_cast<DWORD>(count);
	if (reported) child.Wait();
	return reported ? 0 : 3;
}

bool WriteAll(DWORD stream, std::string_view value)
{
	DWORD written{};
	return ::WriteFile(::GetStdHandle(stream), value.data(), static_cast<DWORD>(value.size()), &written, nullptr)
		&& written == value.size();
}

int ExerciseBoundary()
{
	std::array<wchar_t, 32> name{};
	const DWORD length = ::GetEnvironmentVariableW(L"SAKURA_BOUNDED_PROCESS_TEST_ROLE", name.data(),
		static_cast<DWORD>(name.size()));
	if (length == 0 || length >= name.size()) return 4;
	const std::wstring_view role(name.data(), length);
	if (role == L"spawn") return SpawnGrandchild();
	if (role == L"failed") return 7;
	if (role == L"sleep") {
		::Sleep(kLifetimeMilliseconds);
		return 0;
	}
	if (role == L"stdout-limit" || role == L"stderr-limit") {
		const bool out = role == L"stdout-limit";
		std::array<char, 65536> payload;
		payload.fill(out ? 'o' : 'e');
		return WriteAll(out ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, { payload.data(), payload.size() }) ? 0 : 5;
	}
	if (role != L"echo" && role != L"pump") return 4;
	if (role == L"echo" && !WriteAll(STD_OUTPUT_HANDLE, "stdout:")) return 5;
	std::array<char, 16384> input{};
	for (;;) {
		DWORD read{};
		if (!::ReadFile(::GetStdHandle(STD_INPUT_HANDLE), input.data(), static_cast<DWORD>(input.size()), &read, nullptr)) {
			if (::GetLastError() != ERROR_BROKEN_PIPE) return 6;
			break;
		}
		if (!read) break;
		if (!WriteAll(STD_OUTPUT_HANDLE, { input.data(), read })) return 5;
	}
	if (role == L"echo" && !WriteAll(STD_ERROR_HANDLE, "stderr:owned-environment")) return 5;
	return 0;
}

} // namespace

int main(int argc, char* argv[])
{
	// Accept only the ASCII names supplied by the test, never output values.
	if (argc >= 3 && std::string_view(argv[1]) == "--require-absent") {
		for (int i = 2; i < argc; ++i) {
			if (::GetEnvironmentVariableA(argv[i], nullptr, 0) != 0
				|| ::GetLastError() != ERROR_ENVVAR_NOT_FOUND) return 9;
		}
		return 0;
	}
	if (argc != 2) return 4;
	const std::string_view role(argv[1]);
	if (role == "--boundary") return ExerciseBoundary();
	if (role != "--grandchild") return 4;
	::Sleep(kLifetimeMilliseconds);
	return 0;
}
