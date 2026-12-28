/*! @file
 * @brief Bounded, cancellable execution of one git command.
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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::scm {

//! Why a git invocation ended. Every branch is a separate terminal state, so a
//! caller never has to infer "git is missing" from an empty output buffer.
enum class EGitExecutionStatus : std::uint8_t {
	//! The process exited with code 0.
	Succeeded,
	//! The process ran to completion and exited with a non-zero code.
	Failed,
	//! The request itself was rejected before any process was created.
	InvalidRequest,
	//! `git.exe` could not be resolved from the search path.
	GitUnavailable,
	//! `CreateProcessW` failed.
	LaunchFailed,
	//! The deadline elapsed; the process was terminated.
	TimedOut,
	//! The caller's stop event was signalled; the process was terminated.
	Cancelled,
	//! Standard output exceeded the caller's budget; the process was terminated.
	OutputLimitExceeded,
};

//! Policy for the repository boundary a request is allowed to use. Ordinary
//! commands preserve Git's normal configuration behavior; passive reads opt in
//! to the runner's repository-native safety overrides.
enum class EGitRequestPolicy : std::uint8_t {
	//! Preserve Git's ordinary configuration and hook behavior.
	Ordinary,
	//! Read repository state without allowing a repository-local fsmonitor hook
	//! or command to execute.
	PassiveRepositoryRead,
};

struct GitExecutionRequest final {
	//! Working directory. Also passed as `-C <dir>` so git resolves the right repository.
	const std::wstring workingDirectory{};
	//! Arguments after the program name. Quoting is applied by the runner.
	const std::vector<std::wstring> arguments;
	//! The runner enforces this policy while composing Git's effective arguments.
	//! Callers must not reproduce the safety override in individual argument lists.
	const EGitRequestPolicy policy{ EGitRequestPolicy::Ordinary };
	//! Bytes written to the child's standard input, which is then closed.
	const std::string standardInput;
	const std::uint32_t timeoutMilliseconds{ 15000 };
	const std::size_t maximumOutputBytes{ 4u * 1024u * 1024u };
};

//! A process result is published with its final status and both captured
//! streams. Reading a binary log must not truncate it at an embedded NUL.
class GitExecutionResult final {
public:
	GitExecutionResult() = default;
	explicit GitExecutionResult(EGitExecutionStatus status) noexcept : GitExecutionResult(status, -1) {}
	GitExecutionResult(EGitExecutionStatus status, int exitCode,
		std::vector<std::uint8_t> standardOutput = {}, std::string standardError = {}) noexcept
		: m_status(status), m_exitCode(exitCode), m_standardOutput(std::move(standardOutput)),
		  m_standardError(std::move(standardError)) {}

	[[nodiscard]] EGitExecutionStatus Status() const noexcept { return m_status; }
	//! Meaningful only when the process actually exited.
	[[nodiscard]] int ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] bool Succeeded() const noexcept { return m_status == EGitExecutionStatus::Succeeded; }
	//! Command adapters may report a process completion separately from its
	//! exit code. A command requiring zero must check both before continuing.
	[[nodiscard]] bool ExitedWithZero() const noexcept { return Succeeded() && m_exitCode == 0; }

	[[nodiscard]] const auto& StandardOutput() const noexcept { return m_standardOutput; }
	//! UTF-8, bounded. git writes its human-readable failure reason here.
	[[nodiscard]] const std::string& StandardError() const noexcept { return m_standardError; }
	//! A borrowed view for text parsers, valid until the result releases stdout.
	[[nodiscard]] std::string_view OutputBytes() const & noexcept
	{
		if (m_standardOutput.empty()) return {};
		return { reinterpret_cast<const char*>(m_standardOutput.data()), m_standardOutput.size() };
	}

	[[nodiscard]] std::vector<std::uint8_t> TakeStandardOutput() noexcept { return std::move(m_standardOutput); }
	[[nodiscard]] std::string TakeStandardError() noexcept { return std::move(m_standardError); }

private:
	EGitExecutionStatus m_status = EGitExecutionStatus::InvalidRequest;
	int m_exitCode = -1;
	std::vector<std::uint8_t> m_standardOutput;
	std::string m_standardError;
};

//! Upper bounds that keep an untrusted or runaway request from becoming unbounded work.
inline constexpr std::size_t kMaximumGitArguments = 64;
inline constexpr std::size_t kMaximumGitArgumentLength = 32768;
inline constexpr std::size_t kMaximumGitCommandLineLength = 32000;
inline constexpr std::size_t kMaximumGitStandardInputBytes = 4u * 1024u * 1024u;
inline constexpr std::size_t kMaximumGitStandardErrorBytes = 64u * 1024u;

//!
//! @brief Quote one argument for the `CommandLineToArgvW` convention.
//!
//! An argument with no separator and no quote is emitted verbatim; an empty
//! argument becomes `""`. Otherwise the value is wrapped in quotes, backslashes
//! that precede a quote (or the closing quote) are doubled, and an embedded
//! quote is escaped. Branch names, paths, and commit messages all reach git
//! through this, so it must never let a value split into two arguments.
//!
[[nodiscard]] std::wstring QuoteGitArgument(std::wstring_view value);

//!
//! @brief Prepend `-C <workingDirectory>` to the caller's arguments.
//!
//! The working directory alone is not enough: a caller could be handed a
//! directory that is inside a different repository's worktree, and `-C` is what
//! makes git resolve the repository this request names. Kept public and pure so
//! the composed argument vector can be asserted without creating a process.
//!
[[nodiscard]] std::vector<std::wstring> BuildEffectiveGitArguments(const GitExecutionRequest& request);

//!
//! @brief The signature of the runner behind `RunGit`, as an injected callable.
//!
//! Production code passes `RunGit` itself; tests and command contexts that must
//! observe the exact request the production path would have sent pass a fake
//! with this signature instead of subclassing or reimplementing the runner.
//! An empty callable must never be invoked: callers check `run` before use.
//!
using GitRunner = std::function<GitExecutionResult(const GitExecutionRequest&, HANDLE)>;

//! Resolve `git.exe` from the search path. Empty when it is not discoverable.
[[nodiscard]] std::wstring ResolveGitExecutable();

//! Query the same executable resolution as RunGit without launching a process.
//! Suitable for the no-folder welcome state, where no repository request can run.
[[nodiscard]] bool GitExecutableResolvable();

//! True when the request is structurally executable. Pure; no process is created.
[[nodiscard]] bool IsExecutableGitRequest(const GitExecutionRequest& request) noexcept;

//!
//! @brief Run one git command to completion.
//!
//! Standard output and standard error are captured through separate pipes so a
//! failure reason is never interleaved into parsed output. `stop` may be null;
//! when signalled, the child is terminated and `Cancelled` is returned. The call
//! blocks, so it belongs on a worker thread, never on the UI thread.
//!
[[nodiscard]] GitExecutionResult RunGit(const GitExecutionRequest& request, HANDLE stop);

} // namespace workbench::scm
