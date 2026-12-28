/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/statusbar/StatusbarViewModel.h"

#include <sakura/storage/StorageTypes.h>

#include <algorithm>

namespace workbench::statusbar {

bool StatusbarViewModel::IsValidId(std::string_view id) noexcept
{
	return !id.empty() && id.size() <= 512 && platform::storage::IsValidStorageUtf8(id, false)
		&& std::none_of(id.begin(), id.end(), [](char value) {
			const auto byte = static_cast<unsigned char>(value);
			return byte < 0x20 || byte == 0x7f;
		});
}

bool StatusbarViewModel::SetEntries(std::vector<StatusbarEntry> entries)
{
	if (entries.size() > kMaximumStatusbarEntries) return false;
	std::set<std::string, std::less<>> unique;
	for (const auto& entry : entries) {
		if (!IsValidId(entry.Id()) || entry.Name().empty() || entry.Name().size() > 4096
			|| entry.Name().find(L'\0') != std::wstring::npos || !unique.emplace(entry.Id()).second) return false;
	}
	m_state.Write([&](State& state) {
		if (state.entries != entries) state.entries.swap(entries);
	});
	return true;
}

bool StatusbarViewModel::RestoreHiddenIds(std::vector<std::string> hiddenIds)
{
	if (hiddenIds.size() > kMaximumStatusbarEntries) return false;
	std::set<std::string, std::less<>> next;
	for (auto& id : hiddenIds) {
		if (!IsValidId(id) || !next.emplace(std::move(id)).second) return false;
	}
	m_state.Write([&](State& state) { state.hiddenIds.swap(next); });
	return true;
}

bool StatusbarViewModel::SetHidden(std::string_view id, bool hidden)
{
	if (!IsValidId(id)) return false;
	return m_state.Write([=](State& state) {
		if (hidden) return state.hiddenIds.emplace(id).second;
		const auto found = state.hiddenIds.find(id);
		if (found == state.hiddenIds.end()) return false;
		state.hiddenIds.erase(found);
		return true;
	});
}

bool StatusbarViewModel::Toggle(std::string_view id)
{
	if (!IsValidId(id)) return false;
	m_state.Write([=](State& state) {
		const auto found = state.hiddenIds.find(id);
		if (found == state.hiddenIds.end()) state.hiddenIds.emplace(id);
		else state.hiddenIds.erase(found);
	});
	return true;
}

bool StatusbarViewModel::IsVisible(std::string_view id, bool providerVisible) const noexcept
{
	if (!providerVisible || !IsValidId(id)) return false;
	return m_state.Read([=](const State& state) { return !state.hiddenIds.contains(id); });
}

StatusbarViewSnapshot StatusbarViewModel::Snapshot() const
{
	return m_state.Read([](const State& state) {
		StatusbarViewSnapshot snapshot;
		snapshot.m_entries = state.entries;
		snapshot.m_hiddenIds.assign(state.hiddenIds.begin(), state.hiddenIds.end());
		return snapshot;
	});
}

bool StatusbarViewSnapshot::IsVisible(std::string_view id, bool providerVisible) const noexcept
{
	return providerVisible && StatusbarViewModel::IsValidId(id)
		&& !std::binary_search(m_hiddenIds.begin(), m_hiddenIds.end(), id);
}

} // namespace workbench::statusbar
