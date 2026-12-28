/*! @file
 * @brief Typed, bounded parser for `git worktree list --porcelain -z`.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/worktree/GitWorktreePorcelainParser.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace workbench::worktree {
namespace {

GitWorktreeParseResult Failure(EGitWorktreeParseStatus status, std::size_t offset,
	std::string diagnostic)
{
	return { status, offset, std::move(diagnostic) };
}

std::optional<std::wstring> StrictUtf8ToWide(std::string_view value)
{
	if (value.empty() || value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
		return std::nullopt;
	}
	const int required = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), nullptr, 0);
	if (required <= 0) return std::nullopt;
	std::wstring converted(static_cast<std::size_t>(required), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), converted.data(), required) != required) {
		return std::nullopt;
	}
	return converted;
}

std::optional<std::wstring> NormalizeNfc(std::wstring_view value)
{
	if (value.empty() || value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
		return std::nullopt;
	}
	const int required = ::NormalizeString(NormalizationC, value.data(),
		static_cast<int>(value.size()), nullptr, 0);
	if (required <= 0) return std::nullopt;
	std::wstring normalized(static_cast<std::size_t>(required), L'\0');
	const int written = ::NormalizeString(NormalizationC, value.data(),
		static_cast<int>(value.size()), normalized.data(), required);
	if (written <= 0) return std::nullopt;
	normalized.resize(static_cast<std::size_t>(written));
	return normalized;
}

std::optional<std::wstring> FoldInvariant(std::wstring_view value)
{
	if (value.empty() || value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
		return std::nullopt;
	}
	const int required = ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
		value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr, 0);
	if (required <= 0) return std::nullopt;
	std::wstring folded(static_cast<std::size_t>(required), L'\0');
	const int written = ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
		value.data(), static_cast<int>(value.size()), folded.data(), required,
		nullptr, nullptr, 0);
	if (written <= 0) return std::nullopt;
	folded.resize(static_cast<std::size_t>(written));
	return folded;
}

bool IsDriveAbsolute(std::wstring_view path) noexcept
{
	return path.size() >= 3
		&& ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
		&& path[1] == L':' && path[2] == L'\\';
}

bool IsUncAbsolute(std::wstring_view path) noexcept
{
	if (path.size() < 5 || path[0] != L'\\' || path[1] != L'\\') return false;
	const auto serverEnd = path.find(L'\\', 2);
	if (serverEnd == std::wstring_view::npos || serverEnd == 2) return false;
	const auto shareEnd = path.find(L'\\', serverEnd + 1);
	return shareEnd == std::wstring_view::npos
		? serverEnd + 1 < path.size()
		: shareEnd > serverEnd + 1;
}

bool HasAmbiguousComponent(std::wstring_view path) noexcept
{
	std::size_t start = IsDriveAbsolute(path) ? 3 : 2;
	while (start < path.size()) {
		const auto end = path.find(L'\\', start);
		const auto length = (end == std::wstring_view::npos ? path.size() : end) - start;
		if (length != 0) {
			const auto component = path.substr(start, length);
			if (component == L"." || component == L"..") {
				if (end == std::wstring_view::npos) break;
				start = end + 1;
				continue;
			}
			const wchar_t last = path[start + length - 1];
			if (last == L'.' || last == L' ') return true;
			if (component.find(L':') != std::wstring_view::npos) return true;
		}
		if (end == std::wstring_view::npos) break;
		start = end + 1;
	}
	return false;
}

bool IsValidHead(std::string_view head) noexcept
{
	if (head.size() != 40 && head.size() != 64) return false;
	return std::all_of(head.begin(), head.end(), [](unsigned char value) {
		return std::isxdigit(value) != 0;
	});
}

bool IsValidUtf8(std::string_view value)
{
	if (value.empty()) return true;
	return StrictUtf8ToWide(value).has_value();
}

bool IsValidLocalBranchRef(std::string_view branch)
{
	constexpr std::string_view prefix = "refs/heads/";
	if (!branch.starts_with(prefix) || branch.size() == prefix.size() || !IsValidUtf8(branch)) {
		return false;
	}
	const auto tail = branch.substr(prefix.size());
	if (tail == "@" || tail.ends_with('/') || tail.ends_with('.') || tail.ends_with(".lock")
		|| tail.find("..") != std::string_view::npos || tail.find("@{") != std::string_view::npos) {
		return false;
	}
	std::size_t componentStart = 0;
	for (std::size_t index = 0; index < tail.size(); ++index) {
		const unsigned char value = static_cast<unsigned char>(tail[index]);
		if (value < 0x20 || value == 0x7f || value == ' ' || value == '~' || value == '^'
			|| value == ':' || value == '?' || value == '*' || value == '[' || value == '\\') {
			return false;
		}
		if (value == '/') {
			if (index == componentStart || tail[componentStart] == '.'
				|| tail.substr(componentStart, index - componentStart).ends_with('.')
				|| tail.substr(componentStart, index - componentStart).ends_with(".lock")) {
				return false;
			}
			componentStart = index + 1;
		}
	}
	return componentStart < tail.size() && tail[componentStart] != '.';
}

//! Only one record is mutable. No partially parsed field can reach a caller
//! or the index of normalized identities.
class PendingRecord final {
public:
	[[nodiscard]] bool Empty() const noexcept { return m_fields == 0; }

	[[nodiscard]] std::optional<GitWorktreeParseResult> Append(std::string_view field,
		std::size_t fieldOffset, const GitWorktreeParserLimits& limits)
	{
		const auto fieldBytes = field.size();
		if (fieldBytes > limits.maximumFieldBytes) {
			return Failure(EGitWorktreeParseStatus::FieldLimitExceeded, fieldOffset,
				"porcelain field exceeds the budget");
		}
		if (++m_fields > limits.maximumFieldsPerRecord) {
			return Failure(EGitWorktreeParseStatus::FieldCountLimitExceeded, fieldOffset,
				"porcelain record has too many fields");
		}
		if (fieldBytes + 1 > limits.maximumRecordBytes - m_bytes) {
			return Failure(EGitWorktreeParseStatus::RecordLimitExceeded, fieldOffset,
				"porcelain record exceeds the byte budget");
		}
		m_bytes += fieldBytes + 1;
		if (m_fields == 1 && !field.starts_with("worktree ")) {
			return Failure(EGitWorktreeParseStatus::MalformedRecord, fieldOffset,
				"worktree must be the first field in a record");
		}

		auto duplicate = [&](bool present, const char* name) -> std::optional<GitWorktreeParseResult> {
			if (!present) return std::nullopt;
			return Failure(EGitWorktreeParseStatus::DuplicateField, fieldOffset,
				std::string("duplicate ") + name + " field");
		};
		if (field.starts_with("worktree ")) {
			if (auto failure = duplicate(m_path.has_value(), "worktree")) return std::move(*failure);
			m_path = std::string(field.substr(9));
			if (m_path->empty() || !IsValidUtf8(*m_path)) {
				return Failure(EGitWorktreeParseStatus::InvalidUtf8, fieldOffset,
					"worktree path is empty or invalid UTF-8");
			}
		} else if (field.starts_with("HEAD ")) {
			if (auto failure = duplicate(m_head.has_value(), "HEAD")) return std::move(*failure);
			m_head = std::string(field.substr(5));
			std::transform(m_head->begin(), m_head->end(), m_head->begin(),
				[](unsigned char value) { return static_cast<char>(std::tolower(value)); });
		} else if (field.starts_with("branch ")) {
			if (auto failure = duplicate(m_branch.has_value(), "branch")) return std::move(*failure);
			m_branch = std::string(field.substr(7));
			if (!IsValidLocalBranchRef(*m_branch)) {
				return Failure(EGitWorktreeParseStatus::MalformedRecord, fieldOffset,
					"branch is not a valid local branch ref");
			}
		} else if (field == "detached") {
			if (auto failure = duplicate(m_detached, "detached")) return std::move(*failure);
			m_detached = true;
		} else if (field == "bare") {
			if (auto failure = duplicate(m_bare, "bare")) return std::move(*failure);
			m_bare = true;
		} else if (field == "locked" || field.starts_with("locked ")) {
			if (auto failure = duplicate(m_lockReason.has_value(), "locked")) return std::move(*failure);
			m_lockReason = field.size() == 6 ? std::string{} : std::string(field.substr(7));
			if (!IsValidUtf8(*m_lockReason)) {
				return Failure(EGitWorktreeParseStatus::InvalidUtf8, fieldOffset, "lock reason is invalid UTF-8");
			}
		} else if (field == "prunable" || field.starts_with("prunable ")) {
			if (auto failure = duplicate(m_pruneReason.has_value(), "prunable")) return std::move(*failure);
			m_pruneReason = field.size() == 8 ? std::string{} : std::string(field.substr(9));
			if (!IsValidUtf8(*m_pruneReason)) {
				return Failure(EGitWorktreeParseStatus::InvalidUtf8, fieldOffset, "prune reason is invalid UTF-8");
			}
		} else {
			return Failure(EGitWorktreeParseStatus::UnknownField, fieldOffset,
				"porcelain record contains an unsupported field");
		}
		return std::nullopt;
	}

	[[nodiscard]] std::optional<GitWorktreeParseResult> Finish(std::size_t recordOffset,
		const GitWorktreeParserLimits& limits, std::size_t& recordCount,
		std::vector<GitWorktreeRecord>& records, std::unordered_map<std::wstring, std::size_t>& identities)
	{
		if (m_fields == 0) {
			return Failure(EGitWorktreeParseStatus::MalformedRecord, recordOffset,
				"unexpected empty record");
		}
		if (!m_path) {
			return Failure(EGitWorktreeParseStatus::MalformedRecord, recordOffset,
				"record has no worktree path");
		}
		if (++recordCount > limits.maximumRecords) {
			return Failure(EGitWorktreeParseStatus::RecordLimitExceeded, recordOffset,
				"porcelain record count exceeds the budget");
		}
		if (m_bare) {
			if (m_head || m_branch || m_detached) {
				return Failure(EGitWorktreeParseStatus::MalformedRecord, recordOffset,
					"bare record has checkout-only fields");
			}
		} else {
			if (!m_head) {
				return Failure(EGitWorktreeParseStatus::MalformedRecord, recordOffset,
					"record has no HEAD");
			}
			if (!IsValidHead(*m_head)) {
				return Failure(EGitWorktreeParseStatus::InvalidHead, recordOffset,
					"HEAD is not a supported object identity");
			}
			if (m_detached == m_branch.has_value()) {
				return Failure(EGitWorktreeParseStatus::MalformedRecord, recordOffset,
					"record must name exactly one branch or detached state");
			}
		}

		auto path = NormalizeWindowsWorktreePath(*m_path);
		if (!path) {
			return Failure(EGitWorktreeParseStatus::InvalidPath, recordOffset,
				"worktree path is not an unambiguous absolute Windows path");
		}
		GitWorktreeRecord record(std::move(*path), std::move(m_head).value_or(std::string{}),
			std::move(m_branch), std::move(m_lockReason), std::move(m_pruneReason));
		const auto existing = identities.find(record.Identity());
		if (existing != identities.end()) {
			if (!record.SameMetadata(records[existing->second])) {
				return Failure(EGitWorktreeParseStatus::AmbiguousIdentity, recordOffset,
					"case-aliased worktree identity has conflicting metadata");
			}
		} else {
			identities.emplace(record.Identity(), records.size());
			records.push_back(std::move(record));
		}
		*this = PendingRecord{};
		return std::nullopt;
	}

private:
	std::optional<std::string> m_path;
	std::optional<std::string> m_head;
	std::optional<std::string> m_branch;
	bool m_detached{};
	bool m_bare{};
	std::optional<std::string> m_lockReason;
	std::optional<std::string> m_pruneReason;
	std::size_t m_fields{};
	std::size_t m_bytes{};
};

} // namespace

std::optional<std::pair<std::wstring, std::wstring>> NormalizeWindowsWorktreePath(
	std::string_view utf8Path)
{
	auto wide = StrictUtf8ToWide(utf8Path);
	if (!wide) return std::nullopt;
	return NormalizeWindowsWorktreePath(*wide);
}

std::optional<std::pair<std::wstring, std::wstring>> NormalizeWindowsWorktreePath(
	std::wstring_view path)
{
	if (path.empty() || path.find(L'\0') != std::wstring_view::npos) return std::nullopt;
	std::wstring wide(path);
	std::replace(wide.begin(), wide.end(), L'/', L'\\');
	if (wide.starts_with(L"\\\\?\\") || wide.starts_with(L"\\\\.\\")) return std::nullopt;
	if (!IsDriveAbsolute(wide) && !IsUncAbsolute(wide)) return std::nullopt;
	if (HasAmbiguousComponent(wide)) return std::nullopt;

	const DWORD required = ::GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
	if (required == 0 || required > 32767) return std::nullopt;
	std::wstring full(static_cast<std::size_t>(required), L'\0');
	const DWORD written = ::GetFullPathNameW(wide.c_str(), required, full.data(), nullptr);
	if (written == 0 || written >= required) return std::nullopt;
	full.resize(written);
	std::replace(full.begin(), full.end(), L'/', L'\\');
	if (!IsDriveAbsolute(full) && !IsUncAbsolute(full)) return std::nullopt;
	if (HasAmbiguousComponent(full)) return std::nullopt;
	if (IsDriveAbsolute(full)) full[0] = static_cast<wchar_t>(std::towupper(full[0]));
	while (full.size() > 3 && full.back() == L'\\') full.pop_back();

	auto normalized = NormalizeNfc(full);
	if (!normalized) return std::nullopt;
	auto identity = FoldInvariant(*normalized);
	if (!identity) return std::nullopt;
	return std::pair<std::wstring, std::wstring>{ std::move(*normalized), std::move(*identity) };
}

GitWorktreeParseResult ParseGitWorktreePorcelainZ(std::span<const std::uint8_t> input,
	const GitWorktreeParserLimits& limits)
{
	if (input.empty()) return Failure(EGitWorktreeParseStatus::EmptyInput, 0, "porcelain output is empty");
	if (input.size() > limits.maximumInputBytes) {
		return Failure(EGitWorktreeParseStatus::InputLimitExceeded, limits.maximumInputBytes,
			"porcelain output exceeds the input budget");
	}
	if (limits.maximumRecordBytes == 0 || limits.maximumFieldBytes == 0
		|| limits.maximumFieldsPerRecord == 0 || limits.maximumRecords == 0) {
		return Failure(EGitWorktreeParseStatus::MalformedRecord, 0, "parser limits are invalid");
	}

	std::vector<GitWorktreeRecord> records;
	records.reserve(std::min<std::size_t>(limits.maximumRecords, 32));
	std::unordered_map<std::wstring, std::size_t> identities;
	identities.reserve(std::min<std::size_t>(limits.maximumRecords, 32));
	PendingRecord pending;
	std::size_t offset = 0;
	std::size_t recordCount = 0;
	bool sawSeparator = false;

	while (offset < input.size()) {
		const auto* begin = reinterpret_cast<const char*>(input.data() + offset);
		const auto remaining = input.size() - offset;
		const auto* terminator = static_cast<const char*>(std::memchr(begin, '\0', remaining));
		if (terminator == nullptr) {
			return Failure(EGitWorktreeParseStatus::MalformedRecord, offset,
				"final porcelain field is truncated");
		}
		const std::size_t fieldBytes = static_cast<std::size_t>(terminator - begin);
		const std::size_t fieldOffset = offset;
		offset += fieldBytes + 1;
		if (fieldBytes == 0) {
			auto failure = pending.Finish(fieldOffset, limits, recordCount, records, identities);
			if (failure) return std::move(*failure);
			sawSeparator = true;
			continue;
		}
		sawSeparator = false;
		if (auto failure = pending.Append({ begin, fieldBytes }, fieldOffset, limits)) {
			return std::move(*failure);
		}
	}

	if (!pending.Empty() || !sawSeparator) {
		return Failure(EGitWorktreeParseStatus::MalformedRecord, input.size(),
			"porcelain record is missing its empty NUL terminator");
	}
	return GitWorktreeParseResult(std::move(records));
}

} // namespace workbench::worktree
