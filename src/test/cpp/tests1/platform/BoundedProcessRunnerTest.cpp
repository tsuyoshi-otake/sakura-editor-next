/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <gtest/gtest.h>

#include "platform/process/BoundedProcessRunner.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

namespace platform::process {
namespace {

constexpr wchar_t kChildRoleName[] = L"SAKURA_BOUNDED_PROCESS_TEST_ROLE";

std::wstring CurrentExecutable()
{
	std::wstring path(32768, L'\0');
	const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	path.resize(length);
	return path;
}

std::wstring CurrentDirectory()
{
	std::wstring path(32768, L'\0');
	const DWORD length = ::GetCurrentDirectoryW(static_cast<DWORD>(path.size()), path.data());
	path.resize(length);
	return path;
}

BoundedProcessRequest ChildRequest(std::wstring role)
{
	const auto executable = std::filesystem::path(CurrentExecutable()).replace_filename(L"bounded-process-test-child.exe");
	BoundedProcessRequest request(executable.wstring(), CurrentDirectory(), { L"--boundary" });
	request.SetEnvironmentOverrides({ { kChildRoleName, std::move(role) } });
	request.SetTimeoutMilliseconds(3000);
	return request;
}

std::string Bytes(const std::vector<std::uint8_t>& value)
{
	if (value.empty()) return {};
	return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

class RecordingObserver final : public IBoundedProcessOutputObserver {
public:
	explicit RecordingObserver(const bool accept = true) noexcept : m_accept(accept) {}
	bool OnOutput(const EBoundedProcessStream stream, const std::span<const std::uint8_t> bytes) override
	{
		auto& value = stream == EBoundedProcessStream::StandardOutput ? m_output : m_error;
		value.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return m_accept;
	}
	[[nodiscard]] const std::string& Output() const noexcept { return m_output; }
	[[nodiscard]] const std::string& Error() const noexcept { return m_error; }
private:
	bool m_accept{};
	std::string m_output, m_error;
};

} // namespace

TEST(BoundedProcessRunnerChild, ExercisesRequestedBoundary)
{
	// A valid role must run in the standalone child. A misspelled one must
	// fail immediately, never pass by doing nothing or entering the sleep role.
	auto request = ChildRequest(L"echo");
	request.SetStandardInput("probe");
	const auto echo = RunBoundedProcess(request, nullptr);
	ASSERT_EQ(EBoundedProcessStatus::Succeeded, echo.Status());
	EXPECT_EQ("stdout:probe", Bytes(echo.StandardOutput()));
	EXPECT_EQ("stderr:owned-environment", Bytes(echo.StandardError()));
	const auto invalid = RunBoundedProcess(ChildRequest(L"unknown"), nullptr);
	EXPECT_EQ(EBoundedProcessStatus::Failed, invalid.Status());
	EXPECT_EQ(4, invalid.ExitCode());
}

TEST(BoundedProcessRunner, QuotesArgumentsForCommandLineToArgvW)
{
	EXPECT_EQ(L"plain", QuoteWindowsArgument(L"plain"));
	EXPECT_EQ(L"\"\"", QuoteWindowsArgument(L""));
	EXPECT_EQ(L"\"two words\"", QuoteWindowsArgument(L"two words"));
	EXPECT_EQ(L"\"a\\\"b\"", QuoteWindowsArgument(L"a\"b"));
	EXPECT_EQ(L"\"C:\\space here\\\\\"", QuoteWindowsArgument(L"C:\\space here\\"));
}

TEST(BoundedProcessRunner, CapturesSeparatedStreamsAndClosesStandardInput)
{
	auto request = ChildRequest(L"echo");
	request.SetStandardInput("payload");
	const auto result = RunBoundedProcess(request, nullptr);

	ASSERT_EQ(EBoundedProcessStatus::Succeeded, result.Status());
	EXPECT_EQ(0, result.ExitCode());
	EXPECT_NE(std::string::npos, Bytes(result.StandardOutput()).find("stdout:payload"));
	EXPECT_NE(std::string::npos, Bytes(result.StandardError()).find("stderr:owned-environment"));
}

TEST(BoundedProcessRunner, PublishesLiveSeparatedChunksAndTerminatesWhenRejected)
{
	auto observer = std::make_shared<RecordingObserver>();
	auto request = ChildRequest(L"echo");
	request.SetStandardInput("observed");
	request.SetOutputObserver(observer);
	EXPECT_EQ(EBoundedProcessStatus::Succeeded, RunBoundedProcess(request, nullptr).Status());
	EXPECT_NE(std::string::npos, observer->Output().find("stdout:observed"));
	EXPECT_NE(std::string::npos, observer->Error().find("stderr:owned-environment"));

	auto rejecting = std::make_shared<RecordingObserver>(false);
	auto rejectedRequest = ChildRequest(L"echo");
	rejectedRequest.SetOutputObserver(rejecting);
	EXPECT_EQ(EBoundedProcessStatus::ObserverRejected,
		RunBoundedProcess(rejectedRequest, nullptr).Status());
}

namespace {

//! Signals the borrowed close event once the awaited reply has arrived.
class ClosingObserver final : public IBoundedProcessOutputObserver {
public:
	ClosingObserver(const HANDLE closeEvent, std::string marker) : m_closeEvent(closeEvent), m_marker(std::move(marker)) {}
	bool OnOutput(const EBoundedProcessStream stream, const std::span<const std::uint8_t> bytes) override
	{
		if (stream != EBoundedProcessStream::StandardOutput) return true;
		m_output.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		if (m_output.find(m_marker) != std::string::npos) (void)::SetEvent(m_closeEvent);
		return true;
	}
private:
	HANDLE m_closeEvent{};
	std::string m_marker;
	std::string m_output;
};

class GrandchildObserver final : public IBoundedProcessOutputObserver {
public:
	GrandchildObserver() = default;
	GrandchildObserver(const GrandchildObserver&) = delete;
	GrandchildObserver& operator=(const GrandchildObserver&) = delete;
	~GrandchildObserver() override
	{
		if (m_process == nullptr) return;
		// Clean up even if the runner regresses and leaves a descendant alive.
		if (::WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT) {
			(void)::TerminateProcess(m_process, ERROR_CANCELLED);
			(void)::WaitForSingleObject(m_process, 1000);
		}
		::CloseHandle(m_process);
	}

	bool OnOutput(EBoundedProcessStream stream, std::span<const std::uint8_t> bytes) override
	{
		if (stream != EBoundedProcessStream::StandardOutput || m_process != nullptr) return true;
		m_output.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		const auto end = m_output.find('\n');
		if (end == std::string::npos) return true;

		constexpr std::string_view marker = "grandchild-pid=";
		if (!m_output.starts_with(marker)) return false;
		DWORD processId{};
		const auto conversion = std::from_chars(m_output.data() + marker.size(), m_output.data() + end, processId);
		if (conversion.ec != std::errc{} || conversion.ptr != m_output.data() + end || processId == 0) {
			return false;
		}
		// Open the process while it is alive, so the final wait identifies the
		// same descendant even after it exits.
		m_process = ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, processId);
		return m_process != nullptr && ::WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT;
	}

	[[nodiscard]] HANDLE Process() const noexcept { return m_process; }

private:
	std::string m_output;
	HANDLE m_process{};
};

} // namespace

TEST(BoundedProcessRunner, HoldsStandardInputOpenUntilTheCloseEvent)
{
	const HANDLE closeEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ASSERT_NE(nullptr, closeEvent);
	// The pump echoes until EOF. It reaches EOF only after the observer has
	// seen the echo, so a request/response child is never cut off mid-reply.
	auto request = ChildRequest(L"pump");
	request.SetStandardInput("request-1");
	request.SetStandardInputCloseEvent(closeEvent);
	request.SetOutputObserver(std::make_shared<ClosingObserver>(closeEvent, "request-1"));
	const auto result = RunBoundedProcess(request, nullptr);
	EXPECT_EQ(EBoundedProcessStatus::Succeeded, result.Status());
	EXPECT_NE(std::string::npos, Bytes(result.StandardOutput()).find("request-1"));
	EXPECT_EQ(WAIT_OBJECT_0, ::WaitForSingleObject(closeEvent, 0));

	// Without the signal stdin stays open: the pump is still running well
	// after its echo, so the run ends by cancellation instead of at EOF, and
	// the writer is still joined. Waiting on the echo rather than on a fixed
	// deadline keeps this independent of how long the child takes to start.
	ASSERT_TRUE(::ResetEvent(closeEvent));
	const HANDLE echoed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	const HANDLE stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ASSERT_NE(nullptr, echoed);
	ASSERT_NE(nullptr, stop);
	auto held = ChildRequest(L"pump");
	held.SetStandardInput("held");
	held.SetStandardInputCloseEvent(closeEvent);
	held.SetOutputObserver(std::make_shared<ClosingObserver>(echoed, "held"));
	std::thread canceller([echoed, stop] {
		(void)::WaitForSingleObject(echoed, 20000);
		::Sleep(400);
		(void)::SetEvent(stop);
	});
	const auto heldResult = RunBoundedProcess(held, stop);
	canceller.join();
	EXPECT_EQ(EBoundedProcessStatus::Cancelled, heldResult.Status());
	EXPECT_EQ(WAIT_OBJECT_0, ::WaitForSingleObject(echoed, 0));
	EXPECT_NE(std::string::npos, Bytes(heldResult.StandardOutput()).find("held"));
	EXPECT_EQ(WAIT_TIMEOUT, ::WaitForSingleObject(closeEvent, 0));
	EXPECT_TRUE(::CloseHandle(echoed));
	EXPECT_TRUE(::CloseHandle(stop));
	EXPECT_TRUE(::CloseHandle(closeEvent));
}

TEST(BoundedProcessRunner, StreamsInputLargerThanThePipeWithoutDeadlock)
{
	auto request = ChildRequest(L"pump");
	const std::string payload(256u * 1024u, 'p');
	request.SetStandardInput(payload);
	const auto result = RunBoundedProcess(request, nullptr);

	ASSERT_EQ(EBoundedProcessStatus::Succeeded, result.Status());
	EXPECT_NE(std::string::npos, Bytes(result.StandardOutput()).find(payload));
}

TEST(BoundedProcessRunner, TerminatesOnEitherStreamBudget)
{
	for (const auto role : { L"stdout-limit", L"stderr-limit" }) {
		auto request = ChildRequest(role);
		request.SetMaximumStandardOutputBytes(1024);
		request.SetMaximumStandardErrorBytes(1024);
		const auto result = RunBoundedProcess(request, nullptr);
		EXPECT_EQ(EBoundedProcessStatus::OutputLimitExceeded, result.Status()) << Bytes(result.StandardError());
	}
}

TEST(BoundedProcessRunner, ReportsNonzeroExitCode)
{
	const auto result = RunBoundedProcess(ChildRequest(L"failed"), nullptr);
	EXPECT_EQ(EBoundedProcessStatus::Failed, result.Status());
	EXPECT_EQ(7, result.ExitCode());
}

TEST(BoundedProcessRunner, DistinguishesTimeoutAndCancellation)
{
	auto timeoutRequest = ChildRequest(L"sleep");
	timeoutRequest.SetTimeoutMilliseconds(100);
	EXPECT_EQ(EBoundedProcessStatus::TimedOut, RunBoundedProcess(timeoutRequest, nullptr).Status());

	HANDLE stop = ::CreateEventW(nullptr, TRUE, TRUE, nullptr);
	ASSERT_NE(nullptr, stop);
	auto cancelRequest = ChildRequest(L"sleep");
	const auto cancelled = RunBoundedProcess(cancelRequest, stop);
	::CloseHandle(stop);
	EXPECT_EQ(EBoundedProcessStatus::Cancelled, cancelled.Status());
}

TEST(BoundedProcessRunner, TimeoutOwnsAndTerminatesTheChildProcessTree)
{
	auto request = ChildRequest(L"spawn");
	auto observer = std::make_shared<GrandchildObserver>();
	request.SetOutputObserver(observer);
	request.SetTimeoutMilliseconds(1800);
	const auto result = RunBoundedProcess(request, nullptr);
	ASSERT_EQ(EBoundedProcessStatus::TimedOut, result.Status())
		<< "exit code=" << result.ExitCode() << " stdout=" << Bytes(result.StandardOutput())
		<< " stderr=" << Bytes(result.StandardError());
	ASSERT_NE(nullptr, observer->Process()) << Bytes(result.StandardOutput());
	EXPECT_EQ(WAIT_OBJECT_0, ::WaitForSingleObject(observer->Process(), 1000));
}

TEST(BoundedProcessRunner, BuildsTheEnvironmentBlockInASingleAllocation)
{
	// The block may carry a secret override (GH_TOKEN), so it is built in one
	// allocation: every reallocation would free an older, unscrubbed copy.
	const std::vector<std::pair<std::wstring, std::wstring>> overrides{
		{ L"SAKURA_BPR_B6C_FIRST", L"one" },
		{ L"SAKURA_BPR_B6C_SECOND", L"two" },
	};
	const auto block = detail::BuildEnvironmentBlock(overrides, {});
	EXPECT_EQ(block.capacity(), block.size());

	std::vector<std::wstring> entries;
	for (std::size_t offset = 0; offset + 1 < block.size();) {
		const std::wstring_view entry(block.data() + offset);
		if (entry.empty()) break;
		entries.emplace_back(entry);
		offset += entry.size() + 1;
	}
	const auto first = std::ranges::find(entries, L"SAKURA_BPR_B6C_FIRST=one");
	const auto second = std::ranges::find(entries, L"SAKURA_BPR_B6C_SECOND=two");
	ASSERT_NE(entries.end(), first);
	ASSERT_NE(entries.end(), second);
	EXPECT_LT(first, second) << L"entries stay sorted case-insensitively";
	ASSERT_GE(block.size(), 2U);
	EXPECT_EQ(L'\0', block[block.size() - 1]);
	EXPECT_EQ(L'\0', block[block.size() - 2]) << L"the block ends in a double NUL";
}

TEST(BoundedProcessRunner, HandsSensitiveStandardOutputToTheCallerWithoutACopy)
{
	// The flag exists so a secret-bearing stream (gh auth token) is captured
	// into one preallocated, scrubbed buffer rather than copied and freed.
	auto request = ChildRequest(L"echo");
	request.SetStandardInput("secret-marker");
	request.SetMaximumStandardOutputBytes(4096);
	request.SetSensitiveStandardOutput(true);
	auto result = RunBoundedProcess(request, nullptr);

	ASSERT_EQ(EBoundedProcessStatus::Succeeded, result.Status());
	auto output = result.TakeStandardOutput();
	EXPECT_NE(std::string::npos, Bytes(output).find("stdout:secret-marker"));
	EXPECT_TRUE(result.StandardOutput().empty()) << L"the result no longer owns the bytes";
	EXPECT_EQ(4096U, output.capacity())
		<< L"the runner reserved the full limit before reading, so no reallocation happened";
}

TEST(BoundedProcessRunner, RejectsMalformedRequestsBeforeLaunch)
{
	auto request = ChildRequest(L"echo");
	EXPECT_TRUE(IsExecutableBoundedProcessRequest(request));
	request.SetEnvironmentOverrides({ { L"BAD=NAME", L"value" } });
	EXPECT_FALSE(IsExecutableBoundedProcessRequest(request));
	EXPECT_EQ(EBoundedProcessStatus::InvalidRequest, RunBoundedProcess(request, nullptr).Status());

	BoundedProcessRequest missing(L"C:\\missing\\not-a-tool.exe", CurrentDirectory(), { L"arg" });
	EXPECT_EQ(EBoundedProcessStatus::LaunchFailed, RunBoundedProcess(missing, nullptr).Status());
}

TEST(BoundedProcessRunner, RefusesAnEnvironmentChangeListOneNameBeyondTheBound)
{
	auto request = ChildRequest(L"echo");
	std::vector<std::wstring> removals;
	// Overrides and removals share the bound; the request's own role override
	// is one of the counted entries.
	for (std::size_t index = request.EnvironmentOverrides().size();
		index < kMaximumBoundedProcessEnvironmentOverrides; ++index) {
		removals.push_back(L"SAKURA_BPR_UNUSED_" + std::to_wstring(index));
	}
	request.SetEnvironmentRemovals(removals);
	EXPECT_TRUE(IsExecutableBoundedProcessRequest(request));
	removals.push_back(L"SAKURA_BPR_ONE_TOO_MANY");
	request.SetEnvironmentRemovals(std::move(removals));
	EXPECT_FALSE(IsExecutableBoundedProcessRequest(request));
	EXPECT_EQ(EBoundedProcessStatus::InvalidRequest, RunBoundedProcess(request, nullptr).Status());
}

} // namespace platform::process
