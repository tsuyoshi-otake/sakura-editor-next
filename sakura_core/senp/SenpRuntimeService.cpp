/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "senp/SenpRuntimeService.h"
#include "cxx/WindowMessage.hpp"

#include "senp/SenpChildJob.h"
#include "platform/foundation/NativeWorkerThread.h"
#include "senp/SenpManagementService.h"
#include "workbench/commands/CommandArgumentsJson.h"
#include <sakura/serialization/JsoncDocument.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>

namespace senp {
namespace {

using platform::serialization::JsoncValue;

constexpr DWORD kProtocolTimeoutMilliseconds = 1000;
constexpr std::size_t kMaximumFrameBytes = 4U * 1024U * 1024U;
//! Longest admitted line, in UTF-16 code units.
constexpr std::size_t kMaximumLineUnits = 64U * 1024U;
//! Most slots one `decorations` reply may carry. The bundled indent
//! extension caps its own output per request at the same count.
constexpr std::size_t kMaximumReplySlots = 10000;
//! Byte bound on the pending queue. An entry is charged its key twice (the
//! queue and its dedupe set each hold a copy) plus its own size.
constexpr std::size_t kMaximumPendingBytes = 4U * 1024U * 1024U;
//! Byte bound on the decoration cache. An entry is charged its key twice
//! (the map and its LRU list each hold a copy), its decoration vector's
//! capacity, and its own size.
constexpr std::size_t kMaximumCacheBytes = 16U * 1024U * 1024U;
//! One `decorate` frame carries at most kMaximumBatchLines lines. Past its
//! first line it carries at most kMaximumBatchUnits UTF-16 units, so an
//! extension that emits at most one slot per unit (the indent extension
//! emits one per indent level) never exceeds kMaximumReplySlots because
//! of how lines were grouped; a longer first line travels alone, exactly
//! as it would unbatched.
constexpr std::size_t kMaximumBatchLines = 64;
constexpr std::size_t kMaximumBatchUnits = kMaximumReplySlots;
//! The longest key: "<generation>:<tabSize>:" plus the line's UTF-8, at
//! most 3 bytes per UTF-16 unit.
constexpr std::size_t kMaximumKeyBytes = 20U + 1U + 2U + 1U + kMaximumLineUnits * 3U;

//! Worst-case `decorate` frame for `units` UTF-16 units over `lines` lines:
//! AppendQuoted's widest expansion is a control character escaped to six
//! bytes (\u00XX), each line adds its `{"line":N,"text":""},` wrapper, and
//! the frame adds its header.
constexpr std::size_t WorstCaseDecorateFrameBytes(std::size_t units, std::size_t lines) noexcept
{
	return units * 6U + lines * 32U + 128U;
}
static_assert(WorstCaseDecorateFrameBytes(kMaximumLineUnits, 1) <= kMaximumFrameBytes,
	"a lone longest line always fits one decorate frame");
static_assert(WorstCaseDecorateFrameBytes(kMaximumBatchUnits, kMaximumBatchLines) <= kMaximumFrameBytes,
	"a full batch always fits one decorate frame");

class ScopedHandle final {
public:
	ScopedHandle() = default;
	explicit ScopedHandle(HANDLE value) noexcept : m_value(value) {}
	~ScopedHandle() { Reset(); }
	ScopedHandle(const ScopedHandle&) = delete;
	ScopedHandle& operator=(const ScopedHandle&) = delete;
	ScopedHandle(ScopedHandle&& other) noexcept : m_value(std::exchange(other.m_value, nullptr)) {}
	ScopedHandle& operator=(ScopedHandle&& other) noexcept
	{
		if (this != &other) Reset(std::exchange(other.m_value, nullptr));
		return *this;
	}
	void Reset(HANDLE value = nullptr) noexcept
	{
		if (m_value != nullptr && m_value != INVALID_HANDLE_VALUE) ::CloseHandle(m_value);
		m_value = value;
	}
	[[nodiscard]] HANDLE Get() const noexcept { return m_value; }
	[[nodiscard]] HANDLE* Put() noexcept { return &m_value; }
	[[nodiscard]] bool Valid() const noexcept { return m_value != nullptr && m_value != INVALID_HANDLE_VALUE; }

private:
	HANDLE m_value = nullptr;
};

std::wstring QuoteArgument(std::wstring_view value)
{
	if (!value.empty() && value.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(value);
	std::wstring result(1, L'\"');
	std::size_t slashes = 0;
	for (const wchar_t ch : value) {
		if (ch == L'\\') { ++slashes; continue; }
		if (ch == L'\"') {
			result.append(slashes * 2 + 1, L'\\');
			result.push_back(ch);
			slashes = 0;
			continue;
		}
		result.append(slashes, L'\\');
		slashes = 0;
		result.push_back(ch);
	}
	result.append(slashes * 2, L'\\');
	result.push_back(L'\"');
	return result;
}

std::wstring HostExecutable()
{
	std::array<wchar_t, 32768> path{};
	const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	if (length == 0 || length >= path.size()) return {};
	return (std::filesystem::path(std::wstring(path.data(), length)).parent_path()
		/ L"sakura-senp-host.exe").native();
}

bool WriteAll(HANDLE pipe, const void* bytes, std::size_t length) noexcept
{
	const auto* cursor = static_cast<const std::byte*>(bytes);
	while (length > 0) {
		DWORD written = 0;
		const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(length, 64U * 1024U));
		if (!::WriteFile(pipe, cursor, chunk, &written, nullptr) || written == 0) return false;
		cursor += written;
		length -= written;
	}
	return true;
}

// The v1 transport is a pair of anonymous pipes from CreatePipe, which do not
// support overlapped I/O, so the event-driven wait used by the v2 Transfer is
// not available without changing the transport. This bounded PeekNamedPipe
// poll stands instead: it is capped by kProtocolTimeoutMilliseconds, runs only
// on the v1 worker thread, and checks host-process exit on every iteration.
bool ReadExactTimed(HANDLE pipe, HANDLE process, void* bytes, std::size_t length) noexcept
{
	auto* cursor = static_cast<std::byte*>(bytes);
	const ULONGLONG deadline = ::GetTickCount64() + kProtocolTimeoutMilliseconds;
	while (length > 0) {
		DWORD available = 0;
		if (!::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) return false;
		if (available == 0) {
			if (::WaitForSingleObject(process, 0) == WAIT_OBJECT_0 || ::GetTickCount64() >= deadline) return false;
			::Sleep(1);
			continue;
		}
		DWORD read = 0;
		const DWORD wanted = static_cast<DWORD>(std::min<std::size_t>(length, available));
		if (!::ReadFile(pipe, cursor, wanted, &read, nullptr) || read == 0) return false;
		cursor += read;
		length -= read;
	}
	return true;
}

class HostProcess final : public detail::ISenpExtensionHost {
public:
	explicit HostProcess(std::wstring hostExecutable) : m_hostExecutable(std::move(hostExecutable)) {}
	~HostProcess() override { Close(); }
	HostProcess(const HostProcess&) = delete;
	HostProcess& operator=(const HostProcess&) = delete;

	[[nodiscard]] bool Open(std::wstring_view modulePath, std::wstring_view moduleSha256) override
	{
		Close();
		const bool validDigest = moduleSha256.size() == 64
			&& std::ranges::all_of(moduleSha256, [](wchar_t ch) {
				return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f');
			});
		const auto& executable = !m_hostExecutable.empty() ? m_hostExecutable : HostExecutable();
		if (!validDigest || executable.empty() || !std::filesystem::is_regular_file(executable)
			|| !std::filesystem::is_regular_file(std::filesystem::path(modulePath))) return false;
		// Child-side handles are created non-inheritable; the inherit flag is
		// set only for the minimal window around CreateProcessW below.
		SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, FALSE };
		ScopedHandle childInput;
		ScopedHandle childOutput;
		if (!::CreatePipe(childInput.Put(), m_input.Put(), &security, 0)
			|| !::CreatePipe(m_output.Put(), childOutput.Put(), &security, 0)) return false;
		ScopedHandle nullError(::CreateFileW(L"NUL", GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
		if (!nullError.Valid()) return false;

		m_job.Reset(::CreateJobObjectW(nullptr, nullptr));
		if (!m_job.Valid() || !ConfigureChildJob(m_job.Get(), kExtensionHostJobLimits)) return false;

		std::wstring command = QuoteArgument(executable) + L" --component " + QuoteArgument(modulePath)
			+ L" --component-sha256 " + QuoteArgument(moduleSha256);
		const auto process = detail::LaunchSenpChildProcess(executable, command,
			{ childInput.Get(), childOutput.Get(), nullError.Get() },
			CREATE_NO_WINDOW, m_job.Get());
		childInput.Reset();
		childOutput.Reset();
		nullError.Reset();
		if (!process) return false;
		m_process.Reset(process->hProcess);
		m_thread.Reset(process->hThread);
		m_assignedToJob = true;
		std::string response;
		return Exchange(R"({"type":"hello","protocol":1})", response)
			&& detail::AcceptExtensionHello(response);
	}

	[[nodiscard]] detail::EDecorateResult Decorate(std::uint32_t tabSize,
		const std::vector<detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, IndentDecoration>>& slots) override
	{
		std::string request = R"({"type":"decorate","revision":1,"tabSize":)";
		request += std::to_string(tabSize);
		request += R"(,"lines":[)";
		for (std::size_t index = 0; index < lines.size(); ++index) {
			if (index != 0) request.push_back(',');
			request += R"({"line":)";
			request += std::to_string(lines[index].line);
			request += R"(,"text":)";
			workbench::commands::json::AppendQuoted(request, lines[index].text);
			request.push_back('}');
		}
		request += R"(]})";
		std::string response;
		if (!Exchange(request, response)) return detail::EDecorateResult::Failed;
		return detail::ClassifyDecorationReply(response,
			static_cast<std::uint32_t>(lines.size()), slots);
	}

	void Close() noexcept override
	{
		if (m_process.Valid() && ::WaitForSingleObject(m_process.Get(), 0) != WAIT_OBJECT_0) {
			std::string ignored;
			(void)Exchange(R"({"type":"shutdown"})", ignored);
			if (::WaitForSingleObject(m_process.Get(), 200) != WAIT_OBJECT_0) {
				if (m_assignedToJob) (void)::TerminateJobObject(m_job.Get(), ERROR_CANCELLED);
				else (void)::TerminateProcess(m_process.Get(), ERROR_CANCELLED);
				(void)::WaitForSingleObject(m_process.Get(), 1000);
			}
		}
		m_input.Reset();
		m_output.Reset();
		m_thread.Reset();
		m_process.Reset();
		m_job.Reset();
		m_assignedToJob = false;
	}

private:
	[[nodiscard]] bool Exchange(std::string_view request, std::string& response)
	{
		if (!m_input.Valid() || !m_output.Valid() || !m_process.Valid()
			|| request.empty() || request.size() > kMaximumFrameBytes) return false;
		const auto length = static_cast<std::uint32_t>(request.size());
		if (!WriteAll(m_input.Get(), &length, sizeof(length))
			|| !WriteAll(m_input.Get(), request.data(), request.size())) return false;
		std::uint32_t responseLength = 0;
		if (!ReadExactTimed(m_output.Get(), m_process.Get(), &responseLength, sizeof(responseLength))
			|| responseLength == 0 || responseLength > kMaximumFrameBytes) return false;
		response.resize(responseLength);
		return ReadExactTimed(m_output.Get(), m_process.Get(), response.data(), response.size());
	}

	const std::wstring m_hostExecutable;
	ScopedHandle m_input;
	ScopedHandle m_output;
	ScopedHandle m_process;
	ScopedHandle m_thread;
	ScopedHandle m_job;
	bool m_assignedToJob = false;
};

class PendingLine final {
public:
	PendingLine(std::string encoded, std::size_t offset, std::size_t length, std::uint32_t tab,
		std::uintptr_t requester, std::size_t cost) noexcept
		: key(std::move(encoded)), textOffset(offset), units(length), tabSize(tab), repaintWindow(requester), bytes(cost) {}
	//! The queue retains a requester token, never ownership of an editor.
	//! Resolve it only after the result is visible and the lock is released.
	void Repaint(const detail::SenpRuntimeHooks& hooks) const {
		if (!repaintWindow) return;
		if (const auto& notify = hooks.OnRepaint()) {
			notify(repaintWindow);
			return;
		}
		const auto window = cxx::WindowMessage::Sender(repaintWindow);
		if (::IsWindow(window)) ::InvalidateRect(window, nullptr, FALSE);
	}
private:
	friend class DecorationWorker;
	//! "<generation>:<tabSize>:<UTF-8 line>"; the only copy of the line text,
	//! re-decoded from `textOffset` when the worker builds the frame.
	std::string key;
	std::size_t textOffset = 0;
	//! The line's UTF-16 length, counted against kMaximumBatchUnits.
	std::size_t units = 0;
	std::uint32_t tabSize = 4;
	std::uintptr_t repaintWindow = 0;
	//! Accounted bytes against kMaximumPendingBytes.
	std::size_t bytes = 0;
};
// The longest admitted line always fits an empty pending queue, so
// admission never starves a line that is alone in the queue.
static_assert(2U * kMaximumKeyBytes + sizeof(PendingLine) <= kMaximumPendingBytes,
	"the longest admitted line always fits the pending byte cap");

//! The `(id, modulePath, moduleSha256)` triple that decides whether a host
//! survives a management revision change.
class ExtensionIdentity final {
public:
	ExtensionIdentity(std::wstring extension, std::wstring path, std::wstring digest) noexcept
		: id(std::move(extension)), modulePath(std::move(path)), moduleSha256(std::move(digest)) {}
	[[nodiscard]] auto operator<=>(const ExtensionIdentity&) const = default;
private:
	friend class DecorationWorker;
	std::wstring id;
	std::wstring modulePath;
	std::wstring moduleSha256;
};

//! Retired identities and the diagnostic each one surfaces.
using RetiredHosts = std::map<ExtensionIdentity, std::wstring>;

//! VS Code's extension-host crash policy
//! (`ExtensionHostCrashTracker` in abstractExtensionService.ts): crashes older
//! than this window do not count, and the identity retires on the third crash
//! inside it. VS Code tracks one host serving every extension; a v1 host here
//! is one extension's process, so the same policy applies per identity.
constexpr auto kExtensionHostCrashWindow = std::chrono::minutes(5);
constexpr std::size_t kExtensionHostCrashLimit = 3;
using CrashMap = std::map<ExtensionIdentity, std::deque<std::chrono::steady_clock::time_point>>;

class LiveHost final {
public:
	LiveHost(ExtensionIdentity extension, std::unique_ptr<detail::ISenpExtensionHost> instance) noexcept
		: identity(std::move(extension)), host(std::move(instance)) {}
private:
	friend class DecorationWorker;
	ExtensionIdentity identity;
	std::unique_ptr<detail::ISenpExtensionHost> host;
};

class DecorationWorker final : public std::enable_shared_from_this<DecorationWorker> {
public:
	explicit DecorationWorker(ISenpManagementService& management,
		detail::SenpRuntimeHooks hooks)
		: m_management(management), m_hooks(std::move(hooks)) {}

	[[nodiscard]] bool Start()
	{
		std::lock_guard lock(m_mutex);
		if (m_stop) return false;
		if (m_state == ERuntimeState::Ready || m_state == ERuntimeState::ReadyWithDiagnostics) return true;
		try {
			m_worker = platform::foundation::CNativeWorkerThread::Start<DecorationWorker, &DecorationWorker::WorkerMain>(this);
		} catch (const std::exception&) {
			StoppedLocked();
			return false;
		}
		m_state = ERuntimeState::Ready;
		++m_revision;
		return true;
	}

	void Stop() noexcept
	{
		bool onWorker;
		{
			std::lock_guard lock(m_mutex);
			m_stop = true;
			onWorker = m_workerId == std::this_thread::get_id();
		}
		m_changed.notify_all();
		// A repaint callback can request shutdown. It cannot wait on itself
		// or on another caller joining this worker.
		if (onWorker) return;
		std::lock_guard join(m_joinMutex);
		if (m_worker.Started()) (void)m_worker.Join();
		std::lock_guard lock(m_mutex);
		StoppedLocked();
	}

	void NotifyExtensionsChanged() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (m_stop) return;
		++m_extensionSetGeneration;
		DiscardDecorationsLocked();
	}

	[[nodiscard]] std::optional<std::vector<IndentDecoration>> RequestIndentDecorations(
		std::wstring_view line, std::uint32_t tabSize, std::uintptr_t repaintWindow)
	{
		if (line.size() > kMaximumLineUnits || tabSize == 0 || tabSize > 32) {
			return std::vector<IndentDecoration>{};
		}
		// The key is the only stored copy of the text: a line whose UTF-8
		// encoding cannot round-trip (an unpaired surrogate, or any other
		// lossy conversion) is never queued, so the worker never decorates
		// text that differs from what was painted.
		const auto utf8 = workbench::commands::json::ToUtf8(line);
		const auto roundTrip = workbench::commands::json::ToWideStrict(utf8);
		if (!roundTrip || *roundTrip != line) return std::vector<IndentDecoration>{};
		std::lock_guard lock(m_mutex);
		// Package changes explicitly advance this runtime-owned generation. Paint
		// never takes the management-service lock or copies the extension catalog.
		std::string key = std::to_string(m_extensionSetGeneration);
		key.push_back(':');
		key += std::to_string(tabSize);
		key.push_back(':');
		const std::size_t textOffset = key.size();
		key += utf8;
		if (m_stop || (m_state != ERuntimeState::Ready && m_state != ERuntimeState::ReadyWithDiagnostics)) {
			return std::vector<IndentDecoration>{};
		}
		if (const auto found = m_cache.find(key); found != m_cache.end()) {
			m_cacheOrder.splice(m_cacheOrder.begin(), m_cacheOrder, found->second.order);
			return found->second.decorations;
		}
		if (m_pendingKeys.contains(key)) return std::nullopt;
		const std::size_t bytes = 2U * key.size() + sizeof(PendingLine);
		// A refused admission answers an explicit empty result, the same
		// terminal an invalid line gets: `nullopt` here would promise a repaint
		// nothing was queued to deliver.
		if (m_pendingBytes + bytes > kMaximumPendingBytes) return std::vector<IndentDecoration>{};
		m_pendingKeys.insert(key);
		m_pendingBytes += bytes;
		m_pending.emplace_back(std::move(key), textOffset, line.size(), tabSize, repaintWindow, bytes);
		m_changed.notify_one();
		return std::nullopt;
	}

	[[nodiscard]] RuntimeSnapshot Snapshot()
	{
		std::lock_guard lock(m_mutex);
		return { m_state, m_revision, m_activeHosts, m_diagnostic };
	}

private:
	// Invalidate both sides of the pending/cache invariant in one lock
	// acquisition. Neither cancellation nor shutdown needs to allocate.
	void DiscardDecorationsLocked() noexcept
	{
		m_pending.clear();
		m_pendingBytes = 0;
		m_pendingKeys.clear();
		InvalidateCacheLocked();
	}

	void StoppedLocked()
	{
		if (m_state == ERuntimeState::Stopped) return;
		m_stop = true;
		m_workerId = {};
		m_retryPending = false;
		DiscardDecorationsLocked();
		m_activeHosts = 0;
		m_state = ERuntimeState::Stopped;
		++m_revision;
	}

	//! Drops every cached result. Called only when the effective host set or
	//! the extension-set generation changed - never as an overflow policy,
	//! where oldest-first eviction is the contract.
	void InvalidateCacheLocked() noexcept
	{
		m_cache.clear();
		m_cacheOrder.clear();
		m_cacheBytes = 0;
	}

	void StoreResultLocked(std::string key, std::vector<IndentDecoration> decorations)
	{
		const std::size_t bytes = 2U * key.size()
			+ decorations.capacity() * sizeof(IndentDecoration) + sizeof(CacheEntry);
		m_cacheOrder.push_front(key);
		m_cache.emplace(std::move(key), CacheEntry{ m_cacheOrder.begin(), std::move(decorations), bytes });
		m_cacheBytes += bytes;
		// Least recently used first. The entry just stored always stays, even
		// when it alone exceeds the cap (many hosts, each contributing up to
		// kMaximumReplySlots), so its repaint finds a value instead of
		// re-queueing the same work.
		while (m_cacheBytes > kMaximumCacheBytes && m_cacheOrder.size() > 1) {
			const auto oldest = m_cache.find(m_cacheOrder.back());
			m_cacheBytes -= oldest->second.bytes;
			m_cache.erase(oldest);
			m_cacheOrder.pop_back();
		}
	}

	void PublishHostSetLocked(std::size_t activeHosts, const RetiredHosts& retired)
	{
		m_activeHosts = activeHosts;
		m_diagnostic = RetirementDiagnostic(retired);
		m_state = m_diagnostic.empty()
			? ERuntimeState::Ready : ERuntimeState::ReadyWithDiagnostics;
		++m_revision;
	}

	//! The snapshot names the first retired identity's reason; no retired
	//! identity means every desired host is live.
	[[nodiscard]] static std::wstring RetirementDiagnostic(const RetiredHosts& retired)
	{
		return retired.empty() ? std::wstring{} : retired.begin()->second;
	}

	//! The crash-window state VS Code's ExtensionHostCrashTracker keeps:
	//! crashes older than the window fall off before the new one is counted,
	//! and the answer is how many remain inside it.
	[[nodiscard]] std::size_t RecordCrash(CrashMap& crashes, const ExtensionIdentity& identity)
	{
		const auto now = m_hooks.Now();
		auto& recent = crashes[identity];
		while (!recent.empty() && now - recent.front() >= kExtensionHostCrashWindow) {
			recent.pop_front();
		}
		recent.push_back(now);
		return recent.size();
	}

	//! The diagnostic a third crash inside the window publishes, matching VS
	//! Code's "Extension host terminated unexpectedly 3 times within the last
	//! 5 minutes" with the extension named instead of the host.
	[[nodiscard]] static std::wstring CrashRetirementDiagnostic(const ExtensionIdentity& identity)
	{
		return L"A SENP extension host terminated unexpectedly 3 times within the last 5 minutes: "
			+ identity.id;
	}

	//! VS Code's crash policy at one failed host (R0's explicit terminal, now
	//! counted rather than instant): the crash is recorded against the
	//! identity, the host is closed, and the cache is invalidated because the
	//! effective host set changed. Fewer than three crashes inside the window
	//! leaves the identity restartable - the worker wakes to reopen it at the
	//! next boundary; the third retires it like the old first failure did.
	[[nodiscard]] std::vector<LiveHost>::iterator FailHost(
		std::vector<LiveHost>& hosts, std::vector<LiveHost>::iterator failed,
		RetiredHosts& retired, CrashMap& crashes)
	{
		const auto identity = failed->identity;
		const std::size_t recent = RecordCrash(crashes, identity);
		failed->host->Close();
		const auto next = hosts.erase(failed);
		const bool exhausted = recent >= kExtensionHostCrashLimit;
		if (exhausted) {
			retired.emplace(identity, CrashRetirementDiagnostic(identity));
		}
		{
			std::lock_guard lock(m_mutex);
			InvalidateCacheLocked();
			PublishHostSetLocked(hosts.size(), retired);
			if (!exhausted) m_retryPending = true;
		}
		m_changed.notify_all();
		return next;
	}

	//! Opens every desired identity that is neither live nor retired - a new
	//! package, or a crashed host coming back at a later boundary. A failed
	//! open counts as a crash, so a host that can never start retires after
	//! three attempts inside the window instead of being retried forever.
	//! Every identity is tried at most once per call, never in a tight loop.
	void OpenMissingHosts(const std::set<ExtensionIdentity>& desired,
		std::vector<LiveHost>& hosts, RetiredHosts& retired, CrashMap& crashes,
		const std::function<std::unique_ptr<detail::ISenpExtensionHost>()>& factory,
		bool& changed)
	{
		bool retry = false;
		for (const auto& identity : desired) {
			if (retired.contains(identity)
				|| std::ranges::find(hosts, identity, &LiveHost::identity) != hosts.end()) continue;
			auto host = factory();
			if (host && host->Open(identity.modulePath, identity.moduleSha256)) {
				hosts.push_back({ identity, std::move(host) });
			} else if (RecordCrash(crashes, identity) >= kExtensionHostCrashLimit) {
				retired.emplace(identity, CrashRetirementDiagnostic(identity));
			} else {
				retry = true;
			}
			changed = true;
		}
		const auto diagnostic = RetirementDiagnostic(retired);
		std::lock_guard lock(m_mutex);
		if (changed) InvalidateCacheLocked();
		// Releasing a retirement changes no live host, but its diagnostic
		// must still clear.
		if (changed || diagnostic != m_diagnostic) {
			PublishHostSetLocked(hosts.size(), retired);
		}
		if (retry) m_retryPending = true;
	}

	//! R3's per-host restart: diff the desired identities against the live
	//! set, close only removed/changed hosts, open only added/changed ones,
	//! and invalidate the cache only when the effective set changed.
	void ReconcileHosts(const ManagementSnapshot& management, std::vector<LiveHost>& hosts,
		RetiredHosts& retired, CrashMap& crashes, std::set<ExtensionIdentity>& desired,
		const std::function<std::unique_ptr<detail::ISenpExtensionHost>()>& factory)
	{
		desired.clear();
		for (const auto& extension : management.Extensions()) {
			if (!extension.Enabled() || !extension.ContributesIndentDecorations()) continue;
			desired.insert({ extension.Id(), extension.ModulePath(), extension.ModuleSha256() });
		}
		bool changed = false;
		for (auto it = hosts.begin(); it != hosts.end();) {
			if (desired.contains(it->identity)) ++it;
			else {
				it->host->Close();
				it = hosts.erase(it);
				changed = true;
			}
		}
		// A retired identity stays closed while it remains desired; once the
		// package set drops it, its retirement record, crash history and
		// diagnostic go too.
		std::erase_if(retired, [&](const auto& entry) { return !desired.contains(entry.first); });
		std::erase_if(crashes, [&](const auto& entry) { return !desired.contains(entry.first); });
		OpenMissingHosts(desired, hosts, retired, crashes, factory, changed);
	}

	void ProcessBatch(std::vector<PendingLine>& batch, std::vector<LiveHost>& hosts,
		RetiredHosts& retired, CrashMap& crashes)
	{
		// Re-derive each line's text from its key. Admission proved the UTF-8
		// round trip, so the strict decode is engaged by construction.
		const auto tabSize = batch.front().tabSize;
		std::vector<detail::DecorateLine> lines;
		lines.reserve(batch.size());
		for (std::size_t index = 0; index < batch.size(); ++index) {
			lines.push_back({ static_cast<std::uint32_t>(index),
				workbench::commands::json::ToWideStrict(
					std::string_view(batch[index].key).substr(batch[index].textOffset)).value() });
		}
		// One frame per host per batch. A failed host follows the crash
		// policy (R0); a rejected reply drops only that host's results for
		// this batch, and the batch's lines still complete from the
		// surviving hosts.
		std::vector<std::vector<IndentDecoration>> results(batch.size());
		for (auto it = hosts.begin(); it != hosts.end();) {
			std::vector<std::pair<std::uint32_t, IndentDecoration>> slots;
			const auto outcome = it->host->Decorate(tabSize, lines, slots);
			if (outcome == detail::EDecorateResult::Failed) {
				it = FailHost(hosts, it, retired, crashes);
			} else {
				if (outcome == detail::EDecorateResult::Succeeded) {
					for (const auto& slot : slots) {
						if (slot.first < results.size()) results[slot.first].push_back(slot.second);
					}
				}
				++it;
			}
		}
		// Every line reaches a stored result: merged, sorted, and cached, so
		// a repaint finds a value instead of re-queueing the same work.
		for (std::size_t index = 0; index < batch.size(); ++index) {
			auto& decorations = results[index];
			std::sort(decorations.begin(), decorations.end(), [](const auto& left, const auto& right) {
				return left.Precedes(right);
			});
			{
				std::lock_guard lock(m_mutex);
				// A prior repaint in this batch may have revoked the owner.
				if (m_stop) return;
				m_pendingKeys.erase(batch[index].key);
				StoreResultLocked(std::move(batch[index].key), std::move(decorations));
			}
			batch[index].Repaint(m_hooks);
		}
	}

	void WorkerMain()
	{
		// A callback may release the public service. The private queue and
		// hosts must live through the callback and publish one final snapshot.
		const auto keepAlive = shared_from_this();
		struct Finish final {
			DecorationWorker& worker;
			~Finish()
			{
				std::lock_guard lock(worker.m_mutex);
				worker.StoppedLocked();
			}
		} finish{ *this };
		{
			std::lock_guard lock(m_mutex);
			m_workerId = std::this_thread::get_id();
		}
		const auto factory = [this]() -> std::unique_ptr<detail::ISenpExtensionHost> {
			if (const auto& createHost = m_hooks.Factory()) return createHost();
			return std::make_unique<HostProcess>(m_hooks.Executable());
		};
		std::vector<LiveHost> hosts;
		RetiredHosts retired;
		CrashMap crashes;
		std::set<ExtensionIdentity> desired;
		std::uint64_t managementRevision = 0;
		for (;;) {
			bool retry;
			{
				std::unique_lock lock(m_mutex);
				m_changed.wait(lock, [this] {
					return m_stop || !m_pending.empty() || m_retryPending;
				});
				if (m_stop) break;
				retry = std::exchange(m_retryPending, false);
			}
			// Reconcile before draining: requests keep queueing while this
			// polls, and a changed revision takes one Snapshot() (R2).
			bool reconciled = false;
			if (const auto revision = m_management.Revision(); revision != managementRevision) {
				ReconcileHosts(m_management.Snapshot(), hosts, retired, crashes, desired, factory);
				managementRevision = revision;
				reconciled = true;
			}
			// A crashed identity is reopened once per boundary, like VS
			// Code restarting its extension host. Reconcile already tried
			// every missing host this pass, so the retry only runs when no
			// reconcile did.
			if (retry && !reconciled) {
				bool changed = false;
				OpenMissingHosts(desired, hosts, retired, crashes, factory, changed);
			}
			std::vector<PendingLine> batch;
			{
				std::lock_guard lock(m_mutex);
				// NotifyExtensionsChanged may have emptied the queue while
				// the reconcile ran.
				if (m_stop) break;
				if (m_pending.empty()) continue;
				// Front tabSize only, FIFO (R2): other tabSizes wait for the
				// next pass instead of widening this frame.
				// The first line always goes; later lines join only while the
				// frame stays within kMaximumBatchUnits.
				const auto tabSize = m_pending.front().tabSize;
				std::size_t units = 0;
				while (!m_pending.empty() && batch.size() < kMaximumBatchLines
					&& m_pending.front().tabSize == tabSize
					&& (batch.empty() || units + m_pending.front().units <= kMaximumBatchUnits)) {
					units += m_pending.front().units;
					m_pendingBytes -= m_pending.front().bytes;
					batch.push_back(std::move(m_pending.front()));
					m_pending.pop_front();
				}
			}
			ProcessBatch(batch, hosts, retired, crashes);
		}
	}

	class CacheEntry final {
	public:
		CacheEntry(std::list<std::string>::iterator position, std::vector<IndentDecoration> slots, std::size_t cost) noexcept
			: order(position), decorations(std::move(slots)), bytes(cost) {}
	private:
		friend class DecorationWorker;
		std::list<std::string>::iterator order;
		std::vector<IndentDecoration> decorations;
		std::size_t bytes = 0;
	};

	ISenpManagementService& m_management;
	const detail::SenpRuntimeHooks m_hooks;
	std::mutex m_mutex;
	std::condition_variable m_changed;
	std::mutex m_joinMutex;
	std::thread::id m_workerId;
	platform::foundation::CNativeWorkerThread m_worker;
	bool m_stop = false;
	//! Wakes the worker so a crashed-but-restartable identity is reopened at
	//! this boundary. Set by FailHost and by an OpenMissingHosts pass whose
	//! open failed below the crash limit.
	bool m_retryPending = false;
	std::deque<PendingLine> m_pending;
	std::size_t m_pendingBytes = 0;
	std::set<std::string> m_pendingKeys;
	//! LRU order, most recently used first; a cache hit moves the entry to
	//! the front. Keyed by the same exact text key as the pending dedupe set.
	std::list<std::string> m_cacheOrder;
	std::unordered_map<std::string, CacheEntry> m_cache;
	std::size_t m_cacheBytes = 0;
	std::uint64_t m_extensionSetGeneration = 0;
	// The worker owns all four fields under m_mutex. Snapshot publishes one
	// immutable observation without exposing a writable copy of the state.
	ERuntimeState m_state{ ERuntimeState::Created };
	std::uint64_t m_revision{};
	std::size_t m_activeHosts{};
	std::wstring m_diagnostic;
};

// The public service owns shutdown. The running callback retains only the
// private state, so a last-owner release in a hook cannot invalidate its stack.
class CWin32SenpRuntimeService final : public ISenpRuntimeService {
public:
	CWin32SenpRuntimeService(ISenpManagementService& management, detail::SenpRuntimeHooks hooks)
		: m_worker(std::make_shared<DecorationWorker>(management, std::move(hooks))) {}
	~CWin32SenpRuntimeService() override { Stop(); }
	bool Start() override { return m_worker->Start(); }
	void Stop() noexcept override { m_worker->Stop(); }
	void NotifyExtensionsChanged() noexcept override { m_worker->NotifyExtensionsChanged(); }
	std::optional<std::vector<IndentDecoration>> RequestIndentDecorations(
		std::wstring_view line, std::uint32_t tabSize, std::uintptr_t repaintWindow) override
	{
		return m_worker->RequestIndentDecorations(line, tabSize, repaintWindow);
	}
	RuntimeSnapshot Snapshot() const override { return m_worker->Snapshot(); }

private:
	const std::shared_ptr<DecorationWorker> m_worker;
};

} // namespace

namespace detail {

bool AcceptExtensionHello(std::string_view response)
{
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(response);
	const auto* root = parsed.Succeeded() ? std::get_if<JsoncValue::Object>(&parsed.Document()->Value()) : nullptr;
	if (root == nullptr || root->size() != 3) return false;
	const auto type = root->find(L"type");
	const auto protocol = root->find(L"protocol");
	const auto abi = root->find(L"abi");
	const auto* typeText = type == root->end() ? nullptr : std::get_if<std::wstring>(&type->second.Value());
	const auto* version = protocol == root->end() ? nullptr : std::get_if<std::int64_t>(&protocol->second.Value());
	const auto* abiText = abi == root->end() ? nullptr : std::get_if<std::wstring>(&abi->second.Value());
	return typeText != nullptr && *typeText == L"hello" && version != nullptr && *version == 1
		&& abiText != nullptr && *abiText == L"sakura:senp/extension@1.0.0";
}

EDecorateResult ClassifyDecorationReply(std::string_view response, std::uint32_t lineCount,
	std::vector<std::pair<std::uint32_t, IndentDecoration>>& slots)
{
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(response);
	const auto* root = parsed.Succeeded() ? std::get_if<JsoncValue::Object>(&parsed.Document()->Value()) : nullptr;
	if (root == nullptr) return EDecorateResult::Failed;
	const auto type = root->find(L"type");
	const auto* typeText = type == root->end() ? nullptr : std::get_if<std::wstring>(&type->second.Value());
	if (typeText == nullptr) return EDecorateResult::Failed;
	// A typed error reply is the host speaking the protocol. Only
	// `extensionRejected` is a dropped provider result - a trap or a
	// host-level refusal means the host itself needs the crash policy.
	if (*typeText == L"error") {
		const auto code = root->find(L"code");
		const auto* codeText = code == root->end() ? nullptr : std::get_if<std::wstring>(&code->second.Value());
		return codeText != nullptr && *codeText == L"extensionRejected"
			? EDecorateResult::Rejected : EDecorateResult::Failed;
	}
	if (*typeText != L"decorations") return EDecorateResult::Failed;
	const auto members = root->find(L"slots");
	const auto* array = members == root->end() ? nullptr : std::get_if<JsoncValue::Array>(&members->second.Value());
	// A `decorations` answer outside the accepted bounds - more than
	// kMaximumReplySlots slots, a line index outside the request, a slot
	// field out of range - is a rejected result, not a dead host.
	if (array == nullptr || array->size() > kMaximumReplySlots) return EDecorateResult::Rejected;
	slots.clear();
	slots.reserve(array->size());
	for (const auto& value : *array) {
		const auto* object = std::get_if<JsoncValue::Object>(&value.Value());
		if (object == nullptr) return EDecorateResult::Rejected;
		const auto integer = [object](std::wstring_view name) -> const std::int64_t* {
			const auto found = object->find(name);
			return found == object->end() ? nullptr : std::get_if<std::int64_t>(&found->second.Value());
		};
		const auto* line = integer(L"line");
		const auto* start = integer(L"visualStart");
		const auto* length = integer(L"visualLength");
		const auto* depth = integer(L"depth");
		if (line == nullptr || *line < 0 || *line >= lineCount
			|| start == nullptr || length == nullptr || depth == nullptr
			|| *start < 0 || *length <= 0 || *depth < 0
			|| *start > UINT32_MAX || *length > UINT32_MAX || *depth > UINT32_MAX) {
			return EDecorateResult::Rejected;
		}
		slots.push_back({ static_cast<std::uint32_t>(*line),
			{ static_cast<std::uint32_t>(*start),
				static_cast<std::uint32_t>(*length), static_cast<std::uint32_t>(*depth) } });
	}
	return EDecorateResult::Succeeded;
}

} // namespace detail

std::unique_ptr<ISenpRuntimeService> CreateWin32SenpRuntimeService(
	ISenpManagementService& management, detail::SenpRuntimeHooks hooks)
{
	return std::make_unique<CWin32SenpRuntimeService>(management, std::move(hooks));
}

} // namespace senp
