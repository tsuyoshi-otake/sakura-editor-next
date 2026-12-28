/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteProcess.h"
#include "remote/terminal/RemoteTerminalBackend.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace remote::test {

inline RemoteSessionSnapshot BoundTransferProject()
{
	RemoteSessionSnapshot snapshot;
	snapshot.state = RemoteSessionState::Ready;
	snapshot.epoch = 2;
	snapshot.sessionId = L"workspace";
	snapshot.options = { RemoteKind::Wsl, L"Ubuntu", L"/work" };
	snapshot.canonicalPath = snapshot.options.workspace;
	using Json = remote::RemoteObject::mapped_type;
	snapshot.hello = { { L"user", Json(std::wstring(L"account")) }, { L"uid", Json(std::int64_t{ 1000 }) },
		{ L"machineId", Json(std::wstring(64, L'a')) } };
	snapshot.folder = { { L"path", Json(snapshot.canonicalPath) }, { L"device", Json(std::int64_t{ 1 }) },
		{ L"inode", Json(std::int64_t{ 12 }) } };
	return snapshot;
}

struct TransferScript {
	std::atomic_uint pasteCalls{}, beginCalls{}, chunkCalls{}, commitCalls{}, abortCalls{}, ioCalls{}, keyCalls{};
	std::atomic_bool pauseChunk{}, pauseIo{}, pausePaste{}, loseInputAck{}, refusePaste{}, expirePaste{};
	std::atomic_bool ioBlocked{};
	std::atomic_bool corruptPath{}, corruptId{}, invalidOffset{}, unsupported{}, partialInput{}, denyBegin{};
	std::atomic_bool abcDigest{}, emptyDigest{}, abcData{};
	std::atomic_size_t received{};
};

// Real PTY worker and real wire codec, but no process, clipboard or filesystem.
class TransferChannel final : public IRemoteTransport {
	using Json = platform::serialization::JsoncValue;
public:
	explicit TransferChannel(std::shared_ptr<TransferScript> script) : m_script(std::move(script)) {}

	RemoteTransportResult Open(const RemoteConnectionOptions&, std::stop_token, RemoteDeadline) override { return {}; }
	RemoteTransportResult CheckIdle() override { return {}; }
	bool Close() noexcept override { return true; }

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token stop, RemoteDeadline deadline) override
	{
		auto& script = *m_script;
		const auto paused = [&](const std::atomic_bool& pause) {
			while (pause && !stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return stop.stop_requested() || std::chrono::steady_clock::now() >= deadline;
		};
		const auto lost = [] { return RemoteTransportResult{ L"disconnected", {}, {} }; };
		auto parsed = platform::serialization::CJsoncDocument::ParseStrict(frame);
		if (!parsed.Succeeded()) return lost();
		const auto& request = std::get<RemoteObject>(parsed.Document()->Value());
		const auto& method = std::get<std::wstring>(request.at(L"method").Value());
		const auto& params = std::get<RemoteObject>(request.at(L"params").Value());
		const auto sequence = std::get<std::int64_t>(request.at(L"id").Value());
		if (sequence != ++m_id) return lost();
		const auto success = [&](const std::string& result) {
			return RemoteTransportResult{ {}, {}, R"({"v":1,"id":)" + std::to_string(sequence)
				+ R"(,"ok":true,"result":)" + result + "}\n" };
		};
		const auto failure = [&](const std::string& code) {
			return RemoteTransportResult{ {}, {}, R"({"v":1,"id":)" + std::to_string(sequence)
				+ R"(,"ok":false,"error":{"code":")" + code + R"(","message":"Rejected."}})" + "\n" };
		};
		if (method == L"hello") {
			std::string hello = R"({"os":"Linux","agentVersion":1,"sessionId":"terminal","maxChunkBytes":393216,)"
				R"("user":"account","uid":1000,"machineId":")" + std::string(64, 'a') +
				R"(","capabilities":["openFolder","terminalOpen","terminalIo","terminalClose")";
			if (!script.unsupported) hello += R"(,"terminalTransferBegin","terminalTransferChunk",)"
				R"("terminalTransferCommit","terminalTransferAbort","terminalTransferPaste")";
			return success(hello + "]}");
		}
		if (method == L"openFolder") return success(R"({"path":"/work","version":"folder","device":1,"inode":12})");
		if (method == L"terminalOpen") return success(R"({"running":true})");
		if (method == L"terminalClose") {
			return success(R"({"data":"","accepted":0,"eof":true,"exited":true,"code":0,"signal":1})");
		}
		if (method == L"terminalIo") {
			++script.ioCalls;
			script.ioBlocked = script.pauseIo.load();
			if (paused(script.pauseIo)) return lost();
			script.ioBlocked = false;
			const auto& input = std::get<std::wstring>(params.at(L"input").Value());
			if (!input.empty()) ++script.keyCalls;
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			return success(R"({"data":"","accepted":)" + std::to_string(input.size() / 2) +
				R"(,"eof":false,"exited":false,"code":0,"signal":0})");
		}

		const auto transferId = Utf8(std::get<std::wstring>(params.at(L"transferId").Value()));
		if (method == L"terminalTransferBegin") {
			++script.beginCalls;
			if (script.denyBegin) return failure("quota_exceeded");
			m_transferId = transferId;
			m_names.clear();
			const auto manifest = Utf8(std::get<std::wstring>(params.at(L"manifest").Value()));
			auto files = platform::serialization::CJsoncDocument::ParseStrict(manifest);
			if (!files.Succeeded()) return lost();
			for (const auto& file : std::get<Json::Array>(files.Document()->Value())) {
				const auto& info = std::get<RemoteObject>(file.Value());
				m_names.push_back(Utf8(std::get<std::wstring>(info.at(L"name").Value())));
			}
			script.abcDigest = manifest.find("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") != manifest.npos;
			script.emptyDigest = manifest.find("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") != manifest.npos;
		}
		if (transferId != m_transferId || transferId.size() != 32) return lost();
		const auto result = [&](const std::string& fields) {
			const auto echoed = script.corruptId && method == L"terminalTransferCommit" ? "foreign" : transferId;
			return success(R"({"transferId":")" + echoed + R"(",)" + fields + "}");
		};
		if (method == L"terminalTransferBegin") return result(R"("state":"Transferring")");
		if (method == L"terminalTransferChunk") {
			++script.chunkCalls;
			if (paused(script.pauseChunk)) return lost();
			const auto& data = std::get<std::wstring>(params.at(L"data").Value());
			if (data.empty() || data.size() > 524288 || data.size() % 4) return lost();
			auto size = data.size() / 4 * 3;
			if (data.ends_with(L"=")) --size;
			if (data.ends_with(L"==")) --size;
			if (data == L"YWJj") script.abcData = true;
			script.received += size;
			const auto offset = std::get<std::int64_t>(params.at(L"offset").Value());
			return result(R"("offset":)" + std::to_string(offset + size + (script.invalidOffset ? 1 : 0)));
		}
		if (method == L"terminalTransferCommit") {
			++script.commitCalls;
			std::string paths;
			for (std::size_t i = 0; i < m_names.size(); ++i) {
				if (i) paths += ',';
				paths += script.corruptPath ? "\"/tmp/other/" : "\"/tmp/sakura-terminal-1000/";
				paths += transferId + "/" + std::to_string(i) + "-";
				for (const auto ch : m_names[i]) {
					if (ch == '"') paths += '\\';
					paths += ch;
				}
				paths += '"';
			}
			return result(R"("state":"PastePending","leaseSeconds":3600,"paths":[)" + paths + "]");
		}
		if (method == L"terminalTransferAbort") {
			++script.abortCalls;
			return result(R"("state":"Cancelled")");
		}
		if (method == L"terminalTransferPaste") {
			++script.pasteCalls;
			if (paused(script.pausePaste) || script.loseInputAck) return lost();
			if (script.refusePaste) return result(R"("state":"PastePending","reason":"receiver_changed")");
			if (script.expirePaste) return failure("expired");
			if (script.partialInput) return result(R"("state":"InputOutcomeUnknown")");
			return result(R"("state":"InputAccepted")");
		}
		return lost();
	}

private:
	static std::string Utf8(const std::wstring& value)
	{
		const int length = static_cast<int>(value.size());
		const int bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, nullptr, 0, nullptr, nullptr);
		if (bytes <= 0) return {};
		std::string result(static_cast<std::size_t>(bytes), '\0');
		::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, result.data(), bytes, nullptr, nullptr);
		return result;
	}

	std::shared_ptr<TransferScript> m_script;
	std::int64_t m_id{};
	std::string m_transferId;
	std::vector<std::string> m_names;
};

} // namespace remote::test
