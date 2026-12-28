/*! @file
	@brief Pure layout for document-tab actions.
*/
/*
	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_DOCUMENTTABACTIONLAYOUT_H_
#define SAKURA_DOCUMENTTABACTIONLAYOUT_H_
#pragma once

#include <algorithm>
#include <cstdint>

namespace tabbar {

struct ActionRect {
	const int left = 0;
	const int top = 0;
	const int right = 0;
	const int bottom = 0;

	[[nodiscard]] constexpr bool IsEmpty() const noexcept
	{
		return left >= right || top >= bottom;
	}

	[[nodiscard]] constexpr bool Contains(int x, int y) const noexcept
	{
		return !IsEmpty() && x >= left && x < right && y >= top && y < bottom;
	}

	[[nodiscard]] constexpr int Width() const noexcept
	{
		return (std::max)(0, right - left);
	}

	[[nodiscard]] constexpr int Height() const noexcept
	{
		return (std::max)(0, bottom - top);
	}
};

enum class DocumentTabAction {
	None,
	MarkdownPreview,
	TabList,
	Close,
};

struct DocumentTabActionLayout {
	const ActionRect preview;
	const ActionRect list;
	const ActionRect close;
	const int tabControlRight = 0;
	const int reservedRight = 0;
};

struct DocumentTabContentLayout {
	const ActionRect icon;
	const ActionRect text;
	const ActionRect close;
};

enum class DocumentTabActionVisualState {
	Normal,
	Hovered,
	Pressed,
};

/*!
	@brief The action the document tab's preview button actually invokes

	This is deliberately not markdown.showPreviewToSide. That upstream command
	opens the preview in a side editor group, and this shell has no second
	EditorGroup: the button toggles the Sakura-owned sibling preview pane
	(F_TOGGLE_MARKDOWN_PREVIEW / MarkdownPreviewCommandState::ToggleNativeSibling).
	Declaring the VS Code id here would alias a different concept, so the action
	carries a sakura.* id until real multiple editor groups exist.
*/
inline constexpr wchar_t kMarkdownPreviewCommandId[] = L"sakura.toggleMarkdownSiblingPreview";
inline constexpr wchar_t kMarkdownPreviewCodiconId[] = L"open-preview";

[[nodiscard]] constexpr int ScaleDocumentTabDip(int dip, unsigned int dpi) noexcept
{
	const auto effectiveDpi = dpi == 0 ? 96U : dpi;
	const auto scaled = static_cast<std::int64_t>(dip) * effectiveDpi;
	return static_cast<int>((scaled + 48) / 96);
}

//! VS Code's first editor tab starts at the editor-part content edge. Keeping
//! a legacy host inset exposes an unpainted vertical strip before that tab.
[[nodiscard]] constexpr int CalculateDocumentTabControlLeftInset() noexcept
{
	return 0;
}

[[nodiscard]] constexpr int CalculateDocumentTabItemWidth(
	int availableWidth, int itemCount, int configuredMinimum, int configuredMaximum) noexcept
{
	if (itemCount <= 0) return 0;
	const int minimum = (std::max)(1, configuredMinimum);
	const int maximum = (std::max)(minimum, configuredMaximum);
	const int evenlyDistributed = (std::max)(0, availableWidth - 8) / itemCount;
	return (std::clamp)(evenlyDistributed, minimum, maximum);
}

// The native variable-width tab control measures the caption and image, then
// adds this value to both sides. Keep that measurement in lockstep with the
// owner-drawn 8/4-DIP content rhythm so a close affordance never steals space
// from a caption that otherwise fits.
[[nodiscard]] constexpr int CalculateDocumentTabNativeHorizontalPaddingDip(
	bool showIcon, bool reserveClose) noexcept
{
	constexpr int leading = 8;
	constexpr int icon = 16;
	constexpr int iconGap = 4;
	constexpr int trailing = 8;
	constexpr int closeGap = 4;
	constexpr int closeTarget = 24;
	constexpr int closeTrailing = 4;
	const int ownerDrawNonText = leading + (showIcon ? icon + iconGap : 0)
		+ (reserveClose ? closeGap + closeTarget + closeTrailing : trailing);
	const int nativeImageWidth = showIcon ? icon : 0;
	return (ownerDrawNonText - nativeImageWidth + 1) / 2;
}

[[nodiscard]] constexpr DocumentTabActionVisualState ResolveDocumentTabActionVisualState(
	bool highlighted, bool captured, bool captureOwned) noexcept
{
	if (highlighted && captured && captureOwned) return DocumentTabActionVisualState::Pressed;
	if (highlighted) return DocumentTabActionVisualState::Hovered;
	return DocumentTabActionVisualState::Normal;
}

namespace detail {

[[nodiscard]] constexpr ActionRect PlaceDocumentTabAction(
	int clientLeft, int clientTop, int clientBottom, int right, int width, int topInset) noexcept
{
	const int top = clientTop + topInset;
	if (width <= 0 || right - width < clientLeft || top + width > clientBottom) {
		return { clientLeft, clientTop, clientLeft, clientTop };
	}
	return { right - width, top, right, top + width };
}

} // namespace detail

// Actions use 24-DIP hit targets around 16-DIP glyphs, with a 4-DIP rhythm.
[[nodiscard]] constexpr DocumentTabActionLayout CalculateDocumentTabActionLayout(
	int clientLeft, int clientTop, int clientRight, int clientBottom,
	unsigned int dpi, bool showMarkdownPreview, bool showCloseAll, int sizeBoxWidth = 0) noexcept
{
	clientRight = (std::max)(clientLeft, clientRight);
	clientBottom = (std::max)(clientTop, clientBottom);
	sizeBoxWidth = (std::max)(0, sizeBoxWidth);

	const int button = ScaleDocumentTabDip(24, dpi);
	const int gap = ScaleDocumentTabDip(4, dpi);
	const int outerRight = ScaleDocumentTabDip(4, dpi);
	const int topInset = ScaleDocumentTabDip(4, dpi);
	const int actionCount = 1 + (showMarkdownPreview ? 1 : 0) + (showCloseAll ? 1 : 0);
	const int margin = outerRight * 2 + actionCount * button + (actionCount - 1) * gap;
	const int actionRight = (std::max)(clientLeft, clientRight - sizeBoxWidth);

	const int tabsRight = (std::clamp)(actionRight - margin, clientLeft, clientRight);
	const ActionRect hidden{ clientLeft, clientTop, clientLeft, clientTop };
	const auto place = [&](int right) {
		return detail::PlaceDocumentTabAction(clientLeft, clientTop, clientBottom, right, button, topInset);
	};
	const int closeRight = actionRight - outerRight;
	const int listRight = closeRight - (showCloseAll ? button + gap : 0);
	return {
		showMarkdownPreview ? place(listRight - button - gap) : hidden,
		place(listRight),
		showCloseAll ? place(closeRight) : hidden,
		tabsRight,
		clientRight - tabsRight,
	};
}

[[nodiscard]] constexpr ActionRect CalculateDocumentTabActionGlyphBounds(
	const ActionRect& action, unsigned int dpi) noexcept
{
	if (action.IsEmpty()) return { action.left, action.top, action.left, action.top };
	const int glyph = ScaleDocumentTabDip(16, dpi);
	const int width = (std::min)(glyph, action.Width());
	const int height = (std::min)(glyph, action.Height());
	const int left = action.left + (action.Width() - width) / 2;
	const int top = action.top + (action.Height() - height) / 2;
	return { left, top, left + width, top + height };
}

[[nodiscard]] constexpr DocumentTabContentLayout CalculateDocumentTabContentLayout(
	const ActionRect& tab, unsigned int dpi, bool showIcon, bool showClose) noexcept
{
	if (tab.IsEmpty()) {
		const ActionRect empty{ tab.left, tab.top, tab.left, tab.top };
		return { empty, empty, empty };
	}

	const int leading = ScaleDocumentTabDip(8, dpi);
	const int trailing = ScaleDocumentTabDip(8, dpi);
	const int gap = ScaleDocumentTabDip(4, dpi);
	const int iconSize = ScaleDocumentTabDip(16, dpi);
	const int closeSize = ScaleDocumentTabDip(24, dpi);
	const int closeTrailing = ScaleDocumentTabDip(4, dpi);

	const auto close = [&]() -> ActionRect {
		if (!showClose) return { tab.right, tab.top, tab.right, tab.top };
		const int right = (std::max)(tab.left, tab.right - closeTrailing);
		const int left = (std::max)(tab.left, right - closeSize);
		const int height = (std::min)(closeSize, tab.Height());
		const int top = tab.top + (tab.Height() - height) / 2;
		return { left, top, right, top + height };
	}();
	const int textRight = (std::max)(tab.left, showClose ? close.left - gap : tab.right - trailing);
	const int contentLeft = (std::min)(textRight, tab.left + leading);
	const bool fitsIcon = showIcon && contentLeft + iconSize + gap <= textRight;
	const int iconHeight = (std::min)(iconSize, tab.Height());
	const int iconTop = tab.top + (tab.Height() - iconHeight) / 2;
	const ActionRect icon = fitsIcon
		? ActionRect{ contentLeft, iconTop, contentLeft + iconSize, iconTop + iconHeight }
		: ActionRect{ contentLeft, tab.top, contentLeft, tab.top };
	const int textLeft = fitsIcon ? icon.right + gap : contentLeft;
	return { icon, { textLeft, tab.top, textRight, tab.bottom }, close };
}

[[nodiscard]] constexpr DocumentTabAction HitTestDocumentTabAction(
	const DocumentTabActionLayout& layout, int x, int y) noexcept
{
	if (layout.preview.Contains(x, y)) return DocumentTabAction::MarkdownPreview;
	if (layout.list.Contains(x, y)) return DocumentTabAction::TabList;
	if (layout.close.Contains(x, y)) return DocumentTabAction::Close;
	return DocumentTabAction::None;
}

} // namespace tabbar

#endif // SAKURA_DOCUMENTTABACTIONLAYOUT_H_
