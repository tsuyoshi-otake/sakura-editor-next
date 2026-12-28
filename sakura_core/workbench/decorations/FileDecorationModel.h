/*! @file
 * @brief Provider-neutral file decorations, VS Code's `IDecorationsService` model.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::decorations {

/*!
	@brief The theme-color role one decoration paints its label with.

	VS Code's `IDecorationData.color` is a `ThemeColor`, which is a color *id*
	rather than a color: the provider names a role and the theme resolves it. This
	enumerator is that id in a form the native workbench can carry, so a consumer
	never receives a resolved COLORREF from a provider and no provider needs to
	know which theme is loaded.

	The roles are the Git extension's registered `gitDecoration.*` keys because
	Git is the only decoration provider this product has. A second provider
	contributing its own key extends this enumerator; it must not reuse a Git role
	whose name would then describe the wrong thing.
*/
enum class EFileDecorationColor : std::uint8_t {
	None,
	//! `gitDecoration.addedResourceForeground`
	GitAdded,
	//! `gitDecoration.modifiedResourceForeground`
	GitModified,
	//! `gitDecoration.deletedResourceForeground`
	GitDeleted,
	//! `gitDecoration.renamedResourceForeground`
	GitRenamed,
	//! `gitDecoration.stageModifiedResourceForeground`
	GitStageModified,
	//! `gitDecoration.stageDeletedResourceForeground`
	GitStageDeleted,
	//! `gitDecoration.untrackedResourceForeground`
	GitUntracked,
	//! `gitDecoration.ignoredResourceForeground`
	GitIgnored,
	//! `gitDecoration.conflictingResourceForeground`
	GitConflicting,
	//! `gitDecoration.submoduleResourceForeground`
	GitSubmodule,
};

//! One provider's decoration for one resource, mirroring `vscode.FileDecoration`.
class FileDecoration final {
public:
	FileDecoration(std::wstring badge, std::wstring tooltip, EFileDecorationColor color, bool propagate = true) noexcept
		: m_badge(std::move(badge)), m_tooltip(std::move(tooltip)), m_color(color), m_propagate(propagate) {}

	//! `FileDecoration.badge`. Upstream allows one or two characters; Git uses one.
	[[nodiscard]] const std::wstring& Badge() const noexcept { return m_badge; }
	//! `FileDecoration.tooltip`, unlocalized.
	[[nodiscard]] const std::wstring& Tooltip() const noexcept { return m_tooltip; }
	[[nodiscard]] EFileDecorationColor Color() const noexcept { return m_color; }
	/*!
		@brief `FileDecoration.propagate`, upstream's `IDecorationData.bubble`.

		A propagating decoration is also visible on every ancestor folder of the
		resource. The Git extension clears it for deleted resources alone, so a
		folder is never colored by a file that no longer exists in it.
	*/
	[[nodiscard]] bool Propagates() const noexcept { return m_propagate; }
	friend bool operator==(const FileDecoration&, const FileDecoration&) = default;

private:
	std::wstring m_badge;
	std::wstring m_tooltip;
	EFileDecorationColor m_color;
	bool m_propagate;
};

//! One decorated resource, keyed by its native path.
class FileDecorationEntry final {
public:
	FileDecorationEntry(std::wstring path, FileDecoration decoration) noexcept
		: m_path(std::move(path)), m_decoration(std::move(decoration)) {}

	//! An absolute Windows path. Separators may be either slash; case is ignored.
	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] const FileDecoration& Decoration() const noexcept { return m_decoration; }
	friend bool operator==(const FileDecorationEntry&, const FileDecorationEntry&) = default;

private:
	friend class FileDecorationTable;
	std::wstring m_path;
	FileDecoration m_decoration;
};

/*!
	@brief What one rendered row draws, after ancestors have collected their children.

	This is upstream's `IDecoration`, reduced to the parts a native row can paint.
	`containsChildren` is upstream's own flag: a row whose decoration came from its
	descendants renders the "contains emphasized items" bubble instead of a letter,
	because the letters belong to resources this row is not.
*/
struct ResolvedFileDecoration final {
	const EFileDecorationColor color{ EFileDecorationColor::None };
	const std::wstring badge;
	const std::wstring tooltip;
	const bool containsChildren{};

	friend bool operator==(const ResolvedFileDecoration&, const ResolvedFileDecoration&) = default;
};

//! Upstream's `localize('bubbleTitle', "Contains emphasized items")`, unlocalized.
inline constexpr std::wstring_view kContainsChildrenTooltip = L"Contains emphasized items";

namespace detail {

[[nodiscard]] inline wchar_t FoldPathChar(wchar_t value) noexcept
{
	if (value == L'/') return L'\\';
	if (value >= L'A' && value <= L'Z') return static_cast<wchar_t>(value - L'A' + L'a');
	return value;
}

//! Case-insensitive, separator-insensitive path comparison with no trailing separator.
inline void FoldPath(std::wstring& path) noexcept
{
	for (auto& value : path) value = FoldPathChar(value);
	while (path.size() > 1 && path.back() == L'\\') path.pop_back();
}

} // namespace detail

/*!
	@brief The decoration table one provider published, resolved per rendered row.

	Upstream keeps decorations in a `TernarySearchTree` keyed by URI and answers
	`getDecoration(uri, includeChildren)` from it. This holds the same table sorted
	by folded path, so the descendant walk a folder row needs is a contiguous range
	rather than a scan, and the walk order is deterministic.

	The table is pure data with no window, no provider, and no theme, so the row
	that paints it and the provider that fills it never meet.
*/
class FileDecorationTable final {
public:
	//! Replaces the whole table, which is how upstream's providers publish too:
	//! `onDidChangeFileDecorations` carries the new set, never a delta.
	void Replace(std::vector<FileDecorationEntry> entries)
	{
		// Normalize and sort the incoming publication itself. The previous table
		// remains visible until every key and duplicate has been resolved.
		std::erase_if(entries, [](const auto& entry) { return entry.Path().empty(); });
		for (auto& entry : entries) detail::FoldPath(entry.m_path);
		std::ranges::stable_sort(entries, {}, &FileDecorationEntry::Path);
		// A path published twice keeps the first entry, which is the one the
		// provider's own walk reached first.
		const auto duplicates = std::ranges::unique(entries, {}, &FileDecorationEntry::Path);
		entries.erase(duplicates.begin(), duplicates.end());
		m_entries.swap(entries);
	}

	void Clear() noexcept { m_entries.clear(); }

	[[nodiscard]] bool Empty() const noexcept { return m_entries.empty(); }

	[[nodiscard]] std::size_t Size() const noexcept { return m_entries.size(); }

	/*!
		@brief Upstream's `getDecoration(uri, includeChildren)`.

		The resource's own decoration wins the color, exactly as upstream's
		`reduceRight` over a list whose first element is the resource's own data.
		Descendants only ever contribute when they propagate, and their presence
		alone -- not their color -- is what turns the badge into the bubble.
	*/
	[[nodiscard]] std::optional<ResolvedFileDecoration> Resolve(
		std::wstring_view path, bool includeChildren) const
	{
		if (path.empty()) return std::nullopt;
		std::wstring key;
		key.reserve(path.size() + 1);
		key.assign(path);
		detail::FoldPath(key);

		const auto found = std::ranges::lower_bound(m_entries, key, {}, &FileDecorationEntry::Path);
		const auto* own = found != m_entries.end() && found->Path() == key ? &found->Decoration() : nullptr;
		if (includeChildren) {
			// Search the directory prefix, not its bare name. A sibling such as
			// "repo.txt" sorts between "repo" and "repo\\child".
			const auto directorySize = key.size();
			if (key.back() != L'\\') key += L'\\';
			auto cursor = std::ranges::lower_bound(m_entries, key, {}, &FileDecorationEntry::Path);
			for (; cursor != m_entries.end() && cursor->Path().starts_with(key); ++cursor) {
				if (cursor->Path().size() <= directorySize || !cursor->Decoration().Propagates()) continue;
				return ResolvedFileDecoration{ own ? own->Color() : cursor->Decoration().Color(),
					{}, std::wstring(kContainsChildrenTooltip), true };
			}
		}
		if (!own) return std::nullopt;
		return ResolvedFileDecoration{ own->Color(), own->Badge(), own->Tooltip(), false };
	}

private:
	std::vector<FileDecorationEntry> m_entries;
};

} // namespace workbench::decorations
