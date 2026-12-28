/*! @file
 * @brief Typed, bounded parser for `git worktree list --porcelain -z`.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::worktree {

//! One complete porcelain record. A bare worktree has no HEAD, a detached
//! worktree has a HEAD but no branch. A present, empty reason is a flag with
//! no explanation and must not compare equal to an absent flag.
class GitWorktreeRecord final {
public:
	GitWorktreeRecord(std::pair<std::wstring, std::wstring> location, std::string head,
		std::optional<std::string> branch, std::optional<std::string> lockReason = std::nullopt,
		std::optional<std::string> pruneReason = std::nullopt)
		: m_location(std::move(location)), m_head(std::move(head)), m_branch(std::move(branch)),
		m_lock(std::move(lockReason)), m_prune(std::move(pruneReason)) {}

	//! Lexically normalized absolute Windows path used for display and opening.
	[[nodiscard]] const std::wstring& Path() const noexcept { return m_location.first; }
	//! NFC, invariant-case-folded path used only for Windows identity comparison.
	[[nodiscard]] const std::wstring& Identity() const noexcept { return m_location.second; }
	[[nodiscard]] const std::string& Head() const noexcept { return m_head; }
	[[nodiscard]] const std::optional<std::string>& Branch() const noexcept { return m_branch; }
	[[nodiscard]] bool Bare() const noexcept { return m_head.empty(); }
	[[nodiscard]] bool Detached() const noexcept { return !Bare() && !m_branch; }
	[[nodiscard]] bool Locked() const noexcept { return m_lock.has_value(); }
	[[nodiscard]] bool Prunable() const noexcept { return m_prune.has_value(); }
	[[nodiscard]] const std::optional<std::string>& LockReason() const noexcept { return m_lock; }
	[[nodiscard]] const std::optional<std::string>& PruneReason() const noexcept { return m_prune; }
	[[nodiscard]] bool SameMetadata(const GitWorktreeRecord& other) const noexcept
	{
		return m_head == other.m_head && m_branch == other.m_branch
			&& m_lock == other.m_lock && m_prune == other.m_prune;
	}

private:
	std::pair<std::wstring, std::wstring> m_location;
	std::string m_head;
	std::optional<std::string> m_branch;
	std::optional<std::string> m_lock;
	std::optional<std::string> m_prune;
};

enum class EGitWorktreeParseStatus : std::uint8_t {
	Succeeded,
	EmptyInput,
	InputLimitExceeded,
	FieldLimitExceeded,
	FieldCountLimitExceeded,
	RecordLimitExceeded,
	MalformedRecord,
	UnknownField,
	DuplicateField,
	InvalidUtf8,
	InvalidPath,
	InvalidHead,
	AmbiguousIdentity,
};

struct GitWorktreeParserLimits final {
	const std::size_t maximumInputBytes{ 4u * 1024u * 1024u };
	const std::size_t maximumRecordBytes{ 128u * 1024u };
	const std::size_t maximumFieldBytes{ 32u * 1024u };
	const std::size_t maximumFieldsPerRecord{ 16 };
	const std::size_t maximumRecords{ 1024 };
};

class GitWorktreeParseResult final {
public:
	explicit GitWorktreeParseResult(std::vector<GitWorktreeRecord> records) noexcept
		: m_status(EGitWorktreeParseStatus::Succeeded), m_records(std::move(records)) {}
	GitWorktreeParseResult(EGitWorktreeParseStatus failure, std::size_t offset, std::string diagnostic) noexcept
		: m_status(failure), m_byteOffset(offset), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] bool Succeeded() const noexcept { return m_status == EGitWorktreeParseStatus::Succeeded; }
	[[nodiscard]] EGitWorktreeParseStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] std::size_t ByteOffset() const noexcept { return m_byteOffset; }
	[[nodiscard]] const std::vector<GitWorktreeRecord>& Records() const noexcept { return m_records; }
	[[nodiscard]] std::vector<GitWorktreeRecord> TakeRecords() && noexcept { return std::move(m_records); }
	[[nodiscard]] std::string TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

private:
	EGitWorktreeParseStatus m_status;
	std::vector<GitWorktreeRecord> m_records;
	std::size_t m_byteOffset{};
	std::string m_diagnostic;
};

//! Normalize an absolute drive or UNC path without consulting the filesystem.
//! Device namespaces and Windows-ambiguous trailing-dot/space components fail closed.
[[nodiscard]] std::optional<std::pair<std::wstring, std::wstring>> NormalizeWindowsWorktreePath(
	std::string_view utf8Path);
[[nodiscard]] std::optional<std::pair<std::wstring, std::wstring>> NormalizeWindowsWorktreePath(
	std::wstring_view path);

[[nodiscard]] GitWorktreeParseResult ParseGitWorktreePorcelainZ(
	std::span<const std::uint8_t> input,
	const GitWorktreeParserLimits& limits = {});

} // namespace workbench::worktree
