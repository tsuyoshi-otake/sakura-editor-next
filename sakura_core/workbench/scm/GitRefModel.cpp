/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitRefModel.h"

#include <algorithm>
#include <iterator>
#include <regex>

namespace workbench::scm {

//! Upstream reads `for-each-ref` output as UTF-8 and matches on UTF-16 text, so
//! decode rather than widen byte-by-byte. This matches `GitScmModel.cpp`'s
//! `FromUtf8`, including its fallback: a ref name git wrote in some other
//! encoding still names a real ref, and dropping the whole listing would be a
//! worse answer than a lossy one.
std::wstring DecodeGitOutput(std::string_view bytes)
{
	if (bytes.empty()) {
		return {};
	}
	const int required = ::MultiByteToWideChar(
		CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
	if (required <= 0) {
		return std::wstring(bytes.begin(), bytes.end());
	}
	std::wstring text(static_cast<size_t>(required), L'\0');
	::MultiByteToWideChar(
		CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), text.data(), required);
	return text;
}

namespace {

[[nodiscard]] bool IsObjectName(std::wstring_view text) noexcept
{
	// Upstream's `[0-9a-f]{40}` is SHA-1 only. Reproduce the same bound: a repo
	// git reports with wider object names would drop its refs upstream too, and
	// silently accepting them here would make this list disagree with VS Code.
	if (text.size() != 40) {
		return false;
	}
	return std::all_of(text.begin(), text.end(), [](wchar_t c) noexcept {
		return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
	});
}

//! Splits one output line on NUL. `for-each-ref` emits the format verbatim, so
//! the fields are positional and a short line simply yields fewer of them.
std::vector<std::wstring_view> SplitNul(std::wstring_view line)
{
	std::vector<std::wstring_view> fields;
	size_t begin = 0;
	while (true) {
		const size_t nul = line.find(L'\0', begin);
		if (nul == std::wstring_view::npos) {
			fields.push_back(line.substr(begin));
			break;
		}
		fields.push_back(line.substr(begin, nul - begin));
		begin = nul + 1;
	}
	return fields;
}

[[nodiscard]] std::wstring ShortCommit(std::wstring_view commit)
{
	return std::wstring(commit.substr(0, std::min<size_t>(commit.size(), kGitCommitShortHashLength)));
}

//! `RefItemSeparator`'s label for each kind, verbatim from upstream.
[[nodiscard]] std::wstring ResolveText(const GitRefTextResolver& text, std::string_view key,
	std::wstring_view fallback, std::wstring_view argument = {})
{
	std::wstring result;
	if (text) {
		result = text(key, argument);
	}
	if (result.empty()) result = fallback;
	std::size_t position = 0;
	while (!argument.empty() && (position = result.find(L"{0}", position)) != std::wstring::npos) {
		result.replace(position, 3, argument);
		position += argument.size();
	}
	return result;
}

[[nodiscard]] std::wstring SeparatorLabel(EGitRefKind kind, const GitRefTextResolver& text)
{
	switch (kind) {
	case EGitRefKind::Head: return ResolveText(text, "GitRefBranches", L"branches");
	case EGitRefKind::RemoteHead: return ResolveText(text, "GitRefRemoteBranches", L"remote branches");
	case EGitRefKind::Tag: return ResolveText(text, "GitRefTags", L"tags");
	}
	return {};
}

//! `RefItem`'s label and description for each kind, verbatim from upstream.
[[nodiscard]] GitCheckoutItem MakeRefItem(const GitRef& ref, const GitRefTextResolver& text)
{
	const std::wstring shortCommit = ShortCommit(ref.Commit());
	switch (ref.Kind()) {
	case EGitRefKind::Head:
		return GitCheckoutItem::Reference(L"$(git-branch) " + ref.Name(), shortCommit, ref);
	case EGitRefKind::RemoteHead:
		return GitCheckoutItem::Reference(L"$(cloud) " + ref.Name(),
			ResolveText(text, "GitRefRemoteBranchAt", L"Remote branch at {0}", shortCommit), ref);
	case EGitRefKind::Tag:
		return GitCheckoutItem::Reference(L"$(tag) " + ref.Name(),
			ResolveText(text, "GitRefTagAt", L"Tag at {0}", shortCommit), ref);
	}
	return GitCheckoutItem::Reference({}, {}, ref);
}

//! Emits one upstream `RefProcessor` group: nothing at all when empty, and
//! otherwise its separator followed by its items.
void AppendRefGroup(
	std::vector<GitCheckoutItem>& items, const std::vector<GitRef>& refs, EGitRefKind kind,
	const GitRefTextResolver& text, bool includeOriginHead = false)
{
	bool started = false;
	for (const auto& ref : refs) {
		if (ref.Kind() != kind || (ref.Name().empty() && ref.Commit().empty())
			|| (!includeOriginHead && ref.Name() == L"origin/HEAD")) {
			continue;
		}
		if (!started) {
			items.push_back(GitCheckoutItem::Separator(SeparatorLabel(kind, text), kind));
			started = true;
		}
		items.push_back(MakeRefItem(ref, text));
	}
}

[[nodiscard]] std::vector<GitCheckoutItem> MakeCheckoutCommandItems(const GitRefTextResolver& text)
{
	std::vector<GitCheckoutItem> commands;
	commands.push_back(GitCheckoutItem::Command(EGitCheckoutItemKind::CreateBranch,
		L"$(plus) " + ResolveText(text, "GitCreateBranch", L"Create new branch...")));
	commands.push_back(GitCheckoutItem::Command(EGitCheckoutItemKind::CreateBranchFrom,
		L"$(plus) " + ResolveText(text, "GitCreateBranchFrom", L"Create new branch from...")));
	commands.push_back(GitCheckoutItem::Command(EGitCheckoutItemKind::CheckoutDetached,
		L"$(debug-disconnect) " + ResolveText(text, "GitCheckoutDetached", L"Checkout detached...")));
	return commands;
}

} // namespace

std::vector<std::wstring> BuildForEachRefArguments(int maximumCount)
{
	std::vector<std::wstring> arguments;
	arguments.emplace_back(L"for-each-ref");
	if (maximumCount > 0) {
		arguments.emplace_back(L"--count=" + std::to_wstring(maximumCount));
	}
	arguments.emplace_back(L"--format");
	arguments.emplace_back(kGitRefsFormat);
	return arguments;
}

std::vector<GitRef> ParseForEachRef(std::string_view bytes)
{
	const std::wstring text = DecodeGitOutput(bytes);
	std::vector<GitRef> refs;

	size_t begin = 0;
	while (begin <= text.size()) {
		size_t end = text.find(L'\n', begin);
		if (end == std::wstring::npos) {
			end = text.size();
		}
		std::wstring_view line(text.data() + begin, end - begin);
		begin = end + 1;

		if (!line.empty() && line.back() == L'\r') {
			line.remove_suffix(1);
		}
		if (line.empty()) {
			continue;
		}

		const auto fields = SplitNul(line);
		if (fields.size() < 2) {
			continue;
		}
		const std::wstring_view refName = fields[0];
		const std::wstring_view commit = fields[1];
		// `%(*objectname)` is empty for anything but an annotated tag.
		const std::wstring_view tagCommit = fields.size() > 2 ? fields[2] : std::wstring_view{};

		if (!refName.starts_with(L"refs/") || !IsObjectName(commit)) {
			continue;
		}

		if (refName.starts_with(L"refs/heads/")) {
			const std::wstring_view name = refName.substr(11);
			// Upstream's `([^ ]+)`: a name with a space is not a ref it offers.
			if (name.empty() || name.find(L' ') != std::wstring_view::npos) {
				continue;
			}
			refs.emplace_back(EGitRefKind::Head, name, commit);
		}
		else if (refName.starts_with(L"refs/remotes/")) {
			const std::wstring_view rest = refName.substr(13);
			const size_t slash = rest.find(L'/');
			if (slash == std::wstring_view::npos || slash == 0) {
				continue;
			}
			const std::wstring_view branch = rest.substr(slash + 1);
			if (branch.empty() || branch.find(L' ') != std::wstring_view::npos) {
				continue;
			}
			refs.emplace_back(EGitRefKind::RemoteHead, rest, commit, rest.substr(0, slash));
		}
		else if (refName.starts_with(L"refs/tags/")) {
			const std::wstring_view name = refName.substr(10);
			if (name.empty() || name.find(L' ') != std::wstring_view::npos) {
				continue;
			}
			// An annotated tag reports the commit it points at, not the tag object.
			refs.emplace_back(EGitRefKind::Tag, name, IsObjectName(tagCommit) ? tagCommit : commit);
		}
	}

	return refs;
}

std::vector<GitCheckoutItem> BuildCheckoutItems(
	const std::vector<GitRef>& refs, bool detached, bool filterIsEmpty, const GitRefTextResolver& text)
{
	// `origin/HEAD` is a symbolic alias, so upstream hides it from the ordinary
	// branch list and only keeps it when an explicit detached checkout is asked
	// for.
	std::vector<GitCheckoutItem> picks;
	picks.reserve(refs.size() + 3);
	AppendRefGroup(picks, refs, EGitRefKind::Head, text, detached);
	AppendRefGroup(picks, refs, EGitRefKind::RemoteHead, text, detached);
	if (!detached) {
		AppendRefGroup(picks, refs, EGitRefKind::Tag, text);
	}

	// Detached mode offers no command rows at all.
	if (detached) {
		return picks;
	}

	auto commands = MakeCheckoutCommandItems(text);
	if (picks.empty()) {
		return commands;
	}
	if (filterIsEmpty) {
		// Nothing typed yet: the actions the user cannot reach by typing a name
		// come first.
		commands.insert(commands.end(), std::make_move_iterator(picks.begin()), std::make_move_iterator(picks.end()));
		return commands;
	}

	// Once a filter narrows the refs, the matching refs lead and the commands
	// move below a blank separator.
	std::vector<GitCheckoutItem> items = std::move(picks);
	items.push_back(GitCheckoutItem::Separator());
	items.insert(items.end(), std::make_move_iterator(commands.begin()), std::make_move_iterator(commands.end()));
	return items;
}

std::wstring CheckoutPlaceholder(bool detached, const GitRefTextResolver& text)
{
	return detached
		? ResolveText(text, "GitCheckoutDetachedPlaceholder", L"Select a branch to checkout in detached mode")
		: ResolveText(text, "GitCheckoutPlaceholder", L"Select a branch or tag to checkout");
}

std::vector<GitCheckoutItem> BuildBranchFromItems(
	const std::vector<GitRef>& refs, std::wstring_view headCommit, const GitRefTextResolver& text)
{
	std::vector<GitCheckoutItem> items;

	// Upstream's `HEADItem`: the branch is created from HEAD unless another ref
	// is chosen, so HEAD is the first and default row.
	items.reserve(refs.size() + 4);
	items.push_back(GitCheckoutItem::Reference(L"HEAD", ShortCommit(headCommit),
		GitRef{ EGitRefKind::Head, L"HEAD", headCommit }));

	// `RefItemsProcessor` always skips `origin/HEAD`; only the checkout picker
	// makes an exception for it, and only in detached mode.
	AppendRefGroup(items, refs, EGitRefKind::Head, text);
	AppendRefGroup(items, refs, EGitRefKind::RemoteHead, text);
	AppendRefGroup(items, refs, EGitRefKind::Tag, text);
	return items;
}

std::wstring SanitizeBranchName(std::wstring_view name, wchar_t whitespaceChar)
{
	if (name.empty()) {
		return {};
	}

	// Upstream applies two JavaScript replacements to the trimmed name. The
	// second pattern is reproduced verbatim rather than reimplemented by hand:
	// its alternation order decides which character a match consumes, and any
	// rewrite would quietly produce different names for the same input.
	static const std::wregex leadingDashes(L"^-+");
	static const std::wregex invalid(
		L"^\\.|/\\.|\\.\\.|~|\\^|:|/$|\\.lock$|\\.lock/|\\\\|\\*|\\s|^\\s*$|\\.$|\\[|\\]$");

	std::wstring trimmed(name);
	const size_t first = trimmed.find_first_not_of(L" \t\n\v\f\r");
	if (first == std::wstring::npos) {
		trimmed.clear();
	}
	else {
		const size_t last = trimmed.find_last_not_of(L" \t\n\v\f\r");
		trimmed = trimmed.substr(first, last - first + 1);
	}

	std::wstring result = std::regex_replace(trimmed, leadingDashes, std::wstring());
	return std::regex_replace(result, invalid, std::wstring(1, whitespaceChar));
}

GitBranchNameValidationResult ValidateBranchName(
	std::wstring_view name, const std::vector<GitRef>& refs, wchar_t whitespaceChar,
	const GitRefTextResolver& text)
{
	auto sanitized = SanitizeBranchName(name, whitespaceChar);
	if (sanitized.empty()) {
		return { EGitBranchNameValidation::Empty, {}, {} };
	}
	const auto existing = std::find_if(refs.begin(), refs.end(), [&](const GitRef& ref) {
		return ref.Name() == sanitized;
	});
	if (existing != refs.end()) {
		auto message = ResolveText(text, "GitBranchAlreadyExists", L"Branch \"{0}\" already exists", sanitized);
		return { EGitBranchNameValidation::AlreadyExists, std::move(sanitized), std::move(message) };
	}
	if (sanitized != name) {
		auto message = ResolveText(text, "GitNewBranchWillBe", L"The new branch will be \"{0}\"", sanitized);
		return { EGitBranchNameValidation::Sanitized, std::move(sanitized), std::move(message) };
	}
	return { EGitBranchNameValidation::Valid, std::move(sanitized), {} };
}

std::vector<std::wstring> BuildCheckoutArguments(std::wstring_view refName, bool detached)
{
	std::vector<std::wstring> arguments;
	arguments.emplace_back(L"checkout");
	arguments.emplace_back(L"-q");
	if (detached) {
		arguments.emplace_back(L"--detach");
	}
	if (!refName.empty()) {
		arguments.emplace_back(refName);
	}
	return arguments;
}

std::vector<std::wstring> BuildCheckoutTrackingArguments(std::wstring_view remoteRefName)
{
	std::vector<std::wstring> arguments;
	arguments.emplace_back(L"checkout");
	arguments.emplace_back(L"-q");
	arguments.emplace_back(L"--track");
	if (!remoteRefName.empty()) {
		arguments.emplace_back(remoteRefName);
	}
	return arguments;
}

std::vector<std::wstring> BuildCreateBranchArguments(
	std::wstring_view branchName, std::wstring_view target)
{
	std::vector<std::wstring> arguments;
	arguments.emplace_back(L"checkout");
	arguments.emplace_back(L"-q");
	arguments.emplace_back(L"-b");
	arguments.emplace_back(branchName);
	arguments.emplace_back(L"--no-track");
	if (!target.empty()) {
		arguments.emplace_back(target);
	}
	return arguments;
}

} // namespace workbench::scm
