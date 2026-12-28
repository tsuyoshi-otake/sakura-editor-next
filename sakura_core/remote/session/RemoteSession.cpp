/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/session/RemoteSession.h"

#include "remote/identity/RemoteIdentity.h"
#include "remote/session/RemoteProcess.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <list>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace remote {
namespace {

using Value = platform::serialization::JsoncValue;
using State = RemoteSessionState;
using Clock = std::chrono::steady_clock;
constexpr auto kRequestTimeout = std::chrono::seconds(30);
constexpr std::size_t kMaxOutstanding = 16;
constexpr std::size_t kMaxQueuedBytes = 4 * kRemoteFrameBytes;
constexpr auto kMaximumId = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());

std::uint64_t NextConnectionEpoch() noexcept
{
	// A picker can open a candidate while a different session object still
	// owns the editor. Never reuse the old object's generation in this process.
	static std::atomic<std::uint64_t> last{};
	auto value = last.load(std::memory_order_relaxed);
	while (value < kMaximumId) {
		if (last.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) return value + 1;
	}
	return 0;
}

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

bool Supports(const RemoteObject& hello, std::wstring_view method)
{
	const auto* capabilities = Field<Value::Array>(hello, L"capabilities");
	return capabilities && std::ranges::any_of(*capabilities, [&](const Value& capability) {
		const auto* text = std::get_if<std::wstring>(&capability.Value());
		return text && *text == method;
	});
}

bool IsGitMutation(std::wstring_view method)
{
	return method == L"gitStage" || method == L"gitUnstage" || method == L"gitApplyPatch" ||
		method == L"gitCommit" || method == L"gitFetch" || method == L"gitPull" || method == L"gitSync" || method == L"gitPush" ||
		method == L"gitBranch" || method == L"gitStash";
}

bool IsRestrictedGitOperation(std::wstring_view method)
{
	return IsGitMutation(method) || method == L"gitAuthorize" || method == L"gitHistory" ||
		method == L"gitBranches" || method == L"gitStashList" || method == L"gitSubmodules" ||
		method == L"gitWorktrees" || method == L"gitRevision" || method == L"gitCompare";
}

bool IsWorkspaceOperation(std::wstring_view method)
{
	return method == L"list" || method == L"stat" || method == L"read" || method == L"writeBegin" ||
		method == L"writeChunk" || method == L"writeCommit" || method == L"writeAbort" ||
		method == L"mkdir" || method == L"rename" || method == L"delete" ||
		method == L"gitStatus" || method == L"gitDiff" || IsRestrictedGitOperation(method) || method == L"search" ||
		method == L"watchDirectories" || method == L"pollChanges";
}

bool MayCommit(std::wstring_view method)
{
	return method == L"writeCommit" || method == L"mkdir" || method == L"rename" || method == L"delete" ||
		IsGitMutation(method);
}

bool AppendString(std::string& frame, std::wstring_view text)
{
	if (frame.size() >= kRemoteFrameBytes || text.size() > kRemoteFrameBytes - frame.size()) return false;
	std::string bytes;
	if (!text.empty()) {
		const auto length = static_cast<int>(text.size());
		const auto count = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
			nullptr, 0, nullptr, nullptr);
		if (count <= 0 || static_cast<std::size_t>(count) > kRemoteFrameBytes - frame.size()) return false;
		bytes.resize(count);
		if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
			bytes.data(), count, nullptr, nullptr) != count) return false;
	}
	frame.push_back('"');
	for (const char c : bytes) {
		if (static_cast<unsigned char>(c) < 0x20) {
			static constexpr char hex[] = "0123456789abcdef";
			frame.append("\\u00").push_back(hex[(c >> 4) & 15]);
			frame.push_back(hex[c & 15]);
		}
		else {
			if (c == '"' || c == '\\') frame.push_back('\\');
			frame.push_back(c);
		}
		if (frame.size() >= kRemoteFrameBytes) return false;
	}
	frame.push_back('"');
	return true;
}

// v1 parameters are flat except for the bounded watch path list. Never round a
// version, offset or request id through a floating-point JSON representation.
std::string Encode(std::uint64_t id, std::wstring_view method, const RemoteObject& params)
{
	if (!id || id > kMaximumId || params.size() > 16) return {};
	std::string frame = "{\"v\":1,\"id\":" + std::to_string(id) + ",\"method\":";
	if (!AppendString(frame, method)) return {};
	frame += ",\"params\":{";
	bool first = true;
	for (const auto& [key, value] : params) {
		if (!first) frame.push_back(',');
		first = false;
		if (key.empty() || key.size() > 64 || !AppendString(frame, key)) return {};
		frame.push_back(':');
		const auto& data = value.Value();
		if (const auto* text = std::get_if<std::wstring>(&data)) {
			if (!AppendString(frame, *text)) return {};
		}
		else if (const auto* number = std::get_if<std::int64_t>(&data)) frame += std::to_string(*number);
		else if (const auto* flag = std::get_if<bool>(&data)) frame += *flag ? "true" : "false";
		else if (std::holds_alternative<std::monostate>(data)) frame += "null";
		else if ((method == L"watchDirectories" && key == L"paths") || (method == L"search" && key == L"words")) {
			const auto* items = std::get_if<Value::Array>(&data);
			const bool words = method == L"search";
			if (!items || items->size() > 128 || (words && items->empty())) return {};
			std::size_t remaining = 128;
			frame.push_back('[');
			for (const auto& item : *items) {
				const auto* entry = std::get_if<std::wstring>(&item.Value());
				if (!entry) return {};
				if (words) {
					if (entry->empty() || entry->size() > remaining) return {};
					remaining -= entry->size();
				}
				if (frame.back() != '[') frame.push_back(',');
				if (!AppendString(frame, *entry)) return {};
			}
			frame.push_back(']');
		}
		else return {};
	}
	frame += "}}\n";
	if (frame.size() > kRemoteFrameBytes) return {};
	return frame;
}

bool Decode(std::string_view frame, RemoteReply& reply)
{
	if (frame.empty() || frame.size() > kRemoteFrameBytes || frame.find('\n') != frame.size() - 1) return false;
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(frame.substr(0, frame.size() - 1));
	if (!parsed.Succeeded()) return false;
	const auto* object = std::get_if<RemoteObject>(&parsed.Document()->Value());
	if (!object || object->size() != 4) return false;
	const auto* version = Field<std::int64_t>(*object, L"v");
	const auto* id = Field<std::int64_t>(*object, L"id");
	const auto* ok = Field<bool>(*object, L"ok");
	if (!version || *version != 1 || !id || *id != static_cast<std::int64_t>(reply.id) || !ok) return false;
	if (*ok) {
		const auto* result = Field<RemoteObject>(*object, L"result");
		if (!result) return false;
		reply.result = *result;
	}
	else {
		const auto* error = Field<RemoteObject>(*object, L"error");
		if (!error) return false;
		const auto* code = Field<std::wstring>(*error, L"code");
		const auto* message = Field<std::wstring>(*error, L"message");
		if (!code || code->empty() || code->size() > 64 || code->find_first_not_of(L"abcdefghijklmnopqrstuvwxyz_0123456789") != code->npos ||
			!message || message->size() > 1024 || std::ranges::any_of(*message, [](wchar_t c) { return c < 32; })) return false;
		reply.errorCode = *code;
		reply.message = *message;
	}
	return true;
}

class Request {
	friend class Worker;
	friend RemoteTransportResult Rpc(IRemoteTransport&, std::stop_token, const Request&, RemoteReply&);
	const std::uint64_t id;
	std::string frame;
	const RemoteDeadline deadline;
	std::wstring selection; // Only the one-way browse -> workspace transition.

public:
	Request(std::uint64_t sequence, std::string encoded, RemoteDeadline expires, std::wstring folder)
		: id(sequence), frame(std::move(encoded)), deadline(expires), selection(std::move(folder)) {}
};

RemoteTransportResult Rpc(IRemoteTransport& transport, std::stop_token stop, const Request& request, RemoteReply& reply)
{
	reply.id = request.id;
	if (request.frame.empty()) return { L"invalid_params", L"Cannot encode the remote request.", {} };
	auto response = transport.Exchange(request.frame, stop, request.deadline);
	if (!response.errorCode.empty()) return response;
	if (Clock::now() >= request.deadline) return { L"timeout", L"The remote reply arrived after its deadline.", {} };
	if (!Decode(response.frame, reply)) return { L"protocol_error", L"Invalid or out-of-order remote reply.", {} };
	return {};
}

RemoteTransportResult SetFolder(RemoteSessionSnapshot& snapshot, RemoteReply reply, std::wstring selected, bool browse)
{
	if (!reply.Succeeded()) return { std::move(reply.errorCode), std::move(reply.message), {} };
	const auto* path = Field<std::wstring>(reply.result, L"path");
	const auto* version = Field<std::wstring>(reply.result, L"version");
	if (!path || *path != selected || !version || version->empty() ||
		!reply.result.contains(L"device") || !reply.result.contains(L"inode"))
		return { L"invalid_folder", L"The Linux agent did not confirm the selected folder.", {} };
	snapshot.canonicalPath = *path;
	snapshot.options.workspace = std::move(selected);
	snapshot.folder = std::move(reply.result);
	snapshot.browsing = browse;
	snapshot.state = State::Ready;
	return {};
}

} // namespace

RemoteTransportResult RemoteExchange(IRemoteTransport& transport, std::stop_token stop,
	RemoteDeadline deadline, std::wstring_view method, const RemoteObject& params, RemoteReply& reply)
{
	if (reply.id < 3 || (method != L"terminalOpen" && method != L"terminalTaskOpen" &&
		method != L"terminalIo" && method != L"terminalClose" &&
		method != L"terminalTransferBegin" && method != L"terminalTransferChunk" && method != L"terminalTransferCommit" &&
		method != L"terminalTransferAbort" && method != L"terminalTransferPaste"))
		return { L"invalid_params", L"Invalid terminal request.", {} };
	return Rpc(transport, stop, { reply.id, Encode(reply.id, method, params), deadline, {} }, reply);
}

RemoteTransportResult RemoteHandshake(IRemoteTransport& transport, std::stop_token stop,
	RemoteDeadline deadline, RemoteSessionSnapshot& snapshot)
{
	RemoteReply hello;
	auto error = Rpc(transport, stop, { 1, Encode(1, L"hello", {}), deadline, {} }, hello);
	if (!error.errorCode.empty()) return error;
	if (!hello.Succeeded()) return { std::move(hello.errorCode), std::move(hello.message), {} };
	const auto* version = Field<std::int64_t>(hello.result, L"agentVersion");
	const auto* os = Field<std::wstring>(hello.result, L"os");
	const auto* sessionId = Field<std::wstring>(hello.result, L"sessionId");
	const auto* chunk = Field<std::int64_t>(hello.result, L"maxChunkBytes");
	if (!version || *version != 1 || !os || *os != L"Linux" || !sessionId || sessionId->empty() ||
		sessionId->size() > 128 || !chunk || *chunk != 393216 || !Supports(hello.result, L"openFolder") ||
		(snapshot.browsing && (!Supports(hello.result, L"browse") || !Supports(hello.result, L"list"))))
		return { L"incompatible_agent", L"The Linux agent does not support the requested v1 session.", {} };
	snapshot.sessionId = *sessionId;
	snapshot.hello = std::move(hello.result);
	const auto frame = snapshot.browsing ? Encode(2, L"browse", {}) :
		Encode(2, L"openFolder", { { L"path", Value(snapshot.options.workspace) } });
	RemoteReply folder;
	error = Rpc(transport, stop, { 2, frame, deadline, {} }, folder);
	if (!error.errorCode.empty()) return error;
	return SetFolder(snapshot, std::move(folder), snapshot.options.workspace, snapshot.browsing);
}

namespace {

// The UI owns callbacks. The worker owns the connection and never touches a
// window or callback, even when an OS error races an explicit disconnect.
class Worker final {
public:
	Worker(const RemoteSession::TransportFactory& factory, const RemoteSessionSnapshot& initial)
		: thread([this](std::stop_token stop, const RemoteSession::TransportFactory& create,
			RemoteSessionSnapshot snapshot) { Run(stop, create, std::move(snapshot)); }, factory, initial)
	{
	}

	~Worker() { RequestStop(); }

	bool Enqueue(Request request)
	{
		{
			std::lock_guard lock(mutex);
			if (finished) return false;
			queued.push_back(std::move(request));
		}
		wake.notify_one();
		return true;
	}

	//! Transfer at most one event under the worker lock. The session must
	//! release a finished worker before invoking any user callbacks.
	enum class Event { Idle, Updated, Replied, Finished };
	Event Poll(RemoteSessionSnapshot& state, std::uint64_t& inFlight, std::optional<RemoteReply>& reply)
	{
		std::unique_lock lock(mutex);
		if (finished) {
			inFlight = executing;
			reply = std::move(completed);
			const bool closing = state.state == State::Closing;
			state.localCleanupConfirmed = cleanupConfirmed;
			state.state = closing && cleanupConfirmed ? State::Disconnected : State::Failed;
			if (!closing) {
				state.errorCode = std::move(failure.errorCode);
				state.diagnostic = std::move(failure.message);
			} else if (!cleanupConfirmed) {
				state.errorCode = L"cleanup_unknown";
				state.diagnostic = L"Windows could not confirm remote client cleanup.";
			}
			return Event::Finished;
		}
		if (state.state == State::Closing) return Event::Idle;
		if (ready) {
			state = std::move(*ready);
			ready.reset();
			return Event::Updated;
		}
		if (state.state == State::Connecting && bootstrapping) {
			state.state = State::Bootstrapping;
			return Event::Updated;
		}
		if (!completed) return Event::Idle;
		reply = std::exchange(completed, std::nullopt);
		lock.unlock();
		wake.notify_one();
		return Event::Replied;
	}

	std::uint64_t Cancel(std::optional<RemoteReply>& reply)
	{
		RequestStop();
		std::lock_guard lock(mutex);
		reply = std::exchange(completed, std::nullopt);
		queued.clear();
		return executing;
	}

private:
	std::mutex mutex;
	std::condition_variable wake;
	std::deque<Request> queued;
	std::optional<RemoteSessionSnapshot> ready;
	std::optional<RemoteReply> completed;
	std::uint64_t executing = 0;
	bool bootstrapping = false;
	bool finished = false;
	bool cleanupConfirmed = false;
	RemoteTransportResult failure;
	std::jthread thread;

	void RequestStop() noexcept
	{
		thread.request_stop();
		wake.notify_all();
	}

	void Run(std::stop_token stop, const RemoteSession::TransportFactory& factory, RemoteSessionSnapshot session)
	{
		std::unique_ptr<IRemoteTransport> transport;
		RemoteTransportResult outcome;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			transport = factory();
			if (transport) outcome = Serve(stop, *transport, session);
			else outcome = { L"transport_missing", L"Remote transport is unavailable.", {} };
		})) {
			outcome = { L"transport_error", L"The remote connection failed.", {} };
		}
		const bool closed = !transport || transport->Close();
		transport.reset();
		std::lock_guard lock(mutex);
		failure = std::move(outcome);
		cleanupConfirmed = closed;
		finished = true;
	}

	RemoteTransportResult Serve(std::stop_token stop, IRemoteTransport& transport, RemoteSessionSnapshot& session)
	{
		const auto deadline = Clock::now() + kRequestTimeout;
		auto error = transport.Open(session.options, stop, deadline);
		if (!error.errorCode.empty()) return error;
		{
			std::lock_guard lock(mutex);
			bootstrapping = true;
		}
		error = RemoteHandshake(transport, stop, deadline, session);
		if (!error.errorCode.empty()) return error;
		{
			std::lock_guard lock(mutex);
			ready = session;
		}
		for (;;) {
			std::unique_lock lock(mutex);
			wake.wait_for(lock, std::chrono::milliseconds(250), [&] {
				return stop.stop_requested() || (!completed && !queued.empty());
			});
			if (stop.stop_requested()) return {};
			if (completed || queued.empty()) {
				lock.unlock();
				error = transport.CheckIdle();
				if (!error.errorCode.empty()) return error;
				continue;
			}
			auto request = std::move(queued.front());
			queued.pop_front();
			RemoteReply reply;
			reply.epoch = session.epoch;
			reply.id = request.id;
			if (Clock::now() >= request.deadline) {
				if (!request.selection.empty()) return { L"timeout", L"Remote folder selection expired.", {} };
				reply.errorCode = L"timeout";
				reply.message = L"The request expired before it could be sent.";
				completed = std::move(reply);
				continue;
			}
			executing = request.id;
			lock.unlock();
			error = Rpc(transport, stop, request, reply);
			if (!error.errorCode.empty()) return error;
			if (!request.selection.empty()) {
				error = SetFolder(session, std::move(reply), std::move(request.selection), false);
				if (!error.errorCode.empty()) return error;
				lock.lock();
				ready = session;
			}
			else {
				lock.lock();
				completed = std::move(reply);
			}
			executing = 0;
		}
	}
};

} // namespace

struct RemoteSession::Impl {
	struct Pending {
		const std::uint64_t id;
		const std::size_t bytes;
		const bool mayCommit;
	private:
		friend struct Impl;
		Callback callback;
	public:
		Pending(std::uint64_t sequence, std::size_t size, bool canCommit, Callback listener)
			: id(sequence), bytes(size), mayCommit(canCommit), callback(std::move(listener)) {}
	};

	explicit Impl(TransportFactory create) : factory(std::move(create)) {}

	bool Start(RemoteConnectionOptions options, bool browse)
	{
		if (worker) return false;
		const auto epoch = NextConnectionEpoch();
		if (!epoch) return false;
		state = {};
		state.epoch = epoch;
		if (browse) options.workspace = L"/";
		if (!IsValidRemoteTarget(options.kind, options.target) || !IsRemoteWorkspaceValid(options.workspace)) {
			state.state = State::Failed;
			state.errorCode = L"invalid_target";
			state.diagnostic = L"Specify a valid distribution or SSH alias and an absolute Linux folder.";
			return false;
		}
		state.options = std::move(options);
		state.browsing = browse;
		state.state = State::Connecting;
		state.localCleanupConfirmed = false;
		sequence = 2; // hello and browse/openFolder are reserved.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			worker = std::make_unique<Worker>(factory, state);
		})) {
			worker.reset();
			state.state = State::Failed;
			state.localCleanupConfirmed = true;
			state.errorCode = L"worker_error";
			state.diagnostic = L"Cannot start the remote connection worker.";
			return false;
		}
		return true;
	}

	bool Queue(std::wstring_view method, const RemoteObject& params, Callback callback, std::wstring selection = {})
	{
		if (!worker || state.state != State::Ready || pending.size() >= kMaxOutstanding || sequence >= kMaximumId)
			return false;
		auto frame = Encode(sequence + 1, method, params);
		if (frame.empty() || frame.size() > kMaxQueuedBytes - bytes) return false;
		// Reserve callback storage before publication. Once Enqueue succeeds,
		// splicing cannot allocate or leave an admitted request without an owner.
		const auto size = frame.size();
		const bool selecting = !selection.empty();
		std::list<Pending> staged;
		if (!selecting) staged.emplace_back(sequence + 1, size, MayCommit(method), std::move(callback));
		if (!worker->Enqueue({ sequence + 1, std::move(frame), Clock::now() + kRequestTimeout,
			std::move(selection) })) return false;
		++sequence;
		if (selecting) state.state = State::Bootstrapping;
		else {
			pending.splice(pending.end(), staged);
			bytes += size;
		}
		return true;
	}

	const RemoteSessionSnapshot& Snapshot() const noexcept { return state; }
	bool HasPending() const noexcept { return !pending.empty(); }

	bool Poll()
	{
		if (!worker) return false;
		std::uint64_t executing{};
		std::optional<RemoteReply> reply;
		switch (worker->Poll(state, executing, reply)) {
		case Worker::Event::Idle: return false;
		case Worker::Event::Updated: return true;
		case Worker::Event::Finished:
			worker.reset();
			CancelPending(executing, std::move(reply));
			return true;
		case Worker::Event::Replied:
			auto request = std::move(pending.front());
			pending.pop_front();
			bytes -= request.bytes;
			request.callback(std::move(*reply));
			return true;
		}
		return false;
	}

	void Disconnect()
	{
		if (!worker || state.state == State::Closing) return;
		state.state = State::Closing;
		std::optional<RemoteReply> reply;
		const auto executing = worker->Cancel(reply);
		CancelPending(executing, std::move(reply));
	}

private:
	void CancelPending(std::uint64_t executing, std::optional<RemoteReply> completed)
	{
		const auto epoch = state.epoch;
		auto remaining = std::exchange(pending, {});
		bytes = 0;
		for (auto& request : remaining) {
			if (completed && completed->id == request.id) {
				request.callback(std::move(*completed));
				continue;
			}
			const bool unknown = executing == request.id && request.mayCommit;
			RemoteReply reply;
			reply.id = request.id;
			reply.epoch = epoch;
			reply.errorCode = unknown ? L"outcome_unknown" : L"disconnected";
			reply.message = unknown ? L"The change may have reached Linux. Inspect it before retrying." :
				L"The remote session ended before the request completed.";
			request.callback(std::move(reply));
		}
	}

	TransportFactory factory;
	RemoteSessionSnapshot state;
	std::uint64_t sequence = 0;
	std::size_t bytes = 0;
	std::list<Pending> pending;
	std::unique_ptr<Worker> worker;
};

RemoteSession::RemoteSession() : RemoteSession(CreateRemoteProcess) {}
RemoteSession::RemoteSession(TransportFactory factory) : m_impl(std::make_unique<Impl>(std::move(factory))) {}
RemoteSession::~RemoteSession() = default;

bool RemoteSession::Connect(RemoteConnectionOptions options)
{
	return m_impl->Start(std::move(options), false);
}

bool RemoteSession::BeginBrowse(RemoteConnectionOptions options)
{
	return m_impl->Start(std::move(options), true);
}

bool RemoteSession::OpenBrowsedFolder(std::wstring absolute)
{
	if (!Snapshot().browsing || m_impl->HasPending() || !IsRemoteWorkspaceValid(absolute)) return false;
	const RemoteObject params{ { L"path", Value(absolute) } };
	return m_impl->Queue(L"openFolder", params, {}, std::move(absolute));
}

bool RemoteSession::Send(std::wstring method, RemoteObject params, Callback callback)
{
	if (!callback || !CanSend(method) || IsRestrictedGitOperation(method) ||
		((method == L"gitStatus" || method == L"gitDiff") && params.contains(L"native"))) return false;
	return m_impl->Queue(method, params, std::move(callback));
}

bool RemoteSession::SendGit(std::wstring method, RemoteObject params, Callback callback)
{
	if (!callback || !CanSend(method) ||
		(!IsRestrictedGitOperation(method) && method != L"gitStatus" && method != L"gitDiff")) return false;
	return m_impl->Queue(method, params, std::move(callback));
}

bool RemoteSession::CanSend(std::wstring_view method) const noexcept
{
	const auto& state = Snapshot();
	return state.state == State::Ready && (!state.browsing || method == L"list") &&
		IsWorkspaceOperation(method) && Supports(state.hello, method);
}

bool RemoteSession::Poll()
{
	return m_impl->Poll();
}

void RemoteSession::Disconnect()
{
	m_impl->Disconnect();
}

bool RemoteSession::IsConnected() const noexcept
{
	return Snapshot().state == State::Ready && !Snapshot().browsing;
}

const RemoteSessionSnapshot& RemoteSession::Snapshot() const noexcept
{
	return m_impl->Snapshot();
}

} // namespace remote
