/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/commands/WorkbenchCommandRegistry.h"

#include <cwctype>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::editor {

using WorkbenchCommandTitleResolver =
	std::function<std::wstring(const commands::WorkbenchCommandDescriptor&)>;

//! Presentation data for commands contributed by the native workbench palette.
struct WorkbenchCommandPaletteItem {
	//! Own all text copied from the registry; the overlay can outlive one search result.
	const std::string id{};
	const std::wstring label;
	const std::wstring detail;
};

namespace detail {

inline std::wstring LowercaseCommandPaletteText(std::wstring_view text)
{
	std::wstring lowered(text);
	for (auto& character : lowered) {
		character = static_cast<wchar_t>(std::towlower(character));
	}
	return lowered;
}

inline std::wstring WidenCommandText(std::string_view text)
{
	std::wstring widened;
	widened.reserve(text.size());
	for (const unsigned char character : text) {
		widened.push_back(static_cast<wchar_t>(character));
	}
	return widened;
}

inline bool MatchesCommandPaletteQuery(std::string_view id, std::wstring_view label,
	std::wstring_view loweredQuery)
{
	if (loweredQuery.empty()) return true;
	return LowercaseCommandPaletteText(label).find(loweredQuery) != std::wstring::npos
		|| LowercaseCommandPaletteText(WidenCommandText(id)).find(loweredQuery) != std::wstring::npos;
}

inline bool IsStableCommandId(std::wstring_view candidate, std::string_view stableId) noexcept
{
	if (candidate.size() != stableId.size()) return false;
	for (std::size_t index = 0; index < stableId.size(); ++index) {
		if (candidate[index] != static_cast<wchar_t>(stableId[index])) return false;
	}
	return true;
}

} // namespace detail

//! The live picker and registry dispatch share the same visibility condition.
//! Without a context this enumerates the complete registered palette inventory.
inline std::vector<WorkbenchCommandPaletteItem> SearchRegisteredCommandPalette(
	const commands::WorkbenchCommandRegistry& registry, std::wstring_view query,
	const WorkbenchCommandTitleResolver& titleResolver = {},
	const commands::WorkbenchContextKeySnapshot* context = nullptr)
{
	const auto descriptors = registry.EnumerateSurface(commands::EWorkbenchCommandSurface::CommandPalette);
	std::vector<WorkbenchCommandPaletteItem> result;
	result.reserve(descriptors.size());
	const auto loweredQuery = detail::LowercaseCommandPaletteText(query);
	for (const auto& descriptor : descriptors) {
		if (context && !commands::WorkbenchWhenClauseEvaluator::Evaluate(descriptor.whenClause, *context)) continue;
		auto label = titleResolver ? titleResolver(descriptor) : std::wstring{};
		if (label.empty()) label = detail::WidenCommandText(descriptor.title);
		if (detail::MatchesCommandPaletteQuery(descriptor.id, label, loweredQuery)) {
			result.emplace_back(descriptor.id, std::move(label), L"Sakura Editor");
		}
	}
	return result;
}

//! Routes a registered native palette selection by its stable VS Code command identifier.
//! Unknown or non-palette IDs are left for extension-command dispatch.
template <typename Dispatcher>
bool DispatchRegisteredCommandPaletteSelection(const commands::WorkbenchCommandRegistry& registry,
	std::wstring_view commandId, Dispatcher&& dispatcher)
{
	for (const auto& descriptor : registry.EnumerateSurface(
		commands::EWorkbenchCommandSurface::CommandPalette)) {
		if (detail::IsStableCommandId(commandId, descriptor.id)) {
			std::forward<Dispatcher>(dispatcher)(descriptor.id);
			return true;
		}
	}
	return false;
}

} // namespace workbench::editor
