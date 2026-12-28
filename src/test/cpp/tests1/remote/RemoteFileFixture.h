/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"
#include "remote/session/RemoteProcess.h"

#include <gtest/gtest.h>

#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace remote::test {
using namespace std::chrono_literals;

inline const std::string kVersion(64, 'a');
inline const std::string kCursor(64, 'b');
inline const std::string kUpload = R"({"writeId":")" + std::string(64, 'c') + R"("})";
inline const std::string kRoot = R"({"path":"/","version":"root","device":1,"inode":2})";
inline const std::string kWorkspace = R"({"path":"/work","version":"folder","device":1,"inode":3})";

inline std::string Entry(const std::string& name, const std::string& type = "file", int size = 3)
{
	return R"({"name":")" + name + R"(","type":")" + type + R"(","size":)" +
		std::to_string(size) + R"(,"mtimeNs":1780000000123456789,"mode":420,"links":1,"version":")" + kVersion + R"("})";
}

inline std::string Page(const std::string& entries)
{
	return R"({"entries":[)" + entries + R"(],"unsupportedNames":1,"nextCursor":")" + kCursor + R"("})";
}

inline std::string Content(const std::string& data, int size, int offset = 0, const std::string& token = kVersion)
{
	return R"({"offset":)" + std::to_string(offset) + R"(,"size":)" + std::to_string(size) +
		R"(,"eof":)" + (size - offset <= 393216 ? "true" : "false") +
		R"(,"version":")" + token + R"(","data":")" + data + R"("})";
}

// Only the worker touches the transport. Verify the collected failures on
// the test thread, never with an assertion inside Exchange.
class FileScript {
	struct ExchangeStep {
		const std::string method;
		const std::string result;
		const std::string required;
		const std::string error;
	};

	std::mutex mutex;
	std::deque<ExchangeStep> steps;
	std::string unexpected;

public:
	[[nodiscard]] bool Drained()
	{
		std::lock_guard lock(mutex);
		return steps.empty();
	}

	void Verify()
	{
		std::lock_guard lock(mutex);
		EXPECT_TRUE(unexpected.empty()) << unexpected;
		EXPECT_TRUE(steps.empty());
	}

	void Expect(std::string method, std::string result, std::string required = {}, std::string error = {})
	{
		std::lock_guard lock(mutex);
		steps.emplace_back(std::move(method), std::move(result), std::move(required), std::move(error));
	}

	RemoteTransportResult Exchange(std::string_view frame, int& id)
	{
		std::lock_guard lock(mutex);
		if (steps.empty() ||
			frame.find(R"("method":")" + steps.front().method + '"') == frame.npos ||
			frame.find(steps.front().required) == frame.npos) {
			unexpected = frame.substr(0, 256);
			return { L"protocol_error", L"Unexpected request.", {} };
		}
		const auto& step = steps.front();
		if (step.error == "lost_ack") {
			steps.pop_front();
			return { L"timeout", L"No reply.", {} };
		}
		std::string response = R"({"v":1,"id":)" + std::to_string(++id);
		if (step.error.empty()) response += R"(,"ok":true,"result":)" + step.result;
		else response += R"(,"ok":false,"error":{"code":")" + step.error + R"(","message":"Rejected."})";
		steps.pop_front();
		return { {}, {}, response + "}\n" };
	}
};

class ScriptedFiles final : public IRemoteTransport {
public:
	explicit ScriptedFiles(std::shared_ptr<FileScript> script) : m_script(std::move(script)) {}

	RemoteTransportResult Open(const RemoteConnectionOptions&, std::stop_token, RemoteDeadline) override { return {}; }
	RemoteTransportResult CheckIdle() override { return {}; }
	bool Close() noexcept override { return true; }

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token, RemoteDeadline) override
	{
		return m_script->Exchange(frame, m_id);
	}

private:
	std::shared_ptr<FileScript> m_script;
	int m_id{};
};

template<class Result>
struct Capture {
	const std::shared_ptr<std::vector<Result>> calls = std::make_shared<std::vector<Result>>();
	void operator()(Result result) const { calls->push_back(std::move(result)); }
	const Result& Get() const { return calls->at(0); }
};

class RemoteFileFixture : public ::testing::Test {
protected:
	std::shared_ptr<FileScript> script = std::make_shared<FileScript>();
	RemoteSession session{ [wire = script] { return std::make_unique<ScriptedFiles>(wire); } };
	RemoteFiles files{ session };

	template<class Predicate>
	bool Until(Predicate ready)
	{
		const auto deadline = std::chrono::steady_clock::now() + 5s;
		do {
			session.Poll();
			if (ready()) return true;
			std::this_thread::sleep_for(1ms);
		} while (std::chrono::steady_clock::now() < deadline);
		return false;
	}

	template<class Result>
	bool Complete(const Capture<Result>& capture)
	{
		return Until([&] { return capture.calls->size() == 1; });
	}

	bool Connect(bool browse = false)
	{
		const RemoteConnectionOptions options{ RemoteKind::Wsl, L"Test-Distro", L"/work" };
		script->Expect("hello", R"({"os":"Linux","agentVersion":1,"sessionId":"test","maxChunkBytes":393216,)"
			R"("user":"test","uid":1000,"machineId":"1111111111111111111111111111111111111111111111111111111111111111",)"
			R"("maxFileBytes":268435456,"conditionalAtomicReplace":false,"capabilities":["openFolder","browse","gitStatus","gitDiff","search",)"
			R"("gitAuthorize","gitStage","gitUnstage","gitApplyPatch","gitCommit","gitHistory","gitFetch","gitPull","gitSync","gitPush",)"
			R"("gitBranches","gitBranch","gitStashList","gitStash","gitSubmodules","gitWorktrees","gitRevision","gitCompare",)"
			R"("watchDirectories","pollChanges","list","stat","read","mkdir","rename","delete",)"
			R"("writeBegin","writeChunk","writeCommit","writeAbort"]})");
		script->Expect(browse ? "browse" : "openFolder", browse ? kRoot : kWorkspace);
		return (browse ? session.BeginBrowse(options) : session.Connect(options)) &&
			Until([&] { return session.Snapshot().state == RemoteSessionState::Ready; });
	}

	void TearDown() override
	{
		files.Shutdown();
		session.Disconnect();
		EXPECT_TRUE(Until([&] { return session.Snapshot().state != RemoteSessionState::Closing; }));
		script->Verify();
	}
};

} // namespace remote::test
