/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/activity/ActivityBarModel.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace workbench::activity {
namespace {

constexpr int kDefaultDpi = 96;

[[nodiscard]] int NonNegative(int value) noexcept
{
	return std::max(0, value);
}

} // namespace

std::wstring FormatActivityBarBadge(int number)
{
	if (number <= 0) return {};
	if (number > 999) return std::to_wstring(number / 1000) + L"K+";
	if (number > 99) return L"99+";
	return std::to_wstring(number);
}

void ActivityBarModel::SetViewContainerBadge(std::string_view id, std::optional<ActivityBarNumberBadge> badge)
{
	if (id.empty()) return;
	// Upstream hides a badge at zero or below rather than drawing "0", so a
	// non-positive count is stored as no badge at all.
	if (!badge || badge->Number() <= 0) {
		if (const auto it = m_badges.find(id); it != m_badges.end()) m_badges.erase(it);
		return;
	}
	if (const auto it = m_badges.find(id); it != m_badges.end()) {
		it->second = *badge;
		return;
	}
	m_badges.emplace(std::string(id), *badge);
}

std::optional<ActivityBarNumberBadge> ActivityBarModel::GetViewContainerBadge(std::string_view id) const
{
	const auto it = m_badges.find(id);
	return it == m_badges.end() ? std::nullopt : std::optional(it->second);
}

void ActivityBarModel::SetEntries(std::vector<ActivityBarEntry> entries, std::wstring overflowLabel)
{
	// Identity, not position, decides what survives: an extension that reconnects re-sends the
	// same container id, and the user must not lose the selected container because a different
	// extension happened to register earlier this time.
	const std::string selected(IdAt(m_selected));
	const std::string hovered(IdAt(m_hovered));
	const std::string pressed(IdAt(m_pressed));
	const std::string focused(IdAt(m_focused));

	std::erase_if(entries, [](const ActivityBarEntry& entry) { return entry.id.empty() || entry.id == kOverflowActivityId; });
	m_rendered.reserve(entries.size() + 1);
	m_overflowLabel = std::move(overflowLabel);
	m_entries = std::move(entries);
	m_bounds.assign(m_entries.size(), ActivityBarRect{});

	m_selected = ResolveInteractive(selected);
	m_hovered = ResolveInteractive(hovered);
	m_pressed = ResolveInteractive(pressed);
	m_focused = ResolveInteractive(focused);
	Reflow();
}

void ActivityBarModel::SetViewport(int widthPixels, int heightPixels, unsigned int dpi) noexcept
{
	m_widthPixels = NonNegative(widthPixels);
	m_heightPixels = NonNegative(heightPixels);
	m_dpi = dpi == 0 ? kDefaultDpi : dpi;
	Reflow();
}

void ActivityBarModel::SetViewport(int widthPixels, int heightPixels,
	ActivityBarOrientation orientation, unsigned int dpi) noexcept
{
	m_orientation = orientation;
	SetViewport(widthPixels, heightPixels, dpi);
}

void ActivityBarModel::SetOrientation(ActivityBarOrientation orientation) noexcept
{
	if (m_orientation == orientation) return;
	m_orientation = orientation;
	Reflow();
}

std::size_t ActivityBarModel::IndexOf(std::string_view id) const noexcept
{
	if (id.empty()) return kNoIndex;
	if (id == kOverflowActivityId) return HasOverflow() ? m_entries.size() : kNoIndex;
	for (std::size_t index = 0; index < m_entries.size(); ++index) {
		if (m_entries[index].id == id) return index;
	}
	return kNoIndex;
}

std::string_view ActivityBarModel::IdAt(std::size_t index) const noexcept
{
	if (HasOverflow() && index == m_entries.size()) return kOverflowActivityId;
	return index < m_entries.size() ? std::string_view(m_entries[index].id) : std::string_view{};
}

std::size_t ActivityBarModel::ResolveInteractive(std::string_view id) const noexcept
{
	const auto index = IndexOf(id);
	return IsInteractive(index) ? index : kNoIndex;
}

void ActivityBarModel::SetSelectedItem(std::string_view id) noexcept
{
	const auto index = ResolveInteractive(id);
	const auto selected = index < m_entries.size() && !m_entries[index].IsGlobalAction() ? index : kNoIndex;
	if (selected == m_selected) return;
	m_selected = selected;
	if (HasOverflow()) Reflow();
}

bool ActivityBarModel::IsDraggable(std::string_view id) const noexcept
{
	const auto index = IndexOf(id);
	return index < m_entries.size() && IsTabStop(index) && !m_entries[index].IsGlobalAction();
}

void ActivityBarModel::SetEnabled(std::string_view id, bool enabled) noexcept
{
	const auto index = IndexOf(id);
	if (index >= m_entries.size()) return;
	m_entries[index].enabled = enabled;
	ForgetUnusableStates();
	if (HasOverflow()) Reflow();
}

bool ActivityBarModel::IsEnabled(std::string_view id) const noexcept
{
	return IsInteractive(IndexOf(id));
}

void ActivityBarModel::SetItemVisible(std::string_view id, bool visible) noexcept
{
	const auto index = IndexOf(id);
	if (index >= m_entries.size() || m_entries[index].visible == visible) return;
	m_entries[index].visible = visible;
	ForgetUnusableStates();
	// A removed entry closes its gap, so every remaining entry shifts.
	Reflow();
}

bool ActivityBarModel::IsVisible(std::string_view id) const noexcept
{
	const auto index = IndexOf(id);
	return index < m_entries.size() ? m_entries[index].visible : index != kNoIndex;
}

bool ActivityBarModel::IsInteractive(std::size_t index) const noexcept
{
	if (index == m_entries.size()) return HasOverflow();
	return index < m_entries.size() && m_entries[index].enabled && m_entries[index].visible;
}

bool ActivityBarModel::IsOverflowed(std::size_t index) const noexcept
{
	return HasOverflow() && index < m_entries.size() && m_entries[index].visible && m_bounds[index].Width() == 0;
}

bool ActivityBarModel::IsTabStop(std::size_t index) const noexcept
{
	return IsInteractive(index) && !IsOverflowed(index);
}

void ActivityBarModel::ForgetUnusableStates() noexcept
{
	for (auto* state : { &m_selected, &m_hovered, &m_pressed, &m_focused }) {
		if (!IsInteractive(*state)) *state = kNoIndex;
	}
}

void ActivityBarModel::SetHoveredItem(std::string_view id) noexcept
{
	m_hovered = ResolveInteractive(id);
}

void ActivityBarModel::SetPressedItem(std::string_view id) noexcept
{
	m_pressed = ResolveInteractive(id);
}

void ActivityBarModel::SetFocusedItem(std::string_view id) noexcept
{
	const auto index = ResolveInteractive(id);
	m_focused = IsOverflowed(index) ? m_entries.size() : index;
}

ActivityBarButtonInfo ActivityBarModel::GetButton(std::size_t index) const noexcept
{
	if (HasOverflow() && index == m_entries.size()) {
		return { .id = kOverflowActivityId, .label = m_overflowLabel, .codicon = L"more",
			.bounds = m_overflowBounds, .kind = ActivityBarEntryKind::Overflow,
			.hovered = m_hovered == index, .pressed = m_pressed == index, .focused = m_focused == index };
	}
	if (index >= m_entries.size()) return {};
	const auto& entry = m_entries[index];
	return {
		.id = entry.id,
		.label = entry.label,
		.codicon = entry.codicon,
		.bounds = m_bounds[index],
		// Accounts and Manage are not ViewContainers, so they never carry one.
		.badge = entry.IsGlobalAction() ? std::nullopt : GetViewContainerBadge(entry.id),
		.kind = entry.kind,
		.selected = m_selected == index,
		.hovered = m_hovered == index,
		.pressed = m_pressed == index,
		.focused = m_focused == index,
		.enabled = entry.enabled,
		.visible = entry.visible && !IsOverflowed(index),
	};
}

std::string_view ActivityBarModel::HitTest(int x, int y) const noexcept
{
	for (std::size_t index = 0; index < m_entries.size(); ++index) {
		if (IsInteractive(index) && m_bounds[index].Contains(x, y)) return m_entries[index].id;
	}
	return m_overflowBounds.Contains(x, y) ? kOverflowActivityId : std::string_view{};
}

std::optional<std::size_t> ActivityBarModel::ContainerInsertionIndexAt(
	const int x, const int y) const noexcept
{
	if (x < 0 || y < 0 || x >= m_widthPixels || y >= m_heightPixels) return std::nullopt;
	const bool vertical = m_orientation == ActivityBarOrientation::Vertical;
	if (m_overflowBounds.Contains(x, y)) return std::nullopt;
	const int pointer = vertical ? y : x;
	// Reordering uses the full list of visible containers, including those
	// behind the menu before a selected container promoted into the last slot.
	std::size_t logicalIndex = 0;
	std::size_t lastGap = 0; // An empty bar accepts a drop at its first gap.
	for (std::size_t index = 0; index < m_entries.size(); ++index) {
		const auto& entry = m_entries[index];
		if (!entry.visible || entry.IsGlobalAction()) continue;
		const auto position = logicalIndex++;
		const auto& bounds = m_bounds[index];
		if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) continue;
		const int start = vertical ? bounds.top : bounds.left;
		const int end = vertical ? bounds.bottom : bounds.right;
		if (pointer < start + (end - start) / 2) return position;
		lastGap = position + 1;
	}
	return lastGap;
}

std::optional<ActivityBarRect> ActivityBarModel::ContainerInsertionMarker(
	const std::size_t insertionIndex) const noexcept
{
	const bool vertical = m_orientation == ActivityBarOrientation::Vertical;
	std::size_t logicalIndex = 0;
	std::optional<int> coordinate;
	for (std::size_t index = 0; index < m_entries.size(); ++index) {
		if (!m_entries[index].visible || m_entries[index].IsGlobalAction()) continue;
		const auto position = logicalIndex++;
		const auto& bounds = m_bounds[index];
		if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) continue;
		if (position == insertionIndex) {
			coordinate = vertical ? bounds.top : bounds.left;
			break;
		}
		if (position + 1 == insertionIndex) coordinate = vertical ? bounds.bottom : bounds.right;
	}
	if (!coordinate) return std::nullopt;
	const int thickness = std::max(1, ScaleDip(2, m_dpi));
	const int inset = std::max(0, ScaleDip(6, m_dpi));
	if (vertical) {
		const int top = std::clamp(*coordinate - thickness / 2, 0,
			std::max(0, m_heightPixels - thickness));
		return ActivityBarRect{ std::min(inset, m_widthPixels), top,
			std::max(std::min(inset, m_widthPixels), m_widthPixels - inset), top + thickness };
	}
	const int left = std::clamp(*coordinate - thickness / 2, 0,
		std::max(0, m_widthPixels - thickness));
	return ActivityBarRect{ left, std::min(inset, m_heightPixels), left + thickness,
		std::max(std::min(inset, m_heightPixels), m_heightPixels - inset) };
}

std::string_view ActivityBarModel::MoveFocus(int direction) noexcept
{
	if (m_entries.empty()) return {};
	if (direction == 0) return IdAt(m_focused);
	const int step = direction < 0 ? -1 : 1;
	if (!IsTabStop(m_focused)) {
		m_focused = FirstEnabled(step);
		return IdAt(m_focused);
	}

	const auto count = GetButtonCount();
	for (std::size_t offset = 1; offset <= count; ++offset) {
		// Walking backwards is walking forwards by (count - 1) steps, which keeps the
		// arithmetic unsigned and free of the wrap-around sign games a negative step needs.
		const std::size_t stride = step < 0 ? count - 1 : 1;
		const std::size_t index = (m_focused + stride * offset) % count;
		if (IsTabStop(index)) {
			m_focused = index;
			return IdAt(m_focused);
		}
	}
	m_focused = kNoIndex;
	return {};
}

std::string_view ActivityBarModel::FocusEdge(int direction) noexcept
{
	m_focused = FirstEnabled(direction < 0 ? -1 : 1);
	return IdAt(m_focused);
}

std::string_view ActivityBarModel::Invoke(std::string_view id) const noexcept
{
	const auto index = ResolveInteractive(id);
	return IdAt(index);
}

std::string_view ActivityBarModel::InvokeFocused() const noexcept
{
	return IsTabStop(m_focused) ? IdAt(m_focused) : std::string_view{};
}

int ActivityBarModel::GetPreferredWidthPixels() const noexcept
{
	return ScaleDip(kWidthDip, m_dpi);
}

int ActivityBarModel::GetPreferredHeightPixels() const noexcept
{
	return ScaleDip(m_orientation == ActivityBarOrientation::Horizontal
		? kHorizontalHeightDip : kButtonExtentDip, m_dpi);
}

int ActivityBarModel::GetPreferredExtentPixels() const noexcept
{
	return m_orientation == ActivityBarOrientation::Vertical
		? GetPreferredWidthPixels()
		: GetPreferredHeightPixels();
}

int ActivityBarModel::GetIconSizePixels() const noexcept
{
	return ScaleDip(GetIconSizeDip(), m_dpi);
}

int ActivityBarModel::GetItemFootprintPixels() const noexcept
{
	return ScaleDip(m_orientation == ActivityBarOrientation::Horizontal
		? kHorizontalItemExtentDip : kButtonExtentDip, m_dpi);
}

int ActivityBarModel::GetOuterInsetPixels() const noexcept
{
	return ScaleDip(m_orientation == ActivityBarOrientation::Horizontal
		? kHorizontalOuterInsetDip : 0, m_dpi);
}

int ActivityBarModel::ScaleDip(int dip, unsigned int dpi) noexcept
{
	const auto effectiveDpi = dpi == 0 ? kDefaultDpi : dpi;
	const auto scaled = (static_cast<std::int64_t>(NonNegative(dip)) * effectiveDpi + kDefaultDpi / 2) / kDefaultDpi;
	return static_cast<int>(std::min<std::int64_t>(scaled, std::numeric_limits<int>::max()));
}

std::size_t ActivityBarModel::FirstEnabled(int direction) const noexcept
{
	if (direction < 0) {
		for (std::size_t index = GetButtonCount(); index-- > 0;) {
			if (IsTabStop(index)) return index;
		}
	} else {
		for (std::size_t index = 0; index < GetButtonCount(); ++index) {
			if (IsTabStop(index)) return index;
		}
	}
	return kNoIndex;
}

void ActivityBarModel::Reflow() noexcept
{
	const bool vertical = m_orientation == ActivityBarOrientation::Vertical;
	const int slot = GetItemFootprintPixels();
	const int crossExtent = vertical
		? std::min(m_widthPixels, GetPreferredWidthPixels())
		: std::min(m_heightPixels, GetPreferredHeightPixels());
	const int axisExtent = vertical ? m_heightPixels : m_widthPixels;
	const int outerInset = GetOuterInsetPixels();
	// Horizontal composite bars leave an inset at each end. Clamp the usable
	// interval for narrow clients so no button rectangle can escape the client.
	const int contentStart = vertical ? 0 : std::min(outerInset, axisExtent);
	const int contentEnd = vertical
		? axisExtent
		: std::max(contentStart, axisExtent - outerInset);
	// Reserve a complete action for the overflow menu. The selected ViewContainer
	// takes the last ordinary slot if it would otherwise be in that menu.
	m_rendered.clear();
	m_overflowBounds = {};
	std::size_t globalVisible = 0, visible = 0;
	for (const auto& entry : m_entries) {
		if (!entry.visible) continue;
		++visible;
		if (vertical && entry.IsGlobalAction()) ++globalVisible;
	}
	const int available = contentEnd - contentStart;
	const auto capacity = static_cast<std::size_t>(available / std::max(1, slot));
	std::size_t normalLimit = visible;
	if (!vertical && visible > capacity && available > 0) {
		normalLimit = capacity > 0 ? capacity - 1 : 0;
		const int left = contentStart + static_cast<int>(normalLimit) * slot;
		m_overflowBounds = { left, 0, left + std::min(slot, available), crossExtent };
	}
	const auto globalExtent64 = static_cast<std::int64_t>(slot) * globalVisible;
	const int containerAxisEnd = vertical
		? static_cast<int>(std::max<std::int64_t>(
			0, static_cast<std::int64_t>(axisExtent) - globalExtent64))
		: contentEnd;

	std::size_t normalSlot = 0;
	std::size_t globalSlot = 0;
	for (std::size_t index = 0; index < m_entries.size(); ++index) {
		if (!m_entries[index].visible) {
			m_bounds[index] = {};
			continue;
		}
		const bool reserveSelected = index < m_selected && m_selected != kNoIndex;
		if (HasOverflow() && normalSlot + reserveSelected >= normalLimit) {
			m_bounds[index] = {};
			continue;
		}
		m_rendered.push_back(index);
		if (vertical && m_entries[index].IsGlobalAction()) {
			const auto fromBottom = static_cast<std::int64_t>(globalVisible - globalSlot) * slot;
			++globalSlot;
			const int top = static_cast<int>(std::max<std::int64_t>(
				0, static_cast<std::int64_t>(axisExtent) - fromBottom));
			const int end = std::min(axisExtent, top + slot);
			m_bounds[index] = { 0, top, crossExtent, std::max(top, end) };
			continue;
		}
		const auto axisStart64 = static_cast<std::int64_t>(vertical ? 0 : contentStart)
			+ static_cast<std::int64_t>(slot) * normalSlot;
		++normalSlot;
		const int axisStart = static_cast<int>(std::min<std::int64_t>(
			axisStart64, containerAxisEnd));
		const int axisEnd = std::min(containerAxisEnd, static_cast<int>(std::min<std::int64_t>(
			axisStart64 + slot, std::numeric_limits<int>::max())));
		if (vertical) {
			m_bounds[index] = { 0, axisStart, crossExtent, std::max(axisStart, axisEnd) };
		} else {
			m_bounds[index] = { axisStart, 0, std::max(axisStart, axisEnd), crossExtent };
		}
	}
	if (HasOverflow()) m_rendered.push_back(m_entries.size());
	if (!IsTabStop(m_hovered)) m_hovered = kNoIndex;
	if (!IsTabStop(m_pressed)) m_pressed = kNoIndex;
	if (IsOverflowed(m_focused)) m_focused = m_entries.size();
	else if (m_focused == m_entries.size() && !HasOverflow()) {
		m_focused = IsTabStop(m_selected) ? m_selected : FirstEnabled(-1);
	}
}

} // namespace workbench::activity
