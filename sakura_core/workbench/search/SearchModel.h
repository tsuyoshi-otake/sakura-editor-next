/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

//! HWND-free model of VS Code's Search view state.
//!
//! The types here mirror `vs/workbench/contrib/search/common/searchModel.ts`:
//! a query, a `FileMatch` per file, and a `Match` per hit inside it. Nothing in
//! this header touches Win32 or the file system, so the projection from a
//! completed search onto rendered rows stays testable on its own.
namespace workbench::search {

//! Explicit encodings never fall back to a guessed code page. Auto covers
//! strict UTF-8 and BOM-marked UTF-16 for the Linux workspace provider.
enum class SearchEncoding : std::uint8_t { Auto, Utf8, Utf16LE, Utf16BE, Cp932 };

//! A single root-relative Grep scope. File masks apply to leaf names,
//! directory masks to each ancestor below the requested directory.
class SearchFileScope final {
public:
	SearchFileScope(std::wstring folder, std::vector<std::wstring> includeFiles,
		std::vector<std::wstring> excludeFiles, std::vector<std::wstring> excludeFolders, bool recursive)
		: m_folder(std::move(folder)), m_include(std::move(includeFiles)), m_exclude(std::move(excludeFiles)),
		  m_directories(std::move(excludeFolders)), m_recursive(recursive) {}

	[[nodiscard]] const auto& Folder() const noexcept { return m_folder; }
	[[nodiscard]] const auto& IncludeFiles() const noexcept { return m_include; }
	[[nodiscard]] const auto& ExcludeFiles() const noexcept { return m_exclude; }
	[[nodiscard]] const auto& ExcludeFolders() const noexcept { return m_directories; }
	[[nodiscard]] bool Recursive() const noexcept { return m_recursive; }
	[[nodiscard]] bool operator==(const SearchFileScope& other) const noexcept
	{
		return std::tie(m_folder, m_include, m_exclude, m_directories, m_recursive)
			== std::tie(other.m_folder, other.m_include, other.m_exclude, other.m_directories, other.m_recursive);
	}
private:
	std::wstring m_folder;
	std::vector<std::wstring> m_include;
	std::vector<std::wstring> m_exclude;
	std::vector<std::wstring> m_directories;
	bool m_recursive;
};

//! Upstream's `ITextQuery.contentPattern` plus the widget's replace text.
class SearchQuery final {
public:
	[[nodiscard]] const auto& Text() const noexcept { return m_text; }
	[[nodiscard]] auto TakeText() && noexcept { return std::move(m_text); }
	[[nodiscard]] const auto& ReplaceText() const noexcept { return m_replaceText; }
	[[nodiscard]] bool MatchCase() const noexcept { return m_matchCase; }
	[[nodiscard]] bool WholeWord() const noexcept { return m_wholeWord; }
	[[nodiscard]] bool UseRegex() const noexcept { return m_useRegex; }
	[[nodiscard]] bool PreserveCase() const noexcept { return m_preserveCase; }

	void SetText(std::wstring text) noexcept { m_text = std::move(text); }
	void SetReplaceText(std::wstring text) noexcept { m_replaceText = std::move(text); }
	void SetMatchCase(bool value) noexcept { m_matchCase = value; }
	void SetWholeWord(bool value) noexcept { m_wholeWord = value; }
	void SetUseRegex(bool value) noexcept { m_useRegex = value; }
	void SetPreserveCase(bool value) noexcept { m_preserveCase = value; }

	[[nodiscard]] SearchEncoding Encoding() const noexcept { return m_encoding; }
	[[nodiscard]] const auto& FileScope() const noexcept { return m_scope; }
	void SetEncoding(SearchEncoding encoding) noexcept { m_encoding = encoding; }
	void SetFileScope(std::wstring folder, std::vector<std::wstring> includeFiles,
		std::vector<std::wstring> excludeFiles, std::vector<std::wstring> excludeFolders, bool recursive)
	{
		m_scope.emplace(std::move(folder), std::move(includeFiles), std::move(excludeFiles),
			std::move(excludeFolders), recursive);
	}
	[[nodiscard]] bool RequiresNativeSearch() const noexcept
	{
		return m_useRegex || m_encoding != SearchEncoding::Auto || m_scope ||
			m_text.find_first_of(L"\r\n") != std::wstring::npos;
	}

	//! Results depend on the pattern. Editing a replacement does not rescan files.
	[[nodiscard]] bool SamePattern(const SearchQuery& other) const noexcept
	{
		return m_matchCase == other.m_matchCase && m_wholeWord == other.m_wholeWord
			&& m_useRegex == other.m_useRegex && m_text == other.m_text
			&& m_encoding == other.m_encoding && m_scope == other.m_scope;
	}
	[[nodiscard]] SearchQuery PatternOnly() const
	{
		SearchQuery pattern;
		pattern.m_text = m_text;
		pattern.m_matchCase = m_matchCase;
		pattern.m_wholeWord = m_wholeWord;
		pattern.m_useRegex = m_useRegex;
		pattern.m_encoding = m_encoding;
		pattern.m_scope = m_scope;
		return pattern;
	}
	[[nodiscard]] bool operator==(const SearchQuery& other) const noexcept
	{
		return SamePattern(other) && m_preserveCase == other.m_preserveCase && m_replaceText == other.m_replaceText;
	}

private:
	std::wstring m_text;
	std::wstring m_replaceText;
	SearchEncoding m_encoding = SearchEncoding::Auto;
	std::optional<SearchFileScope> m_scope;
	bool m_matchCase = false;
	bool m_wholeWord = false;
	bool m_useRegex = false;
	//! The replacement adopts the casing of the text it replaces.
	bool m_preserveCase = false;
};

//! One source hit and its bounded preview travel together. Source coordinates
//! are one-based UTF-16 positions. The preview offset is zero-based and may
//! refer to a shorter slice of text than the source match.
class SearchMatch final {
public:
	SearchMatch() = default;
	SearchMatch(std::int64_t line, int column, int length, std::wstring preview,
		int previewOffset, int previewLength) noexcept
		: m_line(line), m_column(column), m_length(length), m_preview(std::move(preview)),
		  m_previewOffset(previewOffset), m_previewLength(previewLength) {}

	[[nodiscard]] std::int64_t Line() const noexcept { return m_line; }
	[[nodiscard]] int Column() const noexcept { return m_column; }
	[[nodiscard]] int Length() const noexcept { return m_length; }
	[[nodiscard]] const auto& Preview() const noexcept { return m_preview; }
	[[nodiscard]] int PreviewOffset() const noexcept { return m_previewOffset; }
	[[nodiscard]] int PreviewLength() const noexcept { return m_previewLength; }
	[[nodiscard]] bool operator==(const SearchMatch& other) const noexcept
	{
		return m_line == other.m_line && m_column == other.m_column && m_length == other.m_length
			&& m_previewOffset == other.m_previewOffset && m_previewLength == other.m_previewLength
			&& m_preview == other.m_preview;
	}

private:
	std::int64_t m_line = 0;
	int m_column = 0;
	int m_length = 0;
	std::wstring m_preview;
	int m_previewOffset = 0;
	int m_previewLength = 0;
};

//! One file plus its ordered hits. Only SearchResults can edit the collection
//! in place, keeping the total count consistent with the visible files.
class SearchFileResult final {
public:
	SearchFileResult(std::wstring path, std::wstring folder, std::wstring name, std::vector<SearchMatch> matches) noexcept
		: m_fullPath(std::move(path)), m_folderLabel(std::move(folder)),
		  m_fileName(std::move(name)), m_matches(std::move(matches)) {}

	[[nodiscard]] const auto& FullPath() const noexcept { return m_fullPath; }
	[[nodiscard]] const auto& FolderLabel() const noexcept { return m_folderLabel; }
	[[nodiscard]] const auto& FileName() const noexcept { return m_fileName; }
	[[nodiscard]] const auto& Matches() const noexcept { return m_matches; }
	[[nodiscard]] bool operator==(const SearchFileResult& other) const noexcept
	{
		return m_fullPath == other.m_fullPath && m_folderLabel == other.m_folderLabel
			&& m_fileName == other.m_fileName && m_matches == other.m_matches;
	}

private:
	friend class SearchResults;
	std::wstring m_fullPath;
	std::wstring m_folderLabel;
	std::wstring m_fileName;
	std::vector<SearchMatch> m_matches;
};

//! Why a completed search stopped.
enum class ESearchCompletion : std::uint8_t {
	//! Ran to the end of the tree.
	Complete,
	//! Superseded by a newer query, or the view closed.
	Cancelled,
	//! `search.maxResults` was reached; the results shown are a prefix.
	LimitHit,
	//! The pattern could not be compiled. `failureText` says why.
	InvalidPattern,
	//! Regular-expression support is unavailable in this build/installation.
	RegexUnavailable,
	//! There is no folder to search.
	NoWorkspace,
};

//! One completed search.
class SearchResults final {
public:
	[[nodiscard]] const auto& Files() const noexcept { return m_files; }
	[[nodiscard]] std::size_t MatchCount() const noexcept { return m_matchCount; }
	[[nodiscard]] ESearchCompletion Completion() const noexcept { return m_completion; }
	[[nodiscard]] const auto& FailureText() const noexcept { return m_failureText; }

	void Finish(ESearchCompletion completion, std::wstring failureText = {}) noexcept
	{
		m_completion = completion;
		m_failureText = std::move(failureText);
	}

	void AddFile(SearchFileResult file)
	{
		m_files.emplace_back(std::move(file));
		m_matchCount += m_files.back().Matches().size();
	}

	void AppendMatch(std::size_t fileIndex, SearchMatch hit)
	{
		m_files.at(fileIndex).m_matches.emplace_back(std::move(hit));
		++m_matchCount;
	}

	//! Dismissing the final hit also removes its file. Invalid row indices
	//! cannot mutate a newer projection or decrement the count twice.
	[[nodiscard]] bool Dismiss(std::size_t fileIndex, std::optional<std::size_t> matchIndex)
	{
		if (fileIndex >= m_files.size()) return false;
		auto& hits = m_files[fileIndex].m_matches;
		if (matchIndex) {
			if (*matchIndex >= hits.size()) return false;
			hits.erase(hits.begin() + static_cast<std::ptrdiff_t>(*matchIndex));
			--m_matchCount;
			if (!hits.empty()) return true;
		}
		m_matchCount -= hits.size();
		m_files.erase(m_files.begin() + static_cast<std::ptrdiff_t>(fileIndex));
		return true;
	}

	[[nodiscard]] bool operator==(const SearchResults& other) const noexcept
	{
		return m_matchCount == other.m_matchCount && m_completion == other.m_completion
			&& m_failureText == other.m_failureText && m_files == other.m_files;
	}

private:
	std::vector<SearchFileResult> m_files;
	std::size_t m_matchCount = 0;
	ESearchCompletion m_completion = ESearchCompletion::Complete;
	std::wstring m_failureText;
};

//! `search.maxResults`' registered default.
inline constexpr std::size_t kSearchMaxResults = 20000;
//! How much of one line the preview keeps. Upstream truncates the rendered
//! label rather than the model; this bound keeps the row model itself small.
inline constexpr int kSearchPreviewMaxLength = 250;

} // namespace workbench::search
