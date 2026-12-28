/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/search/WorkspaceSearchEngine.h"

#include "agent/CSearchAgent.h"
#include "charset/CCodeBase.h"
#include "charset/CCodeFactory.h"
#include "env/CDocTypeManager.h"
#include "extmodule/CBregexp.h"
#include "cxx/ResourceHolder.hpp"
#include "io/CFileLoad.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "types/CType.h"
#include "util/file.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace workbench::search {
namespace {

using platform::foundation::CallbackBoundary;

//! VS Code's registered `files.exclude` and `search.exclude` defaults, as plain
//! directory names because both default sets are `**/<name>` folder globs. A
//! user-editable glob surface is a separate feature; these are the defaults a
//! real VS Code applies before the user touches anything.
constexpr std::wstring_view kExcludedFolderNames[] = {
	L".git", L".svn", L".hg", L"CVS", L".DS_Store",
	L"node_modules", L"bower_components",
};

//! How deep the walk goes. A workspace tree deeper than this is pathological,
//! and an unbounded recursion here would be a stack hazard on a junction loop.
constexpr int kMaximumDepth = 64;

//! Files at or above this size are skipped, matching the intent of upstream's
//! `maxFileSize` guard on the text search provider.
constexpr ULONGLONG kMaximumFileBytes = 16ull * 1024ull * 1024ull;

[[nodiscard]] bool IsExcludedFolder(std::wstring_view name) noexcept
{
	return std::ranges::any_of(kExcludedFolderNames,
		[name](std::wstring_view excluded) {
			return name.size() == excluded.size() && ::_wcsnicmp(name.data(), excluded.data(), name.size()) == 0;
		});
}

//! A request stays cancelled once superseded, including when its owner can
//! no longer answer. Never enter another file or publish a pending edit then.
class SearchCancellation final {
public:
	explicit SearchCancellation(const SearchCancelPredicate& check) : m_check(check) {}

	[[nodiscard]] bool Requested() noexcept
	{
		if (!m_cancelled && m_check) {
			m_cancelled = CallbackBoundary::Invoke(m_check, []() noexcept { return true; });
		}
		return m_cancelled;
	}

	[[nodiscard]] bool WasCancelled() const noexcept { return m_cancelled; }

private:
	const SearchCancelPredicate& m_check;
	bool m_cancelled = false;
};

//! A line the text search must not report. A NUL means the file is binary in
//! the same sense upstream's binary detection means it.
[[nodiscard]] bool LooksBinary(const wchar_t* line, int length) noexcept
{
	for (int index = 0; index < length; ++index) {
		if (line[index] == L'\0') return true;
	}
	return false;
}

//! Trims the leading whitespace once, exactly as upstream's preview does, and
//! bounds the stored text so one very long line cannot dominate the model.
[[nodiscard]] SearchMatch BuildMatch(std::int64_t lineNumber,
	const wchar_t* line, int lineLength, int matchOffset, int matchLength)
{
	int start = 0;
	while (start < lineLength && (line[start] == L' ' || line[start] == L'\t')) ++start;
	// Never trim past the match itself: a match inside the indentation must stay visible.
	start = std::min(start, matchOffset);
	// Keep the hit in the bounded window; a long hit starts at the window's
	// beginning and retains its original source length in SearchMatch::Length().
	const int visibleHit = std::min(matchLength, kSearchPreviewMaxLength);
	if (matchOffset - start > kSearchPreviewMaxLength - visibleHit) {
		const int context = std::min(40, kSearchPreviewMaxLength - visibleHit);
		start = std::max(start, matchOffset - context);
	}
	const auto high = [](wchar_t c) { return c >= 0xd800 && c <= 0xdbff; };
	const auto low = [](wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; };
	if (start > 0 && start < lineLength && low(line[start]) && high(line[start - 1])) --start;
	int end = start + std::min(lineLength - start, kSearchPreviewMaxLength);
	if (end > start && end < lineLength && high(line[end - 1]) && low(line[end])) --end;
	const auto size = std::max(0, end - start);
	const int offset = std::min(matchOffset - start, size);
	return { lineNumber, matchOffset + 1, matchLength,
		std::wstring(line + start, static_cast<std::size_t>(size)), offset, std::min(matchLength, size - offset) };
}

//! One match inside a line, in line-local coordinates.
struct LineHit final {
	const int offset;
	const int length;
};

//! The word list and literal matcher borrow the key's storage. Compile the key
//! and flags together, and keep them at the same address for one request.
class CompiledPattern final {
public:
	explicit CompiledPattern(const SearchQuery& query);
	[[nodiscard]] ESearchCompletion Status() const noexcept { return m_status; }
	[[nodiscard]] const std::wstring& FailureText() const noexcept { return m_failureText; }
	void CollectLineHits(const wchar_t* line, int lineLength, std::vector<LineHit>& hits,
		std::size_t maximum, SearchCancellation* cancellation);

private:
	const std::wstring m_key;
	const SSearchOption m_option;
	CSearchStringPattern m_pattern;
	std::unique_ptr<CBregexp> m_regexp;
	std::vector<std::pair<const wchar_t*, CLogicInt>> m_words;
	ESearchCompletion m_status = ESearchCompletion::Complete;
	std::wstring m_failureText;
};

static_assert(!std::is_move_constructible_v<CompiledPattern>);

CompiledPattern::CompiledPattern(const SearchQuery& query)
	: m_key(query.Text())
	, m_option(query.UseRegex(), query.MatchCase(), query.WholeWord())
{
	if (m_option.UsesRegex()) {
		m_regexp = std::make_unique<CBregexp>();
		// `bShowMessage` is false on purpose: this runs on a worker thread, where a
		// modal message box would block the search behind a dialog nobody asked for.
		if (!InitRegexp(nullptr, *m_regexp, false)) {
			m_status = ESearchCompletion::RegexUnavailable;
			return;
		}
		const int flags = m_option.MatchCase() ? CBregexp::optCaseSensitive : CBregexp::optNothing;
		if (!m_regexp->Compile(m_key.c_str(), flags)) {
			m_status = ESearchCompletion::InvalidPattern;
			m_failureText = m_regexp->GetLastMessage();
			return;
		}
		return;
	}
	if (m_option.WholeWords()) {
		CSearchAgent::CreateWordList(m_words, m_key.c_str(),
			static_cast<int>(m_key.size()));
		return;
	}
	if (!m_pattern.SetPattern(nullptr, m_key.c_str(), m_key.size(),
			m_option, nullptr)) {
		m_status = ESearchCompletion::InvalidPattern;
	}
}

//! Every hit on one line, left to right and non-overlapping, exactly as
//! upstream's `TextSearchProvider` reports them.
void CompiledPattern::CollectLineHits(const wchar_t* line, int lineLength, std::vector<LineHit>& hits,
	std::size_t maximum, SearchCancellation* cancellation)
{
	hits.clear();
	if (lineLength <= 0 && !(cancellation && m_option.UsesRegex())) return;
	const auto room = [&] { return hits.size() < maximum && (!cancellation || !cancellation->Requested()); };
	if (m_option.UsesRegex()) {
		int index = 0;
		while (index <= lineLength && room() && m_regexp->Match(line, lineLength, index)) {
			const int start = static_cast<int>(m_regexp->GetIndex());
			int length = static_cast<int>(m_regexp->GetMatchLen());
			if (start < index || start > lineLength || length < 0 || length > lineLength - start) {
				m_status = ESearchCompletion::InvalidPattern;
				return;
			}
			hits.push_back(LineHit{ start, length });
			if (length <= 0) {
				if (start == lineLength) break;
				length = CNativeW::GetSizeOfChar(line, lineLength, start);
				if (length <= 0) length = 1;
			}
			index = start + length;
		}
		return;
	}
	if (m_option.WholeWords()) {
		int index = 0;
		int matchLength = 0;
		const wchar_t* found = nullptr;
		while (room() && (found = CSearchAgent::SearchStringWord(line, lineLength, index, m_words,
				m_option.MatchCase(), &matchLength)) != nullptr) {
			const int start = static_cast<int>(found - line);
			hits.push_back(LineHit{ start, matchLength });
			index = start + std::max(1, matchLength);
		}
		return;
	}
	const int keyLength = static_cast<int>(m_key.size());
	if (keyLength <= 0) return;
	int index = 0;
	while (index <= lineLength - keyLength && room()) {
		const wchar_t* found = CSearchAgent::SearchString(line + index, lineLength - index, 0,
			m_pattern);
		if (found == nullptr) break;
		const int start = index + static_cast<int>(found - (line + index));
		hits.push_back(LineHit{ start, keyLength });
		index = start + keyLength;
	}
}

//! One request uses one MIME policy. Type-specific encoding is selected for
//! each path and copied by the reader before any client callback can run.
class WorkspaceFileReader final {
public:
	WorkspaceFileReader() noexcept
	{
		const auto data = legacy::shareddata::TryOpenSharedDataCapabilities();
		if (data) m_autoMimeDecode = data->Settings().AutoMimeDecode();
	}

	template<class Consume>
	[[nodiscard]] bool Read(const std::wstring& path, CFileLoad::OpenMode mode, Consume consume) const noexcept
	{
		if (!m_autoMimeDecode.has_value()) return false;
		return CallbackBoundary::Invoke([&] {
			CDocTypeManager types;
			const STypeConfigMini* type = nullptr;
			if (!types.GetTypeConfigMini(types.GetDocumentTypeOfPath(path.c_str()), &type) || !type) return false;
			CFileLoad loader(type->Encoding());
			bool bom = false;
			const auto code = loader.FileOpen(path.c_str(), true, CODE_AUTODETECT, *m_autoMimeDecode, &bom, mode);
			return consume(loader, code, bom);
		}, []() noexcept { return false; });
	}

private:
	std::optional<bool> m_autoMimeDecode;
};

//! An unreadable file contributes no results. An interrupted read keeps any
//! already collected matches, whereas a binary file contributes none.
bool SearchOneFile(const WorkspaceFileReader& reader, const std::wstring& fullPath,
	CompiledPattern& compiled, SearchCancellation& cancellation,
	std::size_t remainingBudget, std::vector<SearchMatch>& matches, bool& limitHit)
{
	const bool read = reader.Read(fullPath, CFileLoad::OpenMode::Shared, [&](CFileLoad& loader, ECodeType, bool) {
		CNativeW lineBuffer;
		CEol eol;
		std::int64_t lineNumber = 0;
		std::vector<LineHit> hits;
		while (loader.ReadLine(&lineBuffer, &eol) != RESULT_FAILURE) {
			++lineNumber;
			if (cancellation.Requested()) break;
			const wchar_t* const line = lineBuffer.GetStringPtr();
			// ReadLine includes EOL. The match and preview must exclude it.
			const int lineLength = std::max<int>(0, lineBuffer.GetStringLength() - eol.GetLen());
			if (LooksBinary(line, lineLength)) {
				matches.clear();
				break;
			}
			// One extra hit is sufficient to prove the result set is partial.
			compiled.CollectLineHits(line, lineLength, hits, remainingBudget - matches.size() + 1, nullptr);
			for (const auto& hit : hits) {
				if (matches.size() >= remainingBudget) {
					limitHit = true;
					return true;
				}
				matches.emplace_back(BuildMatch(lineNumber, line, lineLength, hit.offset, hit.length));
			}
		}
		return true;
	});
	return read || !matches.empty();
}

//! Splits `fullPath` into the parts one result row renders.
[[nodiscard]] SearchFileResult MakeFileResult(const std::wstring& root, std::wstring fullPath,
	std::vector<SearchMatch> matches)
{
	const std::size_t separator = fullPath.find_last_of(L"\\/");
	auto fileName = separator == std::wstring::npos ? fullPath : fullPath.substr(separator + 1);
	std::wstring folder = separator == std::wstring::npos ? std::wstring{} : fullPath.substr(0, separator);
	if (!root.empty() && folder.size() >= root.size()
		&& ::_wcsnicmp(folder.c_str(), root.c_str(), root.size()) == 0) {
		folder = folder.substr(root.size());
		while (!folder.empty() && (folder.front() == L'\\' || folder.front() == L'/')) {
			folder.erase(folder.begin());
		}
	}
	return { std::move(fullPath), std::move(folder), std::move(fileName), std::move(matches) };
}

void SearchFolder(const WorkspaceFileReader& reader, const std::wstring& root,
	const std::wstring& folder, CompiledPattern& compiled, SearchCancellation& cancellation, int depth,
	SearchResults& results)
{
	if (depth > kMaximumDepth || cancellation.Requested()) return;
	if (results.Completion() == ESearchCompletion::LimitHit) return;
	std::wstring spec = folder;
	if (!spec.empty() && spec.back() != L'\\' && spec.back() != L'/') spec += L'\\';
	const std::wstring prefix = spec;
	spec += L'*';
	WIN32_FIND_DATAW found{};
	const HANDLE handle = ::FindFirstFileExW(spec.c_str(), FindExInfoBasic, &found,
		FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (handle == INVALID_HANDLE_VALUE) return;
	cxx::ResourceHolder<&::FindClose> enumeration{ handle };
	std::vector<std::wstring> subFolders;
	do {
		if (cancellation.Requested()) break;
		const std::wstring_view name = found.cFileName;
		if (name == L"." || name == L"..") continue;
		if ((found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
		if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			if (IsExcludedFolder(name)) continue;
			subFolders.push_back(prefix + std::wstring(name));
			continue;
		}
		if (IsExcludedFolder(name)) continue;
		const ULONGLONG size = (static_cast<ULONGLONG>(found.nFileSizeHigh) << 32)
			| static_cast<ULONGLONG>(found.nFileSizeLow);
		if (size == 0 || size >= kMaximumFileBytes) continue;
		std::wstring fullPath = prefix + std::wstring(name);
		std::vector<SearchMatch> matches;
		bool limitHit = false;
		const std::size_t budget = kSearchMaxResults - std::min(kSearchMaxResults, results.MatchCount());
		if (budget == 0) {
			results.Finish(ESearchCompletion::LimitHit);
			break;
		}
		if (!SearchOneFile(reader, fullPath, compiled, cancellation, budget, matches, limitHit)) continue;
		if (!matches.empty()) {
			results.AddFile(MakeFileResult(root, std::move(fullPath), std::move(matches)));
		}
		if (limitHit) {
			results.Finish(ESearchCompletion::LimitHit);
			break;
		}
	} while (::FindNextFileW(enumeration.get(), &found) != FALSE);
	enumeration.reset(nullptr);
	for (const auto& subFolder : subFolders) {
		if (cancellation.Requested() || results.Completion() == ESearchCompletion::LimitHit) break;
		SearchFolder(reader, root, subFolder, compiled, cancellation, depth + 1, results);
	}
}

//! BSubstEx returns the substituted text followed by the original suffix.
//! Expose just the expanded capture text to both the file and memory paths.
[[nodiscard]] std::optional<std::wstring_view> Expand(CBregexp& replacer, const wchar_t* source,
	int length, int offset, int matched)
{
	if (replacer.Replace(source, length, offset) <= 0) return std::nullopt;
	const auto output = static_cast<int>(replacer.GetStringLen());
	const auto suffix = length - offset - matched;
	if (output < suffix) return std::nullopt;
	if (output == suffix) return std::wstring_view{};
	const auto* begin = replacer.GetString();
	if (!begin) return std::nullopt;
	return std::wstring_view(begin, static_cast<std::size_t>(output - suffix));
}

//! Verify the entire recorded slice before committing anything. Both lists
//! are in source order, so collect hits once per affected line and walk them
//! together even when only a subset of the original hits was selected.
[[nodiscard]] bool RebuildFile(CFileLoad& loader, const SearchFileResult& file,
	const SearchQuery& query, CompiledPattern& compiled, CBregexp* replacer,
	SearchCancellation& cancellation, std::vector<LineHit>& hits, CNativeW& rebuilt)
{
	CNativeW lineBuffer;
	CEol eol;
	std::int64_t lineNumber = 0;
	std::size_t matchIndex = 0;
	for (;;) {
		const auto status = loader.ReadLine(&lineBuffer, &eol);
		// StableSnapshot throws on malformed input, leaving RESULT_FAILURE for EOF.
		if (status == RESULT_FAILURE) break;
		if (status != RESULT_COMPLETE || cancellation.Requested()) return false;
		++lineNumber;
		const wchar_t* const line = lineBuffer.GetStringPtr();
		const int lineLength = lineBuffer.GetStringLength();
		const int textLength = lineLength - eol.GetLen();
		if (matchIndex < file.Matches().size() && file.Matches()[matchIndex].Line() == lineNumber) {
			// At most one non-overlapping match starts at each offset, including EOF.
			compiled.CollectLineHits(line, textLength, hits, static_cast<std::size_t>(textLength) + 1, nullptr);
		}
		int emitted = 0;
		std::size_t hitIndex = 0;
		while (matchIndex < file.Matches().size() && file.Matches()[matchIndex].Line() == lineNumber) {
			const auto& match = file.Matches()[matchIndex];
			if (match.Column() <= 0 || match.Length() < 0) return false;
			const int offset = match.Column() - 1;
			if (offset < emitted || offset > textLength || match.Length() > textLength - offset) return false;
			while (hitIndex < hits.size() && hits[hitIndex].offset < offset) ++hitIndex;
			if (hitIndex == hits.size() || hits[hitIndex].offset != offset
				|| hits[hitIndex].length != match.Length()) return false;

			rebuilt.AppendString(line + emitted, offset - emitted);
			if (replacer) {
				const auto replacement = Expand(*replacer, line, textLength, offset, match.Length());
				if (!replacement) return false;
				if (!replacement->empty()) rebuilt.AppendString(replacement->data(), static_cast<int>(replacement->size()));
			}
			else if (query.PreserveCase()) {
				const std::wstring_view matched(line + offset, static_cast<std::size_t>(match.Length()));
				const auto replacement = ApplyPreserveCase(query.ReplaceText(), matched);
				rebuilt.AppendString(replacement.c_str(), static_cast<int>(replacement.size()));
			}
			else {
				rebuilt.AppendString(query.ReplaceText().c_str(), static_cast<int>(query.ReplaceText().size()));
			}
			emitted = offset + match.Length();
			++matchIndex;
		}
		rebuilt.AppendString(line + emitted, lineLength - emitted);
	}
	return matchIndex == file.Matches().size();
}

//! Acquire the sibling file exclusively. Only that successful acquisition
//! owns cleanup; a pre-existing .skrnew belongs to somebody else.
[[nodiscard]] bool PublishReplacement(const std::wstring& path, const CNativeW& rebuilt,
	ECodeType code, bool bom, SearchCancellation& cancellation) noexcept
{
	return CallbackBoundary::Invoke([&] {
		auto converter = CCodeFactory::CreateCodeBase(code, 0);
		if (!converter) return false;
		CMemory prefix;
		if (bom) {
			converter->GetBom(&prefix);
			if (prefix.GetRawLength() <= 0) return false;
		}
		CMemory encoded;
		if (rebuilt.GetStringLength() != 0 && (converter->UnicodeToCode(rebuilt, &encoded) != RESULT_COMPLETE
			|| encoded.GetRawLength() <= 0)) return false;

		const auto temporary = path + L".skrnew";
		const auto created = ::CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		if (created == INVALID_HANDLE_VALUE) return false;
		cxx::ResourceHolder<&::DeleteFileW> cleanup{ temporary.c_str() };
		cxx::ResourceHolder<&::CloseHandle> output{ created };
		const auto write = [&](const CMemory& bytes) {
			const auto size = static_cast<DWORD>(bytes.GetRawLength());
			DWORD written = 0;
			return size == 0 || (::WriteFile(output.get(), bytes.GetRawPtr(), size, &written, nullptr) && written == size);
		};
		if (!write(prefix) || !write(encoded) || cancellation.Requested()) return false;
		output.reset(nullptr);
		if (!::MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
		(void)cleanup.release();
		return true;
	}, []() noexcept { return false; });
}

std::wstring MapCase(std::wstring_view text, DWORD mode)
{
	if (text.empty()) return {};
	const int length = static_cast<int>(text.size());
	const int size = ::LCMapStringEx(LOCALE_NAME_INVARIANT, mode, text.data(), length,
		nullptr, 0, nullptr, nullptr, 0);
	if (size <= 0) return std::wstring(text);
	std::wstring result(size, L'\0');
	if (::LCMapStringEx(LOCALE_NAME_INVARIANT, mode, text.data(), length,
		result.data(), size, nullptr, nullptr, 0) != size) return std::wstring(text);
	return result;
}

} // namespace

class WorkspaceTextSearch::Impl final {
public:
	Impl(const SearchQuery& query, bool replacing)
		: m_query(query), m_pattern(query), m_replacing(replacing)
	{
		if (replacing && query.UseRegex() && m_pattern.Status() == ESearchCompletion::Complete) {
			m_replacer = std::make_unique<CBregexp>();
			if (!InitRegexp(nullptr, *m_replacer, false)) {
				m_status = ESearchCompletion::RegexUnavailable;
			} else if (!m_replacer->Compile(query.Text().c_str(), query.ReplaceText().c_str(),
				query.MatchCase() ? CBregexp::optCaseSensitive : CBregexp::optNothing)) {
				m_status = ESearchCompletion::InvalidPattern;
				m_failure = m_replacer->GetLastMessage();
			}
		}
	}

private:
	friend class WorkspaceTextSearch;
	const SearchQuery m_query;
	CompiledPattern m_pattern;
	const bool m_replacing;
	std::unique_ptr<CBregexp> m_replacer;
	std::vector<LineHit> m_hits;
	ESearchCompletion m_status = ESearchCompletion::Complete;
	std::wstring m_failure;
};

WorkspaceTextSearch::WorkspaceTextSearch(const SearchQuery& query, bool replacing)
	: m_impl(std::make_unique<Impl>(query, replacing)) {}
WorkspaceTextSearch::~WorkspaceTextSearch() = default;

ESearchCompletion WorkspaceTextSearch::Status() const noexcept
{
	return m_impl->m_status == ESearchCompletion::Complete ? m_impl->m_pattern.Status() : m_impl->m_status;
}

const std::wstring& WorkspaceTextSearch::FailureText() const noexcept
{
	return m_impl->m_failure.empty() ? m_impl->m_pattern.FailureText() : m_impl->m_failure;
}

ESearchCompletion WorkspaceTextSearch::Collect(const std::wstring& text, std::size_t remaining,
	const SearchCancelPredicate& cancelled, std::vector<SearchMatch>& matches)
{
	matches.clear();
	if (Status() != ESearchCompletion::Complete) return Status();
	if (text.size() >= static_cast<std::size_t>((std::numeric_limits<int>::max)()) || remaining > kSearchMaxResults)
		return ESearchCompletion::LimitHit;
	SearchCancellation cancellation(cancelled);
	auto& hits = m_impl->m_hits;
	if (m_impl->m_query.WholeWord() && !m_impl->m_query.UseRegex()) {
		// SearchStringWord stops at a line delimiter. Use the editor's logical
		// lines for parsing, but retain absolute UTF-16 offsets for Rebuild.
		hits.clear();
		std::vector<LineHit> row;
		const bool extended = legacy::shareddata::RequireSharedDataCapabilities()
			.SearchSettings().Snapshot().EnablesExtendedEol();
		const auto* delimiters = extended ? L"\r\n\u0085\u2028\u2029" : L"\r\n";
		std::size_t start = 0;
		std::int64_t line = 1;
		while (start < text.size()) {
			if (cancellation.Requested()) return ESearchCompletion::Cancelled;
			const auto end = (std::min)(text.find_first_of(delimiters, start), text.size());
			const auto length = static_cast<int>(end - start);
			const auto* content = text.c_str() + start;
			m_impl->m_pattern.CollectLineHits(content, length, row, remaining - matches.size() + 1, &cancellation);
			if (cancellation.Requested()) return ESearchCompletion::Cancelled;
			for (const auto& hit : row) {
				if (matches.size() == remaining) return ESearchCompletion::LimitHit;
				hits.push_back({ static_cast<int>(start) + hit.offset, hit.length });
				matches.emplace_back(BuildMatch(line, content, length, hit.offset, hit.length));
			}
			if (end == text.size()) break;
			start = end + 1;
			if (text[end] == L'\r' && start < text.size() && text[start] == L'\n') ++start;
			++line;
		}
		return ESearchCompletion::Complete;
	}
	m_impl->m_pattern.CollectLineHits(text.c_str(), static_cast<int>(text.size()), hits, remaining + 1, &cancellation);
	if (cancellation.Requested()) return ESearchCompletion::Cancelled;
	if (Status() != ESearchCompletion::Complete) return Status();
	// Track the current line only. A document with many short lines needs
	// no auxiliary line index. CRLF belongs to the preceding logical line.
	std::size_t start = 0;
	std::int64_t line = 1;
	auto end = text.find_first_of(L"\r\n");
	for (const auto& hit : hits) {
		if (matches.size() == remaining) return ESearchCompletion::LimitHit;
		if (cancellation.Requested()) return ESearchCompletion::Cancelled;
		const auto offset = static_cast<std::size_t>(hit.offset);
		while (end != text.npos && offset > end) {
			auto next = end + 1;
			if (text[end] == L'\r' && next < text.size() && text[next] == L'\n') ++next;
			if (next > offset) break;
			++line;
			start = next;
			end = text.find_first_of(L"\r\n", start);
		}
		const auto rowEnd = (std::max)(offset, (std::min)(end, text.size()));
		matches.emplace_back(BuildMatch(line, text.c_str() + start, static_cast<int>(rowEnd - start),
			static_cast<int>(offset - start), hit.length));
	}
	return ESearchCompletion::Complete;
}

WorkspaceTextSearch::Edit WorkspaceTextSearch::Rebuild(const std::wstring& text, const std::vector<SearchMatch>& captured,
	std::optional<std::size_t> selected, std::size_t maximumMatches, std::size_t maximumUnits,
	const SearchCancelPredicate& cancelled, std::wstring& edited, std::size_t& changed)
{
	if (!m_impl->m_replacing || Status() != ESearchCompletion::Complete) return Edit::InvalidPattern;
	if (captured.empty() || (selected && *selected >= captured.size())) return Edit::Conflict;
	std::vector<SearchMatch> actual;
	const auto status = Collect(text, maximumMatches, cancelled, actual);
	if (status == ESearchCompletion::Cancelled) return Edit::Cancelled;
	if (status != ESearchCompletion::Complete) return Edit::Conflict;
	const auto& query = m_impl->m_query;
	std::wstring output;
	output.reserve((std::min)(maximumUnits, text.size()));
	std::size_t cursor = 0, copied = 0, differences = 0;
	SearchCancellation cancellation(cancelled);
	for (std::size_t i = 0; i < captured.size(); ++i) {
		if (cancellation.Requested()) return Edit::Cancelled;
		while (cursor < actual.size() && actual[cursor] != captured[i]) ++cursor;
		if (cursor == actual.size()) return Edit::Conflict;
		const auto& hit = m_impl->m_hits[cursor++];
		if (selected && *selected != i) continue;
		const auto position = static_cast<std::size_t>(hit.offset);
		const auto length = static_cast<std::size_t>(hit.length);
		if (position < copied || position > text.size() || length > text.size() - position) return Edit::Conflict;
		const auto original = std::wstring_view(text).substr(position, length);
		std::wstring mapped;
		std::wstring_view replacement = query.ReplaceText();
		if (m_impl->m_replacer) {
			const auto expanded = Expand(*m_impl->m_replacer, text.c_str(), static_cast<int>(text.size()),
				hit.offset, hit.length);
			if (!expanded) return Edit::InvalidPattern;
			replacement = *expanded;
		} else if (query.PreserveCase()) {
			mapped = ApplyPreserveCase(query.ReplaceText(), original);
			replacement = mapped;
		}
		if (position - copied > maximumUnits - output.size()) return Edit::TooLarge;
		output.append(text, copied, position - copied);
		if (replacement.size() > maximumUnits - output.size()) return Edit::TooLarge;
		output.append(replacement);
		if (replacement != original) ++differences;
		copied = position + length;
	}
	if (text.size() - copied > maximumUnits - output.size()) return Edit::TooLarge;
	output.append(text, copied, text.size() - copied);
	changed = differences;
	edited = std::move(output);
	return Edit::Ready;
}

std::wstring ApplyPreserveCase(std::wstring_view replacement, std::wstring_view matched)
{
	if (matched.empty() || replacement.empty()) return std::wstring(replacement);
	// VS Code's buildReplaceStringWithCasePreserved pairs segments only
	// when exactly one kind of separator has equal, nonzero counts.
	const auto paired = [&](wchar_t separator) {
		const auto count = std::ranges::count(matched, separator);
		return count > 0 && count == std::ranges::count(replacement, separator);
	};
	const bool hyphens = paired(L'-');
	if (hyphens != paired(L'_')) {
		const auto separator = hyphens ? L'-' : L'_';
		std::wstring result;
		result.reserve(replacement.size());
		for (;;) {
			const auto left = replacement.find(separator);
			const auto right = matched.find(separator);
			result += ApplyPreserveCase(replacement.substr(0, left), matched.substr(0, right));
			if (left == replacement.npos) return result;
			result += separator;
			replacement.remove_prefix(left + 1);
			matched.remove_prefix(right + 1);
		}
	}
	if (MapCase(matched, LCMAP_UPPERCASE) == matched) return MapCase(replacement, LCMAP_UPPERCASE);
	if (MapCase(matched, LCMAP_LOWERCASE) == matched) return MapCase(replacement, LCMAP_LOWERCASE);
	const auto first = matched.substr(0, 1);
	DWORD mode{};
	if (MapCase(first, LCMAP_LOWERCASE) != first) mode = LCMAP_UPPERCASE;
	else if (MapCase(first, LCMAP_UPPERCASE) != first) mode = LCMAP_LOWERCASE;
	else return std::wstring(replacement);
	return MapCase(replacement.substr(0, 1), mode).append(replacement.substr(1));
}

SearchResults RunWorkspaceSearch(std::wstring_view root, const SearchQuery& query,
	const SearchCancelPredicate& cancelled)
{
	SearchResults results;
	if (query.Text().empty()) return results;
	if (root.empty()) {
		results.Finish(ESearchCompletion::NoWorkspace);
		return results;
	}
	CompiledPattern compiled(query);
	if (compiled.Status() != ESearchCompletion::Complete) {
		results.Finish(compiled.Status(), compiled.FailureText());
		return results;
	}
	std::wstring rootPath(root);
	while (rootPath.size() > 3 && (rootPath.back() == L'\\' || rootPath.back() == L'/')) {
		rootPath.pop_back();
	}
	const WorkspaceFileReader reader;
	SearchCancellation cancellation(cancelled);
	SearchFolder(reader, rootPath, rootPath, compiled, cancellation, 0, results);
	if (cancellation.Requested()) results.Finish(ESearchCompletion::Cancelled);
	return results;
}

ReplaceOutcome ReplaceMatches(const std::vector<SearchFileResult>& files, const SearchQuery& query,
	const SearchCancelPredicate& cancelled)
{
	ReplaceOutcome outcome;
	if (query.Text().empty()) return outcome;
	outcome.m_failedFiles.reserve(files.size());
	const auto rejectAll = [&] {
		for (const auto& file : files) outcome.m_failedFiles.push_back(file.FullPath());
	};
	CompiledPattern compiled(query);
	if (compiled.Status() != ESearchCompletion::Complete) {
		rejectAll();
		return outcome;
	}
	// Regular-expression replacement needs its own compilation, because the
	// replacement text carries `$1` group references that only the pattern that
	// was compiled together with it can expand.
	std::unique_ptr<CBregexp> replacer;
	if (query.UseRegex()) {
		replacer = std::make_unique<CBregexp>();
		if (!InitRegexp(nullptr, *replacer, false)
			|| !replacer->Compile(query.Text().c_str(), query.ReplaceText().c_str(),
				query.MatchCase() ? CBregexp::optCaseSensitive : CBregexp::optNothing)) {
			rejectAll();
			return outcome;
		}
	}
	const WorkspaceFileReader reader;
	SearchCancellation cancellation(cancelled);
	std::vector<LineHit> hits;
	outcome.m_changedFiles.reserve(files.size());
	for (const auto& file : files) {
		if (cancellation.Requested()) break;
		if (file.Matches().empty()) continue;
		// Own the path before publication so recording a successful write needs no allocation.
		auto path = file.FullPath();
		CNativeW rebuilt;
		ECodeType code = CODE_AUTODETECT;
		bool bom = false;
		const bool ready = reader.Read(file.FullPath(), CFileLoad::OpenMode::StableSnapshot,
			[&](CFileLoad& loader, ECodeType detected, bool hasBom) {
				code = detected;
				bom = hasBom;
				return RebuildFile(loader, file, query, compiled, replacer.get(), cancellation, hits, rebuilt);
			});
		if (!ready || !PublishReplacement(file.FullPath(), rebuilt, code, bom, cancellation)) {
			if (cancellation.WasCancelled()) break;
			outcome.m_failedFiles.push_back(std::move(path));
			continue;
		}
		outcome.m_changedFiles.push_back(std::move(path));
		outcome.m_replacedMatches += file.Matches().size();
	}
	return outcome;
}

} // namespace workbench::search
