/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "RemoteLiveFixture.h"
#include "remote/terminal/RemoteTerminalBackend.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>

namespace {

using namespace remote;
using namespace remote::test;
using namespace terminal;
using namespace std::chrono_literals;

RemoteSessionSnapshot BoundProject()
{
	RemoteSessionSnapshot snapshot;
	snapshot.state = RemoteSessionState::Ready;
	snapshot.epoch = 2;
	snapshot.sessionId = L"first-session";
	snapshot.options = { RemoteKind::Wsl, L"Ubuntu", L"/work" };
	snapshot.canonicalPath = snapshot.options.workspace;
	using Json = remote::RemoteObject::mapped_type;
	snapshot.hello = { { L"user", Json(std::wstring(L"account")) }, { L"uid", Json(std::int64_t{ 1000 }) },
		{ L"machineId", Json(std::wstring(64, L'a')) } };
	snapshot.folder = { { L"path", Json(snapshot.canonicalPath) }, { L"device", Json(std::int64_t{ 1 }) },
		{ L"inode", Json(std::int64_t{ 12 }) } };
	return snapshot;
}

TerminalLaunchOptions LinuxOptions()
{
	TerminalLaunchOptions launch{ L"/bin/bash", {}, {}, { 80, 24 } };
	return launch;
}

bool WaitRunning(const RemoteTerminalStatus& status, std::chrono::seconds timeout = 3s)
{
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	while (status.phase == RemoteTerminalPhase::Starting && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(5ms);
	return status.phase == RemoteTerminalPhase::Running;
}

struct Scenario {
	bool changedRoot{};
	bool loseAck{};
	bool invalidOutput{};
	bool signalled{};
	bool supportsTasks{ true };
	bool rejectTask{};
	bool loseTaskAck{};
	std::string taskRequest{};
	std::atomic_uint taskLaunches{};
	std::atomic_bool pauseStartup{};
	std::atomic_uint launches{};
	std::atomic_uint inputOffers{};
	std::atomic_uint closed{};
	std::atomic_bool resized{};
};

class Channel final : public IRemoteTransport {
public:
	explicit Channel(std::shared_ptr<Scenario> test) : m_test(std::move(test)) {}

	RemoteTransportResult Open(const RemoteConnectionOptions&, std::stop_token stop,
		RemoteDeadline deadline) override
	{
		while (m_test->pauseStartup && !stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(5ms);
		if (stop.stop_requested()) return { L"cancelled", {}, {} };
		return {};
	}

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token, RemoteDeadline) override
	{
		auto success = [&](const std::string& value) {
			return RemoteTransportResult{ {}, {}, R"({"v":1,"id":)" + std::to_string(++m_id)
				+ R"(,"ok":true,"result":)" + value + "}\n" };
		};
		if (frame.find("\"hello\"") != frame.npos)
			return success(std::string(R"({"os":"Linux","agentVersion":1,"sessionId":"new-agent","maxChunkBytes":393216,)")
				+ R"("user":"account","uid":1000,"machineId":")" + std::string(64, 'a')
				+ R"(","capabilities":["openFolder","terminalOpen","terminalIo","terminalClose")"
				+ (m_test->supportsTasks ? R"(,"terminalTaskOpen","terminalTransferBegin","terminalTransferChunk","terminalTransferCommit","terminalTransferAbort","terminalTransferPaste")" : "")
				+ "]}");
		if (frame.find("\"openFolder\"") != frame.npos)
			return success(std::string(R"({"path":"/work","version":"v2","device":1,"inode":)")
				+ (m_test->changedRoot ? "99}" : "12}"));
		if (frame.find("\"terminalTaskOpen\"") != frame.npos) {
			m_test->taskRequest = frame;
			++m_test->taskLaunches;
			if (m_test->loseTaskAck) return { L"disconnected", {}, {} };
			if (m_test->rejectTask) return { {}, {},
				R"({"v":1,"id":3,"ok":false,"error":{"code":"launch_failed","message":"Rejected"}})" "\n" };
			return success(R"({"running":true})");
		}
		if (frame.find("\"terminalOpen\"") != frame.npos) {
			++m_test->launches;
			return success(R"({"running":true})");
		}
		if (frame.find("\"terminalClose\"") != frame.npos)
			return success(R"({"data":"","accepted":0,"eof":true,"exited":true,"code":0,"signal":1})");
		if (frame.find("\"terminalIo\"") == frame.npos) return { L"unknown", {}, {} };
		if (frame.find("\"columns\":130") != frame.npos && frame.find("\"rows\":44") != frame.npos)
			m_test->resized = true;
		if (m_test->invalidOutput)
			return success(R"({"data":"xx","accepted":0,"eof":false,"exited":false,"code":0,"signal":0})");
		if (frame.find("\"input\":\"00ff03\"") != frame.npos) {
			++m_test->inputOffers;
			if (m_test->loseAck) return { L"disconnected", {}, {} };
			if (m_test->signalled)
				return success(R"({"data":"","accepted":3,"eof":true,"exited":true,"code":0,"signal":9})");
			return success(R"({"data":"001be697a5ff","accepted":3,"eof":true,"exited":true,"code":7,"signal":0})");
		}
		std::this_thread::sleep_for(5ms);
		return success(R"({"data":"","accepted":0,"eof":false,"exited":false,"code":0,"signal":0})");
	}

	RemoteTransportResult CheckIdle() override { return {}; }
	bool Close() noexcept override { ++m_test->closed; return true; }

private:
	std::shared_ptr<Scenario> m_test;
	int m_id = 0;
};

struct Harness {
	const std::shared_ptr<Scenario> test = std::make_shared<Scenario>();
	const std::shared_ptr<RemoteTerminalStatus> status = std::make_shared<RemoteTerminalStatus>();
	std::unique_ptr<ITerminalBackend> backend{};

	explicit Harness(decltype(&CreateRemoteTerminalBackend) create = CreateRemoteTerminalBackend)
		: backend(create(BoundProject(), status, [scenario = test] { return std::make_unique<Channel>(scenario); })) {}
};

constexpr std::array<std::uint8_t, 3> kBytes{ 0, 0xff, 3 };

TerminalLaunchOptions TaskOptions()
{
	auto launch = LinuxOptions();
	launch.SetCommand(L"./bin/test", launch.Arguments());
	launch.SetContext(L"/work/sub dir", launch.InitialSize());
	return launch;
}

TEST(RemoteTerminalBackendTest, TaskUsesOneTypedExecAndDisablesFileTransfer)
{
	Harness h(CreateRemoteTaskBackend);
	ASSERT_TRUE(h.backend);
	auto launch = TaskOptions();
	launch.SetCommand(launch.ExecutablePath(), { L"", L"$HOME;* ' \"\\\n\t", L"\u65e5" });
	launch.ReplaceEnvironment({ { L"Path", L"quoted \"value\"" }, { L"PATH", L"/bin" },
		{ L"empty", L"" }, { L"delete", std::nullopt } });
	EXPECT_TRUE(IsValidRemoteTaskLaunch(launch, L"/work"));
	EXPECT_TRUE(IsValidRemoteTaskLaunch(launch, L"/"));
	EXPECT_FALSE(IsValidRemoteTaskLaunch(launch, L""));
	EXPECT_FALSE(IsValidRemoteTaskLaunch(launch, L"/Work"));
	ASSERT_TRUE(h.backend->Start(launch).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	EXPECT_FALSE(h.backend->Start(launch).succeeded);
	EXPECT_FALSE(h.status->transfer.Capture().Available());
	EXPECT_TRUE(h.backend->Resize({ 130, 44 }).succeeded);
	EXPECT_EQ(TerminalBackendWriteStatus::Completed, h.backend->WriteInput(kBytes).status);
	const auto outcome = h.backend->WaitForExit(3s);
	ASSERT_EQ(TerminalBackendExitStatus::Exited, outcome.status);
	EXPECT_EQ(7U, outcome.exitCode);
	EXPECT_EQ(0U, h.status->signal.load());
	EXPECT_EQ(0U, h.status->errorCode.load());
	EXPECT_TRUE(h.test->resized.load());
	EXPECT_EQ(1U, h.test->taskLaunches.load());
	EXPECT_EQ(0U, h.test->launches.load());
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(h.test->taskRequest);
	ASSERT_TRUE(parsed.Succeeded());
	const auto& object = std::get<RemoteObject>(parsed.Document()->Value());
	const auto& params = std::get<RemoteObject>(object.at(L"params").Value());
	ASSERT_EQ(6U, params.size());
	EXPECT_EQ(24, std::get<std::int64_t>(params.at(L"rows").Value()));
	EXPECT_EQ(80, std::get<std::int64_t>(params.at(L"columns").Value()));
	EXPECT_EQ(launch.ExecutablePath(), std::get<std::wstring>(params.at(L"executable").Value()));
	EXPECT_EQ(launch.WorkingDirectory(), std::get<std::wstring>(params.at(L"cwd").Value()));
	EXPECT_EQ(LR"(["","$HOME;* ' \"\\\u000a\u0009",")" L"\u65e5\"]",
		std::get<std::wstring>(params.at(L"arguments").Value()));
	constexpr auto expectedEnvironment = LR"({"Path":"quoted \"value\"","PATH":"/bin","empty":"","delete":null})";
	EXPECT_EQ(expectedEnvironment,
		std::get<std::wstring>(params.at(L"environment").Value()));
}

TEST(RemoteTerminalBackendTest, TaskPreservesSignalAndExplicitShellArguments)
{
	Harness h(CreateRemoteTaskBackend);
	h.test->signalled = true;
	ASSERT_TRUE(h.backend);
	auto launch = LinuxOptions();
	launch.SetContext(L"/work", launch.InitialSize());
	launch.SetCommand(launch.ExecutablePath(), { L"-c", L"printf '%s' 'literal text'" });
	ASSERT_TRUE(h.backend->Start(launch).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	EXPECT_EQ(TerminalBackendWriteStatus::Completed, h.backend->WriteInput(kBytes).status);
	const auto exit = h.backend->WaitForExit(3s);
	ASSERT_EQ(TerminalBackendExitStatus::Exited, exit.status);
	EXPECT_EQ(137U, exit.exitCode);
	EXPECT_EQ(9U, h.status->signal.load());
	EXPECT_TRUE(h.status->stopConfirmed.load());
	EXPECT_EQ(0U, h.test->launches.load());
	EXPECT_EQ(1U, h.test->taskLaunches.load());
	EXPECT_NE(std::string::npos, h.test->taskRequest.find("printf '%s' 'literal text'"));
}

TEST(RemoteTerminalBackendTest, TaskRejectsInvalidPathsHarnessAndUnboundedInputBeforeOpening)
{
	auto unbound = BoundProject();
	unbound.epoch = 0;
	EXPECT_FALSE(CreateRemoteTaskBackend(unbound));
	Harness h(CreateRemoteTaskBackend);
	ASSERT_TRUE(h.backend);
	auto reject = [&](const TerminalLaunchOptions& launch) {
		EXPECT_FALSE(IsValidRemoteTaskLaunch(launch, L"/work"));
		const auto result = h.backend->Start(launch);
		EXPECT_FALSE(result.succeeded);
		EXPECT_EQ(ERROR_INVALID_PARAMETER, result.errorCode);
	};
	auto launch = TaskOptions();
	for (const auto cwd : { L"", L".", L"C:\\work", L"/Work", L"/work2", L"/work/..", L"/work//sub" }) {
		launch.SetContext(cwd, launch.InitialSize());
		reject(launch);
	}
	launch = TaskOptions();
	for (const auto exe : { L"", L"C:\\cmd.exe", L"../test", L"././test", L"/bin//test", L"//bin/test", L"x\n" }) {
		launch.SetCommand(exe, launch.Arguments());
		reject(launch);
	}
	launch = TaskOptions();
	launch.PrependChildPath(L"C:\\harness");
	reject(launch);
	launch = TaskOptions();
	for (const auto key : { L"", L"1", L"A=B", L"x-y", L"Sakura_test", L"harness_path", L"WSLENV", L"wsl_interop" }) {
		launch.ReplaceEnvironment({ { key, L"value" } });
		reject(launch);
	}
	launch.ReplaceEnvironment({ { L"var", L"" }, { L"var", std::nullopt } });
	reject(launch);
	launch.SetCommand(L"make", launch.Arguments());
	launch.ReplaceEnvironment({ { L"PATH", std::nullopt } });
	reject(launch);
	launch = TaskOptions();
	launch.SetCommand(launch.ExecutablePath(), { std::wstring(L"x\0y", 3) });
	reject(launch);
	launch.SetCommand(launch.ExecutablePath(), { std::wstring(1, static_cast<wchar_t>(0xd800)) });
	reject(launch);
	launch.SetCommand(launch.ExecutablePath(), { std::wstring(11000, L'\u65e5') });
	reject(launch);
	launch.SetCommand(launch.ExecutablePath(), std::vector<std::wstring>(257, L""));
	reject(launch);
	launch.SetCommand(launch.ExecutablePath(), std::vector<std::wstring>(4, std::wstring(32768, L'x')));
	reject(launch);
	launch.SetCommand(launch.ExecutablePath(), {});
	for (int i = 0; i < 257; ++i)
		launch.OverrideEnvironment({ L"key" + std::to_wstring(i), L"" });
	reject(launch);
	h.backend->Close();
	EXPECT_EQ(0U, h.test->taskLaunches.load());
	EXPECT_EQ(0U, h.test->closed.load());
}

TEST(RemoteTerminalBackendTest, TaskFailsClosedOnMismatchMissingCapabilityOrUnconfirmedLaunch)
{
	for (auto reason : { ERROR_ACCESS_DENIED, ERROR_NOT_SUPPORTED, ERROR_OPEN_FAILED, ERROR_CONNECTION_ABORTED }) {
		Harness h(CreateRemoteTaskBackend);
		ASSERT_TRUE(h.backend);
		h.test->changedRoot = reason == ERROR_ACCESS_DENIED;
		h.test->supportsTasks = reason != ERROR_NOT_SUPPORTED;
		h.test->rejectTask = reason == ERROR_OPEN_FAILED;
		h.test->loseTaskAck = reason == ERROR_CONNECTION_ABORTED;
		auto launch = TaskOptions();
		launch.SetCommand(L"make", launch.Arguments());
		ASSERT_TRUE(h.backend->Start(launch).succeeded);
		const auto exit = h.backend->WaitForExit(3s);
		ASSERT_EQ(TerminalBackendExitStatus::Failed, exit.status);
		EXPECT_EQ(reason, exit.errorCode);
		EXPECT_EQ(reason, h.status->errorCode.load());
		EXPECT_FALSE(h.status->stopConfirmed.load());
		EXPECT_TRUE(h.status->localCleanupConfirmed.load());
		EXPECT_FALSE(h.backend->Start(launch).succeeded);
		EXPECT_EQ(0U, h.test->launches.load());
		EXPECT_EQ(h.test->rejectTask || h.test->loseTaskAck ? 1U : 0U, h.test->taskLaunches.load());
		EXPECT_EQ(1U, h.test->closed.load());
	}
}

TEST(RemoteTerminalBackendTest, TaskCloseDuringIdentityCheckNeverDispatchesCommand)
{
	Harness h(CreateRemoteTaskBackend);
	ASSERT_TRUE(h.backend);
	h.test->pauseStartup = true;
	ASSERT_TRUE(h.backend->Start(TaskOptions()).succeeded);
	h.backend->RequestGracefulClose();
	h.test->pauseStartup = false;
	const auto exit = h.backend->WaitForExit(3s);
	ASSERT_EQ(TerminalBackendExitStatus::Failed, exit.status);
	EXPECT_EQ(ERROR_CANCELLED, exit.errorCode);
	EXPECT_EQ(ERROR_CANCELLED, h.status->errorCode.load());
	EXPECT_EQ(0U, h.test->taskLaunches.load());
	EXPECT_EQ(0U, h.test->launches.load());
	EXPECT_TRUE(h.status->localCleanupConfirmed.load());
	EXPECT_FALSE(h.status->stopConfirmed.load());
}

TEST(RemoteTerminalBackendTest, RejectsUnboundProjectsAndLocalLaunchFieldsWithoutTransport)
{
	auto project = BoundProject();
	project.browsing = true;
	EXPECT_FALSE(CreateRemoteTerminalBackend(project));
	project = BoundProject();
	project.hello.erase(L"machineId");
	EXPECT_FALSE(CreateRemoteTerminalBackend(project));
	project = BoundProject();
	project.state = RemoteSessionState::Disconnected;
	EXPECT_FALSE(CreateRemoteTerminalBackend(project));

	Harness h;
	ASSERT_TRUE(h.backend);
	auto launch = LinuxOptions();
	launch.SetContext(L"C:\\workspace", launch.InitialSize());
	EXPECT_FALSE(h.backend->Start(launch).succeeded);
	launch = LinuxOptions();
	launch.SetCommand(launch.ExecutablePath(), { L"-c" });
	EXPECT_FALSE(h.backend->Start(launch).succeeded);
	launch = LinuxOptions();
	launch.OverrideEnvironment({ L"PATH", L"C:\\bin" });
	EXPECT_FALSE(h.backend->Start(launch).succeeded);
	launch = LinuxOptions();
	launch.SetCommand(L"cmd.exe", launch.Arguments());
	EXPECT_FALSE(h.backend->Start(launch).succeeded);
	EXPECT_EQ(0U, h.test->launches.load());
	EXPECT_FALSE(h.backend->GetProcessIdentity());
	EXPECT_FALSE(h.backend->OwnsProcess(1, 1));
}

TEST(RemoteTerminalBackendTest, NewAgentMustProveSameProjectBeforeLaunchingShell)
{
	Harness h;
	h.test->changedRoot = true;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	const auto outcome = h.backend->WaitForExit(3s);
	EXPECT_EQ(TerminalBackendExitStatus::Failed, outcome.status);
	EXPECT_EQ(ERROR_ACCESS_DENIED, outcome.errorCode);
	EXPECT_EQ(0U, h.test->launches.load());
	EXPECT_EQ(1U, h.test->closed.load());
	EXPECT_FALSE(h.status->stopConfirmed.load());
}

TEST(RemoteTerminalBackendTest, StartupInputIsRejectedAndCancellationDoesNotLaunch)
{
	Harness h;
	h.test->pauseStartup = true;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	EXPECT_EQ(TerminalBackendWriteStatus::Closed, h.backend->WriteInput(kBytes).status);
	h.backend->ForceTerminate();
	h.backend->Close();
	EXPECT_EQ(0U, h.test->launches.load());
	EXPECT_EQ(0U, h.test->inputOffers.load());
	EXPECT_TRUE(h.status->localCleanupConfirmed.load());
}

TEST(RemoteTerminalBackendTest, BinaryInputOutputResizeAndExitCodeAreIndependentOfFrameBoundaries)
{
	Harness h;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	EXPECT_TRUE(h.backend->Resize({ 130, 44 }).succeeded);
	const auto write = h.backend->WriteInput(kBytes);
	ASSERT_EQ(TerminalBackendWriteStatus::Completed, write.status);
	EXPECT_EQ(3U, write.bytesTransferred);
	std::array<std::uint8_t, 6> data{};
	ASSERT_EQ(2U, h.backend->ReadOutput(std::span(data).first(2), 3s).bytesTransferred);
	ASSERT_EQ(4U, h.backend->ReadOutput(std::span(data).subspan(2), 3s).bytesTransferred);
	constexpr std::array<std::uint8_t, 6> expected{ 0, 0x1b, 0xe6, 0x97, 0xa5, 0xff };
	EXPECT_EQ(expected, data);
	EXPECT_EQ(TerminalBackendReadStatus::EndOfFile, h.backend->ReadOutput(data, 3s).status);
	const auto exit = h.backend->WaitForExit(3s);
	EXPECT_EQ(TerminalBackendExitStatus::Exited, exit.status);
	EXPECT_EQ(7U, exit.exitCode);
	EXPECT_TRUE(h.test->resized.load());
	EXPECT_EQ(0U, h.status->signal.load());
	EXPECT_TRUE(h.status->stopConfirmed.load());
	h.backend->Close();
	h.backend->Close();
	EXPECT_EQ(1U, h.test->closed.load());
}

TEST(RemoteTerminalBackendTest, LostInputAckNeverReplaysOrConfirmsRemoteShutdown)
{
	Harness h;
	h.test->loseAck = true;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	EXPECT_EQ(TerminalBackendWriteStatus::Failed, h.backend->WriteInput(kBytes).status);
	EXPECT_EQ(TerminalBackendExitStatus::Failed, h.backend->WaitForExit(3s).status);
	EXPECT_EQ(1U, h.test->inputOffers.load());
	EXPECT_EQ(1U, h.test->launches.load());
	EXPECT_TRUE(h.status->localCleanupConfirmed.load());
	EXPECT_FALSE(h.status->stopConfirmed.load());
	EXPECT_FALSE(h.backend->Start(LinuxOptions()).succeeded);
}

TEST(RemoteTerminalBackendTest, RejectsMalformedOutputAndDistinguishesSignalExit)
{
	Harness bad;
	bad.test->invalidOutput = true;
	ASSERT_TRUE(bad.backend);
	ASSERT_TRUE(bad.backend->Start(LinuxOptions()).succeeded);
	EXPECT_EQ(TerminalBackendExitStatus::Failed, bad.backend->WaitForExit(3s).status);
	Harness h;
	h.test->signalled = true;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	EXPECT_EQ(TerminalBackendWriteStatus::Completed, h.backend->WriteInput(kBytes).status);
	EXPECT_EQ(137U, h.backend->WaitForExit(3s).exitCode);
	EXPECT_EQ(9U, h.status->signal.load());
	EXPECT_TRUE(h.status->stopConfirmed.load());
}

TEST(RemoteTerminalBackendTest, ExplicitCloseConfirmsRemoteAndLocalCleanupSeparately)
{
	Harness h;
	ASSERT_TRUE(h.backend);
	ASSERT_TRUE(h.backend->Start(LinuxOptions()).succeeded);
	ASSERT_TRUE(WaitRunning(*h.status));
	h.backend->RequestGracefulClose();
	EXPECT_EQ(TerminalBackendExitStatus::Exited, h.backend->WaitForExit(3s).status);
	EXPECT_EQ(1U, h.status->signal.load());
	EXPECT_TRUE(h.status->stopConfirmed.load());
	EXPECT_TRUE(h.status->localCleanupConfirmed.load());
}

bool SendBytes(ITerminalBackend& backend, std::string_view input)
{
	while (!input.empty()) {
		const auto* bytes = reinterpret_cast<const std::uint8_t*>(input.data());
		const auto write = backend.WriteInput({ bytes, input.size() });
		if (write.status != TerminalBackendWriteStatus::Completed || !write.bytesTransferred) return false;
		input.remove_prefix(write.bytesTransferred);
	}
	return true;
}

bool ReadUntil(ITerminalBackend& backend, std::string_view marker)
{
	std::string output;
	std::array<std::uint8_t, 4096> bytes{};
	const auto deadline = std::chrono::steady_clock::now() + 10s;
	while (std::chrono::steady_clock::now() < deadline && output.size() < 256 * 1024) {
		const auto read = backend.ReadOutput(bytes, 150ms);
		if (read.status == TerminalBackendReadStatus::Timeout) continue;
		if (read.status != TerminalBackendReadStatus::Data) return false;
		output.append(reinterpret_cast<const char*>(bytes.data()), read.bytesTransferred);
		if (output.find(marker) != output.npos) return true;
	}
	return false;
}

void LiveTerminal(const RemoteConnectionOptions& options, const std::wstring& config = {})
{
	RemoteSession parent([&]() { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); });
	ASSERT_TRUE(parent.Connect(options));
	ASSERT_TRUE(Until(parent, [&] { return parent.IsConnected() ||
		parent.Snapshot().state == RemoteSessionState::Failed; }, 35s));
	ASSERT_TRUE(parent.IsConnected());
	auto status = std::make_shared<RemoteTerminalStatus>();
	auto backend = CreateRemoteTerminalBackend(parent.Snapshot(), status,
		[config] { return CreateRemoteTerminalProcess(config); });
	ASSERT_TRUE(backend);
	ASSERT_TRUE(backend->Start(LinuxOptions()).succeeded);
	ASSERT_TRUE(WaitRunning(*status, 35s));
	ASSERT_TRUE(backend->Resize({ 130, 44 }).succeeded);
	ASSERT_TRUE(SendBytes(*backend,
		"unset HISTFILE PROMPT_COMMAND; PS1='ready:$? > '; "
		"test -t 0 && test -t 1 && printf 'pty:%s\\n' \"$(stty size)\"\r"));
	ASSERT_TRUE(ReadUntil(*backend, "pty:44 130"));
	ASSERT_TRUE(SendBytes(*backend, "bash -c 'printf \"run%s\\n\" ning; exec sleep 20'\r"));
	ASSERT_TRUE(ReadUntil(*backend, "running"));
	ASSERT_TRUE(SendBytes(*backend, "\x03"));
	ASSERT_TRUE(ReadUntil(*backend, "ready:130"));
	ASSERT_TRUE(SendBytes(*backend, "exit 7\r"));
	std::array<std::uint8_t, 4096> drain{};
	const auto deadline = std::chrono::steady_clock::now() + 10s;
	while (std::chrono::steady_clock::now() < deadline) {
		const auto read = backend->ReadOutput(drain, 100ms);
		if (read.status == TerminalBackendReadStatus::EndOfFile) break;
		ASSERT_NE(TerminalBackendReadStatus::Failed, read.status);
	}
	const auto exit = backend->WaitForExit(10s);
	EXPECT_EQ(TerminalBackendExitStatus::Exited, exit.status);
	EXPECT_EQ(7U, exit.exitCode);
	EXPECT_TRUE(status->stopConfirmed.load());
	EXPECT_TRUE(status->localCleanupConfirmed.load());
	backend->Close();
	parent.Disconnect();
	EXPECT_TRUE(Until(parent, [&] { return parent.Snapshot().state == RemoteSessionState::Disconnected; }, 5s));
}

TEST(RemoteTerminalLiveTest, Wsl)
{
	const auto target = FixtureVariable(L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (target.empty() || folder.empty()) GTEST_SKIP() << "Requires a disposable WSL terminal fixture";
	LiveTerminal({ RemoteKind::Wsl, target, folder });
}

TEST(RemoteTerminalLiveTest, Ssh)
{
	const auto target = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_HOST");
	const auto config = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (target.empty() || folder.empty() || config.empty()) GTEST_SKIP() << "Requires a disposable SSH terminal fixture";
	LiveTerminal({ RemoteKind::Ssh, target, folder }, config);
}

} // namespace
