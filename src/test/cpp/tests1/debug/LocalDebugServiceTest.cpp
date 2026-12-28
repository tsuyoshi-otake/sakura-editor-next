/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "debug/dap/ILocalDebugAdapter.h"
#include "debug/runtime/LocalDebugLaunch.h"
#include "debug/runtime/LocalDebugService.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>

namespace debug::runtime {
namespace {

using Value = platform::serialization::JsoncValue;
using State = LocalDebugState;

launch::LaunchConfiguration Sample(std::wstring name = L"Sample", Value::Object fields = {})
{
	fields.insert_or_assign(L"program", Value(std::wstring(L"${workspaceFolder}/probe.py")));
	return { std::move(name), L"debugpy", L"launch", std::move(fields) };
}

struct Wire {
	dap::CDapProtocolCodec codec{};
	std::vector<dap::DapMessage> sent{};
	std::string data{};
	std::uint64_t sequence{};
	int closed{};
	bool online{ true };
	bool available{ true };

	void Receive(const dap::DapMessage& message)
	{
		std::string frame;
		ASSERT_TRUE(codec.Encode(message, frame).Succeeded());
		data += frame;
	}

	void Event(const std::string& name, const std::string& body = "{}")
	{
		Receive(dap::DapEvent{ ++sequence, name, body });
	}

	const dap::DapRequest* Last(const std::string& name) const
	{
		for (auto item = sent.rbegin(); item != sent.rend(); ++item) {
			const auto* request = std::get_if<dap::DapRequest>(&*item);
			if (request && request->Command() == name) return request;
		}
		return nullptr;
	}

	void Reply(const std::string& name, const std::string& body = "{}", const std::string& error = {})
	{
		const auto* request = Last(name);
		ASSERT_NE(nullptr, request) << name;
		Receive(dap::DapResponse{ ++sequence, request->Sequence(), error.empty(), name, error, body });
	}
};

class Adapter final : public dap::ILocalDebugAdapter {
public:
	explicit Adapter(std::shared_ptr<Wire> wire) : m_wire(std::move(wire)) {}
	bool Start() override { return m_wire->available; }
	std::wstring Error() const override { return m_wire->available ? L"connection lost" : L"debugpy missing"; }
	bool Poll(std::string& bytes) override
	{
		bytes = std::exchange(m_wire->data, {});
		return m_wire->online;
	}
	bool Send(std::string_view bytes) noexcept override
	{
		return m_wire->online && m_wire->codec.Feed(bytes, m_wire->sent).Succeeded();
	}
	void Close() noexcept override { ++m_wire->closed; }
private:
	std::shared_ptr<Wire> m_wire;
};

class LocalDebugServiceTest : public ::testing::Test {
protected:
	std::shared_ptr<Wire> wire = std::make_shared<Wire>();
	LocalDebugService service{ [this] { return std::make_unique<Adapter>(wire); } };
	const std::wstring root = LR"(C:\sample)";
	const std::wstring path = root + LR"(\probe.py)";

	void Initialize()
	{
		ASSERT_EQ(State::Starting, service.State());
		ASSERT_NE(nullptr, wire->Last("initialize"));
		EXPECT_EQ(nullptr, wire->Last("launch"));
		wire->Reply("initialize", R"({"supportsConfigurationDoneRequest":true})");
		ASSERT_TRUE(service.Poll());
		ASSERT_NE(nullptr, wire->Last("launch"));
		EXPECT_EQ(nullptr, wire->Last("configurationDone"));
		wire->Event("initialized");
		service.Poll();
	}

	void Pause()
	{
		ASSERT_NE(nullptr, wire->Last("configurationDone"));
		wire->Reply("configurationDone");
		wire->Reply("launch");
		wire->Event("stopped", R"({"reason":"breakpoint","threadId":7})");
		ASSERT_TRUE(service.Poll());
		ASSERT_EQ(State::Paused, service.State());
		wire->Reply("stackTrace", R"({"stackFrames":[{"id":0,"name":"main","line":3,"source":{"path":"C:\\sample\\probe.py"}},{"id":2,"name":"caller","line":1}]})");
		ASSERT_TRUE(service.Poll());
		ASSERT_EQ(0, service.Snapshot().activeFrameId);
	}
};

TEST_F(LocalDebugServiceTest, ResolvesFolderFileAndArgumentsWithoutAllowingAdapterOverride)
{
	Value::Object fields;
	fields[L"args"] = Value(Value::Array{ Value(std::wstring(L"${file}")), Value(std::wstring(L"a\"b\tc")) });
	const auto input = Sample(L"Sample", fields);
	std::wstring error;
	const auto launch = ResolveLocalDebugLaunch(input, root, path, error);
	ASSERT_TRUE(launch);
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(launch->arguments);
	ASSERT_TRUE(parsed.Succeeded());
	const auto& object = std::get<Value::Object>(parsed.Document()->Value());
	EXPECT_EQ(path, std::get<std::wstring>(object.at(L"program").Value()));
	EXPECT_EQ(root, std::get<std::wstring>(object.at(L"cwd").Value()));
	EXPECT_EQ(L"internalConsole", std::get<std::wstring>(object.at(L"console").Value()));
	const auto& args = std::get<Value::Array>(object.at(L"args").Value());
	ASSERT_EQ(2u, args.size());
	EXPECT_EQ(path, std::get<std::wstring>(args[0].Value()));
	EXPECT_EQ(L"a\"b\tc", std::get<std::wstring>(args[1].Value()));
	EXPECT_FALSE(service.Start(input, root, L""));
	fields[L"python"] = Value(std::wstring(L"workspace.exe"));
	EXPECT_FALSE(ResolveLocalDebugLaunch(Sample(L"Sample", fields), root, path, error));
	EXPECT_EQ(L"Unsupported debugpy launch property: python", error);
	EXPECT_FALSE(service.Start(Sample(L"Sample", std::move(fields)), root, path));
	EXPECT_TRUE(wire->sent.empty());
	EXPECT_FALSE(service.NeedsPolling());
}

TEST_F(LocalDebugServiceTest, BreakpointStackScopeInspectionAndContinueUseTheStoppedFrame)
{
	ASSERT_TRUE(service.ToggleBreakpoint(path, 3));
	ASSERT_TRUE(service.Start(Sample(), root, path));
	EXPECT_TRUE(service.NeedsPolling());
	Initialize();
	EXPECT_EQ(nullptr, wire->Last("configurationDone"));
	ASSERT_NE(nullptr, wire->Last("setBreakpoints"));
	EXPECT_NE(std::string::npos, wire->Last("setBreakpoints")->ArgumentsJson()->find(R"("line":3)"));
	wire->Reply("setBreakpoints", R"({"breakpoints":[{"verified":true}]})");
	service.Poll();
	Pause();
	auto snapshot = service.Snapshot();
	ASSERT_EQ(1u, snapshot.breakpoints.size());
	EXPECT_TRUE(snapshot.breakpoints.front().verified);
	ASSERT_EQ(2u, snapshot.frames.size());
	EXPECT_EQ(path, snapshot.frames.front().path);
	wire->Reply("scopes", R"({"scopes":[{"name":"Locals","variablesReference":2}]})");
	service.Poll();
	wire->Reply("variables", R"({"variables":[{"name":"x","value":"41"}]})");
	service.Poll();
	snapshot = service.Snapshot();
	ASSERT_EQ(1u, snapshot.variables.size());
	EXPECT_EQ(L"41", snapshot.variables[0].value);
	ASSERT_TRUE(service.SelectFrame(2));
	ASSERT_TRUE(service.Continue());
	EXPECT_FALSE(service.Continue());
	wire->Event("continued");
	wire->Reply("continue");
	wire->Reply("scopes", R"({"scopes":[{"name":"Old","variablesReference":55}]})");
	service.Poll();
	EXPECT_EQ(State::Running, service.State());
	EXPECT_TRUE(service.Snapshot().variables.empty());
	ASSERT_TRUE(service.ToggleBreakpoint(path, 3));
	EXPECT_NE(std::string::npos, wire->Last("setBreakpoints")->ArgumentsJson()->find(R"("breakpoints":[])"));
	ASSERT_TRUE(service.Stop());
	wire->Reply("disconnect");
	service.Poll();
	EXPECT_FALSE(service.NeedsPolling());
	EXPECT_EQ(1, wire->closed);
}

TEST_F(LocalDebugServiceTest, IndependentConsolesRetainResultsAndFinalizePendingEvaluationsOnDisconnect)
{
	ASSERT_TRUE(service.Start(Sample(), root, path));
	Initialize();
	Pause();
	wire->Event("output", R"({"category":"stdout","output":"first output\n"})");
	ASSERT_TRUE(service.Evaluate(L"x+1"));
	wire->Reply("evaluate", R"({"result":"42"})");
	service.Poll();
	ASSERT_TRUE(service.Evaluate(L"unknown"));
	wire->Reply("evaluate", "{}", "NameError");
	service.Poll();
	const auto first = service.Snapshot();
	ASSERT_EQ(2u, first.history.size());
	EXPECT_NE(std::wstring::npos, first.transcript.find(L"42"));
	EXPECT_NE(std::wstring::npos, first.transcript.find(L"NameError"));
	ASSERT_TRUE(service.Evaluate(L"pending"));
	auto previous = wire;
	wire = std::make_shared<Wire>();
	ASSERT_TRUE(service.Start(Sample(L"Other"), root, path));
	Initialize();
	Pause();
	const auto other = service.Snapshot().activeSessionId;
	ASSERT_NE(first.activeSessionId, other);
	EXPECT_FALSE(service.SelectSession(0));
	EXPECT_EQ(other, service.Snapshot().activeSessionId);
	previous->online = false;
	wire->Event("output", R"({"category":"stderr","output":"second output\n"})");
	service.Poll();
	EXPECT_EQ(L"second output\n", service.Snapshot().transcript);
	EXPECT_TRUE(service.Snapshot().history.empty());
	EXPECT_EQ(1, previous->closed);
	ASSERT_TRUE(service.SelectSession(first.activeSessionId));
	EXPECT_EQ(State::Failed, service.State());
	EXPECT_EQ(0u, service.Snapshot().pendingEvaluations);
	EXPECT_NE(std::wstring::npos, service.Snapshot().transcript.find(L"cancelled"));
	previous->Reply("evaluate", R"({"result":"late"})");
	service.Poll();
	EXPECT_EQ(std::wstring::npos, service.Snapshot().transcript.find(L"late"));
	EXPECT_TRUE(service.SelectSession(other));
	EXPECT_EQ(L"second output\n", service.Snapshot().transcript);
	service.Shutdown();
	EXPECT_EQ(1, wire->closed);
	EXPECT_FALSE(service.NeedsPolling());
}

TEST_F(LocalDebugServiceTest, FailureAndCancellationReleaseEachSessionBeforeRestart)
{
	wire->available = false;
	EXPECT_FALSE(service.Start(Sample(), root, path));
	EXPECT_EQ(State::Failed, service.State());
	EXPECT_EQ(L"debugpy missing", service.Snapshot().diagnostic);
	EXPECT_EQ(1, wire->closed);
	wire = std::make_shared<Wire>();
	ASSERT_TRUE(service.Restart());
	wire->Reply("initialize", "{}", "bad handshake");
	service.Poll();
	EXPECT_EQ(State::Failed, service.State());
	EXPECT_EQ(1, wire->closed);
	wire = std::make_shared<Wire>();
	ASSERT_TRUE(service.Restart());
	EXPECT_TRUE(service.Stop());
	EXPECT_EQ(1, wire->closed);
	EXPECT_EQ(State::Ended, service.State());
	EXPECT_FALSE(service.NeedsPolling());
}

TEST(LocalDebugServiceLive, PythonAdapterStopsInspectsEvaluatesAndContinues)
{
	wchar_t python[32768]{};
	const auto length = ::GetEnvironmentVariableW(L"SAKURA_DEBUGPY_TEST_PYTHON", python, static_cast<DWORD>(std::size(python)));
	if (!length) GTEST_SKIP() << "Set SAKURA_DEBUGPY_TEST_PYTHON to an isolated Python with debugpy.";
	ASSERT_LT(length, std::size(python));
	const auto directory = std::filesystem::temp_directory_path() /
		(L"sakura-debugpy-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
	ASSERT_TRUE(std::filesystem::create_directory(directory));
	const auto path = directory / L"probe.py";
	struct Cleanup {
		const std::filesystem::path& file;
		~Cleanup()
		{
			std::error_code error;
			std::filesystem::remove(file, error);
			EXPECT_FALSE(error) << error.message();
			// Windows can still hold a directory handle briefly after the job is empty.
			using namespace std::chrono_literals;
			const auto deadline = std::chrono::steady_clock::now() + 1s;
			auto delay = 5ms;
			const auto folder = file.parent_path();
			while (!std::filesystem::remove(folder, error)) {
				if (error != std::error_code(ERROR_SHARING_VIOLATION, std::system_category())) break;
				const auto now = std::chrono::steady_clock::now();
				if (now >= deadline) break;
				const auto jitter = std::chrono::milliseconds(::GetCurrentThreadId() % 5);
				std::this_thread::sleep_until((std::min)(deadline, now + delay + jitter));
				delay = (std::min)(delay * 2, 80ms);
			}
			EXPECT_FALSE(error) << error.message();
		}
	} cleanup{ path };
	{
		std::ofstream source(path, std::ios::binary);
		source << "x = 41\nprint('before breakpoint', flush=True)\nprint('after breakpoint', x, flush=True)\n";
		source.close();
		ASSERT_TRUE(source.good());
	}
	LocalDebugService service{ std::wstring(python) };
	ASSERT_TRUE(service.ToggleBreakpoint(path.native(), 3));
	ASSERT_TRUE(service.Start(Sample(), directory.native(), path.native()));
	auto until = [&](auto ready) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
		do {
			service.Poll();
			const auto current = service.Snapshot();
			if (ready(current)) return true;
			if (!service.NeedsPolling()) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		} while (std::chrono::steady_clock::now() < deadline);
		return false;
	};
	ASSERT_TRUE(until([](const auto& state) {
		return state.state == State::Paused && !state.frames.empty() &&
			std::ranges::any_of(state.variables, [](const auto& variable) {
				return variable.name == L"x" && variable.value == L"41";
			});
	})) << service.Snapshot().transcript;
	const auto paused = service.Snapshot();
	EXPECT_EQ(3, paused.frames.front().line);
	EXPECT_NE(std::wstring::npos, paused.transcript.find(L"before breakpoint"));
	ASSERT_TRUE(service.Evaluate(L"x + 1"));
	ASSERT_TRUE(until([](const auto& state) {
		return state.pendingEvaluations == 0 && state.transcript.find(L"42") != std::wstring::npos;
	})) << service.Snapshot().transcript;
	ASSERT_TRUE(service.Continue());
	ASSERT_TRUE(until([](const auto& state) { return state.state == State::Ended; })) << service.Snapshot().transcript;
	EXPECT_NE(std::wstring::npos, service.Snapshot().transcript.find(L"after breakpoint"));
	EXPECT_FALSE(service.NeedsPolling());
}

} // namespace
} // namespace debug::runtime
