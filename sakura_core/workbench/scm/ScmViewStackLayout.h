/*! @file
 * @brief Pure geometry and capability state for the native Source Control View stack.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <cstdint>

namespace workbench::scm {

//! The native multiline EDIT formatting inset corresponding to VS Code's SCM
//! input content padding.
inline constexpr int kScmInputPaddingDip = 4;
inline constexpr int kScmInputMinimumHeightDip = 26;
inline constexpr int kScmInputBorderDip = 1;

//! Whether the Graph view has a history snapshot to render.  Keeping this a
//! typed state prevents "the history could not be read" from being rendered as
//! "this repository has no commits".
enum class EScmGraphPresentationStatus : std::uint8_t {
	//! No history has been read yet, or reading it failed.  The frame shows a
	//! message instead of an empty list, because an empty list would be a claim.
	Unavailable,
	Available,
};

//! Presentation contract for the `workbench.scm.history` frame.
class ScmGraphPresentation final {
public:
	constexpr ScmGraphPresentation() = default;
	constexpr explicit ScmGraphPresentation(EScmGraphPresentationStatus status) noexcept : m_status(status) {}
	[[nodiscard]] constexpr EScmGraphPresentationStatus Status() const noexcept { return m_status; }

	[[nodiscard]] constexpr bool IsInteractive() const noexcept
	{
		switch (m_status) {
		case EScmGraphPresentationStatus::Unavailable: return false;
		case EScmGraphPresentationStatus::Available: return true;
		}
		return false;
	}

	//! A Graph View belongs to a Source Control provider.  The native host has no
	//! history-provider capability yet, but it can show the requested frame only
	//! while an actual repository provider is present.
	[[nodiscard]] constexpr bool ShouldRenderFrameForProvider(bool repositoryAvailable) const noexcept
	{
		return repositoryAvailable;
	}

	[[nodiscard]] constexpr bool operator==(const ScmGraphPresentation& other) const noexcept { return m_status == other.m_status; }

private:
	EScmGraphPresentationStatus m_status{ EScmGraphPresentationStatus::Unavailable };
};

//! One vertical span in a View stack.  Empty spans are valid when the host is
//! shorter than its chrome; consumers must then simply avoid drawing them.
struct ScmVerticalBounds final {
	const int top{};
	const int bottom{};

	[[nodiscard]] constexpr bool Empty() const noexcept { return bottom <= top; }
	[[nodiscard]] constexpr bool operator==(const ScmVerticalBounds& other) const
	{
		return top == other.top && bottom == other.bottom;
	}
};

//! Client-relative formatting rectangle for the real multiline SCM EDIT.  A
//! multiline control supports EM_SETRECTNP, so unlike Search and Quick Input it
//! keeps the full painted HWND and centers its first line with equal padding.
struct ScmInputFormattingBounds final {
	const int left{};
	const int top{};
	const int right{};
	const int bottom{};

	[[nodiscard]] constexpr bool operator==(const ScmInputFormattingBounds& other) const
	{
		return left == other.left && top == other.top
			&& right == other.right && bottom == other.bottom;
	}
};

//! Geometry for the painted SCM input frame, its native multiline EDIT child,
//! and the child's formatting rectangle.  The frame shares Search's 26-DIP
//! minimum while extra commit lines grow the control by the measured line height.
struct ScmInputGeometry final {
	const int frameHeight{};
	const ScmInputFormattingBounds editor{};
	const ScmInputFormattingBounds formatting{};

	[[nodiscard]] constexpr bool operator==(const ScmInputGeometry& other) const
	{
		return frameHeight == other.frameHeight && editor == other.editor
			&& formatting == other.formatting;
	}
};

[[nodiscard]] constexpr int ScaleScmInputDip(int value, unsigned int dpi) noexcept
{
	const unsigned int effectiveDpi = dpi == 0 ? 96U : dpi;
	return std::max(0, (value * static_cast<int>(effectiveDpi) + 48) / 96);
}

[[nodiscard]] constexpr ScmInputGeometry BuildScmInputGeometry(
	int width,
	int lineHeight,
	int lineCount,
	unsigned int dpi) noexcept
{
	const int pad = ScaleScmInputDip(kScmInputPaddingDip, dpi);
	const int border = ScaleScmInputDip(kScmInputBorderDip, dpi);
	const int boundedWidth = std::max(0, width);
	const int contentHeight = std::max(1, lineHeight) * std::max(1, lineCount);
	const int frameHeight = std::max(
		ScaleScmInputDip(kScmInputMinimumHeightDip, dpi), contentHeight + 2 * pad);
	const int editorWidth = std::max(0, boundedWidth - 2 * border);
	const int editorHeight = std::max(0, frameHeight - 2 * border);
	const int verticalSlack = std::max(0, frameHeight - contentHeight);
	const int outerTop = verticalSlack / 2;
	const int outerBottom = verticalSlack - outerTop;
	const int horizontalFormattingInset = std::max(0, pad - border);
	const int formattingTop = std::max(0, outerTop - border);
	const int formattingBottomInset = std::max(0, outerBottom - border);
	return {
		.frameHeight = frameHeight,
		.editor = {
			.left = border,
			.top = border,
			.right = std::max(border, boundedWidth - border),
			.bottom = std::max(border, frameHeight - border),
		},
		.formatting = {
			.left = horizontalFormattingInset,
			.top = formattingTop,
			.right = std::max(horizontalFormattingInset,
				editorWidth - horizontalFormattingInset),
			.bottom = std::max(formattingTop,
				editorHeight - formattingBottomInset),
		},
	};
}

//! Scaled native measurements fed into the pure View-stack projection.
struct ScmViewStackMeasurements final {
	const int clientTop{};
	const int clientBottom{};
	const int viewHeaderHeight{};
	const int repositoryRowHeight{};
	const int inputOuterMargin{};
	const int inputHeight{};
	//! `.scm-editor > .scm-editor-action-button`: the Commit button rendered
	//! directly under the input, or zero when the provider contributes none.
	const int actionButtonHeight{};
	const int graphBodyHeight{};
	//! The sash's own hit height, split evenly across the boundary it straddles.
	const int sashHeight{};
	//! The smallest Changes body the Graph is allowed to squeeze it to while it
	//! grows, so a drag can never leave the change list with no rows at all.
	const int minimumBodyHeight{};
	const bool repositoriesVisible{};
	//! A collapsed section keeps its header and gives up its whole body, which is
	//! upstream's own collapsed pane: the twistie is still there to reopen it.
	const bool repositoriesCollapsed{};
	const bool changesCollapsed{};
	const bool graphCollapsed{};
	//! A sole Changes view is merged into its Source Control container upstream,
	//! so its own pane header is not drawn or allocated.
	const bool changesHeaderVisible{ true };
	const bool inputVisible{};
	const bool actionButtonVisible{};
	const bool graphVisible{};

	[[nodiscard]] constexpr bool operator==(const ScmViewStackMeasurements& other) const
	{
		return clientTop == other.clientTop && clientBottom == other.clientBottom
			&& viewHeaderHeight == other.viewHeaderHeight && repositoryRowHeight == other.repositoryRowHeight
			&& inputOuterMargin == other.inputOuterMargin && inputHeight == other.inputHeight
			&& actionButtonHeight == other.actionButtonHeight && graphBodyHeight == other.graphBodyHeight
			&& sashHeight == other.sashHeight && minimumBodyHeight == other.minimumBodyHeight
			&& repositoriesVisible == other.repositoriesVisible && repositoriesCollapsed == other.repositoriesCollapsed
			&& changesCollapsed == other.changesCollapsed && graphCollapsed == other.graphCollapsed
			&& changesHeaderVisible == other.changesHeaderVisible && inputVisible == other.inputVisible
			&& actionButtonVisible == other.actionButtonVisible && graphVisible == other.graphVisible;
	}
};

//! The three sibling SCM views projected into the single native SCM HWND.
struct ScmViewStackLayout final {
	const ScmVerticalBounds repositoriesHeader;
	const ScmVerticalBounds repositoryRow;
	const ScmVerticalBounds changesHeader;
	const ScmVerticalBounds input;
	const ScmVerticalBounds actionButton;
	const ScmVerticalBounds changesBody;
	const ScmVerticalBounds graphHeader;
	const ScmVerticalBounds graphBody;
	//! The drag handle between the Changes body and the Graph section. It is an
	//! overlay, exactly as upstream's 4px `.monaco-sash` is: it consumes no space
	//! and sits across the boundary rather than beside it.
	const ScmVerticalBounds sash;

	[[nodiscard]] constexpr bool operator==(const ScmViewStackLayout& other) const
	{
		return repositoriesHeader == other.repositoriesHeader && repositoryRow == other.repositoryRow
			&& changesHeader == other.changesHeader && input == other.input
			&& actionButton == other.actionButton && changesBody == other.changesBody
			&& graphHeader == other.graphHeader && graphBody == other.graphBody
			&& sash == other.sash;
	}
};

//! Builds the non-overlapping vertical layout for Repositories, Changes, and
//! Graph.  The Graph frame reserves its own lower area before the Changes list
//! / welcome body is handed to a child HWND, so the two can never overpaint.
[[nodiscard]] constexpr ScmViewStackLayout BuildScmViewStackLayout(
	ScmViewStackMeasurements measurements) noexcept
{
	const int clientTop = measurements.clientTop;
	const int clientBottom = std::max(clientTop, measurements.clientBottom);
	const int headerHeight = std::max(0, measurements.viewHeaderHeight);
	const int repositoryRowHeight = std::max(0, measurements.repositoryRowHeight);
	const int inputOuterMargin = std::max(0, measurements.inputOuterMargin);
	const int inputHeight = std::max(0, measurements.inputHeight);
	const int actionButtonHeight = std::max(0, measurements.actionButtonHeight);
	const int graphBodyHeight = std::max(0, measurements.graphBodyHeight);

	int cursor = clientTop;
	const auto consume = [&cursor, clientBottom](int height) constexpr {
		const int top = cursor;
		cursor = std::min(clientBottom, cursor + std::max(0, height));
		return ScmVerticalBounds{ top, cursor };
	};

	const auto repositoriesHeader = measurements.repositoriesVisible ? consume(headerHeight) : ScmVerticalBounds{};
	const auto repositoryRow = measurements.repositoriesVisible
		? consume(measurements.repositoriesCollapsed ? 0 : repositoryRowHeight) : ScmVerticalBounds{};
	const auto changesHeader = consume(measurements.changesHeaderVisible ? headerHeight : 0);
	// The commit box and its button belong to the Changes section. A collapsed
	// section reserves neither the controls nor their associated margins.
	const bool changesOpen = !measurements.changesCollapsed;
	const bool showInput = changesOpen && measurements.inputVisible;
	const bool showButton = changesOpen && measurements.actionButtonVisible;
	if (showInput) (void)consume(inputOuterMargin);
	const auto input = consume(showInput ? inputHeight : 0);
	if (showInput) (void)consume(inputOuterMargin);
	const auto actionButton = consume(showButton ? actionButtonHeight : 0);
	if (showButton) (void)consume(inputOuterMargin);

	const int available = std::max(0, clientBottom - cursor);
	int graphReserve = 0;
	if (measurements.graphVisible) {
		if (measurements.graphCollapsed) {
			graphReserve = std::min(available, headerHeight);
		} else if (!changesOpen) {
			// With the Changes section closed there is no body to protect, so the
			// Graph takes what is left instead of holding a gap open below itself.
			graphReserve = available;
		} else {
			const int minimumBody = std::max(0, measurements.minimumBodyHeight);
			const int largest = std::max(0, available - minimumBody);
			graphReserve = std::min(largest, headerHeight + graphBodyHeight);
			// The header alone still fits even where the body would not, because a
			// section with no header cannot be reopened.
			graphReserve = std::max(graphReserve, std::min(available, headerHeight));
		}
	}
	const int graphTop = clientBottom - graphReserve;
	const auto graphHeader = measurements.graphVisible
		? ScmVerticalBounds{ graphTop, std::min(clientBottom, graphTop + headerHeight) }
		: ScmVerticalBounds{};
	const auto graphBody = measurements.graphVisible
		? ScmVerticalBounds{ graphHeader.bottom, measurements.graphCollapsed ? graphHeader.bottom : clientBottom }
		: ScmVerticalBounds{};
	// A collapsed Graph has no height to drag. A hidden Graph has no boundary.
	const int sashHeight = std::max(0, measurements.sashHeight);
	const auto sash = measurements.graphVisible && !measurements.graphCollapsed && changesOpen
		? ScmVerticalBounds{ graphTop - sashHeight / 2, graphTop + (sashHeight - sashHeight / 2) }
		: ScmVerticalBounds{};
	return {
		.repositoriesHeader = repositoriesHeader, .repositoryRow = repositoryRow,
		.changesHeader = changesHeader, .input = input, .actionButton = actionButton,
		.changesBody = { cursor, graphTop }, .graphHeader = graphHeader, .graphBody = graphBody, .sash = sash,
	};
}

} // namespace workbench::scm
