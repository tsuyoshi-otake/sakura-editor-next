/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/search/SearchModel.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

//! The file-system half of the Search view: it walks one workspace folder and
//! produces the model in SearchModel.h. It owns no window and no thread, so the
//! view can run it on whatever worker it likes.
namespace workbench::search {

//! Polled between files and between lines. Returning true abandons the search.
using SearchCancelPredicate = std::function<bool()>;

/*!
	@brief Runs one text search over `root`.

	Directory traversal skips the entries VS Code's own registered defaults for
	`files.exclude` and `search.exclude` skip, so a search in a repository does
	not walk `.git` or `node_modules`. Those globs are not user-editable yet;
	the `files to include` / `files to exclude` boxes are a separate surface.
*/
[[nodiscard]] SearchResults RunWorkspaceSearch(std::wstring_view root, const SearchQuery& query,
	const SearchCancelPredicate& cancelled);

//! Compiled on the search worker. Unlike disk traversal, the caller owns the
//! complete decoded document and its identity. Matches keep source lengths
//! across CR/LF boundaries even when the preview is clipped to one line.
class WorkspaceTextSearch final {
public:
	explicit WorkspaceTextSearch(const SearchQuery& query, bool replacing = false);
	~WorkspaceTextSearch();
	WorkspaceTextSearch(const WorkspaceTextSearch&) = delete;
	WorkspaceTextSearch& operator=(const WorkspaceTextSearch&) = delete;
	[[nodiscard]] ESearchCompletion Status() const noexcept;
	[[nodiscard]] const std::wstring& FailureText() const noexcept;

	[[nodiscard]] ESearchCompletion Collect(const std::wstring& text, std::size_t remaining,
		const SearchCancelPredicate& cancelled, std::vector<SearchMatch>& matches);
	enum class Edit { Ready, Cancelled, InvalidPattern, Conflict, TooLarge };
	//! Re-run the complete pattern before writing. Every requested match must
	//! be an ordered member of the replay, including zero-width assertions.
	[[nodiscard]] Edit Rebuild(const std::wstring& text, const std::vector<SearchMatch>& captured,
		std::optional<std::size_t> selected, std::size_t maximumMatches, std::size_t maximumUnits,
		const SearchCancelPredicate& cancelled, std::wstring& edited, std::size_t& changed);

private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

//! What one replace pass actually did.
class ReplaceOutcome final {
public:
	[[nodiscard]] std::size_t ReplacedMatches() const noexcept { return m_replacedMatches; }
	//! Only files actually published, in order. Skipped and cancelled files are absent.
	[[nodiscard]] const std::vector<std::wstring>& ChangedFiles() const noexcept { return m_changedFiles; }
	//! Files whose contents no longer matched the recorded positions, or that
	//! could not be rewritten. Upstream reports the same case as a failed edit
	//! rather than replacing at a guessed position.
	[[nodiscard]] const std::vector<std::wstring>& FailedFiles() const noexcept { return m_failedFiles; }

private:
	friend ReplaceOutcome ReplaceMatches(const std::vector<SearchFileResult>&,
		const SearchQuery&, const SearchCancelPredicate&);
	std::size_t m_replacedMatches = 0;
	std::vector<std::wstring> m_changedFiles;
	std::vector<std::wstring> m_failedFiles;
};

/*!
	@brief Rewrites every listed match with the query's replacement text.

	The caller passes the exact `SearchFileResult`s to act on, so "Replace All",
	"replace this file", and "replace this one match" are the same operation over
	different slices of the model. A file is rewritten only when every recorded
	match still matches at its recorded position; otherwise the file is left
	untouched and named in `FailedFiles()`.
*/
[[nodiscard]] ReplaceOutcome ReplaceMatches(const std::vector<SearchFileResult>& files,
	const SearchQuery& query, const SearchCancelPredicate& cancelled);

//! Applies the query's `preserveCase` rule to one replacement.
//! Exposed for tests; `matched` is the text about to be overwritten.
[[nodiscard]] std::wstring ApplyPreserveCase(std::wstring_view replacement, std::wstring_view matched);

} // namespace workbench::search
