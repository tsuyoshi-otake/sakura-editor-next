/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/scm/GitStatusRefresh.h"

#include <utility>

namespace workbench::scm {
namespace {

constexpr std::size_t kMaximumStatusBytes = 4u * 1024u * 1024u;
//! How many commits the Graph reads. Upstream pages its history; this reads one
//! bounded page, because an unbounded `git log` on the refresh timer is not.
constexpr std::size_t kGraphHistoryCount = 50;

} // namespace

GitExecutionRequest MakeGitStatusRefreshRequest(const std::wstring& root)
{
	return {
		.workingDirectory = root,
		.arguments = { L"status", L"--porcelain=v2", L"--branch", L"-z", L"--untracked-files=normal" },
		.policy = EGitRequestPolicy::PassiveRepositoryRead,
		.timeoutMilliseconds = 3000,
		.maximumOutputBytes = kMaximumStatusBytes,
	};
}

GitExecutionRequest MakeGitHistoryRefreshRequest(const std::wstring& root)
{
	return {
		.workingDirectory = root,
		.arguments = MakeGitHistoryArguments(kGraphHistoryCount),
		.policy = EGitRequestPolicy::PassiveRepositoryRead,
		.timeoutMilliseconds = 3000,
		.maximumOutputBytes = kMaximumStatusBytes,
	};
}

GitStatusRefreshOutcome RunGitStatusRefresh(
	const std::wstring& root,
	HANDLE stop,
	const GitOutputSink& sink,
	const GitRunner& run)
{
	GitStatusRefreshOutcome outcome;
	const auto execution = RunGitLogged(MakeGitStatusRefreshRequest(root), stop, sink, run);
	if (execution.Status() == EGitExecutionStatus::Cancelled) {
		outcome.cancelled = true;
		return outcome;
	}
	outcome.execution = execution.Status();
	outcome.failureReason = execution.StandardError();
	if (execution.Succeeded()) {
		outcome.state = ParsePorcelainV2(execution.OutputBytes());
	}
	// Only a repository has a history to read, and a repository with no commit
	// at all makes `git log` fail; that failure is reported as "unavailable"
	// rather than as an empty history.
	if (execution.Succeeded() && outcome.state.IsRepository()) {
		const auto history = RunGitLogged(MakeGitHistoryRefreshRequest(root), stop, sink, run);
		if (history.Status() == EGitExecutionStatus::Cancelled) {
			outcome.cancelled = true;
			return outcome;
		}
		if (history.Succeeded()) {
			outcome.historyRead = true;
			outcome.history = ParseGitHistory(history.OutputBytes());
		}
	}
	return outcome;
}

} // namespace workbench::scm
