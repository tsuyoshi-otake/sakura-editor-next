/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/tasks/TaskProblemCollector.h"

#include "workbench/tasks/ProblemMatcherEngine.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace workbench::tasks {
namespace {

//! Bounded so one noisy task cannot grow the buffered stream without limit.
constexpr std::size_t kMaximumCapturedOutputBytes = 4U * 1024U * 1024U;
constexpr std::size_t kMaximumStableIdBytes = 160U;
constexpr std::wstring_view kTasksArtifactSuffix = L"/.vscode/tasks.json";

std::atomic<std::uint64_t> s_outputOperationSerial{ 1 };

std::string NextOutputOperationId()
{
	const auto serial = s_outputOperationSerial.fetch_add(1, std::memory_order_relaxed);
	return "tasks." + std::to_string(serial);
}

[[nodiscard]] std::string ToUtf8(const std::wstring_view text)
{
	if (text.empty()) return {};
	const int required = ::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (required <= 0) return {};
	std::string result(static_cast<std::size_t>(required), '\0');
	::WideCharToMultiByte(
		CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), required, nullptr, nullptr);
	return result;
}

//! Marker and output stable ids are bounded UTF-8; keep the label's readable
//! characters and fold anything else to a dash rather than failing the run.
[[nodiscard]] std::string SanitizeStableId(std::string value)
{
	for (auto& character : value) {
		const unsigned char byte = static_cast<unsigned char>(character);
		const bool safe = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')
			|| (byte >= '0' && byte <= '9') || byte == '.' || byte == '-' || byte == '_' || byte == ':';
		if (!safe) character = '-';
	}
	if (value.size() > kMaximumStableIdBytes) value.resize(kMaximumStableIdBytes);
	return value;
}

const char* ProblemMatchStatusName(const EProblemMatchStatus status) noexcept
{
	switch (status) {
	case EProblemMatchStatus::Ok: return "Ok";
	case EProblemMatchStatus::EmptyPatternList: return "EmptyPatternList";
	case EProblemMatchStatus::MaximumPatternsExceeded: return "MaximumPatternsExceeded";
	case EProblemMatchStatus::InvalidRegexp: return "InvalidRegexp";
	case EProblemMatchStatus::InvalidGroupIndex: return "InvalidGroupIndex";
	case EProblemMatchStatus::MissingRequiredCaptureField: return "MissingRequiredCaptureField";
	case EProblemMatchStatus::MissingWorkspaceRoot: return "MissingWorkspaceRoot";
	case EProblemMatchStatus::InvalidFileLocation: return "InvalidFileLocation";
	case EProblemMatchStatus::InvalidSeverityValue: return "InvalidSeverityValue";
	case EProblemMatchStatus::InvalidLineOrColumnValue: return "InvalidLineOrColumnValue";
	case EProblemMatchStatus::InvalidUtf8Line: return "InvalidUtf8Line";
	case EProblemMatchStatus::MaximumLinesExceeded: return "MaximumLinesExceeded";
	case EProblemMatchStatus::MaximumLineLengthExceeded: return "MaximumLineLengthExceeded";
	case EProblemMatchStatus::MaximumMarkersExceeded: return "MaximumMarkersExceeded";
	}
	return "Unknown";
}

const char* MarkerOperationStatusName(const problems::EMarkerOperationStatus status) noexcept
{
	switch (status) {
	case problems::EMarkerOperationStatus::Replaced: return "Replaced";
	case problems::EMarkerOperationStatus::Deleted: return "Deleted";
	case problems::EMarkerOperationStatus::CollectionCleared: return "CollectionCleared";
	case problems::EMarkerOperationStatus::OwnerDisposed: return "OwnerDisposed";
	case problems::EMarkerOperationStatus::Stopped: return "Stopped";
	case problems::EMarkerOperationStatus::AlreadyStopped: return "AlreadyStopped";
	case problems::EMarkerOperationStatus::NotApplicable: return "NotApplicable";
	case problems::EMarkerOperationStatus::InvalidOwner: return "InvalidOwner";
	case problems::EMarkerOperationStatus::InvalidCollection: return "InvalidCollection";
	case problems::EMarkerOperationStatus::InvalidResource: return "InvalidResource";
	case problems::EMarkerOperationStatus::InvalidMarker: return "InvalidMarker";
	case problems::EMarkerOperationStatus::MaximumOwnersExceeded: return "MaximumOwnersExceeded";
	case problems::EMarkerOperationStatus::MaximumCollectionsExceeded: return "MaximumCollectionsExceeded";
	case problems::EMarkerOperationStatus::MaximumResourcesExceeded: return "MaximumResourcesExceeded";
	case problems::EMarkerOperationStatus::MaximumMarkersExceeded: return "MaximumMarkersExceeded";
	case problems::EMarkerOperationStatus::MaximumPayloadExceeded: return "MaximumPayloadExceeded";
	case problems::EMarkerOperationStatus::StaleGeneration: return "StaleGeneration";
	case problems::EMarkerOperationStatus::StaleRevision: return "StaleRevision";
	case problems::EMarkerOperationStatus::RevisionExhausted: return "RevisionExhausted";
	}
	return "Unknown";
}

//! Splits the captured byte stream into LF-separated lines, dropping a
//! trailing CR. The final unterminated fragment is kept: a task may end
//! without a trailing newline and upstream feeds partial lines too.
[[nodiscard]] std::vector<std::string> SplitOutputLines(const std::vector<std::uint8_t>& buffer)
{
	std::vector<std::string> lines;
	std::string current;
	current.reserve(256);
	for (const auto byte : buffer) {
		if (byte == '\n') {
			if (!current.empty() && current.back() == '\r') current.pop_back();
			lines.push_back(std::move(current));
			current.clear();
			continue;
		}
		current.push_back(static_cast<char>(byte));
	}
	if (!current.empty()) {
		if (current.back() == '\r') current.pop_back();
		lines.push_back(std::move(current));
	}
	return lines;
}

//! One parser per Linux PTY. Chunks can end inside UTF-8, CRLF, a colour
//! sequence or an OSC hyperlink. Never publish control-string payloads.
class RemoteTaskText final {
public:
	std::string Feed(std::span<const std::uint8_t> bytes, bool endOfInput)
	{
		if (!bytes.empty()) m_pending.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		std::size_t length = m_pending.size();
		if (!endOfInput && length) {
			auto lead = length - 1;
			while (lead && length - lead < 4 && (m_pending[lead] & 0xc0) == 0x80) --lead;
			const auto first = static_cast<unsigned char>(m_pending[lead]);
			const auto expected = first >= 0xf0 ? 4U : first >= 0xe0 ? 3U : first >= 0xc2 ? 2U : 1U;
			if (length - lead < expected) length = lead;
		}
		if (!length) return {};
		std::wstring decoded(length, L'\0');
		const int size = static_cast<int>(length);
		int count = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, m_pending.data(), size, decoded.data(), size);
		if (!count) {
			// Replacement characters are acceptable for display, never for a
			// file identity. The collector will decline this run's markers.
			invalidUtf8 = true;
			count = ::MultiByteToWideChar(CP_UTF8, 0, m_pending.data(), size, decoded.data(), size);
		}
		m_pending.erase(0, length);
		std::size_t written = 0;
		for (int i = 0; i < count; ++i) {
			const auto c = decoded[i];
			if (m_escape == State::String || m_escape == State::StringEscape) {
				const bool end = c == L'\a' || c == 0x9c || (m_escape == State::StringEscape && c == L'\\');
				m_escape = end ? State::Text : c == 0x1b ? State::StringEscape : State::String;
				continue;
			}
			if (c == 0x1b) { m_escape = State::Escape; continue; }
			if (c == 0x9b) { m_escape = State::Csi; continue; }
			if (c == 0x9d || c == 0x90 || c == 0x98 || c == 0x9e || c == 0x9f) {
				m_escape = State::String;
				continue;
			}
			if (c == L'\r' || c == L'\n') {
				m_escape = State::Text;
				if (c == L'\r' || !m_return) decoded[written++] = L'\n';
				m_return = c == L'\r';
				continue;
			}
			if (m_escape == State::Escape) {
				if (c == L'[') m_escape = State::Csi;
				else if (c == L']' || c == L'P' || c == L'X' || c == L'^' || c == L'_') m_escape = State::String;
				else if (c >= 0x30) m_escape = State::Text;
				continue;
			}
			if (m_escape == State::Csi) {
				if (c >= 0x40 && c <= 0x7e) m_escape = State::Text;
				continue;
			}
			if ((c < 0x20 && c != L'\t') || (c >= 0x7f && c <= 0x9f)) continue;
			m_return = false;
			decoded[written++] = c;
		}
		return ToUtf8(std::wstring_view(decoded).substr(0, written));
	}

	[[nodiscard]] bool HasInvalidUtf8() const noexcept { return invalidUtf8; }

private:
	bool invalidUtf8 = false;
	enum class State { Text, Escape, Csi, String, StringEscape };
	State m_escape = State::Text;
	std::string m_pending;
	bool m_return = false;
};

//! Split a decoded stream on UTF-8 boundaries within OutputService's payload
//! limit. Do not insert line breaks at chunk boundaries.
bool AppendRemoteText(output::IOutputService& service, std::string_view text)
{
	while (!text.empty()) {
		auto size = (std::min)(text.size(), output::OutputServiceLimits{}.maximumPayloadBytes);
		while (size && size < text.size() && (text[size] & 0xc0) == 0x80) --size;
		if (!size) return false;
		if (!service.AppendOutput({
			.operation = { NextOutputOperationId(), {} },
			.owner = { std::string(kTasksOutputOwnerId), kTasksOutputOwnerGeneration },
			.channelId = std::string(kTasksOutputChannelId),
			.text = std::string(text.substr(0, size)),
		}).Succeeded()) return false;
		text.remove_prefix(size);
	}
	return true;
}

std::string RemoteLogField(std::wstring_view value)
{
	const auto bytes = ToUtf8(value.substr(0, 1024));
	RemoteTaskText cleaner;
	auto result = cleaner.Feed({ reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size() }, true);
	std::replace(result.begin(), result.end(), '\n', ' ');
	return result;
}

std::string RemoteRunResult(ETaskExecutionRunState state, std::uint32_t exitCode)
{
	switch (state) {
	case ETaskExecutionRunState::Exited: return "exited with code " + std::to_string(exitCode);
	case ETaskExecutionRunState::Failed: return "failed";
	case ETaskExecutionRunState::Cancelled: return "cancelled";
	case ETaskExecutionRunState::Closed: return "closed";
	default: return "invalid terminal state";
	}
}

/*!
	@brief One task run's output -> matcher -> markers pipeline.

	The service calls `OnOutput` for each drained chunk outside its lock and
	`OnTerminal` exactly once. All marker application happens inside the
	terminal delivery so Problems updates atomically at run end, the same
	boundary upstream's `problemCollectors` uses (its collector lives until
	the task's process end).
*/
class CTaskProblemCollector final : public ITaskRunObserver {
public:
	CTaskProblemCollector(
		std::uint64_t runId,
		TaskConfigurationDefinition definition,
		std::vector<ProblemMatcherDefinition> matchers,
		problems::MarkerService& markers,
		output::IOutputService& output,
		std::shared_ptr<CTaskMarkerGenerationBook> generations)
		: m_definition(std::move(definition))
		, m_matchers(std::move(matchers))
		, m_markers(markers)
		, m_output(output)
		, m_generations(std::move(generations))
		, m_workspaceRoot(DeriveTaskWorkspaceRootUri(m_definition))
		, m_collectionId(SanitizeStableId("task." + ToUtf8(m_definition.Label())))
	{
		if (m_workspaceRoot && m_workspaceRoot->Scheme() == L"vscode-remote") {
			m_remote.emplace();
			m_runId = runId;
			m_outputFailed = !EnsureTasksOutputChannel(m_output).Succeeded();
		}
		// Generations are minted at run start, not terminal delivery: a stale
		// run whose terminal callback lands after a newer run must still fence
		// below the newer run's generation. Matchers sharing an owner mint
		// once, because a second generation would adopt-and-wipe the first
		// matcher's just written data.
		for (const auto& matcher : m_matchers) {
			auto ownerId = ToUtf8(matcher.owner);
			if (ownerId.empty() || !problems::MarkerService::IsValidStableId(ownerId)) continue;
			m_ownerGenerations.try_emplace(std::move(ownerId), 0);
		}
		for (auto& [ownerId, generation] : m_ownerGenerations) {
			generation = m_generations->Next(ownerId);
		}
	}

	void OnOutput(const std::span<const std::uint8_t> bytes) noexcept override
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::unique_lock lock(m_mutex);
			if (m_terminalSeen) return;
			const auto count = (std::min)(bytes.size(), kMaximumCapturedOutputBytes - m_captured);
			if (count != bytes.size()) m_truncated = true;
			if (!count) return;
			m_captured += count;
			const auto accepted = bytes.first(count);
			if (!m_remote) {
				m_buffer.insert(m_buffer.end(), accepted.begin(), accepted.end());
				return;
			}
			const auto decoded = m_remote->Feed(accepted, false);
			if (!m_matchers.empty() && !m_remote->HasInvalidUtf8()) {
				m_buffer.insert(m_buffer.end(), decoded.begin(), decoded.end());
			}
			m_pendingText += decoded;
			if (m_pendingText.size() < 16 * 1024 && decoded.find('\n') == std::string::npos) return;
			std::string text;
			text.swap(m_pendingText);
			m_needsNewline = text.back() != '\n';
			lock.unlock();
			if (!m_outputFailed && !AppendRemoteText(m_output, text)) m_outputFailed = true;
		})) {
			const std::lock_guard lock(m_mutex);
			m_truncated = true;
		}
	}

	void OnTerminal(
		const ETaskExecutionRunState terminalState, std::uint32_t exitCode,
		const std::wstring& diagnostic) noexcept override
	{
		bool truncated = false;
		{
			const std::lock_guard lock(m_mutex);
			if (m_terminalSeen) return;
			m_terminalSeen = true;
			truncated = m_truncated;
		}
		// Terminal ownership was claimed under m_mutex. Even a failing
		// output provider cannot reopen this run or admit a second flush.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (m_remote) {
				m_pendingText += m_remote->Feed({}, true);
				if (!m_pendingText.empty()) m_needsNewline = m_pendingText.back() != '\n';
				if (m_needsNewline) m_pendingText.push_back('\n');
				if (m_outputFailed || !AppendRemoteText(m_output, m_pendingText)) {
					ReportFailure("remote output delivery failed");
				}
				std::string summary = "task #" + std::to_string(m_runId) + " '" +
					RemoteLogField(m_definition.Label()) + "': " + RemoteRunResult(terminalState, exitCode);
				if (!diagnostic.empty()) summary += " " + RemoteLogField(diagnostic);
				(void)AppendTasksOutputLine(m_output, summary);
			}
			if (truncated) {
				ReportFailure("output capture was truncated; reported problems may be incomplete");
				if (m_remote) return;
			}
			if (m_matchers.empty()) return;
			if (m_remote && m_remote->HasInvalidUtf8()) {
				ReportFailure("problem matcher failed: InvalidUtf8Line");
				return;
			}
			if (m_remote && std::count(m_buffer.begin(), m_buffer.end(), '\n')
					> static_cast<std::ptrdiff_t>(ProblemMatcherEngineLimits{}.maximumLines)) {
				ReportFailure("problem matcher failed: MaximumLinesExceeded");
				return;
			}
			ApplyMatchers(SplitOutputLines(m_buffer));
		})) {
			ReportFailure("output capture could not be materialized");
		}
	}

private:
	void ApplyMatchers(const std::vector<std::string>& lines)
	{
		std::map<std::string, std::vector<const ProblemMatcherDefinition*>> byOwner;
		for (const auto& matcher : m_matchers) {
			auto ownerId = ToUtf8(matcher.owner);
			if (ownerId.empty() || !problems::MarkerService::IsValidStableId(ownerId)) {
				ReportFailure("problem matcher owner '" + SanitizeStableId(ownerId)
					+ "' is not a valid marker owner id");
				continue;
			}
			byOwner[std::move(ownerId)].push_back(&matcher);
		}
		for (const auto& [ownerId, matchers] : byOwner) {
			ApplyOwner(ownerId, m_ownerGenerations.at(ownerId), matchers, lines);
		}
	}

	void ApplyOwner(
		const std::string& ownerId,
		const std::uint64_t generation,
		const std::vector<const ProblemMatcherDefinition*>& matchers,
		const std::vector<std::string>& lines) noexcept
	{
		if (!platform::foundation::CallbackBoundary::Try([&] {
			// The pre-minted generation is the reconciliation: adopting it
			// removes this owner's previous collections entirely, which is
			// upstream's changeOne/remove pair for resources the rerun no
			// longer reports, and a stale generation can never write back.
			if (m_remote && !m_generations->IsCurrent(ownerId, generation)) return;
			const auto previous = m_generations->Resources(ownerId);
			std::vector<platform::uri::Uri> delivered;
			std::unordered_set<std::wstring> deliveredKeys;
			std::size_t failures = 0;
			const ProblemMatcherRunContext context{ { ownerId, generation }, m_collectionId, m_workspaceRoot };
			for (const auto* matcher : matchers) {
				const auto outcome = ProblemMatcherEngine::ProcessOutputLines(*matcher, lines, context);
				if (!outcome.Succeeded()) {
					++failures;
					ReportFailure("problem matcher '" + SanitizeStableId(ToUtf8(matcher->owner))
						+ "' failed: " + ProblemMatchStatusName(outcome.status));
					continue;
				}
				for (const auto& request : outcome.replacements) {
					if (m_remote && !m_generations->IsCurrent(ownerId, generation)) return;
					const auto result = m_markers.Replace(request);
					if (!result.Succeeded()) {
						ReportFailure("marker replacement failed: "
							+ std::string(MarkerOperationStatusName(result.status)));
						continue;
					}
					if (deliveredKeys.insert(problems::MarkerService::ResourceKey(request.resource)).second) {
						delivered.push_back(request.resource);
					}
				}
			}
			// An owner whose matchers all failed leaves the last accepted marker
			// state untouched: the minted generation was never adopted, so the
			// previous generation stays live and the ledger is unchanged.
			if (failures == matchers.size()) return;
			// Upstream's remove(owner, uris): resources the previous run
			// delivered but this run did not get an explicit empty replace.
			// The first such call is also what adopts the new generation for a
			// zero-match run, which is what clears the prior markers.
			for (const auto& uri : previous) {
				const auto key = problems::MarkerService::ResourceKey(uri);
				if (deliveredKeys.contains(key)) continue;
				const problems::ReplaceMarkersRequest remove {
					.collection = { { ownerId, generation }, m_collectionId },
					.resource = uri,
				};
				const auto result = m_markers.Replace(remove);
				if (!result.Succeeded() && result.status != problems::EMarkerOperationStatus::NotApplicable) {
					ReportFailure("marker removal failed: " + std::string(MarkerOperationStatusName(result.status)));
				}
			}
			m_generations->Commit(ownerId, generation, std::move(delivered));
		})) {
			ReportFailure("problem matcher application threw an exception");
		}
	}

	void ReportFailure(std::string_view detail) noexcept
	{
		// Build the message inside the boundary as well. A diagnostic
		// provider failure must not replace the run's terminal outcome.
		(void)platform::foundation::CallbackBoundary::Try([&] {
			auto message = "task '" + SanitizeStableId(ToUtf8(m_definition.Label())) + "': ";
			message.append(detail);
			(void)AppendTasksOutputLine(m_output, message);
		});
	}

	std::mutex m_mutex;
	std::vector<std::uint8_t> m_buffer;
	std::size_t m_captured{};
	std::optional<RemoteTaskText> m_remote;
	std::string m_pendingText;
	std::uint64_t m_runId{};
	std::atomic<bool> m_outputFailed{};
	bool m_needsNewline{};
	bool m_terminalSeen{};
	bool m_truncated{};
	TaskConfigurationDefinition m_definition;
	std::vector<ProblemMatcherDefinition> m_matchers;
	std::map<std::string, std::uint64_t> m_ownerGenerations;
	problems::MarkerService& m_markers;
	output::IOutputService& m_output;
	std::shared_ptr<CTaskMarkerGenerationBook> m_generations;
	std::optional<platform::uri::Uri> m_workspaceRoot;
	std::string m_collectionId;
};

} // namespace

output::OutputOperationResult EnsureTasksOutputChannel(output::IOutputService& service)
{
	const output::OutputOwner owner { std::string(kTasksOutputOwnerId), kTasksOutputOwnerGeneration };
	const auto snapshot = service.Snapshot();
	const auto* channel = snapshot.Find(kTasksOutputChannelId);
	if (channel && channel->owner == owner && channel->kind == output::EOutputChannelKind::Output) {
		return { output::EOutputOperationStatus::Succeeded, output::EOutputOperationReason::None, snapshot.Revision() };
	}
	return service.CreateChannel({
		.operation = { NextOutputOperationId(), {} },
		.owner = owner,
		.channelId = std::string(kTasksOutputChannelId),
		.label = std::string(kTasksOutputChannelLabel),
		.kind = output::EOutputChannelKind::Output,
	});
}

output::OutputOperationResult AppendTasksOutputLine(output::IOutputService& service, const std::string_view text)
{
	auto ensured = EnsureTasksOutputChannel(service);
	if (!ensured.Succeeded()) return ensured;
	std::string line(text);
	if (line.empty() || line.back() != '\n') line.push_back('\n');
	return service.AppendOutput({
		.operation = { NextOutputOperationId(), {} },
		.owner = { std::string(kTasksOutputOwnerId), kTasksOutputOwnerGeneration },
		.channelId = std::string(kTasksOutputChannelId),
		.text = std::move(line),
	});
}

std::uint64_t CTaskMarkerGenerationBook::OwnerBook::Next() noexcept
{
	if (m_generation != std::numeric_limits<std::uint64_t>::max()) ++m_generation;
	return m_generation;
}

std::uint64_t CTaskMarkerGenerationBook::Next(const std::string_view ownerId)
{
	return m_owners.Write([&](Owners& owners) { return owners[std::string(ownerId)].Next(); });
}

bool CTaskMarkerGenerationBook::IsCurrent(const std::string_view ownerId, const std::uint64_t generation) const
{
	return m_owners.Read([&](const Owners& owners) {
		const auto found = owners.find(ownerId);
		return found != owners.end() && found->second.IsCurrent(generation);
	});
}

std::vector<platform::uri::Uri> CTaskMarkerGenerationBook::Resources(const std::string_view ownerId) const
{
	return m_owners.Read([&](const Owners& owners) {
		const auto found = owners.find(ownerId);
		return found == owners.end() ? std::vector<platform::uri::Uri> {} : found->second.Resources();
	});
}

void CTaskMarkerGenerationBook::Commit(
	const std::string_view ownerId, const std::uint64_t generation, std::vector<platform::uri::Uri> resources)
{
	m_owners.Write([&](Owners& owners) {
		owners[std::string(ownerId)].Commit(generation, resources);
	});
}

std::optional<platform::uri::Uri> DeriveTaskWorkspaceRootUri(const TaskConfigurationDefinition& definition)
{
	if (!definition.SourceUri()) return std::nullopt;
	if (definition.SourceUri()->Scheme() == L"vscode-remote"
		|| (definition.FolderUri() && definition.FolderUri()->Scheme() == L"vscode-remote")) {
		if (!definition.FolderUri()) return std::nullopt;
		const auto artifact = ResolveRemoteTaskFile(*definition.FolderUri(), kTasksArtifactSuffix.substr(1));
		if (!artifact || artifact->ToString() != definition.SourceUri()->ToString()) return std::nullopt;
		return definition.FolderUri();
	}
	std::wstring text = definition.SourceUri()->ToString();
	if (text.size() <= kTasksArtifactSuffix.size()
		|| text.compare(text.size() - kTasksArtifactSuffix.size(), kTasksArtifactSuffix.size(), kTasksArtifactSuffix) != 0) {
		return std::nullopt;
	}
	text.resize(text.size() - kTasksArtifactSuffix.size());
	auto parsed = platform::uri::Uri::Parse(text);
	if (!parsed) return std::nullopt;
	return std::move(parsed).TakeValue();
}

TaskRunObserverFactory MakeTaskRunObserverFactory(
	problems::MarkerService& markers,
	output::IOutputService& output,
	std::shared_ptr<CTaskMarkerGenerationBook> generations,
	std::optional<RemoteTaskObservation> remote)
{
	return [&markers, &output, generations = std::move(generations), remote = std::move(remote)](
		const std::uint64_t runId, const TaskConfigurationDefinition& definition) -> std::shared_ptr<ITaskRunObserver> {
		if (!generations) return {};
		if (remote) {
			if (!remote->epoch || remote->epoch != definition.Generation()
				|| remote->folderUri.Scheme() != L"vscode-remote") return {};
			const auto root = DeriveTaskWorkspaceRootUri(definition);
			if (!root || root->ToString() != remote->folderUri.ToString()) return {};
		}
		else if (definition.ProblemMatchers().empty()
			|| (definition.SourceUri() && definition.SourceUri()->Scheme() == L"vscode-remote")
			|| (definition.FolderUri() && definition.FolderUri()->Scheme() == L"vscode-remote")) return {};
		std::vector<ProblemMatcherDefinition> matchers;
		matchers.reserve(definition.ProblemMatchers().size());
		for (const auto& name : definition.ProblemMatchers()) {
			const auto resolved = BuiltinProblemMatchers::Resolve(name, remote.has_value());
			if (!resolved.Succeeded()) {
				// The catalog already flags an unknown name, so Start rejects
				// such a task before this factory ever runs. Keep the guard so
				// the seam stays fail-closed for direct service callers.
				(void)AppendTasksOutputLine(output,
					"task '" + SanitizeStableId(ToUtf8(definition.Label()))
						+ "': problem matcher '" + SanitizeStableId(ToUtf8(name)) + "' is not supported");
				return {};
			}
			matchers.push_back(*resolved.definition);
		}
		return platform::foundation::CallbackBoundary::Invoke([&] {
			return std::make_shared<CTaskProblemCollector>(
				runId, definition, std::move(matchers), markers, output, generations);
		}, []() noexcept { return std::shared_ptr<CTaskProblemCollector>{}; });
	};
}

} // namespace workbench::tasks
