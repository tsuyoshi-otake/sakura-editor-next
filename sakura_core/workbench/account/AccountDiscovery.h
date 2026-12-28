/*! @file
 * @brief Bounded local Git and GitHub CLI account discovery.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "workbench/scm/GitCommandRunner.h"

namespace workbench::account {

//! A discovery snapshot is always in one of these explicit states.
enum class EAccountDiscoveryState : std::uint8_t {
	//! A worker has been requested but has not reached a terminal result.
	Loading,
	//! Both local sources were read and parsed without a source failure.
	Ready,
	//! At least one source produced usable data, while another source failed or was incomplete.
	Partial,
	//! No source produced usable account data.
	Unavailable,
	//! The owning service has been stopped and cannot be refreshed again.
	Stopped,
};

//! Per-source state keeps an unconfigured Git identity distinct from an
//! unavailable executable or a failed/invalid response. A valid GitHub query
//! with zero accounts is Ready plus an empty account vector.
enum class EAccountSourceState : std::uint8_t {
	Loading,
	Ready,
	Partial,
	Unconfigured,
	Unavailable,
	Failed,
	//! The source executable could not be resolved from PATH.
	NotInstalled,
};

[[nodiscard]] constexpr bool IsTerminalAccountDiscoveryState(
	const EAccountDiscoveryState state) noexcept
{
	return state != EAccountDiscoveryState::Loading;
}

//! The process boundary deliberately has no token, scope, or token-source fields.
enum class EAccountCommandStatus : std::uint8_t {
	Succeeded,
	Failed,
	Unavailable,
	LaunchFailed,
	TimedOut,
	Cancelled,
	OutputLimitExceeded,
	InvalidRequest,
};

//! Bounds applied before process creation and again by the JSON parser.
struct AccountDiscoveryLimits final {
	std::size_t maximumJsonBytes{256u * 1024u};
	std::size_t maximumHosts{64};
	std::size_t maximumAccounts{256};
	std::size_t maximumStringBytes{1024};
	std::size_t maximumNestingDepth{32};

	[[nodiscard]] bool IsValid() const noexcept;
};

inline constexpr std::uint32_t kDefaultAccountCommandTimeoutMilliseconds = 5000;
inline constexpr std::size_t kDefaultAccountCommandOutputBytes = 256u * 1024u;

struct AccountDiscoveryRequest final {
	const std::wstring workingDirectory;
	const std::uint32_t timeoutMilliseconds{kDefaultAccountCommandTimeoutMilliseconds};
	const std::size_t maximumOutputBytes{kDefaultAccountCommandOutputBytes};
	const AccountDiscoveryLimits limits{};

	[[nodiscard]] bool IsValid() const noexcept;
};

class AccountGitIdentity final {
public:
	AccountGitIdentity(std::wstring name, std::wstring email)
		: m_name(std::move(name)), m_email(std::move(email)) {}
	[[nodiscard]] const std::wstring& UserName() const noexcept { return m_name; }
	[[nodiscard]] const std::wstring& UserEmail() const noexcept { return m_email; }
	//! Identity comparisons preserve the exact display spelling of both fields.
	[[nodiscard]] bool operator==(const AccountGitIdentity& other) const noexcept
	{
		return m_name == other.m_name && m_email == other.m_email;
	}

private:
	std::wstring m_name;
	std::wstring m_email;
};

//! gh reports the authentication state separately from the active marker.
//! Unknown includes an omitted, empty, or newer state value and is deliberately
//! retained as an explicit value instead of being mistaken for success.
enum class EGitHubAccountState : std::uint8_t {
	Success,
	Failure,
	Unknown,
};

struct GitHubCliAccount final {
	const std::wstring host;
	const std::wstring login;
	const std::wstring gitProtocol;
	const bool active{};
	const EGitHubAccountState state{EGitHubAccountState::Unknown};

	//! A changed active selection or authentication state is observable even
	//! when the host and login still identify the same account.
	[[nodiscard]] bool operator==(const GitHubCliAccount& other) const noexcept
	{
		return active == other.active && state == other.state && host == other.host
			&& login == other.login && gitProtocol == other.gitProtocol;
	}
};

//! A self-contained read of both sources. Only the refresh owner may stamp
//! a revision or replace a non-terminal result before publishing it.
class AccountDiscoverySnapshot final {
	friend class AccountDiscoveryService;
public:
	AccountDiscoverySnapshot(EAccountDiscoveryState state = EAccountDiscoveryState::Stopped,
		EAccountSourceState git = EAccountSourceState::Unavailable,
		EAccountSourceState github = EAccountSourceState::Unavailable,
		std::optional<AccountGitIdentity> identity = {}, std::vector<GitHubCliAccount> accounts = {}) noexcept
		: m_state(state), m_gitState(git), m_githubState(github),
		  m_gitIdentity(std::move(identity)), m_githubAccounts(std::move(accounts)) {}

	[[nodiscard]] EAccountDiscoveryState State() const noexcept { return m_state; }
	[[nodiscard]] EAccountSourceState GitState() const noexcept { return m_gitState; }
	[[nodiscard]] EAccountSourceState GitHubState() const noexcept { return m_githubState; }
	[[nodiscard]] const auto& GitIdentity() const noexcept { return m_gitIdentity; }
	[[nodiscard]] const auto& GitHubAccounts() const noexcept { return m_githubAccounts; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	//! Distinct publications can be rejected before comparing bounded account
	//! lists. Equal revisions from independent services still compare by value.
	[[nodiscard]] bool operator==(const AccountDiscoverySnapshot& other) const noexcept
	{
		return m_revision == other.m_revision && m_state == other.m_state
			&& m_gitState == other.m_gitState && m_githubState == other.m_githubState
			&& m_gitIdentity == other.m_gitIdentity && m_githubAccounts == other.m_githubAccounts;
	}

private:
	EAccountDiscoveryState m_state;
	EAccountSourceState m_gitState;
	EAccountSourceState m_githubState;
	std::optional<AccountGitIdentity> m_gitIdentity;
	std::vector<GitHubCliAccount> m_githubAccounts;
	std::uint64_t m_revision = 0;
};

//! Parser result intentionally contains only display-safe account data.
enum class EGitHubAuthParseStatus : std::uint8_t {
	Ready,
	Partial,
	Invalid,
	Oversized,
};

class GitHubAuthParseResult final {
public:
	GitHubAuthParseResult(EGitHubAuthParseStatus outcome = EGitHubAuthParseStatus::Invalid,
		std::vector<GitHubCliAccount> accounts = {}) noexcept
		: status(outcome), m_accounts(std::move(accounts)) {}

	const EGitHubAuthParseStatus status;
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EGitHubAuthParseStatus::Ready
			|| status == EGitHubAuthParseStatus::Partial;
	}
	[[nodiscard]] const auto& Accounts() const noexcept { return m_accounts; }
	[[nodiscard]] std::vector<GitHubCliAccount> TakeAccounts() && noexcept { return std::move(m_accounts); }

private:
	std::vector<GitHubCliAccount> m_accounts;
};

//! The safe gh runner accepts no caller-supplied command arguments. The
//! implementation always invokes exactly `auth status --json hosts`.
struct GhAuthStatusRequest final {
	const std::wstring workingDirectory;
	const std::uint32_t timeoutMilliseconds{kDefaultAccountCommandTimeoutMilliseconds};
	const std::size_t maximumOutputBytes{kDefaultAccountCommandOutputBytes};
	const AccountDiscoveryLimits limits{};

	[[nodiscard]] bool IsValid() const noexcept;
};

class GhAuthStatusResult final {
public:
	GhAuthStatusResult(EAccountCommandStatus outcome = EAccountCommandStatus::InvalidRequest,
		int code = -1, GitHubAuthParseResult records = {}) noexcept
		: status(outcome), exitCode(code), m_records(std::move(records)) {}

	const EAccountCommandStatus status;
	const int exitCode;
	//! Only parser status and display-safe records cross this process boundary.
	//! Raw stdout is consumed and destroyed inside RunGhAuthStatus, so token,
	//! scope, and token-source members cannot escape through this result.
	[[nodiscard]] EGitHubAuthParseStatus ParseStatus() const noexcept { return m_records.status; }
	[[nodiscard]] bool Empty() const noexcept { return m_records.Accounts().empty(); }
	[[nodiscard]] auto TakeAccounts() && noexcept { return std::move(m_records).TakeAccounts(); }

private:
	GitHubAuthParseResult m_records;
};

using GhAuthStatusRunner = std::function<GhAuthStatusResult(
	const GhAuthStatusRequest&, HANDLE stop)>;

using GitAccountRunner = std::function<scm::GitExecutionResult(
	const scm::GitExecutionRequest&, HANDLE stop)>;

struct AccountDiscoveryRunners final {
	const GitAccountRunner runGit;
	const GhAuthStatusRunner runGhAuthStatus;
};

//! Parse the `hosts` object returned by `gh auth status --json hosts`.
//! Unknown members, including token/scopes/tokenSource-like members, are
//! ignored and never copied into the result.
[[nodiscard]] GitHubAuthParseResult ParseGitHubAuthStatus(
	std::string_view json,
	AccountDiscoveryLimits limits = {});

//! Alias kept descriptive for callers that do not need to mention the CLI.
[[nodiscard]] inline GitHubAuthParseResult ParseGitHubCliAccounts(
	std::string_view json,
	AccountDiscoveryLimits limits = {})
{
	return ParseGitHubAuthStatus(json, limits);
}

//! The fixed command vector is public so process-boundary tests can assert that
//! no token-display flag can be supplied by a caller.
[[nodiscard]] std::vector<std::wstring> BuildGhAuthStatusArguments();

//! Bounded, cancellable execution of the fixed gh authentication query.
[[nodiscard]] GhAuthStatusResult RunGhAuthStatus(
	const GhAuthStatusRequest& request, HANDLE stop);

namespace detail {

//! The two platform calls RunGhAuthStatus makes before any launch: resolving
//! the gh.exe candidate and verifying it carries the shared GitHub-publisher
//! Authenticode signature. Production binds
//! platform::ResolveWindowsExecutable and
//! platform::security::VerifyGitHubCliTrust; tests substitute both so each
//! branch is covered without a real gh.exe or a real signature.
struct GhExecutableGate final {
	const std::function<std::optional<std::wstring>()> resolveExecutable;
	const std::function<bool(std::wstring_view)> verifyExecutableTrust;
};

//! The gate-checking RunGhAuthStatus. The public overload binds the real
//! resolver and verifier described on GhExecutableGate.
[[nodiscard]] GhAuthStatusResult RunGhAuthStatus(
	const GhAuthStatusRequest& request, HANDLE stop,
	const GhExecutableGate& gate);

} // namespace detail

//! Run both local sources synchronously through the injected boundaries. The
//! default runners are workbench::scm::RunGit and RunGhAuthStatus.
[[nodiscard]] AccountDiscoverySnapshot DiscoverAccounts(
	const AccountDiscoveryRequest& request,
	const AccountDiscoveryRunners& runners = {},
	HANDLE stop = nullptr);

//! A status returned by the asynchronous wrapper's request gate.
enum class EAccountRefreshResult : std::uint8_t {
	Started,
	AlreadyInFlight,
	RejectedStopped,
	InvalidRequest,
	Unavailable,
};

using AccountDiscoveryFunction = std::function<AccountDiscoverySnapshot(
	const AccountDiscoveryRequest&, HANDLE stop)>;

/*! @brief Thread-safe, one-worker account discovery owner.

No detached work or retry occurs. A second request while the first worker is
running is explicitly deduplicated. Stop signals the shared event, waits for
the worker, and publishes Stopped before returning.
*/
class AccountDiscoveryService final {
public:
	AccountDiscoveryService();
	explicit AccountDiscoveryService(AccountDiscoveryFunction discover);
	//! The refresh supplies the directory. Defaults supply its time, output and account limits.
	AccountDiscoveryService(AccountDiscoveryFunction discover, AccountDiscoveryRequest defaults);
	~AccountDiscoveryService();

	[[nodiscard]] EAccountRefreshResult RequestRefresh(std::wstring workingDirectory);
	[[nodiscard]] AccountDiscoverySnapshot Snapshot() const;
	//! Cheap UI-cadence read; does not copy the bounded account list.
	[[nodiscard]] bool GitHubCliExecutableMissing() const;
	void Stop() noexcept;

private:
	class RefreshWorker;
	const std::unique_ptr<RefreshWorker> m_worker;
};

} // namespace workbench::account
