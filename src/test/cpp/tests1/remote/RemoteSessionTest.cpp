/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/ResourceHolder.hpp"

#include <type_traits>

#include "RemoteLiveFixture.h"
#include "sakura_rc.h"

#include <filesystem>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;
using Value = platform::serialization::JsoncValue;

const RemoteConnectionOptions kTarget{ RemoteKind::Wsl, L"Test-Distro", L"/work" };

std::string Success(int id, const std::string& body)
{
	return R"({"v":1,"id":)" + std::to_string(id) + R"(,"ok":true,"result":)" + body + "}\n";
}

std::string Hello()
{
	return Success(1, R"({"os":"Linux","agentVersion":1,"sessionId":"agent-1","maxChunkBytes":393216,)"
		R"("capabilities":["browse","openFolder","list","read","mkdir","writeCommit","stat"]})");
}

std::string Folder(int id, const std::string& name)
{
	return Success(id, R"({"path":")" + name + R"(","version":"v1","device":2,"inode":5})");
}

// A fixture channel cannot reconnect, read a real profile or launch a child.
struct Script {
	std::vector<std::string> replies{ Hello(), Folder(2, "/work") };
	std::vector<std::string> sent{};
	std::mutex mutex{};
	std::atomic<int> opened{};
	std::atomic<int> closed{};
	std::atomic<bool> idleLoss{};
	int blockAt{};
	bool confirmClose{ true };
	std::thread::id worker{};

	std::vector<std::string> Requests()
	{
		std::lock_guard lock(mutex);
		return sent;
	}
};

class Channel final : public IRemoteTransport {
public:
	explicit Channel(std::shared_ptr<Script> script) : m_script(std::move(script)) {}

	RemoteTransportResult Open(const RemoteConnectionOptions&, std::stop_token, RemoteDeadline) override
	{
		m_script->worker = std::this_thread::get_id();
		++m_script->opened;
		return {};
	}

	RemoteTransportResult Exchange(std::string_view bytes, std::stop_token stop, RemoteDeadline deadline) override
	{
		{
			std::lock_guard lock(m_script->mutex);
			m_script->sent.emplace_back(bytes);
		}
		++m_index;
		if (m_index == m_script->blockAt) {
			while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(1ms);
			return { L"cancelled", L"Stopped.", {} };
		}
		if (static_cast<std::size_t>(m_index) > m_script->replies.size())
			return { L"timeout", L"No response.", {} };
		return { {}, {}, m_script->replies[m_index - 1] };
	}

	RemoteTransportResult CheckIdle() override
	{
		if (m_script->idleLoss.load()) return { L"disconnected", L"The child exited.", {} };
		return {};
	}

	bool Close() noexcept override
	{
		++m_script->closed;
		return m_script->confirmClose;
	}

private:
	std::shared_ptr<Script> m_script;
	int m_index = 0;
};

RemoteSession::TransportFactory Fixture(std::shared_ptr<Script> script)
{
	return [script = std::move(script)] { return std::make_unique<Channel>(script); };
}

TEST(RemoteSessionTest, NoImplicitLaunchInvalidTargetsOrLocalWorkspaceFallback)
{
	auto script = std::make_shared<Script>();
	RemoteSession session(Fixture(script));
	static_assert(std::is_same_v<decltype(session.Snapshot()), const RemoteSessionSnapshot&>);
	EXPECT_EQ(RemoteSessionState::Disconnected, session.Snapshot().state);
	EXPECT_EQ(0u, session.Snapshot().epoch);
	EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	EXPECT_TRUE(session.Snapshot().options.workspace.empty());
	EXPECT_FALSE(session.Poll());
	EXPECT_FALSE(session.IsConnected());
	EXPECT_FALSE(session.Send(L"stat", {}, [](RemoteReply) {}));
	for (const auto* bad : { L"", L"-F", L"-oProxyCommand=test", L"user@host", L"host:22",
		L"host other", L"test\n", L"$.cmd", L"$(run)", L"host\\path", L".", L".." }) {
		EXPECT_FALSE(session.Connect({ RemoteKind::Ssh, bad, L"/code" }));
		EXPECT_TRUE(RemoteProcessArguments(RemoteKind::Wsl, bad).empty());
	}
	for (const auto* bad : { L"", L"local", L"X:\\project", L"//host/share", L"/a/../b", L"/a/.", L"/a/" })
		EXPECT_FALSE(session.Connect({ RemoteKind::Wsl, L"Test", bad }));
	EXPECT_FALSE(session.Connect({ RemoteKind::Wsl, L"Test", std::wstring(L"/a\0b", 4) }));
	EXPECT_EQ(L"invalid_target", session.Snapshot().errorCode);
	EXPECT_EQ(0, script->opened.load());
}

TEST(RemoteSessionTest, IsolatedBootstrapUsesOnlyAnExplicitTargetAndStrictBatchSsh)
{
	auto wsl = RemoteProcessArguments(RemoteKind::Wsl, L"Ubuntu-24.04");
	ASSERT_EQ(10u, wsl.size());
	EXPECT_EQ(L"--distribution", wsl[0]);
	EXPECT_EQ(L"Ubuntu-24.04", wsl[1]);
	EXPECT_EQ(L"--exec", wsl[4]);
	EXPECT_EQ(L"/usr/bin/python3", wsl[5]);
	EXPECT_EQ(L"-I", wsl[6]);
	EXPECT_EQ(L"-u", wsl[7]);
	EXPECT_EQ(L"-c", wsl[8]);
	auto ssh = RemoteProcessArguments(RemoteKind::Ssh, L"fixture-host");
	ASSERT_GT(ssh.size(), 3u);
	for (const auto* expected : { L"-T", L"-oBatchMode=yes", L"-oStrictHostKeyChecking=yes",
		L"-oUpdateHostKeys=no", L"-oForwardAgent=no", L"-oPermitLocalCommand=no",
		L"-oConnectionAttempts=1", L"-oClearAllForwardings=yes" }) {
		EXPECT_NE(ssh.end(), std::ranges::find(ssh, expected));
	}
	EXPECT_EQ(L"--", ssh[ssh.size() - 3]);
	EXPECT_EQ(L"fixture-host", ssh[ssh.size() - 2]);
	EXPECT_EQ(L"exec /usr/bin/python3 -I -u -c '" + wsl.back() + L"'", ssh.back());
	EXPECT_EQ(ssh.back(), RemoteProcessArguments(RemoteKind::Ssh, L"another-host").back());
	EXPECT_EQ(nullptr, CreateRemoteTestProcess(L"config-relative"));
}

TEST(RemoteSessionTest, NegotiatesOnceOnWorkerAndCompletesRequestsInOrderOnOwner)
{
	auto script = std::make_shared<Script>();
	script->replies.push_back(R"({"v":1,"id":3,"ok":false,"error":{"code":"not_found","message":"Missing"}})" "\n");
	script->replies.push_back(Success(4, R"({"size":9007199254740993})"));
	RemoteSession session(Fixture(script));
	const auto owner = std::this_thread::get_id();
	ASSERT_TRUE(session.Connect(kTarget));
	EXPECT_FALSE(session.Connect(kTarget));
	EXPECT_FALSE(session.Send(L"stat", {}, [](RemoteReply) {}));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	EXPECT_TRUE(session.IsConnected());
	// Editing a disconnected copy for a different workspace must never
	// retarget the established session or grant a new epoch.
	auto edited = session.Snapshot();
	edited.options.workspace = L"/other";
	edited.sessionId.clear();
	++edited.epoch;
	EXPECT_EQ(kTarget.workspace, session.Snapshot().options.workspace);
	EXPECT_NE(edited.epoch, session.Snapshot().epoch);
	EXPECT_EQ(L"agent-1", session.Snapshot().sessionId);
	EXPECT_EQ(L"/work", session.Snapshot().canonicalPath);
	EXPECT_NE(owner, script->worker);
	std::vector<RemoteReply> replies;
	auto callback = [&](RemoteReply reply) {
		EXPECT_EQ(owner, std::this_thread::get_id());
		replies.emplace_back(std::move(reply));
	};
	EXPECT_FALSE(session.Send(L"openFolder", {}, callback));
	EXPECT_FALSE(session.Send(L"writeChunk", {}, callback)); // Not negotiated.
	EXPECT_FALSE(session.Send(L"stat", { { L"path", Value(std::wstring(1, wchar_t(0xD800))) } }, callback));
	EXPECT_FALSE(session.Send(L"stat", { { L"path", Value(std::wstring(kRemoteFrameBytes, L'x')) } }, callback));
	ASSERT_TRUE(session.Send(L"stat", { { L"path", Value(std::wstring(L"quote\"/\u96ea\n")) } }, callback));
	ASSERT_TRUE(session.Send(L"stat", {}, callback));
	ASSERT_TRUE(Until(session, [&] { return replies.size() == 2; }));
	EXPECT_EQ(3u, replies.front().id);
	EXPECT_EQ(session.Snapshot().epoch, replies.front().epoch);
	EXPECT_EQ(L"not_found", replies.front().errorCode);
	ASSERT_TRUE(replies.back().Succeeded());
	EXPECT_EQ(9007199254740993LL, std::get<std::int64_t>(replies.back().result.at(L"size").Value()));
	const auto sent = script->Requests();
	ASSERT_EQ(4u, sent.size());
	EXPECT_EQ("{\"v\":1,\"id\":1,\"method\":\"hello\",\"params\":{}}\n", sent[0]);
	EXPECT_NE(std::string::npos, sent[1].find(R"("method":"openFolder","params":{"path":"/work"})"));
	EXPECT_NE(std::string::npos, sent[2].find("quote\\\"/\xe9\x9b\xaa\\u000a"));
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	EXPECT_EQ(1, script->closed.load());
}

TEST(RemoteSessionTest, PickerAuthorizesListingOnlyAndCanCommitOneSelection)
{
	auto script = std::make_shared<Script>();
	script->replies[1] = Folder(2, "/");
	script->replies.push_back(Success(3, R"({"entries":[],"nextCursor":null})"));
	script->replies.push_back(Folder(4, "/selected"));
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.BeginBrowse(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	EXPECT_FALSE(session.IsConnected());
	EXPECT_TRUE(session.Snapshot().browsing);
	EXPECT_EQ(L"/", session.Snapshot().canonicalPath);
	EXPECT_FALSE(session.Send(L"read", {}, [](RemoteReply) {}));
	EXPECT_FALSE(session.Send(L"mkdir", {}, [](RemoteReply) {}));
	bool listed = false;
	ASSERT_TRUE(session.Send(L"list", {}, [&](RemoteReply reply) { listed = reply.Succeeded(); }));
	EXPECT_FALSE(session.OpenBrowsedFolder(L"/selected"));
	ASSERT_TRUE(Until(session, [&] { return listed; }));
	EXPECT_FALSE(session.OpenBrowsedFolder(L"/../invalid"));
	ASSERT_TRUE(session.OpenBrowsedFolder(L"/selected"));
	EXPECT_FALSE(session.OpenBrowsedFolder(L"/different"));
	EXPECT_FALSE(session.Send(L"list", {}, [](RemoteReply) {}));
	ASSERT_TRUE(Until(session, [&] { return session.IsConnected(); }));
	EXPECT_EQ(L"/selected", session.Snapshot().options.workspace);
	EXPECT_FALSE(session.OpenBrowsedFolder(L"/different"));
	EXPECT_FALSE(session.Snapshot().browsing);
	EXPECT_EQ(1, script->opened.load());
	const auto requests = script->Requests();
	ASSERT_EQ(4u, requests.size());
	EXPECT_NE(std::string::npos, requests[1].find(R"("method":"browse")"));
	EXPECT_NE(std::string::npos, requests[3].find(R"("params":{"path":"/selected"})"));
}

TEST(RemoteSessionTest, ReplacementCandidateCannotReuseTheActiveWindowEpoch)
{
	RemoteSession active(Fixture(std::make_shared<Script>()));
	RemoteSession candidate(Fixture(std::make_shared<Script>()));
	ASSERT_TRUE(active.Connect(kTarget));
	ASSERT_TRUE(WaitState(active, RemoteSessionState::Ready));
	ASSERT_TRUE(candidate.Connect(kTarget));
	ASSERT_TRUE(WaitState(candidate, RemoteSessionState::Ready));
	EXPECT_GT(candidate.Snapshot().epoch, active.Snapshot().epoch);
	candidate.Disconnect();
	ASSERT_TRUE(WaitState(candidate, RemoteSessionState::Disconnected));
	EXPECT_TRUE(active.IsConnected());
}

TEST(RemoteSessionTest, IncompatibleAgentCannotOpenFolderOrDisruptCurrentSession)
{
	auto live = std::make_shared<Script>();
	live->replies.push_back(Success(3, R"({"size":9})"));
	bool observed = false;
	RemoteSession current(Fixture(live));
	ASSERT_TRUE(current.Connect(kTarget));
	ASSERT_TRUE(WaitState(current, RemoteSessionState::Ready));
	const auto epoch = current.Snapshot().epoch;
	for (const char version : { '0', '2' }) {
		auto other = std::make_shared<Script>();
		auto& hello = other->replies.front();
		const std::string key = R"("agentVersion":)";
		const auto pos = hello.find(key);
		ASSERT_NE(std::string::npos, pos);
		hello.at(pos + key.size()) = version;
		RemoteSession candidate(Fixture(other));
		ASSERT_TRUE(candidate.Connect(kTarget));
		ASSERT_TRUE(WaitState(candidate, RemoteSessionState::Failed));
		EXPECT_EQ(L"incompatible_agent", candidate.Snapshot().errorCode);
		EXPECT_EQ(1u, other->Requests().size());
		EXPECT_EQ(1, other->closed.load());
		EXPECT_TRUE(current.IsConnected());
		EXPECT_EQ(epoch, current.Snapshot().epoch);
	}
	ASSERT_TRUE(current.Send(L"stat", { { L"path", Value(std::wstring(L"file")) } }, [&](RemoteReply reply) {
		observed = reply.Succeeded() && reply.epoch == epoch;
	}));
	ASSERT_TRUE(Until(current, [&] { return observed; }));
	current.Disconnect();
	EXPECT_TRUE(WaitState(current, RemoteSessionState::Disconnected));
}

// The app ships the source in RCDATA. Compare the same two byte streams
// exercised by live tests without starting an editor or executing a DLL.
TEST(RemoteSessionTest, PackagedApplicationContainsBothTestedAgentResources)
{
	std::wstring path(32768, L'\0');
	const auto count = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	ASSERT_GT(count, 0u);
	ASSERT_LT(count, path.size());
	path.resize(count);
	const auto binary = std::filesystem::path(path).parent_path() / L"sakura.exe";
	if (!std::filesystem::is_regular_file(binary)) GTEST_SKIP() << "Application not built alongside tests1";
	cxx::ResourceHolder<&::FreeLibrary> app{
		::LoadLibraryExW(binary.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE) };
	ASSERT_NE(nullptr, app.get());
	const auto bytes = [](HMODULE module, int id) -> std::string_view {
		const auto resource = ::FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
		if (!resource) return {};
		const auto length = ::SizeofResource(module, resource);
		const auto loaded = ::LoadResource(module, resource);
		const auto* data = loaded ? static_cast<const char*>(::LockResource(loaded)) : nullptr;
		return data && length && length <= kRemoteFrameBytes ? std::string_view(data, length) : std::string_view{};
	};
	std::size_t total{};
	for (int id : { IDR_SAKURA_REMOTE_AGENT, IDR_SAKURA_REMOTE_PTY }) {
		const auto expected = bytes(::GetModuleHandleW(nullptr), id);
		const auto actual = bytes(app.get(), id);
		EXPECT_FALSE(expected.empty());
		EXPECT_TRUE(expected == actual) << "Application and test resource differ, id " << id;
		total += actual.size();
	}
	EXPECT_LT(total, kRemoteFrameBytes);
	EXPECT_TRUE(::FreeLibrary(app.release()));
}

TEST(RemoteSessionTest, RejectsInvalidHandshakeWithoutReplay)
{
	for (const auto& invalid : std::vector<std::string>{
		"login banner\n" + Hello(), Hello() + Hello(), std::string(1, '\xff') + "\n",
		std::string(kRemoteFrameBytes, ' ') + "\n", "{}", "{\"v\":1,\"v\":1}\n",
		Success(2, "{}"), Success(1, "{}"), "{\"v\":1,\"id\":1,\"result\":{}}\n" }) {
		auto script = std::make_shared<Script>();
		script->replies[0] = invalid;
		RemoteSession session(Fixture(script));
		ASSERT_TRUE(session.Connect(kTarget));
		ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
		EXPECT_FALSE(session.IsConnected());
		EXPECT_FALSE(session.Snapshot().errorCode.empty());
		EXPECT_EQ(1u, script->Requests().size());
		EXPECT_EQ(1, script->closed.load());
		EXPECT_FALSE(session.Poll());
	}
	auto script = std::make_shared<Script>();
	script->replies[1] = Folder(2, "/other");
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
	EXPECT_EQ(L"invalid_folder", session.Snapshot().errorCode);
}

TEST(RemoteSessionTest, LostCommitAckIsUnknownQueuedWorkIsNotReplayedAndEpochAdvances)
{
	auto script = std::make_shared<Script>();
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	const auto epoch = session.Snapshot().epoch;
	std::vector<RemoteReply> outcomes;
	auto callback = [&](RemoteReply reply) { outcomes.push_back(std::move(reply)); };
	// Block the first operation until a following operation is queued.
	script->blockAt = 3;
	ASSERT_TRUE(session.Send(L"writeCommit", {}, callback));
	ASSERT_TRUE(session.Send(L"mkdir", {}, callback));
	ASSERT_TRUE(Until(session, [&] { return script->Requests().size() == 3; }));
	session.Disconnect();
	session.Disconnect();
	EXPECT_FALSE(session.Connect(kTarget));
	ASSERT_EQ(2u, outcomes.size());
	EXPECT_EQ(L"outcome_unknown", outcomes[0].errorCode);
	EXPECT_EQ(L"disconnected", outcomes[1].errorCode);
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	EXPECT_GT(session.Snapshot().epoch, epoch);
	EXPECT_EQ(5u, script->Requests().size());
	EXPECT_EQ(2u, outcomes.size());
	EXPECT_EQ(2, script->opened.load());
}

TEST(RemoteSessionTest, TimeoutWithoutAnAckTerminatesSessionAndNeverRetries)
{
	auto script = std::make_shared<Script>();
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	std::vector<RemoteReply> outcomes;
	ASSERT_TRUE(session.Send(L"mkdir", {}, [&](RemoteReply reply) { outcomes.push_back(std::move(reply)); }));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
	ASSERT_EQ(1u, outcomes.size());
	EXPECT_EQ(L"outcome_unknown", outcomes.front().errorCode);
	EXPECT_EQ(L"timeout", session.Snapshot().errorCode);
	EXPECT_EQ(3u, script->Requests().size());
	EXPECT_EQ(1, script->closed.load());
	EXPECT_FALSE(session.Poll());
}

TEST(RemoteSessionTest, QueueCountIsBoundedAndDisconnectSettlesEveryAcceptedRequest)
{
	auto script = std::make_shared<Script>();
	script->blockAt = 3;
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	int callbacks = 0;
	auto callback = [&](RemoteReply reply) {
		EXPECT_FALSE(reply.Succeeded());
		++callbacks;
	};
	for (int index = 0; index < 16; ++index) ASSERT_TRUE(session.Send(L"read", {}, callback));
	EXPECT_FALSE(session.Send(L"read", {}, callback));
	session.Disconnect();
	EXPECT_EQ(16, callbacks);
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_EQ(16, callbacks);
}

TEST(RemoteSessionTest, BootstrapCancellationAndIdleLossExposeCleanupState)
{
	auto script = std::make_shared<Script>();
	script->blockAt = 1;
	script->confirmClose = false;
	RemoteSession session(Fixture(script));
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Bootstrapping));
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
	EXPECT_EQ(L"cleanup_unknown", session.Snapshot().errorCode);
	EXPECT_FALSE(session.Snapshot().localCleanupConfirmed);
	EXPECT_EQ(1, script->closed.load());
	script->blockAt = 0;
	script->confirmClose = true;
	ASSERT_TRUE(session.Connect(kTarget));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Ready));
	script->idleLoss = true;
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Failed));
	EXPECT_EQ(L"disconnected", session.Snapshot().errorCode);
	EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	EXPECT_EQ(2, script->closed.load());
}

void LiveReadOnly(RemoteSession& session, const RemoteConnectionOptions& options)
{
	ASSERT_TRUE(session.Connect(options));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode << L" " << session.Snapshot().diagnostic;
	EXPECT_EQ(options.workspace, session.Snapshot().canonicalPath);
	EXPECT_FALSE(session.Snapshot().sessionId.empty());
	std::optional<RemoteReply> page;
	ASSERT_TRUE(session.Send(L"list", { { L"path", Value(std::wstring()) }, { L"limit", Value(std::int64_t{ 1 }) } },
		[&](RemoteReply reply) { page = std::move(reply); }));
	ASSERT_TRUE(Until(session, [&] { return page.has_value(); }, 35s));
	EXPECT_TRUE(page->Succeeded()) << page->errorCode;
	EXPECT_TRUE(page->result.contains(L"entries"));
	session.Disconnect();
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
	EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
}

TEST(RemoteSessionLiveTest, Ssh)
{
	const auto host = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_HOST");
	const auto config = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (host.empty() || config.empty() || folder.empty()) GTEST_SKIP() << "Explicit disposable SSH fixture required";
	RemoteSession session([config] { return CreateRemoteTestProcess(config); });
	LiveReadOnly(session, { RemoteKind::Ssh, host, folder });
}

TEST(RemoteSessionLiveTest, Wsl)
{
	const auto distro = FixtureVariable(L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (distro.empty() || folder.empty()) GTEST_SKIP() << "Explicit disposable WSL fixture required";
	RemoteSession session;
	LiveReadOnly(session, { RemoteKind::Wsl, distro, folder });
}

} // namespace
