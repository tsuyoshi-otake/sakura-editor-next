/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <optional>
#include "remote/terminal/RemoteTerminalBackend.h"

#include "remote/identity/RemoteIdentity.h"
#include "remote/session/RemoteProcess.h"

#include <algorithm>
#include <condition_variable>
#include <initializer_list>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <variant>

namespace remote {

class RemoteTerminalBackend;

using namespace std::chrono_literals;
using namespace terminal;

namespace {
using Clock = std::chrono::steady_clock;
using Json = platform::serialization::JsoncValue;
using Phase = RemoteTerminalPhase;

constexpr std::size_t kInputLimit = 16 * 1024;
constexpr std::size_t kOutputLimit = 64 * 1024;
constexpr std::wstring_view kHex = L"0123456789abcdef";
enum class Launch { Interactive, Task };

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

bool SupportsMethods(const RemoteObject& hello, std::initializer_list<std::wstring_view> requiredMethods)
{
	const auto* methods = Field<Json::Array>(hello, L"capabilities");
	if (!methods) return false;
	return std::all_of(requiredMethods.begin(), requiredMethods.end(), [methods](std::wstring_view required) {
		return std::any_of(methods->begin(), methods->end(), [required](const auto& value) {
			const auto* name = std::get_if<std::wstring>(&value.Value());
			return name && *name == required;
		});
	});
}

std::wstring EncodeInput(std::span<const std::uint8_t> source)
{
	std::wstring text;
	text.reserve(source.size() * 2);
	for (const auto byte : source) {
		text += kHex[byte >> 4];
		text += kHex[byte & 15];
	}
	return text;
}

struct IoResult {
	friend class ::remote::RemoteTerminalBackend;
private:
	std::vector<std::uint8_t> data;
	std::size_t accepted = 0;
	bool eof = false;
	bool exited = false;
	unsigned code = 0;
	unsigned signal = 0;

	bool Decode(const RemoteObject& reply, std::size_t offered, std::size_t capacity)
	{
		const auto* text = Field<std::wstring>(reply, L"data");
		const auto* count = Field<std::int64_t>(reply, L"accepted");
		const auto* end = Field<bool>(reply, L"eof");
		const auto* done = Field<bool>(reply, L"exited");
		const auto* status = Field<std::int64_t>(reply, L"code");
		const auto* sig = Field<std::int64_t>(reply, L"signal");
		if (!text || text->size() % 2 || text->size() > capacity * 2 ||
			!count || *count < 0 || static_cast<std::uint64_t>(*count) > offered ||
			!end || !done || !status || *status < 0 || *status > 255 ||
			!sig || *sig < 0 || *sig > 64 || (*sig && *status) || (!*done && (*sig || *status)))
			return false;
		data.reserve(text->size() / 2);
		for (std::size_t i = 0; i < text->size(); i += 2) {
			const auto high = kHex.find((*text)[i]);
			const auto low = kHex.find((*text)[i + 1]);
			if (high == kHex.npos || low == kHex.npos) return false;
			data.push_back(static_cast<std::uint8_t>(high * 16 + low));
		}
		accepted = static_cast<std::size_t>(*count);
		eof = *end;
		exited = *done;
		code = static_cast<unsigned>(*status);
		signal = static_cast<unsigned>(*sig);
		return true;
	}
};

RemoteObject Dimensions(TerminalSize size)
{
	return { { L"rows", Json(std::int64_t{ size.Rows() }) }, { L"columns", Json(std::int64_t{ size.Columns() }) } };
}

// terminalTaskOpen carries two JSON strings within the flat v1 envelope. Keep
// argv and the case-sensitive environment typed until the Linux exec boundary.
int TaskBytes(std::wstring_view value, std::size_t limit)
{
	if (value.empty()) return 0;
	if (value.size() > limit || value.find(L'\0') != value.npos) return -1;
	const int bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	return bytes > 0 && static_cast<std::size_t>(bytes) <= limit ? bytes : -1;
}

void AppendTaskString(std::wstring& out, std::wstring_view value)
{
	out += L'"';
	for (const auto c : value) {
		if (c < 0x20) {
			out += L"\\u00";
			out += kHex[c >> 4];
			out += kHex[c & 15];
		}
		else {
			if (c == L'\\' || c == L'"') out += L'\\';
			out += c;
		}
	}
	out += L'"';
}

bool TaskEnvironmentName(std::wstring_view name)
{
	if (name.empty() || name.size() > 255) return false;
	std::wstring upper;
	for (auto c : name) {
		if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
		if (c != L'_' && !(c >= L'A' && c <= L'Z') &&
			(upper.empty() || c < L'0' || c > L'9')) return false;
		upper += c;
	}
	return !upper.starts_with(L"SAKURA_") && !upper.starts_with(L"HARNESS_") &&
		upper != L"WSLENV" && upper != L"WSL_INTEROP";
}

bool TaskParameters(const TerminalLaunchOptions& options, std::wstring_view root, RemoteObject* params)
{
	if (!options.PrependPathDirectories().empty() || !options.InitialSize().Rows() || !options.InitialSize().Columns() ||
		!IsRemoteWorkspaceValid(root)) return false;
	const auto& executable = options.ExecutablePath();
	const auto& cwd = options.WorkingDirectory();
	const int length = TaskBytes(executable, 4095);
	const auto control = [](wchar_t c) { return c < 0x20 || (c >= 0x7f && c <= 0x9f); };
	if (length <= 0 || executable.find(L'\\') != executable.npos || std::ranges::any_of(executable, control)
		|| TaskBytes(cwd, 4095) <= 0 || std::ranges::any_of(cwd, control) || !IsRemoteWorkspaceValid(cwd)
		|| !cwd.starts_with(root) || (root != L"/" && cwd.size() > root.size() && cwd[root.size()] != L'/')
		|| options.Arguments().size() > 256 || options.EnvironmentOverrides().size() > 256) return false;
	// Reuse the agent's component rules without rewriting what exec receives.
	const auto path = executable.starts_with(L"/") ? executable :
		L"/" + executable.substr(executable.starts_with(L"./") ? 2 : 0);
	if (path == L"/" || !IsRemoteWorkspaceValid(path)) return false;

	constexpr int limit = 128 * 1024;
	int total = length + 1;
	std::wstring arguments = L"[";
	for (const auto& argument : options.Arguments()) {
		const auto bytes = TaskBytes(argument, 32768);
		if (bytes < 0 || (total += bytes + 1) > limit) return false;
		if (params) {
			if (arguments.size() > 1) arguments += L',';
			AppendTaskString(arguments, argument);
		}
	}
	arguments += L']';
	std::set<std::wstring_view> names;
	std::wstring environment = L"{";
	for (const auto& variable : options.EnvironmentOverrides()) {
		const auto& name = variable.Name();
		const auto& value = variable.Value();
		if (!TaskEnvironmentName(name) || !names.insert(name).second) return false;
		if (name == L"PATH" && (!value || value->empty()) && executable.find(L'/') == executable.npos)
			return false;
		const auto bytes = value ? TaskBytes(*value, 32768) : 0;
		if (bytes < 0 || (total += static_cast<int>(name.size()) + bytes + 2) > limit) return false;
		if (params) {
			if (environment.size() > 1) environment += L',';
			AppendTaskString(environment, name);
			environment += L':';
			if (value) AppendTaskString(environment, *value);
			else environment += L"null";
		}
	}
	if (params) {
		environment += L'}';
		params->emplace(L"executable", executable);
		params->emplace(L"cwd", cwd);
		params->emplace(L"arguments", std::move(arguments));
		params->emplace(L"environment", std::move(environment));
	}
	return true;
}

std::uint32_t OpenFailure(std::wstring_view code)
{
	if (code == L"outside_root" || code == L"permission_denied") return ERROR_ACCESS_DENIED;
	if (code == L"invalid_params") return ERROR_INVALID_PARAMETER;
	if (code == L"not_found") return ERROR_FILE_NOT_FOUND;
	if (code == L"not_directory") return ERROR_DIRECTORY;
	if (code == L"unsupported") return ERROR_NOT_SUPPORTED;
	return ERROR_OPEN_FAILED;
}

} // namespace

bool IsValidRemoteTaskLaunch(const TerminalLaunchOptions& options, std::wstring_view root)
{
	return TaskParameters(options, root, nullptr);
}

// The single transport worker owns every RPC. The session reader and writer
// hand off one bounded chunk each; neither can issue an independent exchange.
class RemoteTerminalBackend final : public ITerminalBackend {
public:
	RemoteTerminalBackend(RemoteProjectIdentity identity, std::uint64_t epoch, std::shared_ptr<RemoteTerminalStatus> status,
		RemoteSession::TransportFactory factory, Launch launch)
		: m_binding(std::move(identity)), m_epoch(epoch), m_status(std::move(status)),
		  m_factory(std::move(factory)), m_launch(launch) {}

	~RemoteTerminalBackend() override { Close(); }

	TerminalStartResult Start(const TerminalLaunchOptions& options) override
	{
		RemoteObject params;
		if (m_launch == Launch::Task) {
			if (!TaskParameters(options, m_binding.options.workspace, &params))
				return TerminalStartResult::Failure(ERROR_INVALID_PARAMETER, L"Invalid Linux task launch options.");
		}
		else if (options.ExecutablePath() != L"/bin/bash" || !options.Arguments().empty() ||
			!options.WorkingDirectory().empty() || !options.EnvironmentOverrides().empty() ||
			!options.PrependPathDirectories().empty() || !options.InitialSize().Rows() || !options.InitialSize().Columns())
			return TerminalStartResult::Failure(ERROR_INVALID_PARAMETER, L"Unsupported Linux terminal launch options.");
		const std::lock_guard lock(m_mutex);
		if (m_worker || m_closing)
			return TerminalStartResult::Failure(ERROR_INVALID_STATE, L"The Linux terminal cannot be restarted.");
		m_size = options.InitialSize();
		m_worker.emplace([this](std::stop_token stop, RemoteObject request) {
			Run(stop, request);
		}, std::move(params));
		return TerminalStartResult::Success();
	}

	TerminalBackendReadResult ReadOutput(std::span<std::uint8_t> destination,
		std::chrono::milliseconds timeout) override
	{
		using Status = TerminalBackendReadStatus;
		if (destination.empty()) return { Status::Failed, 0, ERROR_INVALID_PARAMETER };
		std::unique_lock lock(m_mutex);
		if (!m_changed.wait_for(lock, timeout, [&] { return m_done || m_eof || !m_output.empty(); }))
			return {};
		if (m_output.empty()) return m_error ? TerminalBackendReadResult{ Status::Failed, 0, m_error }
			: TerminalBackendReadResult{ Status::EndOfFile, 0, 0 };
		const auto amount = (std::min)(destination.size(), m_output.size() - m_offset);
		std::copy_n(m_output.data() + m_offset, amount, destination.data());
		m_offset += amount;
		if (m_offset == m_output.size()) {
			m_output.clear();
			m_offset = 0;
			m_changed.notify_all();
		}
		return { Status::Data, amount, 0 };
	}

	TerminalBackendWriteResult WriteInput(std::span<const std::uint8_t> source) override
	{
		using Status = TerminalBackendWriteStatus;
		std::unique_lock lock(m_mutex);
		if (m_status->phase != Phase::Running || m_closing || m_eof || m_done)
			return { Status::Closed, 0, ERROR_NOT_READY };
		if (source.empty() || !m_input.empty() || m_accepted)
			return { Status::Failed, 0, ERROR_INVALID_PARAMETER };
		m_input = EncodeInput(source.first((std::min)(source.size(), kInputLimit)));
		m_status->transfer.Writing(true);
		m_changed.notify_all();
		return AwaitAcknowledgement(lock);
	}

	TerminalBackendOperationResult Resize(TerminalSize size) override
	{
		const std::lock_guard lock(m_mutex);
		if (m_done || m_closing || !m_worker || !size.Rows() || !size.Columns())
			return { false, ERROR_INVALID_PARAMETER };
		m_size = size;
		m_changed.notify_all();
		return { true, 0 };
	}

	void RequestGracefulClose() noexcept override
	{
		const std::lock_guard lock(m_mutex);
		if (m_done || m_closing) return;
		m_closing = true;
		m_status->transfer.Disconnect();
		if (!m_worker) {
			m_done = true;
			m_error = ERROR_CANCELLED;
			m_status->errorCode = m_error;
			m_status->localCleanupConfirmed = true;
			m_status->phase = Phase::Failed;
		}
		else m_status->phase = Phase::Closing;
		m_changed.notify_all();
	}

	TerminalBackendExitResult WaitForExit(std::chrono::milliseconds timeout) noexcept override
	{
		std::unique_lock lock(m_mutex);
		if (!m_changed.wait_for(lock, timeout, [&] { return m_done; })) return {};
		if (m_error) return { TerminalBackendExitStatus::Failed, 0, m_error };
		return { TerminalBackendExitStatus::Exited, m_exitCode, 0 };
	}

	void ForceTerminate() noexcept override
	{
		RequestGracefulClose();
		if (m_worker) m_worker->request_stop();
		m_changed.notify_all();
	}

	void Close() noexcept override
	{
		RequestGracefulClose();
		if (!m_worker || !m_worker->joinable()) return;
		if (WaitForExit(CTerminalSession::kGracefulCloseTimeout).status == TerminalBackendExitStatus::TimedOut)
			ForceTerminate();
		m_worker->join();
	}

private:
	TerminalBackendWriteResult AwaitAcknowledgement(std::unique_lock<std::mutex>& lock)
	{
		using Status = TerminalBackendWriteStatus;
		// A positive ACK advances the session writer by exactly that prefix.
		// Lost ACKs terminate the channel; never replay input on another one.
		if (!m_changed.wait_for(lock, 12s, [&] { return m_accepted || m_done || m_closing || m_eof; })) {
			if (m_worker) m_worker->request_stop();
			return { Status::Failed, 0, ERROR_TIMEOUT };
		}
		if (m_accepted) {
			m_status->transfer.Writing(false);
			return { Status::Completed, std::exchange(m_accepted, 0), 0 };
		}
		return { Status::Failed, 0, m_error ? m_error : ERROR_BROKEN_PIPE };
	}
	// The handshake may have overlapped RequestGracefulClose. Decide under
	// the same lock as that request, then notify without holding the lock.
	void PublishRunning(bool transfers)
	{
		{
			const std::lock_guard lock(m_mutex);
			if (m_closing) return;
			if (transfers) m_status->transfer.Bind(m_epoch, m_binding.uid);
			m_status->phase = Phase::Running;
		}
		if (m_status->onReady) {
			// A missed UI notification must not terminate a live shell.
			(void)platform::foundation::CallbackBoundary::Try([&] { m_status->onReady(); });
		}
	}

	void Run(std::stop_token stop, RemoteObject& params) noexcept
	{
		std::unique_ptr<IRemoteTransport> transport;
		std::uint32_t error = ERROR_GEN_FAILURE;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			transport = m_factory ? m_factory() : CreateRemoteTerminalProcess();
			if (transport) error = Serve(*transport, stop, params);
		})) {
			error = ERROR_UNHANDLED_EXCEPTION;
		}
		m_status->transfer.Disconnect();
		const bool cleaned = !transport || transport->Close();
		m_status->localCleanupConfirmed = cleaned;
		const std::lock_guard lock(m_mutex);
		m_error = !cleaned && !error ? ERROR_TIMEOUT : error;
		m_status->errorCode = m_error;
		m_done = true;
		m_status->phase = m_error ? Phase::Failed : Phase::Exited;
		m_changed.notify_all();
	}

	std::uint32_t Serve(IRemoteTransport& transport, std::stop_token stop, RemoteObject& params)
	{
		RemoteSessionSnapshot session;
		session.options = m_binding.options;
		const auto deadline = Clock::now() + 30s;
		if (!transport.Open(session.options, stop, deadline).errorCode.empty() ||
			!RemoteHandshake(transport, stop, deadline, session).errorCode.empty())
			return ERROR_CONNECTION_ABORTED;
		if (!MatchesRemoteReconnect(m_binding, session)) return ERROR_ACCESS_DENIED;
		const auto method = m_launch == Launch::Task ? L"terminalTaskOpen" : L"terminalOpen";
		if (!SupportsMethods(session.hello, { method, L"terminalIo", L"terminalClose" })) return ERROR_NOT_SUPPORTED;
		const bool transfers = m_launch == Launch::Interactive &&
			SupportsMethods(session.hello, { L"terminalTransferBegin", L"terminalTransferChunk",
			L"terminalTransferCommit", L"terminalTransferAbort", L"terminalTransferPaste" });
		TerminalSize size;
		{
			const std::lock_guard lock(m_mutex);
			if (m_closing || stop.stop_requested()) return ERROR_CANCELLED;
			size = m_size;
		}
		RemoteReply open;
		open.id = 3;
		params.merge(Dimensions(size));
		const auto outcome = RemoteExchange(transport, stop, Clock::now() + 10s, method, params, open);
		params.clear(); // Do not retain command or environment during the PTY session.
		if (!outcome.errorCode.empty()) {
			if (outcome.errorCode == L"timeout") return ERROR_TIMEOUT;
			if (outcome.errorCode == L"protocol_error") return ERROR_INVALID_DATA;
			return ERROR_CONNECTION_ABORTED;
		}
		if (!open.Succeeded()) return OpenFailure(open.errorCode);
		const auto* running = Field<bool>(open.result, L"running");
		if (!running || !*running) return ERROR_INVALID_DATA;
		PublishRunning(transfers);
		return Pump(transport, stop, transfers);
	}

	std::uint32_t Pump(IRemoteTransport& transport, std::stop_token stop, bool transfers)
	{
		std::uint64_t id = 4;
		unsigned idle = 0;
		while (!stop.stop_requested()) {
			// Alternate a single bounded transfer step with normal PTY I/O.
			// A large drop must never monopolize the session's only channel.
			if (transfers && !m_status->transfer.Advance(transport, stop, id)) return ERROR_CONNECTION_ABORTED;
			RemoteObject params;
			std::size_t offered = 0;
			std::size_t capacity = 0;
			bool closing = false;
			{
				std::unique_lock lock(m_mutex);
				// Backpressure: retain no extra output beyond one frame. Refresh
				// the lease even if the terminal renderer remains suspended.
				m_changed.wait_for(lock, 1s, [&] {
					return m_output.empty() || !m_input.empty() || m_closing || stop.stop_requested() ||
						m_status->transfer.Active();
				});
				if (stop.stop_requested()) return ERROR_CANCELLED;
				closing = m_closing;
				if (!closing) {
					capacity = m_output.empty() && !m_eof ? kOutputLimit : 0;
					offered = m_input.size() / 2;
					params = Dimensions(m_size);
					params.emplace(L"limit", static_cast<std::int64_t>(capacity));
					params.emplace(L"input", m_input);
					params.emplace(L"waitMs", std::int64_t{ m_status->transfer.Active() ? 0 :
						(offered ? 25 : (idle < 5 ? 35 : 100)) });
				}
			}
			RemoteReply reply;
			reply.id = id++;
			const auto method = closing ? L"terminalClose" : L"terminalIo";
			const auto deadline = Clock::now() + (closing ? 1400ms : 10s);
			const auto outcome = RemoteExchange(transport, stop, deadline, method, params, reply);
			if (!outcome.errorCode.empty() || !reply.Succeeded()) return ERROR_CONNECTION_ABORTED;
			IoResult result;
			if (!result.Decode(reply.result, offered, capacity) || (closing && (!result.exited || !result.eof)))
				return ERROR_INVALID_DATA;
			const std::lock_guard lock(m_mutex);
			if ((m_eof && !result.eof) || (m_status->stopConfirmed && (!result.exited ||
				m_status->signal != result.signal || (!result.signal && m_exitCode != result.code))))
				return ERROR_INVALID_DATA;
			idle = result.data.empty() && !result.accepted ? (std::min)(5U, idle + 1) : 0;
			if (!result.data.empty()) m_output = std::move(result.data);
			if (result.accepted) {
				m_input.clear();
				m_accepted = result.accepted;
			}
			m_eof = result.eof;
			if (result.eof || result.exited) {
				m_status->phase = Phase::Closing;
				m_status->transfer.Disconnect();
			}
			if (result.exited) {
				m_exitCode = result.signal ? 128 + result.signal : result.code;
				m_status->signal = result.signal;
				m_status->stopConfirmed = true;
			}
			m_changed.notify_all();
			if (m_eof && result.exited) return 0;
		}
		return ERROR_CANCELLED;
	}

	const RemoteProjectIdentity m_binding;
	const std::uint64_t m_epoch;
	const std::shared_ptr<RemoteTerminalStatus> m_status;
	const RemoteSession::TransportFactory m_factory;
	const Launch m_launch;
	std::mutex m_mutex;
	std::condition_variable m_changed;
	TerminalSize m_size;
	std::wstring m_input;
	std::size_t m_accepted = 0;
	std::vector<std::uint8_t> m_output;
	std::size_t m_offset = 0;
	std::uint32_t m_error = 0;
	std::uint32_t m_exitCode = 0;
	bool m_closing = false;
	bool m_eof = false;
	bool m_done = false;
	// Constructed on admission, destroyed before any state read by Run.
	std::optional<std::jthread> m_worker;
};

static std::unique_ptr<terminal::ITerminalBackend> CreateBoundBackend(Launch launch,
	const RemoteSessionSnapshot& connected, std::shared_ptr<RemoteTerminalStatus> status,
	RemoteSession::TransportFactory factory)
{
	auto identity = BuildRemoteProjectIdentity(connected);
	if (!identity || !connected.epoch || connected.sessionId.empty()) return nullptr;
	if (!status) status = std::make_shared<RemoteTerminalStatus>();
	return std::make_unique<RemoteTerminalBackend>(
		std::move(*identity), connected.epoch, std::move(status), std::move(factory), launch);
}

std::unique_ptr<terminal::ITerminalBackend> CreateRemoteTerminalBackend(
	const RemoteSessionSnapshot& connected, std::shared_ptr<RemoteTerminalStatus> status,
	RemoteSession::TransportFactory factory)
{
	return CreateBoundBackend(Launch::Interactive, connected, std::move(status), std::move(factory));
}

std::unique_ptr<terminal::ITerminalBackend> CreateRemoteTaskBackend(
	const RemoteSessionSnapshot& connected, std::shared_ptr<RemoteTerminalStatus> status,
	RemoteSession::TransportFactory factory)
{
	return CreateBoundBackend(Launch::Task, connected, std::move(status), std::move(factory));
}

} // namespace remote
