/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/tasks/ProblemMatcherEngine.h"

#include "remote/identity/RemoteIdentity.h"

#include <iterator>
#include <algorithm>
#include <charconv>
#include <cwctype>
#include <map>
#include <regex>
#include <utility>

namespace workbench::tasks {
namespace {

//! Strict UTF-8 -> UTF-16 decode. Unlike a best-effort diagnostic decoder, malformed input is a
//! hard failure: task output is untrusted external text and this adapter must never substitute a
//! replacement character and keep matching against corrupted content.
bool TryDecodeStrictUtf8(const std::string_view value, std::wstring& out)
{
	out.clear();
	out.reserve(value.size());
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80) {
			out.push_back(static_cast<wchar_t>(first));
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2 && first <= 0xdf) {
			continuationCount = 1;
			codePoint = first & 0x1fU;
		} else if (first >= 0xe0 && first <= 0xef) {
			continuationCount = 2;
			codePoint = first & 0x0fU;
		} else if (first >= 0xf0 && first <= 0xf4) {
			continuationCount = 3;
			codePoint = first & 0x07U;
		} else {
			return false;
		}
		if (index + continuationCount >= value.size()) return false;
		for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
			const auto next = static_cast<unsigned char>(value[index + continuation]);
			if ((next & 0xc0U) != 0x80U) return false;
			codePoint = (codePoint << 6) | (next & 0x3fU);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffffU || (codePoint >= 0xd800U && codePoint <= 0xdfffU)) return false;
		if (codePoint > 0xffffU) {
			const auto adjusted = codePoint - 0x10000U;
			out.push_back(static_cast<wchar_t>(0xd800U + (adjusted >> 10)));
			out.push_back(static_cast<wchar_t>(0xdc00U + (adjusted & 0x3ffU)));
		} else {
			out.push_back(static_cast<wchar_t>(codePoint));
		}
		index += continuationCount + 1;
	}
	return true;
}

//! `ProblemMarker::message`/`code`/`source` are UTF-8 `std::string`; captured text is decoded
//! UTF-16 already known to be well-formed (it came from `TryDecodeStrictUtf8`), so this encode
//! side cannot itself fail on well-formed input.
std::string EncodeUtf8(const std::wstring_view wide)
{
	std::string out;
	out.reserve(wide.size());
	for (std::size_t index = 0; index < wide.size(); ++index) {
		std::uint32_t codePoint = wide[index];
		if (codePoint >= 0xd800U && codePoint <= 0xdbffU && index + 1 < wide.size()) {
			const std::uint32_t low = wide[index + 1];
			if (low >= 0xdc00U && low <= 0xdfffU) {
				codePoint = 0x10000U + ((codePoint - 0xd800U) << 10) + (low - 0xdc00U);
				++index;
			}
		}
		if (codePoint < 0x80U) {
			out.push_back(static_cast<char>(codePoint));
		} else if (codePoint < 0x800U) {
			out.push_back(static_cast<char>(0xc0U | (codePoint >> 6)));
			out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		} else if (codePoint < 0x10000U) {
			out.push_back(static_cast<char>(0xe0U | (codePoint >> 12)));
			out.push_back(static_cast<char>(0x80U | ((codePoint >> 6) & 0x3fU)));
			out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		} else {
			out.push_back(static_cast<char>(0xf0U | (codePoint >> 18)));
			out.push_back(static_cast<char>(0x80U | ((codePoint >> 12) & 0x3fU)));
			out.push_back(static_cast<char>(0x80U | ((codePoint >> 6) & 0x3fU)));
			out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		}
	}
	return out;
}

//! Requires every character to be an ASCII digit; a captured line/column with surrounding text,
//! a sign, or non-ASCII digits is a typed failure rather than a best-effort `wcstol` parse.
std::optional<std::uint32_t> ParsePositiveInteger(const std::wstring_view text)
{
	if (text.empty() || text.size() > 10) return std::nullopt;
	std::string narrow;
	narrow.reserve(text.size());
	for (const wchar_t character : text) {
		if (character < L'0' || character > L'9') return std::nullopt;
		narrow.push_back(static_cast<char>(character));
	}
	std::uint64_t value{};
	const auto result = std::from_chars(narrow.data(), narrow.data() + narrow.size(), value);
	if (result.ec != std::errc{} || result.ptr != narrow.data() + narrow.size()) return std::nullopt;
	if (value == 0 || value > 0xffffffffU) return std::nullopt;
	return static_cast<std::uint32_t>(value);
}

std::optional<problems::EMarkerSeverity> ParseSeverityWord(const std::wstring_view text)
{
	std::wstring lowered(text);
	std::transform(lowered.begin(), lowered.end(), lowered.begin(),
		[](const wchar_t character) { return static_cast<wchar_t>(std::towlower(static_cast<wint_t>(character))); });
	if (lowered == L"error") return problems::EMarkerSeverity::Error;
	if (lowered == L"warning" || lowered == L"warn") return problems::EMarkerSeverity::Warning;
	if (lowered == L"info" || lowered == L"information") return problems::EMarkerSeverity::Information;
	if (lowered == L"hint") return problems::EMarkerSeverity::Hint;
	return std::nullopt;
}

//! Select the resource provider before interpreting any absolute path.
std::optional<platform::uri::Uri> ResolveAbsoluteFile(
	const EProblemMatcherFileLocation fileLocation, const std::wstring& captured,
	const std::optional<platform::uri::Uri>& workspaceRoot)
{
	if (workspaceRoot && workspaceRoot->Scheme() == L"vscode-remote") {
		return ResolveRemoteTaskFile(*workspaceRoot, captured);
	}
	if (fileLocation == EProblemMatcherFileLocation::Absolute) {
		auto parsed = platform::uri::Uri::FromWindowsPath(captured);
		return std::move(parsed).ToOptional();
	}

	if (!workspaceRoot) return std::nullopt;
	auto rootPath = workspaceRoot->ToWindowsPath();
	if (!rootPath) return std::nullopt;
	std::wstring joined = *rootPath.Value();
	while (!joined.empty() && (joined.back() == L'\\' || joined.back() == L'/')) joined.pop_back();
	std::wstring relative(captured);
	std::replace(relative.begin(), relative.end(), L'/', L'\\');
	while (!relative.empty() && relative.front() == L'\\') relative.erase(relative.begin());
	if (relative.empty()) return std::nullopt;
	joined.push_back(L'\\');
	joined += relative;
	auto parsed = platform::uri::Uri::FromWindowsPath(joined);
	return std::move(parsed).ToOptional();
}

//! A run collects diagnostics by comparison key, then publishes one complete
//! request per resource. Retain the first URI spelling even for Windows aliases.
class RequestsByResource final {
public:
	void Add(const platform::uri::Uri& resource, problems::ProblemMarker marker)
	{
		auto found = m_groups.try_emplace(problems::MarkerService::ResourceKey(resource), resource).first;
		found->second.Add(std::move(marker));
	}

	[[nodiscard]] std::vector<problems::ReplaceMarkersRequest> Finish(const ProblemMatcherRunContext& context) &&
	{
		// Comparison keys can be length-prefixed. Order by the canonical URI,
		// computing it only once per group, before moving the collected payload.
		std::vector<std::pair<std::wstring, Group*>> ordered;
		ordered.reserve(m_groups.size());
		std::ranges::transform(m_groups, std::back_inserter(ordered), [](auto& item) {
			return std::pair<std::wstring, Group*>{ item.second.CanonicalUri(), &item.second };
		});
		std::sort(ordered.begin(), ordered.end(),
			[](const auto& left, const auto& right) { return left.first < right.first; });
		std::vector<problems::ReplaceMarkersRequest> result;
		result.reserve(ordered.size());
		for (const auto& item : ordered) std::move(*item.second).Publish(context, result);
		return result;
	}

private:
	class Group final {
	public:
		explicit Group(const platform::uri::Uri& resource) : m_resource(resource) {}
		void Add(problems::ProblemMarker marker) { m_markers.push_back(std::move(marker)); }
		[[nodiscard]] std::wstring CanonicalUri() const { return m_resource.ToString(); }
		void Publish(const ProblemMatcherRunContext& context, std::vector<problems::ReplaceMarkersRequest>& result) &&
		{
			result.emplace_back(problems::MarkerCollectionIdentity{ context.owner, context.collectionId },
				std::move(m_resource), std::nullopt, std::move(m_markers));
		}
	private:
		platform::uri::Uri m_resource;
		std::vector<problems::ProblemMarker> m_markers;
	};

	std::map<std::wstring, Group, std::less<>> m_groups;
};

//! Field values accumulated while walking a multiline pattern chain. Each successfully matched
//! pattern instance overwrites only the fields it actually captures, so an earlier pattern's
//! `file`/`line` survives into a later pattern that only captures `severity`/`code`/`message`.
class AccumulatedFields final {
public:
	[[nodiscard]] EProblemMatchStatus Capture(const ProblemMatcherDefinition& definition,
		const ProblemMatcherPattern& fieldDefinition, const std::wsmatch& match, const ProblemMatcherRunContext& context)
	{
		const auto captured = [&match](const int groupIndex) { return match[groupIndex].str(); };

		if (fieldDefinition.file) {
			auto resolved = ResolveAbsoluteFile(definition.fileLocation, captured(*fieldDefinition.file), context.workspaceRoot);
			if (!resolved) return EProblemMatchStatus::InvalidFileLocation;
			fileUri = std::move(resolved);
		}
		if (fieldDefinition.line) {
			const auto value = ParsePositiveInteger(captured(*fieldDefinition.line));
			if (!value) return EProblemMatchStatus::InvalidLineOrColumnValue;
			line = value;
		}
		if (fieldDefinition.column && (match[*fieldDefinition.column].matched
			|| !context.workspaceRoot || context.workspaceRoot->Scheme() != L"vscode-remote")) {
			const auto value = ParsePositiveInteger(captured(*fieldDefinition.column));
			if (!value) return EProblemMatchStatus::InvalidLineOrColumnValue;
			column = value;
		}
		if (fieldDefinition.endLine) {
			const auto value = ParsePositiveInteger(captured(*fieldDefinition.endLine));
			if (!value) return EProblemMatchStatus::InvalidLineOrColumnValue;
			endLine = value;
		}
		if (fieldDefinition.endColumn) {
			const auto value = ParsePositiveInteger(captured(*fieldDefinition.endColumn));
			if (!value) return EProblemMatchStatus::InvalidLineOrColumnValue;
			endColumn = value;
		}
		if (fieldDefinition.severity) {
			const auto value = ParseSeverityWord(captured(*fieldDefinition.severity));
			if (!value) return EProblemMatchStatus::InvalidSeverityValue;
			severity = value;
		}
		if (fieldDefinition.code) {
			code = EncodeUtf8(captured(*fieldDefinition.code));
		}
		if (fieldDefinition.message) {
			message = EncodeUtf8(captured(*fieldDefinition.message));
		}
		return EProblemMatchStatus::Ok;
	}

	[[nodiscard]] bool Append(const ProblemMatcherDefinition& definition, const ProblemMatcherEngineLimits& limits, RequestsByResource& grouped, std::size_t& totalMarkers) const
	{
		if (fileUri && line && message) {
			const std::uint32_t startLine = *line - 1;
			const std::uint32_t startColumn = column ? (*column - 1) : 0;
			const std::uint32_t lastLine = endLine ? (*endLine - 1) : startLine;
			const std::uint32_t lastColumn = endColumn ? (*endColumn - 1)
				: (lastLine == startLine ? startColumn + 1 : startColumn);

			if (++totalMarkers > limits.maximumMarkersPerRun) return false;
			grouped.Add(*fileUri, {
				{ startLine, startColumn, lastLine, lastColumn },
				severity.value_or(definition.defaultSeverity), *message, code,
				definition.source ? std::optional<std::string>(EncodeUtf8(*definition.source)) : std::nullopt,
				{},
			});
		}
		return true;
	}

private:
	std::optional<platform::uri::Uri> fileUri{};
	std::optional<std::uint32_t> line;
	std::optional<std::uint32_t> column;
	std::optional<std::uint32_t> endLine;
	std::optional<std::uint32_t> endColumn;
	std::optional<problems::EMarkerSeverity> severity;
	std::optional<std::string> code;
	std::optional<std::string> message;
};

} // namespace

std::optional<platform::uri::Uri> ResolveRemoteTaskFile(
	const platform::uri::Uri& root, std::wstring_view file)
{
	if (root.Scheme() != L"vscode-remote" || !root.HasAuthority() || root.Query() || root.Fragment()
		|| file.empty() || file.starts_with(L"\\\\") || file.ends_with(L'/') || file.ends_with(L"/.")) {
		return std::nullopt;
	}
	const bool windowsDrive = file.size() > 2 && file[1] == L':' && (file[2] == L'/' || file[2] == L'\\')
		&& ((file[0] >= L'a' && file[0] <= L'z') || (file[0] >= L'A' && file[0] <= L'Z'));
	if (windowsDrive) return std::nullopt;

	const std::wstring_view authority = root.Authority();
	constexpr std::wstring_view wsl = L"wsl+";
	constexpr std::wstring_view ssh = L"ssh-remote+";
	if (!authority.starts_with(wsl) && !authority.starts_with(ssh)) return std::nullopt;
	const bool isWsl = authority.starts_with(wsl);
	const remote::RemoteConnectionOptions options {
		isWsl ? remote::RemoteKind::Wsl : remote::RemoteKind::Ssh,
		std::wstring(authority.substr(isWsl ? wsl.size() : ssh.size())), root.Path()
	};

	// Only "." can be removed lexically without following a possible symlink.
	// Keep percent signs and backslashes literal, including in the workspace path.
	const bool absolute = file.starts_with(L'/');
	if (absolute) file.remove_prefix(1);
	std::wstring normalized;
	while (!file.empty()) {
		const auto slash = file.find(L'/');
		const auto part = file.substr(0, slash);
		if (part.empty() || part == L"..") return std::nullopt;
		if (part != L".") {
			if (!normalized.empty()) normalized.push_back(L'/');
			normalized.append(part);
		}
		if (slash == std::wstring_view::npos) break;
		file.remove_prefix(slash + 1);
	}
	std::wstring_view relative = normalized;
	if (absolute && root.Path() != L"/") {
		if (!root.Path().starts_with(L'/')) return std::nullopt;
		const auto folder = std::wstring_view(root.Path()).substr(1);
		if (!relative.starts_with(folder) || relative.size() <= folder.size()
			|| relative[folder.size()] != L'/') return std::nullopt;
		relative.remove_prefix(folder.size() + 1);
	}
	if (relative.empty()) return std::nullopt;
	return remote::RemoteFileUri(options, relative);
}

ProblemMatcherLookupResult BuiltinProblemMatchers::Resolve(const std::wstring_view name, const bool remotePty)
{
	// The built-ins agree on the first four captures. GCC has no code,
	// so its message is group five. GCC and tsc are relative to the folder.
	const auto builtin = [](std::wstring owner, std::wstring source, EProblemMatcherFileLocation location,
		std::wstring expression, std::optional<int> code, int message) -> ProblemMatcherLookupResult {
		return { EProblemMatcherLookupStatus::Found, ProblemMatcherDefinition{
			.owner = std::move(owner),
			.source = std::move(source),
			.fileLocation = location,
			.patterns = { ProblemMatcherPattern{
				.regexp = std::move(expression), .file = 1, .line = 2, .column = 3,
				.severity = 4, .code = code, .message = message } },
		} };
	};

	if (name == L"$msCompile") {
		return builtin(L"msCompile", L"msCompile", EProblemMatcherFileLocation::Absolute,
			LR"(^(?:\d+>)?(.*?)\((\d+)(?:,(\d+))?\)\s*:\s*(error|warning|info)\s+([A-Za-z]+\d+)\s*:\s*(.*)$)", 5, 6);
	}
	if (name == L"$gcc") {
		return builtin(L"gcc", L"gcc", EProblemMatcherFileLocation::Relative,
			remotePty
				? LR"(^(.*?):(\d+):(\d+):\s*(?:fatal )?(warning|error)\s*:\s*(.*)$)"
				: LR"(^(.*?):(\d+):(\d+):\s*(warning|error)\s*:\s*(.*)$)", std::nullopt, 5);
	}
	if (name == L"$tsc") {
		return builtin(L"typescript", L"ts", EProblemMatcherFileLocation::Relative,
			remotePty
				? LR"(^(.*?)[(:](\d+)[,:](\d+)(?:\):|\s+-)\s*(error|warning)\s+(TS\d+)\s*:\s*(.*)$)"
				: LR"(^(.*?)\((\d+),(\d+)\):\s*(error|warning)\s+(TS\d+)\s*:\s*(.*)$)", 5, 6);
	}

	return { EProblemMatcherLookupStatus::UnknownName, std::nullopt };
}

ProblemMatchOutcome ProblemMatcherEngine::ProcessOutputLines(
	const ProblemMatcherDefinition& definition, const std::vector<std::string>& lines,
	const ProblemMatcherRunContext& context, const ProblemMatcherEngineLimits& limits)
{
	if (definition.patterns.empty()) return { EProblemMatchStatus::EmptyPatternList };
	if (definition.patterns.size() > limits.maximumPatterns) return { EProblemMatchStatus::MaximumPatternsExceeded };
	if (definition.fileLocation == EProblemMatcherFileLocation::Relative && !context.workspaceRoot) {
		return { EProblemMatchStatus::MissingWorkspaceRoot };
	}
	if (lines.size() > limits.maximumLines) return { EProblemMatchStatus::MaximumLinesExceeded };

	{
		bool hasFile = false;
		bool hasLine = false;
		bool hasMessage = false;
		for (const auto& pattern : definition.patterns) {
			hasFile = hasFile || pattern.file.has_value();
			hasLine = hasLine || pattern.line.has_value();
			hasMessage = hasMessage || pattern.message.has_value();
		}
		if (!hasFile || !hasLine || !hasMessage) return { EProblemMatchStatus::MissingRequiredCaptureField };
	}

	std::vector<std::wregex> compiled;
	compiled.reserve(definition.patterns.size());
	for (const auto& pattern : definition.patterns) {
		try {
			compiled.emplace_back(pattern.regexp, std::regex::ECMAScript);
		} catch (const std::regex_error&) {
			return { EProblemMatchStatus::InvalidRegexp };
		}
		const auto groupCount = static_cast<std::size_t>(compiled.back().mark_count());
		const auto checkIndex = [groupCount](const std::optional<int>& field) {
			return field && (*field < 1 || static_cast<std::size_t>(*field) > groupCount);
		};
		if (checkIndex(pattern.file) || checkIndex(pattern.line) || checkIndex(pattern.column)
			|| checkIndex(pattern.endLine) || checkIndex(pattern.endColumn) || checkIndex(pattern.severity)
			|| checkIndex(pattern.code) || checkIndex(pattern.message)) {
			return { EProblemMatchStatus::InvalidGroupIndex };
		}
	}

	RequestsByResource grouped;
	std::size_t totalMarkers{};
	std::size_t patternIndex{};
	AccumulatedFields state;

	const auto emitFieldError = [](const EProblemMatchStatus status, const std::size_t lineIndex) {
		return ProblemMatchOutcome{ status, lineIndex, {} };
	};

	for (std::size_t lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
		if (lines[lineIndex].size() > limits.maximumLineLength) {
			return emitFieldError(EProblemMatchStatus::MaximumLineLengthExceeded, lineIndex);
		}
		std::wstring line;
		if (!TryDecodeStrictUtf8(lines[lineIndex], line)) {
			return emitFieldError(EProblemMatchStatus::InvalidUtf8Line, lineIndex);
		}

		for (;;) {
			std::wsmatch match;
			if (!std::regex_search(line, match, compiled[patternIndex])) {
				if (patternIndex != 0) {
					patternIndex = 0;
					state = AccumulatedFields{};
					continue;
				}
				break;
			}

			const auto& fieldDefinition = definition.patterns[patternIndex];
			const auto status = state.Capture(definition, fieldDefinition, match, context);
			if (status != EProblemMatchStatus::Ok) return emitFieldError(status, lineIndex);
			if (patternIndex + 1 == compiled.size()) {
				if (!state.Append(definition, limits, grouped, totalMarkers)) {
					return emitFieldError(EProblemMatchStatus::MaximumMarkersExceeded, lineIndex);
				}

				if (fieldDefinition.loop) {
					// Stay on the last pattern; retained fields (notably `file`) carry into the
					// next match so repeated detail lines under one header keep producing markers.
				} else {
					patternIndex = 0;
					state = AccumulatedFields{};
				}
			} else {
				++patternIndex;
			}
			break;
		}
	}

	return { EProblemMatchStatus::Ok, std::nullopt, std::move(grouped).Finish(context) };
}

} // namespace workbench::tasks
