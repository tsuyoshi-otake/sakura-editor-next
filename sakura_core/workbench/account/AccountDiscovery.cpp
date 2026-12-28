/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/account/AccountDiscovery.h"
#include "platform/foundation/NativeWorkerThread.h"

#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>
#include <picojson/picojson.h>

#include <algorithm>
#include <array>
#include <climits>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <limits>
#include <utility>

namespace workbench::account {
namespace {

using JsonArray = picojson::array;
using JsonObject = picojson::object;
using JsonValue = picojson::value;

constexpr std::size_t kMaximumRequestPathLength = 32768;
constexpr std::size_t kMaximumTimeoutMilliseconds = 120000;
constexpr std::size_t kMaximumOutputBytes = 1024u * 1024u;
constexpr std::size_t kMaximumNestingDepth = 64;
constexpr std::size_t kMaximumHosts = 1024;
constexpr std::size_t kMaximumAccounts = 4096;
constexpr std::size_t kMaximumStringBytes = 16u * 1024u;

bool IsValidUtf8(std::string_view value, const bool allowEmpty, const std::size_t maximum) noexcept
{
	if ((!allowEmpty && value.empty()) || value.size() > maximum
		|| value.find('\0') != std::string_view::npos) {
		return false;
	}

	const auto* bytes = reinterpret_cast<const unsigned char*>(value.data());
	for (std::size_t index = 0; index < value.size();) {
		const auto first = bytes[index];
		if (first <= 0x7f) {
			++index;
			continue;
		}
		std::size_t tails = 0;
		std::uint32_t point = 0;
		if ((first & 0xe0) == 0xc0) {
			tails = 1;
			point = first & 0x1f;
		} else if ((first & 0xf0) == 0xe0) {
			tails = 2;
			point = first & 0x0f;
		} else if ((first & 0xf8) == 0xf0) {
			tails = 3;
			point = first & 0x07;
		} else {
			return false;
		}
		if (index + tails >= value.size()) return false;
		for (std::size_t tail = 1; tail <= tails; ++tail) {
			const auto byte = bytes[index + tail];
			if ((byte & 0xc0) != 0x80) return false;
			point = (point << 6) | (byte & 0x3f);
		}
		const auto minimum = tails == 1 ? 0x80u : tails == 2 ? 0x800u : 0x10000u;
		if (point < minimum || point > 0x10ffff
			|| (point >= 0xd800 && point <= 0xdfff)) return false;
		index += tails + 1;
	}
	return true;
}

bool HasBoundedJsonNesting(std::string_view payload, const std::size_t maximumDepth) noexcept
{
	std::size_t depth = 0;
	bool inString = false;
	bool escaped = false;
	for (const char character : payload) {
		if (inString) {
			if (escaped) {
				escaped = false;
			} else if (character == '\\') {
				escaped = true;
			} else if (character == '"') {
				inString = false;
			}
			continue;
		}
		if (character == '"') {
			inString = true;
		} else if (character == '{' || character == '[') {
			if (++depth > maximumDepth) return false;
		} else if (character == '}' || character == ']') {
			if (depth == 0) return false;
			--depth;
		}
	}
	return !inString && !escaped && depth == 0;
}

const JsonValue* Find(const JsonObject& object, const std::string& key) noexcept
{
	const auto found = object.find(key);
	return found == object.end() ? nullptr : &found->second;
}

bool DecodeUtf8(std::string_view value, std::wstring& output, const std::size_t maximum)
{
	if (!IsValidUtf8(value, false, maximum) || value.size() > static_cast<std::size_t>(INT_MAX)) return false;
	const int inputLength = static_cast<int>(value.size());
	const int required = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), inputLength, nullptr, 0);
	if (required <= 0) return false;
	std::wstring decoded(static_cast<std::size_t>(required), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), inputLength, decoded.data(), required) != required) return false;
	output = std::move(decoded);
	return true;
}

bool IsDisplayText(const std::wstring& value, const bool allowEmpty) noexcept
{
	if (!allowEmpty && value.empty()) return false;
	return std::all_of(value.begin(), value.end(), [](const wchar_t character) {
		return character >= L' ' && character != 0x7f;
	});
}

bool ReadText(const JsonObject& object, const std::string& key, std::wstring& output,
	const std::size_t maximum, const bool allowEmpty = false)
{
	const auto* field = Find(object, key);
	if (field == nullptr || !field->is<std::string>()) return false;
	if (!DecodeUtf8(field->get<std::string>(), output, maximum) || !IsDisplayText(output, allowEmpty)) return false;
	return true;
}

bool ReadAccountState(const JsonObject& object, EGitHubAccountState& output,
	const std::size_t maximum)
{
	const auto* field = Find(object, "state");
	if (field == nullptr) {
		output = EGitHubAccountState::Unknown;
		return true;
	}
	if (field->is<std::string>() && field->get<std::string>().empty()) {
		output = EGitHubAccountState::Unknown;
		return true;
	}
	std::wstring state;
	if (!ReadText(object, "state", state, maximum, true)) return false;
	if (state == L"success") {
		output = EGitHubAccountState::Success;
	} else if (state == L"failure") {
		output = EGitHubAccountState::Failure;
	} else {
		output = EGitHubAccountState::Unknown;
	}
	return true;
}

std::optional<GitHubCliAccount> ParseHostAccount(const std::string& hostKey, const JsonObject& object,
	const AccountDiscoveryLimits& limits)
{
	std::wstring host;
	const auto* hostField = Find(object, "host");
	if (hostField != nullptr) {
		if (!ReadText(object, "host", host, limits.maximumStringBytes)) return std::nullopt;
	} else if (!DecodeUtf8(hostKey, host, limits.maximumStringBytes) || !IsDisplayText(host, false)) {
		return std::nullopt;
	}

	std::wstring login;
	if (!ReadText(object, "login", login, limits.maximumStringBytes)) {
		// Older gh builds used `user` in this nested record. Accept it as a
		// compatibility spelling while retaining the same display-only shape.
		if (!ReadText(object, "user", login, limits.maximumStringBytes)) return std::nullopt;
	}
	std::wstring protocol;
	if (!ReadText(object, "gitProtocol", protocol, limits.maximumStringBytes)) return std::nullopt;
	const auto* active = Find(object, "active");
	if (!active || !active->is<bool>()) return std::nullopt;
	EGitHubAccountState state = EGitHubAccountState::Unknown;
	if (!ReadAccountState(object, state, limits.maximumStringBytes)) return std::nullopt;

	return GitHubCliAccount{ std::move(host), std::move(login), std::move(protocol), active->get<bool>(), state };
}

bool IsStopSignalled(HANDLE stop) noexcept
{
	return stop != nullptr && ::WaitForSingleObject(stop, 0) == WAIT_OBJECT_0;
}

bool DecodeGitValue(const scm::GitExecutionResult& result, const AccountDiscoveryLimits& limits,
	std::wstring& value)
{
	if (!result.Succeeded()) return false;
	const std::size_t maximumBytes = std::min(limits.maximumStringBytes + 2u, kMaximumStringBytes + 2u);
	auto text = result.OutputBytes();
	if (text.size() > maximumBytes) return false;
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
	if (text.empty()) {
		value.clear();
		return true;
	}
	if (!DecodeUtf8(text, value, limits.maximumStringBytes) || !IsDisplayText(value, false)) return false;
	return true;
}

// Cancellation has no source state to merge. A completed source owns its
// display payload until the aggregate snapshot takes it.
template<class Payload>
class SourceResult final {
public:
	explicit SourceResult(EAccountSourceState outcome, Payload payload = {})
		: state(outcome), m_payload(std::move(payload)) {}
	const EAccountSourceState state;
	[[nodiscard]] Payload Take() && { return std::move(m_payload); }

private:
	Payload m_payload;
};

using GitSourceResult = SourceResult<std::optional<AccountGitIdentity>>;
using GhSourceResult = SourceResult<std::vector<GitHubCliAccount>>;

bool IsGitCancellation(const scm::GitExecutionResult& result) noexcept
{
	return result.Status() == scm::EGitExecutionStatus::Cancelled;
}

std::optional<GitSourceResult> ReadGitIdentity(const AccountDiscoveryRequest& request,
	const AccountDiscoveryRunners& runners, HANDLE stop)
{
	const auto runGit = runners.runGit ? runners.runGit
		: GitAccountRunner([](const scm::GitExecutionRequest& gitRequest, HANDLE gitStop) {
			return scm::RunGit(gitRequest, gitStop);
		});

	std::array<scm::GitExecutionResult, 2> results;
	std::array<std::wstring, 2> values;
	const std::array<std::wstring_view, 2> keys{ L"user.name", L"user.email" };
	std::array<bool, 2> decoded{};
	for (std::size_t index = 0; index < keys.size(); ++index) {
		if (IsStopSignalled(stop)) {
			return std::nullopt;
		}
		const scm::GitExecutionRequest gitRequest{
			.workingDirectory = request.workingDirectory,
			.arguments = { L"config", L"--get", std::wstring(keys[index]) },
			.policy = scm::EGitRequestPolicy::PassiveRepositoryRead,
			.timeoutMilliseconds = request.timeoutMilliseconds,
			.maximumOutputBytes = request.maximumOutputBytes,
		};
		// Each key is independent. A failed lookup must not discard the
		// other value or turn an unavailable runner into an empty config.
		results[index] = platform::foundation::CallbackBoundary::Invoke(
			[&] { return runGit(gitRequest, stop); }, [] {
				return scm::GitExecutionResult{ scm::EGitExecutionStatus::LaunchFailed };
			});
		if (IsGitCancellation(results[index])) {
			return std::nullopt;
		}
		if (IsStopSignalled(stop)) {
			return std::nullopt;
		}
		decoded[index] = DecodeGitValue(results[index], request.limits, values[index]);
	}

	const bool namePresent = decoded[0] && !values[0].empty();
	const bool emailPresent = decoded[1] && !values[1].empty();
	if (namePresent || emailPresent) {
		return GitSourceResult{ namePresent && emailPresent ? EAccountSourceState::Ready : EAccountSourceState::Partial,
			AccountGitIdentity{ std::move(values[0]), std::move(values[1]) } };
	}
	const auto isConfigMissing = [](const scm::GitExecutionResult& result) {
		return result.Status() == scm::EGitExecutionStatus::Succeeded
			|| result.Status() == scm::EGitExecutionStatus::Failed;
	};
	const auto hasNoConfiguredValue = [&decoded, &results, &values](const std::size_t index) {
		return (decoded[index] && values[index].empty())
			|| (results[index].Status() == scm::EGitExecutionStatus::Failed
				&& results[index].StandardOutput().empty());
	};
	if (hasNoConfiguredValue(0) && hasNoConfiguredValue(1)
		&& isConfigMissing(results[0]) && isConfigMissing(results[1])) {
		return GitSourceResult{ EAccountSourceState::Unconfigured };
	}
	if (results[0].Status() == scm::EGitExecutionStatus::GitUnavailable
		|| results[1].Status() == scm::EGitExecutionStatus::GitUnavailable) {
		return GitSourceResult{ EAccountSourceState::NotInstalled };
	}
	return GitSourceResult{ !decoded[0] || !decoded[1] ? EAccountSourceState::Failed : EAccountSourceState::Unavailable };
}

std::optional<GhSourceResult> ReadGitHubAccounts(const AccountDiscoveryRequest& request,
	const AccountDiscoveryRunners& runners, HANDLE stop)
{
	const auto runGh = runners.runGhAuthStatus ? runners.runGhAuthStatus
		: GhAuthStatusRunner([](const GhAuthStatusRequest& ghRequest, HANDLE ghStop) {
			return RunGhAuthStatus(ghRequest, ghStop);
		});
	const GhAuthStatusRequest ghRequest{ request.workingDirectory, request.timeoutMilliseconds,
		request.maximumOutputBytes, request.limits };
	auto result = platform::foundation::CallbackBoundary::Invoke(
		[&] { return runGh(ghRequest, stop); },
		[]() noexcept { return GhAuthStatusResult{ EAccountCommandStatus::LaunchFailed }; });
	if (result.status == EAccountCommandStatus::Cancelled || IsStopSignalled(stop)) return std::nullopt;
	if (result.ParseStatus() == EGitHubAuthParseStatus::Invalid && result.Empty()) {
		return GhSourceResult{ result.status == EAccountCommandStatus::Unavailable
			? EAccountSourceState::NotInstalled
			: result.status == EAccountCommandStatus::LaunchFailed
				? EAccountSourceState::Unavailable : EAccountSourceState::Failed };
	}
	EAccountSourceState state = EAccountSourceState::Failed;
	if (result.ParseStatus() == EGitHubAuthParseStatus::Ready) {
		if (result.status == EAccountCommandStatus::Succeeded
			|| (result.status == EAccountCommandStatus::Failed && result.Empty())) {
			// gh uses a non-zero exit code for an unauthenticated or invalid-token
			// status even when it returns a valid hosts object. An empty, valid
			// object is therefore a trustworthy Ready/no-accounts result.
			state = EAccountSourceState::Ready;
		} else if (result.status == EAccountCommandStatus::Failed) {
			// Keep records from a non-zero status, but make the degraded
			// command outcome visible in the aggregate.
			state = EAccountSourceState::Partial;
		}
	} else if (result.ParseStatus() == EGitHubAuthParseStatus::Partial) {
		state = EAccountSourceState::Partial;
	}
	return GhSourceResult{ state, std::move(result).TakeAccounts() };
}

} // namespace

bool AccountDiscoveryLimits::IsValid() const noexcept
{
	return maximumJsonBytes != 0 && maximumJsonBytes <= kMaximumOutputBytes
		&& maximumHosts != 0 && maximumHosts <= kMaximumHosts
		&& maximumAccounts != 0 && maximumAccounts <= kMaximumAccounts
		&& maximumStringBytes != 0 && maximumStringBytes <= kMaximumStringBytes
		&& maximumNestingDepth != 0 && maximumNestingDepth <= kMaximumNestingDepth;
}

bool AccountDiscoveryRequest::IsValid() const noexcept
{
	return !workingDirectory.empty() && workingDirectory.size() <= kMaximumRequestPathLength
		&& timeoutMilliseconds != 0 && timeoutMilliseconds <= kMaximumTimeoutMilliseconds
		&& maximumOutputBytes != 0 && maximumOutputBytes <= kMaximumOutputBytes
		&& limits.IsValid();
}

bool GhAuthStatusRequest::IsValid() const noexcept
{
	return !workingDirectory.empty() && workingDirectory.size() <= kMaximumRequestPathLength
		&& timeoutMilliseconds != 0 && timeoutMilliseconds <= kMaximumTimeoutMilliseconds
		&& maximumOutputBytes != 0 && maximumOutputBytes <= kMaximumOutputBytes
		&& limits.IsValid();
}

GitHubAuthParseResult ParseGitHubAuthStatus(std::string_view json, AccountDiscoveryLimits limits)
{
	// The parser owns partial records until the whole response has been
	// classified. A thrown parse cannot publish any partially built account.
	return platform::foundation::CallbackBoundary::Invoke([&]() -> GitHubAuthParseResult {
		std::vector<GitHubCliAccount> accounts;
		if (!limits.IsValid() || json.size() > limits.maximumJsonBytes) {
			return { EGitHubAuthParseStatus::Oversized };
		}
		if (!IsValidUtf8(json, false, limits.maximumJsonBytes)
			|| !HasBoundedJsonNesting(json, limits.maximumNestingDepth)) return {};

		JsonValue rootValue;
		std::string parseError;
		auto position = picojson::parse(rootValue, json.begin(), json.end(), &parseError);
		while (position != json.end()
			&& (*position == ' ' || *position == '\t' || *position == '\r' || *position == '\n')) ++position;
		if (!parseError.empty() || position != json.end() || !rootValue.is<JsonObject>()) return {};
		const auto* hostsValue = Find(rootValue.get<JsonObject>(), "hosts");
		if (hostsValue == nullptr || !hostsValue->is<JsonObject>()) return {};
		const auto& hosts = hostsValue->get<JsonObject>();
		if (hosts.size() > limits.maximumHosts) {
			return { EGitHubAuthParseStatus::Oversized };
		}

		bool malformed = false;
		std::size_t accountCount = 0;
		std::vector<const JsonObject::value_type*> orderedHosts;
		orderedHosts.reserve(hosts.size());
		std::ranges::transform(hosts, std::back_inserter(orderedHosts), [](const auto& entry) { return &entry; });
		std::ranges::sort(orderedHosts, [](const auto* left, const auto* right) {
			const bool leftIsGitHub = left->first == "github.com";
			const bool rightIsGitHub = right->first == "github.com";
			if (leftIsGitHub != rightIsGitHub) return leftIsGitHub;
			return left->first < right->first;
		});
		for (const auto* hostEntry : orderedHosts) {
			const auto& [hostKey, hostValue] = *hostEntry;
			if (!hostValue.is<JsonArray>()) {
				malformed = true;
				continue;
			}
			const auto& records = hostValue.get<JsonArray>();
			if (records.size() > limits.maximumAccounts - std::min(accountCount, limits.maximumAccounts)) {
				return { EGitHubAuthParseStatus::Oversized };
			}
			for (const auto& record : records) {
				++accountCount;
				auto account = record.is<JsonObject>()
					? ParseHostAccount(hostKey, record.get<JsonObject>(), limits) : std::nullopt;
				if (!account) {
					malformed = true;
					continue;
				}
				accounts.emplace_back(std::move(*account));
			}
		}
		return { malformed ? EGitHubAuthParseStatus::Partial : EGitHubAuthParseStatus::Ready, std::move(accounts) };
	}, [] { return GitHubAuthParseResult{}; });
}

std::vector<std::wstring> BuildGhAuthStatusArguments()
{
	return { L"auth", L"status", L"--json", L"hosts" };
}

AccountDiscoverySnapshot DiscoverAccounts(const AccountDiscoveryRequest& request,
	const AccountDiscoveryRunners& runners, HANDLE stop)
{
	if (!request.IsValid()) return { EAccountDiscoveryState::Unavailable };
	if (IsStopSignalled(stop)) return {};

	auto git = ReadGitIdentity(request, runners, stop);
	if (!git) return {};
	const auto gitState = git->state;
	auto identity = std::move(*git).Take();
	if (IsStopSignalled(stop)) {
		return { EAccountDiscoveryState::Stopped, EAccountSourceState::Unavailable,
			EAccountSourceState::Unavailable, std::move(identity) };
	}
	auto gh = ReadGitHubAccounts(request, runners, stop);
	if (!gh) {
		return { EAccountDiscoveryState::Stopped, EAccountSourceState::Unavailable,
			EAccountSourceState::Unavailable, std::move(identity) };
	}
	const auto ghState = gh->state;
	auto accounts = std::move(*gh).Take();
	if (IsStopSignalled(stop)) {
		return { EAccountDiscoveryState::Stopped, EAccountSourceState::Unavailable,
			EAccountSourceState::Unavailable, std::move(identity), std::move(accounts) };
	}
	auto state = EAccountDiscoveryState::Unavailable;
	if (gitState == EAccountSourceState::Ready && ghState == EAccountSourceState::Ready) {
		state = EAccountDiscoveryState::Ready;
	} else if (identity || !accounts.empty()
		|| gitState == EAccountSourceState::Partial || ghState == EAccountSourceState::Partial
		|| gitState == EAccountSourceState::Failed || ghState == EAccountSourceState::Failed
		|| gitState == EAccountSourceState::Ready || ghState == EAccountSourceState::Ready) {
		state = EAccountDiscoveryState::Partial;
	}
	return { state, gitState, ghState, std::move(identity), std::move(accounts) };
}

// One stable callback context owns the event, the current request and the
// publication lock until the external stop owner has joined the native worker.
class AccountDiscoveryService::RefreshWorker final {
public:
	RefreshWorker(AccountDiscoveryFunction discover, AccountDiscoveryRequest defaults);
	~RefreshWorker();
	RefreshWorker(const RefreshWorker&) = delete;
	RefreshWorker& operator=(const RefreshWorker&) = delete;

	EAccountRefreshResult RequestRefresh(std::wstring workingDirectory);
	AccountDiscoverySnapshot Snapshot();
	bool GitHubCliExecutableMissing();
	void Stop() noexcept;

private:
	std::uint64_t NextRevisionLocked() noexcept;
	void Discover() noexcept;
	void PublishWorkerResult(AccountDiscoverySnapshot result) noexcept;

	const AccountDiscoveryFunction m_discover;
	const AccountDiscoveryRequest m_defaults;
	std::mutex m_mutex;
	std::condition_variable m_condition;
	std::optional<AccountDiscoveryRequest> m_request;
	std::thread::id m_workerId{};
	HANDLE m_stopEvent{};
	AccountDiscoverySnapshot m_snapshot;
	bool m_workerRunning{};
	bool m_stopJoining{};
	bool m_stopping{};
	std::uint64_t m_revision{};
	platform::foundation::CNativeWorkerThread m_worker;
};

AccountDiscoveryService::RefreshWorker::RefreshWorker(AccountDiscoveryFunction discover,
	AccountDiscoveryRequest defaults)
	: m_discover(discover ? std::move(discover)
		: AccountDiscoveryFunction([](const AccountDiscoveryRequest& request, HANDLE stop) {
			return DiscoverAccounts(request, {}, stop);
		}))
	, m_defaults(std::move(defaults))
{
	m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

AccountDiscoveryService::RefreshWorker::~RefreshWorker()
{
	Stop();
	if (m_stopEvent != nullptr) {
		::CloseHandle(m_stopEvent);
		m_stopEvent = nullptr;
	}
}

std::uint64_t AccountDiscoveryService::RefreshWorker::NextRevisionLocked() noexcept
{
	if (m_revision != (std::numeric_limits<std::uint64_t>::max)()) ++m_revision;
	return m_revision;
}

void AccountDiscoveryService::RefreshWorker::PublishWorkerResult(AccountDiscoverySnapshot result) noexcept
{
	std::lock_guard lock(m_mutex);
	m_workerRunning = false;
	if (!m_stopping) {
		if (result.m_state == EAccountDiscoveryState::Loading
			|| result.m_state == EAccountDiscoveryState::Stopped) {
			result.m_state = EAccountDiscoveryState::Unavailable;
		}
		result.m_revision = NextRevisionLocked();
		m_snapshot = std::move(result);
	}
	m_condition.notify_all();
}

EAccountRefreshResult AccountDiscoveryService::RefreshWorker::RequestRefresh(std::wstring workingDirectory)
{
	std::unique_lock lock(m_mutex);
	if (m_stopping || m_stopJoining) return EAccountRefreshResult::RejectedStopped;
	if (m_workerRunning) return EAccountRefreshResult::AlreadyInFlight;
	if (workingDirectory.empty()) {
		m_snapshot = AccountDiscoverySnapshot{ EAccountDiscoveryState::Unavailable };
		m_snapshot.m_revision = NextRevisionLocked();
		return EAccountRefreshResult::InvalidRequest;
	}
	if (m_worker.Started()) {
		(void)m_worker.Join();
		m_workerId = {};
	}
	if (m_stopEvent == nullptr || !::ResetEvent(m_stopEvent)) {
		m_snapshot = AccountDiscoverySnapshot{ EAccountDiscoveryState::Unavailable };
		m_snapshot.m_revision = NextRevisionLocked();
		return EAccountRefreshResult::Unavailable;
	}
	m_request.emplace(std::move(workingDirectory), m_defaults.timeoutMilliseconds,
		m_defaults.maximumOutputBytes, m_defaults.limits);
	if (!m_request->IsValid()) {
		m_snapshot = AccountDiscoverySnapshot{ EAccountDiscoveryState::Unavailable };
		m_snapshot.m_revision = NextRevisionLocked();
		return EAccountRefreshResult::InvalidRequest;
	}
	m_snapshot = AccountDiscoverySnapshot{ EAccountDiscoveryState::Loading,
		EAccountSourceState::Loading, EAccountSourceState::Loading };
	m_snapshot.m_revision = NextRevisionLocked();
	m_workerRunning = true;
	if (!platform::foundation::CallbackBoundary::Try([this] {
		m_worker = platform::foundation::CNativeWorkerThread::Start<
			RefreshWorker, &RefreshWorker::Discover>(this);
	})) {
		m_workerRunning = false;
		m_workerId = {};
		m_snapshot = AccountDiscoverySnapshot{ EAccountDiscoveryState::Unavailable };
		m_snapshot.m_revision = NextRevisionLocked();
		return EAccountRefreshResult::Unavailable;
	}
	return EAccountRefreshResult::Started;
}

void AccountDiscoveryService::RefreshWorker::Discover() noexcept
{
	{
		std::lock_guard lock(m_mutex);
		m_workerId = std::this_thread::get_id();
	}
	PublishWorkerResult(platform::foundation::CallbackBoundary::Invoke([&] {
		return m_discover(*m_request, m_stopEvent);
	}, []() noexcept { return AccountDiscoverySnapshot{ EAccountDiscoveryState::Unavailable }; }));
}

AccountDiscoverySnapshot AccountDiscoveryService::RefreshWorker::Snapshot()
{
	std::lock_guard lock(m_mutex);
	return m_snapshot;
}

bool AccountDiscoveryService::RefreshWorker::GitHubCliExecutableMissing()
{
	std::lock_guard lock(m_mutex);
	return m_snapshot.State() != EAccountDiscoveryState::Loading
		&& m_snapshot.State() != EAccountDiscoveryState::Stopped
		&& m_snapshot.GitHubState() == EAccountSourceState::NotInstalled;
}

void AccountDiscoveryService::RefreshWorker::Stop() noexcept
{
	platform::foundation::CNativeWorkerThread worker;
	{
		std::unique_lock lock(m_mutex);
		if (m_stopJoining) {
			if (m_workerRunning && m_workerId == std::this_thread::get_id()) {
				// An outer Stop may already be joining this worker. Waiting from
				// the worker itself would deadlock that join; the outer call has
				// already published Stopped and signalled the event.
				return;
			}
			m_condition.wait(lock, [this] { return !m_stopJoining; });
			return;
		}
		m_stopJoining = true;
		m_stopping = true;
		if (m_stopEvent != nullptr) (void)::SetEvent(m_stopEvent);
		m_snapshot = {};
		m_snapshot.m_revision = NextRevisionLocked();
		if (m_workerRunning && m_workerId == std::this_thread::get_id()) {
			// A discovery callback owns no service listener, but an injected test
			// callback may still request Stop reentrantly. A thread cannot join
			// itself; leave the joinable worker for its next external Stop/destructor.
			m_stopJoining = false;
			m_condition.notify_all();
			return;
		}
		worker = std::move(m_worker);
	}
	if (worker.Started()) (void)worker.Join();
	{
		std::lock_guard lock(m_mutex);
		m_workerRunning = false;
		m_workerId = {};
		m_stopJoining = false;
	}
	m_condition.notify_all();
}

AccountDiscoveryService::AccountDiscoveryService()
	: AccountDiscoveryService({}, {})
{
}

AccountDiscoveryService::AccountDiscoveryService(AccountDiscoveryFunction discover)
	: AccountDiscoveryService(std::move(discover), {})
{
}

AccountDiscoveryService::AccountDiscoveryService(AccountDiscoveryFunction discover,
	AccountDiscoveryRequest defaults)
	: m_worker(std::make_unique<RefreshWorker>(std::move(discover), std::move(defaults)))
{
}

AccountDiscoveryService::~AccountDiscoveryService() = default;

EAccountRefreshResult AccountDiscoveryService::RequestRefresh(std::wstring workingDirectory)
{
	return m_worker->RequestRefresh(std::move(workingDirectory));
}

AccountDiscoverySnapshot AccountDiscoveryService::Snapshot() const
{
	return m_worker->Snapshot();
}

bool AccountDiscoveryService::GitHubCliExecutableMissing() const
{
	return m_worker->GitHubCliExecutableMissing();
}

void AccountDiscoveryService::Stop() noexcept
{
	m_worker->Stop();
}

} // namespace workbench::account
