/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "debug/dap/DebugAdapterProcess.h"

#include <chrono>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace {
using namespace debug::dap;
using namespace std::chrono_literals;

std::wstring TestPython()
{
	constexpr auto name = L"SAKURA_DEBUGPY_TEST_PYTHON";
	const DWORD length = ::GetEnvironmentVariableW(name, nullptr, 0);
	if (!length) return {};
	std::wstring value(length, L'\0');
	if (::GetEnvironmentVariableW(name, value.data(), length) != length - 1) return {};
	value.resize(length - 1);
	return value;
}

TEST(DebugAdapterProcess, ClosedTransportRejectsStaleInputAndOutput)
{
	DebugAdapterProcess adapter;
	std::string bytes = "stale";
	EXPECT_FALSE(adapter.Poll(bytes));
	EXPECT_TRUE(bytes.empty());
	EXPECT_FALSE(adapter.Send("late request"));
	adapter.Close();
	adapter.Close();
	EXPECT_FALSE(adapter.Poll(bytes));
}

TEST(DebugAdapterProcess, InvalidExplicitInterpreterNeverFallsBackToPathOrWorkingDirectory)
{
	DebugAdapterProcess adapter;
	EXPECT_FALSE(adapter.Start(L"python.exe"));
	EXPECT_FALSE(adapter.Start(L".\\python.exe"));
	EXPECT_FALSE(adapter.Start(L"C:python.exe"));
	EXPECT_FALSE(adapter.Start(L"C:\\Windows\\System32\\cmd.exe"));
	EXPECT_FALSE(adapter.Start(std::wstring(L"C:\\python.exe") + L'\0' + L" -c print(1)"));
	ASSERT_FALSE(adapter.Error().empty());
	adapter.Close();
	EXPECT_FALSE(adapter.Error().empty());
	std::string bytes;
	EXPECT_FALSE(adapter.Poll(bytes));
	EXPECT_FALSE(adapter.Send("initialize"));
}

TEST(DebugAdapterProcess, DebugpyRespondsOverPrivateStdioAcrossRestarts)
{
	const auto python = TestPython();
	if (python.empty()) GTEST_SKIP() << "Set SAKURA_DEBUGPY_TEST_PYTHON to an isolated Python with debugpy.";
	DebugAdapterProcess adapter(python);
	for (unsigned generation = 1; generation <= 2; ++generation) {
		ASSERT_TRUE(adapter.Start()) << adapter.Error();
		EXPECT_FALSE(adapter.Start());
		EXPECT_TRUE(adapter.Error().empty());
		const std::string body = "{\"seq\":" + std::to_string(generation) +
			R"(,"type":"request","command":"initialize","arguments":{"adapterID":"debugpy","padding":")" +
			std::string(128 * 1024, 'x') + "\"}}";
		// The request exceeds the pipe buffer and must survive asynchronous
		// completion after the caller has discarded its temporary frame.
		ASSERT_TRUE(adapter.Send("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body));
		CDapProtocolCodec codec;
		const auto deadline = std::chrono::steady_clock::now() + 15s;
		bool initialized = false;
		std::string bytes;
		while (!initialized && std::chrono::steady_clock::now() < deadline) {
			ASSERT_TRUE(adapter.Poll(bytes)) << adapter.Error();
			if (bytes.empty()) {
				std::this_thread::sleep_for(10ms);
				continue;
			}
			std::vector<DapMessage> messages;
			ASSERT_TRUE(codec.Feed(bytes, messages).Succeeded());
			for (const auto& message : messages) {
				if (const auto* response = std::get_if<DapResponse>(&message)) {
					EXPECT_EQ(generation, response->RequestSequence());
					EXPECT_EQ("initialize", response->Command());
					EXPECT_TRUE(response->Success());
					initialized = true;
				}
			}
		}
		ASSERT_TRUE(initialized);
		adapter.Close();
		EXPECT_FALSE(adapter.Poll(bytes));
		EXPECT_TRUE(bytes.empty());
	}
}

TEST(DebugAdapterProcess, ClosingWithAnOutstandingWriteAndOverflowAreTerminal)
{
	const auto python = TestPython();
	if (python.empty()) GTEST_SKIP() << "Set SAKURA_DEBUGPY_TEST_PYTHON to an isolated Python with debugpy.";
	DebugAdapterProcess adapter;
	ASSERT_TRUE(adapter.Start(python)) << adapter.Error();
	const auto started = std::chrono::steady_clock::now();
	ASSERT_TRUE(adapter.Send(std::string(512 * 1024, 'a')));
	adapter.Close();
	EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
	EXPECT_FALSE(adapter.Send("stale"));
	ASSERT_TRUE(adapter.Start(python));
	EXPECT_FALSE(adapter.Send(std::string(2 * 1024 * 1024, 'x')));
	EXPECT_FALSE(adapter.Error().empty());
	std::string bytes;
	EXPECT_FALSE(adapter.Poll(bytes));
	adapter.Close();
}
} // namespace
