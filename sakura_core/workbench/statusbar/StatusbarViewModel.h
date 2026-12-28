/*! @file
 * @brief Pure VS Code-compatible status bar entry visibility model.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "platform/foundation/LockedModel.h"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::statusbar {

inline constexpr char kHiddenStatusbarStorageKey[] = "workbench.statusbar.hidden";
inline constexpr std::size_t kMaximumStatusbarEntries = 2048;

enum class EStatusbarEntryAlignment : std::uint8_t { Left, Right };

class StatusbarEntry final {
public:
	StatusbarEntry(std::string id, std::wstring name,
		EStatusbarEntryAlignment alignment = EStatusbarEntryAlignment::Left, bool providerVisible = true)
		: m_id(std::move(id)), m_name(std::move(name)), m_alignment(alignment), m_providerVisible(providerVisible) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] EStatusbarEntryAlignment Alignment() const noexcept { return m_alignment; }
	[[nodiscard]] bool ProviderVisible() const noexcept { return m_providerVisible; }

private:
	// The same id may be republished with another localized name, location
	// or provider visibility. None of those updates may be coalesced.
	[[nodiscard]] friend bool operator==(const StatusbarEntry&, const StatusbarEntry&) noexcept = default;

	std::string m_id;
	std::wstring m_name;
	EStatusbarEntryAlignment m_alignment;
	bool m_providerVisible;
};

//! The native bar observes one ordered set of entries and its hidden-id index.
//! A later provider refresh cannot mutate a previously delivered snapshot.
class StatusbarViewSnapshot final {
public:
	[[nodiscard]] const std::vector<StatusbarEntry>& Entries() const noexcept { return m_entries; }
	[[nodiscard]] const std::vector<std::string>& HiddenIds() const noexcept { return m_hiddenIds; }
	[[nodiscard]] bool IsVisible(std::string_view id, bool providerVisible = true) const noexcept;

private:
	friend class StatusbarViewModel;
	std::vector<StatusbarEntry> m_entries;
	std::vector<std::string> m_hiddenIds;
};

class StatusbarViewModel final {
public:
	[[nodiscard]] bool SetEntries(std::vector<StatusbarEntry> entries);
	[[nodiscard]] bool RestoreHiddenIds(std::vector<std::string> hiddenIds);
	[[nodiscard]] bool SetHidden(std::string_view id, bool hidden);
	[[nodiscard]] bool Toggle(std::string_view id);
	[[nodiscard]] bool IsVisible(std::string_view id, bool providerVisible = true) const noexcept;
	[[nodiscard]] StatusbarViewSnapshot Snapshot() const;

	[[nodiscard]] static bool IsValidId(std::string_view id) noexcept;

private:
	class State final {
		friend class StatusbarViewModel;
		std::vector<StatusbarEntry> entries;
		std::set<std::string, std::less<>> hiddenIds;
	};
	platform::foundation::LockedModel<State> m_state;
};

} // namespace workbench::statusbar
