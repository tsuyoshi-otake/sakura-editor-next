/*! @file
	@brief Native quick-pick and input-box value types
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class EQuickInputKind { QuickPick, InputBox };
enum class EQuickInputState { Accepted, Cancelled, HostLost, Overloaded };

struct SQuickPickItem {
	const std::size_t sourceIndex = 0;
	const std::wstring label;
	const std::wstring description;
	const std::wstring detail;
	const bool picked = false;
};

//! One modal invocation owns all labels and input text through WM_NCDESTROY.
//! Only a picker can request multiple answers, only a text box can mask input.
class SQuickInputRequest final {
public:
	[[nodiscard]] static SQuickInputRequest QuickPick(std::wstring_view title, std::wstring_view cue,
		std::vector<SQuickPickItem> choices, bool multiple = false)
	{
		return SQuickInputRequest(title, cue, std::move(choices), multiple);
	}

	[[nodiscard]] static SQuickInputRequest InputBox(std::wstring_view title, std::wstring_view cue,
		std::wstring_view value = {}, bool password = false)
	{
		return SQuickInputRequest(title, cue, value, password);
	}

	[[nodiscard]] bool IsPicker() const noexcept { return m_kind == EQuickInputKind::QuickPick; }
	[[nodiscard]] const auto& Title() const noexcept { return m_title; }
	[[nodiscard]] const auto& Placeholder() const noexcept { return m_placeholder; }
	[[nodiscard]] const auto& Value() const noexcept { return m_value; }
	[[nodiscard]] bool CanPickMany() const noexcept { return m_multiple; }
	[[nodiscard]] bool Password() const noexcept { return m_password; }
	[[nodiscard]] const auto& Items() const noexcept { return m_items; }

private:
	SQuickInputRequest(std::wstring_view title, std::wstring_view cue, std::vector<SQuickPickItem> choices, bool multiple)
		: m_kind(EQuickInputKind::QuickPick), m_title(title), m_placeholder(cue),
		  m_multiple(multiple), m_items(std::move(choices)) {}
	SQuickInputRequest(std::wstring_view title, std::wstring_view cue, std::wstring_view value, bool password)
		: m_kind(EQuickInputKind::InputBox), m_title(title), m_placeholder(cue), m_value(value), m_password(password) {}

	EQuickInputKind m_kind;
	std::wstring m_title;
	std::wstring m_placeholder;
	std::wstring m_value;
	bool m_multiple = false;
	bool m_password = false;
	std::vector<SQuickPickItem> m_items;
};

//! An accepted empty string or empty multi-selection is distinct from cancellation.
class SQuickInputCompletion final {
public:
	[[nodiscard]] static SQuickInputCompletion Cancelled() noexcept { return SQuickInputCompletion(EQuickInputState::Cancelled); }
	[[nodiscard]] static SQuickInputCompletion HostLost() noexcept { return SQuickInputCompletion(EQuickInputState::HostLost); }
	[[nodiscard]] static SQuickInputCompletion Overloaded() noexcept { return SQuickInputCompletion(EQuickInputState::Overloaded); }
	[[nodiscard]] static SQuickInputCompletion Picked(std::vector<std::size_t> indices) noexcept
	{
		return SQuickInputCompletion(std::move(indices));
	}
	[[nodiscard]] static SQuickInputCompletion Entered(std::wstring value) noexcept
	{
		return SQuickInputCompletion(std::move(value));
	}

	[[nodiscard]] EQuickInputState State() const noexcept { return m_state; }
	[[nodiscard]] const auto& SelectedIndices() const noexcept { return m_indices; }
	[[nodiscard]] std::optional<std::size_t> SingleSelection() const noexcept
	{
		if (m_indices.size() != 1) return std::nullopt;
		return m_indices.front();
	}
	[[nodiscard]] std::optional<std::wstring> TakeText() && noexcept { return std::move(m_value); }

private:
	explicit SQuickInputCompletion(EQuickInputState state) noexcept : m_state(state) {}
	explicit SQuickInputCompletion(std::vector<std::size_t> indices) noexcept
		: m_state(EQuickInputState::Accepted), m_indices(std::move(indices)) {}
	explicit SQuickInputCompletion(std::wstring value) noexcept
		: m_state(EQuickInputState::Accepted), m_value(std::move(value)) {}

	EQuickInputState m_state;
	std::vector<std::size_t> m_indices;
	std::optional<std::wstring> m_value;
};
