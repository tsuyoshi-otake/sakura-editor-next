/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitHistoryModel.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace workbench::scm {
namespace {

std::wstring ToWide(std::string_view value)
{
	if (value.empty()) return {};
	const int length = ::MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
		nullptr, 0);
	if (length <= 0) return {};
	std::wstring result(static_cast<std::size_t>(length), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
		result.data(), length);
	return result;
}

std::wstring_view Trim(std::wstring_view value)
{
	while (!value.empty() && (value.front() == L' ' || value.front() == L'\r' || value.front() == L'\n')) {
		value.remove_prefix(1);
	}
	while (!value.empty() && (value.back() == L' ' || value.back() == L'\r' || value.back() == L'\n')) {
		value.remove_suffix(1);
	}
	return value;
}

//! Split on one separator, keeping empty fields: an empty parent list and an
//! empty decoration list are both meaningful.
std::vector<std::wstring_view> Split(std::wstring_view value, wchar_t separator)
{
	std::vector<std::wstring_view> parts;
	for (;;) {
		const auto found = value.find(separator);
		if (found == std::wstring_view::npos) { parts.push_back(value); break; }
		parts.push_back(value.substr(0, found));
		value.remove_prefix(found + 1);
	}
	return parts;
}

std::int64_t ParseTimestamp(std::wstring_view value)
{
	value = Trim(value);
	std::int64_t seconds = 0;
	bool any = false;
	for (const wchar_t character : value) {
		if (character < L'0' || character > L'9') break;
		seconds = seconds * 10 + (character - L'0');
		any = true;
	}
	return any ? seconds : 0;
}

} // namespace

std::wstring MakeGitHistoryFormat()
{
	std::wstring format = L"--format=%H%x1f%P%x1f%D%x1f%an%x1f%ae%x1f%at%x1f%s%x1f%B%x1e";
	return format;
}

std::vector<std::wstring> MakeGitHistoryArguments(std::size_t maximumCount)
{
	return {
		L"log",
		L"--topo-order",
		L"--max-count=" + std::to_wstring(maximumCount == 0 ? 1u : maximumCount),
		MakeGitHistoryFormat(),
	};
}

std::vector<GitHistoryRef> ParseGitHistoryRefs(std::wstring_view decorations)
{
	std::vector<GitHistoryRef> refs;
	const auto parts = Split(decorations, L',');
	refs.reserve(parts.size());
	for (const auto part : parts) {
		auto name = Trim(part);
		if (name.empty()) continue;
		// `HEAD -> main` is one decoration naming the checked-out branch. Upstream
		// badges that branch as the current one, so the arrow is what carries the
		// distinction and must not be dropped with the prefix.
		if (const auto arrow = name.find(L" -> "); arrow != std::wstring_view::npos
			&& name.substr(0, arrow) == L"HEAD") {
			refs.emplace_back(EGitHistoryRefKind::Head, std::wstring(Trim(name.substr(arrow + 4))));
			continue;
		}
		if (name.starts_with(L"tag: ")) {
			refs.emplace_back(EGitHistoryRefKind::Tag, std::wstring(Trim(name.substr(5))));
			continue;
		}
		if (name == L"HEAD") {
			// A detached HEAD decorates the commit by itself.
			refs.emplace_back(EGitHistoryRefKind::Head, L"HEAD");
			continue;
		}
		// git's decoration list carries short names only, so a name with a slash
		// is a remote-tracking branch (`origin/main`) and one without is local.
		const auto kind = name.find(L'/') == std::wstring_view::npos
			? EGitHistoryRefKind::LocalBranch : EGitHistoryRefKind::RemoteBranch;
		refs.emplace_back(kind, std::wstring(name));
	}
	return refs;
}

std::vector<GitHistoryItem> ParseGitHistory(std::string_view bytes)
{
	std::vector<GitHistoryItem> items;
	const std::wstring text = ToWide(bytes);
	const auto records = Split(text, kGitHistoryRecordSeparator);
	items.reserve(records.size());
	for (auto record : records) {
		record = Trim(record);
		if (record.empty()) continue;
		const auto fields = Split(record, kGitHistoryFieldSeparator);
		// Eight fields, in the order `MakeGitHistoryFormat` asks for them. A record
		// with fewer is not a commit we can describe, and guessing which field is
		// missing would attach a subject to the wrong commit.
		if (fields.size() < 8) continue;
		const auto id = Trim(fields[0]);
		if (id.empty()) continue;
		std::vector<std::wstring> parents;
		for (const auto parent : Split(fields[1], L' ')) {
			const auto trimmed = Trim(parent);
			if (!trimmed.empty()) parents.emplace_back(trimmed);
		}
		// Keep the subject verbatim, including spaces and colons. Trim only
		// the outer whitespace on %B for the clipboard; blank lines inside
		// the body belong to the commit message.
		items.emplace_back(std::wstring(id), std::move(parents),
			std::wstring(fields[6]), std::wstring(Trim(fields[7])),
			std::wstring(Trim(fields[3])), std::wstring(Trim(fields[4])),
			ParseTimestamp(fields[5]), ParseGitHistoryRefs(fields[2]));
	}
	return items;
}

std::string BuildGitHistoryItemArguments(std::wstring_view historyItemId)
{
	std::string json;
	json += '"';
	// A commit id is hexadecimal, so nothing in it needs escaping; anything that
	// is not hexadecimal is not a commit id and is dropped rather than encoded.
	for (const wchar_t character : historyItemId) {
		if ((character >= L'0' && character <= L'9') || (character >= L'a' && character <= L'f')
			|| (character >= L'A' && character <= L'F')) {
			json += static_cast<char>(character);
		}
	}
	json += '"';
	return json;
}

std::optional<std::wstring> ParseGitHistoryItemArguments(std::string_view argumentsJson)
{
	constexpr std::string_view whitespace = " \t\r\n";
	const auto begin = argumentsJson.find_first_not_of(whitespace);
	if (begin == std::string_view::npos) return std::nullopt;
	const auto end = argumentsJson.find_last_not_of(whitespace);
	const auto quoted = argumentsJson.substr(begin, end - begin + 1);
	if (quoted.size() < 3 || quoted.front() != '"' || quoted.back() != '"') return std::nullopt;
	const auto id = quoted.substr(1, quoted.size() - 2);
	const auto hexadecimal = [](char character) {
		return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')
			|| (character >= 'A' && character <= 'F');
	};
	if (!std::all_of(id.begin(), id.end(), hexadecimal)) return std::nullopt;
	return ToWide(id);
}

std::vector<ScmGraphRow> BuildScmHistoryGraph(const std::vector<GitHistoryItem>& items)
{
	std::vector<ScmGraphRow> rows;
	rows.reserve(items.size());
	std::size_t nextColorIndex = 0;
	const auto takeColor = [&nextColorIndex]() {
		const std::size_t color = nextColorIndex % kScmGraphColorCount;
		nextColorIndex = (nextColorIndex + 1) % kScmGraphColorCount;
		return color;
	};

	for (const auto& item : items) {
		const auto inputSwimlanes = ScmGraphRow::InputSwimlanes(rows);
		std::vector<ScmGraphSwimlane> outputSwimlanes;
		outputSwimlanes.reserve(inputSwimlanes.size() + item.parentIds.size());
		std::size_t circleLane = 0;
		std::size_t circleColorIndex = 0;
		bool circleFound = false;
		bool firstParentPlaced = false;
		for (std::size_t index = 0; index < inputSwimlanes.size(); ++index) {
			const auto& lane = inputSwimlanes[index];
			if (lane.id != item.id) { outputSwimlanes.push_back(lane); continue; }
			if (!circleFound) {
				circleFound = true;
				circleLane = index;
				circleColorIndex = lane.colorIndex;
			}
			// The first lane waiting for this commit continues into its first
			// parent; any further lane waiting for the same commit is a merge
			// arriving here and simply ends.
			if (!firstParentPlaced && !item.parentIds.empty()) {
				firstParentPlaced = true;
				// Keep this lane even when the first parent is already awaited by
				// another lane. The duplicate is intentional: VS Code uses the
				// second copy on the next row to draw the branch's connector into
				// the shared parent. Removing it leaves the branch line cut off at
				// the child commit.
				outputSwimlanes.emplace_back(item.parentIds.front(), lane.colorIndex);
			}
		}
		if (!circleFound) {
			// Nothing was waiting for this commit, so it starts its own lane at the
			// right-hand end: a tip that no already-drawn commit descends from.
			circleLane = outputSwimlanes.size();
			circleColorIndex = takeColor();
			if (!item.parentIds.empty()) {
				outputSwimlanes.emplace_back(item.parentIds.front(), circleColorIndex);
			}
		}
		for (std::size_t parent = 1; parent < item.parentIds.size(); ++parent) {
			outputSwimlanes.emplace_back(item.parentIds[parent], takeColor());
		}

		rows.emplace_back(std::move(outputSwimlanes), circleLane, circleColorIndex);
	}
	return rows;
}

} // namespace workbench::scm
