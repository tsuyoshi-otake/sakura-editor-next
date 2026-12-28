/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/scm/GitOutputChannel.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/scm/GitRefModel.h"

#include <utility>

namespace workbench::scm {
namespace {

[[nodiscard]] std::string ToUtf8(std::wstring_view text)
{
	if (text.empty()) {
		return {};
	}
	const int required = ::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (required <= 0) {
		return {};
	}
	std::string result(static_cast<std::size_t>(required), '\0');
	::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), required, nullptr, nullptr);
	return result;
}

//! Upstream's raw `args.join(' ')`: a literal space-joined argv, not a
//! reparsable command line. This is the text VS Code's own Git Output channel
//! shows, so no quoting is added here either.
[[nodiscard]] std::wstring JoinArguments(const std::vector<std::wstring>& arguments)
{
	std::wstring joined;
	for (std::size_t index = 0; index < arguments.size(); ++index) {
		if (index != 0) {
			joined.push_back(L' ');
		}
		joined += arguments[index];
	}
	return joined;
}

//!
//! @brief Reproduces `extensions/git/src/main.ts`'s log listener: split the
//! raw logged text on `\r?\n`, drop every trailing blank line, then rejoin
//! the remainder with `\n`. A single-line input is unaffected; this only
//! matters for multi-line stderr that ends with one or more blank lines,
//! which `appendLine` would otherwise render as trailing empty rows.
//!
[[nodiscard]] std::wstring TrimTrailingBlankLines(std::wstring_view text)
{
	std::vector<std::wstring_view> lines;
	std::size_t start = 0;
	for (std::size_t index = 0; index <= text.size(); ++index) {
		if (index == text.size() || text[index] == L'\n') {
			std::wstring_view line = text.substr(start, index - start);
			if (!line.empty() && line.back() == L'\r') {
				line.remove_suffix(1);
			}
			lines.push_back(line);
			start = index + 1;
		}
	}
	while (!lines.empty() && lines.back().empty()) {
		lines.pop_back();
	}
	std::wstring rejoined;
	for (std::size_t index = 0; index < lines.size(); ++index) {
		if (index != 0) {
			rejoined.push_back(L'\n');
		}
		rejoined += lines[index];
	}
	return rejoined;
}

} // namespace

output::OutputOperationResult EnsureGitOutputChannel(
	output::IOutputService& service,
	const output::OutputOwner& owner,
	const std::string& operationId)
{
	// Snapshot-based existence check first: the provider's remembered-operation
	// replay cache is bounded (`maximumRememberedOperations`), so relying on it
	// alone would make a long-lived owner generation eventually see a spurious
	// `Conflict` on its Nth `RunGitLogged` call once the original create
	// operation has been evicted. A channel that already exists for this exact
	// owner/generation/kind needs no further mutation.
	const auto snapshot = service.Snapshot();
	const auto* channel = snapshot.Find(kGitOutputChannelId);
	if (channel && channel->owner == owner && channel->kind == output::EOutputChannelKind::Log) {
		return { output::EOutputOperationStatus::Succeeded, output::EOutputOperationReason::None, snapshot.Revision() };
	}
	return service.CreateChannel({
		.operation = { operationId, {} },
		.owner = owner,
		.channelId = std::string(kGitOutputChannelId),
		.label = std::string(kGitOutputChannelLabel),
		.kind = output::EOutputChannelKind::Log,
	});
}

std::vector<output::OutputLogEntry> BuildGitOutputLogEntries(
	const std::vector<std::wstring>& arguments,
	std::chrono::milliseconds elapsed,
	const GitExecutionResult& result)
{
	std::vector<output::OutputLogEntry> entries;
	entries.reserve(result.StandardError().empty() ? 1 : 2);

	std::wstring header = L"> git ";
	header += JoinArguments(arguments);
	header += L" [";
	header += std::to_wstring(elapsed.count());
	header += L"ms]";

	auto headerMessage = ToUtf8(TrimTrailingBlankLines(header));
	if (headerMessage.empty()) {
		// `IsValidBoundedText` rejects an empty message; an unusable line (for
		// example an encoding failure) still leaves a non-empty marker rather
		// than silently dropping the whole invocation from the channel.
		headerMessage = "> git";
	}
	entries.emplace_back(output::EOutputLogLevel::Info, std::move(headerMessage), std::nullopt);

	// Matches upstream's own gate: `if (bufferResult.stderr.length > 0)`, on the
	// raw byte length, before any trimming.
	if (!result.StandardError().empty()) {
		const std::wstring decoded = DecodeGitOutput(std::string_view(result.StandardError()));
		std::wstring trimmed = TrimTrailingBlankLines(decoded);
		if (!trimmed.empty()) {
			auto error = ToUtf8(trimmed);
			if (!error.empty()) entries.emplace_back(output::EOutputLogLevel::Info, std::move(error), std::nullopt);
		}
	}

	return entries;
}

output::OutputOperationResult AppendGitOutputLogEntries(
	output::IOutputService& service,
	const output::OutputOwner& owner,
	const std::string& operationId,
	std::vector<output::OutputLogEntry> entries,
	std::optional<std::uint64_t> expectedRevision)
{
	return service.AppendLog({
		.operation = { operationId, expectedRevision },
		.owner = owner,
		.channelId = std::string(kGitOutputChannelId),
		.entries = std::move(entries),
	});
}

bool GitOutputSink::EnsureChannel() const noexcept
{
	if (!m_service) return false;
	return platform::foundation::CallbackBoundary::Invoke([&] {
		const auto ensured = EnsureGitOutputChannel(*m_service, m_owner, m_createId);
		return ensured.Succeeded() || ensured.status == output::EOutputOperationStatus::Conflict;
	}, []() noexcept { return false; });
}

void GitOutputSink::Mirror(const GitExecutionRequest& request, std::chrono::milliseconds elapsed,
	const GitExecutionResult& result) const noexcept
{
	if (!EnsureChannel() || !m_nextId) return;
	// The operation-id source and provider are both external callbacks. An
	// exhausted or throwing source drops this entry only, never the result.
	(void)platform::foundation::CallbackBoundary::Try([&] {
		const auto operationId = m_nextId();
		if (!operationId) return;
		auto entries = BuildGitOutputLogEntries(BuildEffectiveGitArguments(request), elapsed, result);
		(void)AppendGitOutputLogEntries(*m_service, m_owner, *operationId, std::move(entries));
	});
}

GitExecutionResult RunGitLogged(
	const GitExecutionRequest& request,
	HANDLE stop,
	const GitOutputSink& sink)
{
	return RunGitLogged(request, stop, sink, GitRunner(RunGit));
}

GitExecutionResult RunGitLogged(
	const GitExecutionRequest& request,
	HANDLE stop,
	const GitOutputSink& sink,
	const GitRunner& run)
{
	const auto start = std::chrono::steady_clock::now();
	// An empty callable is a caller error, answered with the same terminal
	// status `RunGit` gives a structurally invalid request -- never a throw.
	GitExecutionResult result = run ? run(request, stop) : GitExecutionResult{};

	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - start);
	sink.Mirror(request, elapsed, result);
	return result;
}

} // namespace workbench::scm
