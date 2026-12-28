/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace minimap {

enum class Side : std::uint8_t {
	Right,
	Left,
};

enum class Size : std::uint8_t {
	Proportional,
	Fill,
	Fit,
};

enum class ShowSlider : std::uint8_t {
	Always,
	MouseOver,
};

enum class AutoHide : std::uint8_t {
	None,
	MouseOver,
	Scroll,
};

//! Commands exposed by VS Code's minimap context menu. Keeping the command
//! model independent from HMENU lets paint, configuration, and tests share one
//! authoritative state transition.
enum class ContextCommand : std::uint8_t {
	ToggleEnabled,
	ToggleRenderCharacters,
	SizeProportional,
	SizeFill,
	SizeFit,
	SliderMouseOver,
	SliderAlways,
	SideRight,
	SideLeft,
};

//! The supported native projection of VS Code's editor.minimap settings.
class Options final {
public:
	// Parsed in one pass while the workbench settings snapshot is alive.
	struct Settings final {
		const bool enabled = true;
		const std::wstring_view autohide{};
		const std::wstring_view side{};
		const std::wstring_view size{};
		const std::wstring_view showSlider{};
		const bool renderCharacters = true;
		const std::int64_t maxColumn = 120;
		const std::int64_t scale = 1;
	};

	[[nodiscard]] static constexpr Options FromSettings(const Settings& settings) noexcept
	{
		Options result;
		result.enabled = settings.enabled;
		if (settings.autohide == L"mouseover") result.autohide = AutoHide::MouseOver;
		else if (settings.autohide == L"scroll") result.autohide = AutoHide::Scroll;
		if (settings.side == L"left") result.side = Side::Left;
		if (settings.size == L"fill") result.size = Size::Fill;
		else if (settings.size == L"fit") result.size = Size::Fit;
		if (settings.showSlider == L"always") result.showSlider = ShowSlider::Always;
		result.renderCharacters = settings.renderCharacters;
		result.maxColumn = static_cast<int>(std::clamp<std::int64_t>(settings.maxColumn, 1, 10000));
		result.scale = static_cast<int>(std::clamp<std::int64_t>(settings.scale, 1, 3));
		return result;
	}

	[[nodiscard]] constexpr bool Enabled() const noexcept { return enabled; }
	[[nodiscard]] constexpr AutoHide AutoHideMode() const noexcept { return autohide; }
	[[nodiscard]] constexpr Side Placement() const noexcept { return side; }
	[[nodiscard]] constexpr Size Sizing() const noexcept { return size; }
	[[nodiscard]] constexpr ShowSlider SliderVisibility() const noexcept { return showSlider; }
	[[nodiscard]] constexpr bool RenderCharacters() const noexcept { return renderCharacters; }
	[[nodiscard]] constexpr int MaxColumn() const noexcept { return maxColumn; }
	[[nodiscard]] constexpr int Scale() const noexcept { return scale; }

	[[nodiscard]] constexpr bool HasSamePaneLayout(const Options& other) const noexcept
	{
		return enabled == other.enabled && side == other.side
			&& maxColumn == other.maxColumn && scale == other.scale;
	}

private:
	// Settings equality also includes the composition-only switches.
	[[nodiscard]] friend constexpr bool operator==(const Options&, const Options&) noexcept = default;
	friend constexpr Options ApplyContextCommand(Options options, ContextCommand command) noexcept;

	bool enabled = true;
	AutoHide autohide = AutoHide::None;
	Side side = Side::Right;
	Size size = Size::Proportional;
	ShowSlider showSlider = ShowSlider::MouseOver;
	bool renderCharacters = true;
	int maxColumn = 120;
	int scale = 1;
};

[[nodiscard]] constexpr Options ApplyContextCommand(
	Options options, ContextCommand command) noexcept
{
	switch (command) {
	case ContextCommand::ToggleEnabled:
		options.enabled = !options.enabled;
		break;
	case ContextCommand::ToggleRenderCharacters:
		options.renderCharacters = !options.renderCharacters;
		break;
	case ContextCommand::SizeProportional:
		options.size = Size::Proportional;
		break;
	case ContextCommand::SizeFill:
		options.size = Size::Fill;
		break;
	case ContextCommand::SizeFit:
		options.size = Size::Fit;
		break;
	case ContextCommand::SliderMouseOver:
		options.showSlider = ShowSlider::MouseOver;
		break;
	case ContextCommand::SliderAlways:
		options.showSlider = ShowSlider::Always;
		break;
	case ContextCommand::SideRight:
		options.side = Side::Right;
		break;
	case ContextCommand::SideLeft:
		options.side = Side::Left;
		break;
	}
	return options;
}

//! Only these settings alter the retained overview raster. Slider visibility,
//! side, enabled, and autohide affect composition or workbench layout instead.
[[nodiscard]] constexpr bool HasSameOverviewRendering(
	const Options& left, const Options& right) noexcept
{
	return left.Sizing() == right.Sizing()
		&& left.RenderCharacters() == right.RenderCharacters()
		&& left.MaxColumn() == right.MaxColumn()
		&& left.Scale() == right.Scale();
}

[[nodiscard]] constexpr int LineToPixel(std::int64_t line, std::int64_t lineCount, int height) noexcept
{
	if (lineCount <= 0 || height <= 0) return 0;
	line = std::clamp<std::int64_t>(line, 0, lineCount);
	return static_cast<int>((line * height) / lineCount);
}

[[nodiscard]] constexpr std::int64_t PixelToLine(int pixel, std::int64_t lineCount, int height) noexcept
{
	if (lineCount <= 0 || height <= 0) return 0;
	pixel = std::clamp(pixel, 0, height - 1);
	return std::min<std::int64_t>(lineCount - 1,
		(static_cast<std::int64_t>(pixel) * lineCount) / height);
}

struct ViewportPixels {
	const int top = 0;
	const int bottom = 0;

	[[nodiscard]] constexpr int Height() const noexcept { return bottom - top; }

private:
	[[nodiscard]] friend constexpr bool operator==(const ViewportPixels&, const ViewportPixels&) noexcept = default;
};

[[nodiscard]] constexpr ViewportPixels ViewportToPixels(std::int64_t topLine, std::int64_t bottomLine,
	std::int64_t lineCount, int height) noexcept
{
	if (lineCount <= 0 || height <= 0) return {};
	int top = LineToPixel(topLine, lineCount, height);
	int bottom = LineToPixel(bottomLine, lineCount, height);
	if (bottom <= top) bottom = std::min(height, top + 1);
	return { top, bottom };
}

struct LayoutInput {
	const std::int64_t lineCount = 0;
	const std::int64_t editorTopLine = 0;
	const std::int64_t editorVisibleLines = 0;
	const int height = 0;
	// Zero uses the logical scale. A caller with a device DPI supplies pixels.
	const int deviceScale = 0;
};

//! Pure minimap geometry. Paint and pointer handling consume the same mapping.
struct Layout {
	const std::int64_t lineCount;
	const std::int64_t firstLine;
	const std::int64_t visibleLineSpan;
	const std::int64_t editorVisibleLines;
	const int height;
	const int lineHeight;
	const bool sampled;
	const ViewportPixels viewport;

	constexpr Layout() noexcept : Layout(0, 0, 0, 0, 0, 1, false, 0) {}

	// The drawable window is a subrange of the document, including when a
	// resize leaves an empty surface. The row stride is always positive.
	constexpr Layout(std::int64_t count, std::int64_t first, std::int64_t span,
	                 std::int64_t visible, int pixels, int rowHeight, bool sample,
	                 std::int64_t editorTop) noexcept
		: lineCount(std::max<std::int64_t>(0, count)),
		  firstLine(std::clamp<std::int64_t>(first, 0, lineCount)),
		  visibleLineSpan(std::clamp<std::int64_t>(span, 0, lineCount - firstLine)),
		  editorVisibleLines(std::clamp<std::int64_t>(visible, 0, lineCount)),
		  height(std::max(0, pixels)), lineHeight(std::max(1, rowHeight)), sampled(sample),
		  viewport(ProjectViewport(editorTop)) {}

	[[nodiscard]] constexpr std::int64_t LastLineExclusive() const noexcept
	{
		return firstLine + visibleLineSpan;
	}

	[[nodiscard]] constexpr int LineToY(std::int64_t line) const noexcept
	{
		if (Empty()) return 0;
		const auto offset = std::clamp(line, firstLine, LastLineExclusive()) - firstLine;
		if (sampled) return LineToPixel(offset, visibleLineSpan, height);
		return static_cast<int>(offset * lineHeight);
	}

	[[nodiscard]] constexpr std::int64_t YToLine(int y) const noexcept
	{
		if (Empty()) return 0;
		if (sampled) return firstLine + PixelToLine(y, visibleLineSpan, height);
		const auto offset = std::clamp(y, 0, height - 1) / lineHeight;
		return firstLine + std::min<std::int64_t>(visibleLineSpan - 1, offset);
	}

	[[nodiscard]] constexpr std::int64_t CenteredEditorTopForY(int y) const noexcept
	{
		if (Empty()) return 0;
		const auto centerLine = YToLine(y);
		const auto maximumTop = std::max<std::int64_t>(0, lineCount - editorVisibleLines);
		return std::clamp(centerLine - editorVisibleLines / 2,
			std::int64_t{ 0 }, maximumTop);
	}

private:
	[[nodiscard]] constexpr bool Empty() const noexcept
	{
		return height == 0 || visibleLineSpan == 0;
	}

	[[nodiscard]] constexpr ViewportPixels ProjectViewport(std::int64_t editorTop) const noexcept
	{
		if (Empty()) return {};
		const auto topLine = std::clamp(editorTop, std::int64_t{ 0 }, lineCount);
		const auto bottomLine = topLine + std::min(editorVisibleLines, lineCount - topLine);
		const int top = std::clamp(LineToY(topLine), 0, height);
		const int bottom = std::clamp(LineToY(bottomLine), 0, height);
		return { top, bottom > top ? bottom : (top == height ? top : top + 1) };
	}
};

//! Identity of the retained overview raster. The editor viewport and slider
//! are composition state; they do not change which lines or pixels are
//! rasterized into the retained overview.
struct OverviewIdentity {
	const std::int64_t lineCount = 0;
	const std::int64_t firstLine = 0;
	const std::int64_t visibleLineSpan = 0;
	const int height = 0;
	const int lineHeight = 1;
	const bool sampled = false;


private:
	[[nodiscard]] friend constexpr bool operator==(const OverviewIdentity&, const OverviewIdentity&) noexcept = default;
};

[[nodiscard]] constexpr OverviewIdentity GetOverviewIdentity(
	const Layout& layout) noexcept
{
	return {
		.lineCount = layout.lineCount,
		.firstLine = layout.firstLine,
		.visibleLineSpan = layout.visibleLineSpan,
		.height = layout.height,
		.lineHeight = layout.lineHeight,
		.sampled = layout.sampled,
	};
}

//! Viewport/slider movement must not rebuild the O(N) overview raster. A
//! proportional minimap remains correct because firstLine and visibleLineSpan
//! are part of this identity and therefore invalidate the cache when they
//! actually change.
[[nodiscard]] constexpr bool HasSameOverviewIdentity(
	const Layout& left, const Layout& right) noexcept
{
	return GetOverviewIdentity(left) == GetOverviewIdentity(right);
}

[[nodiscard]] constexpr Layout CalculateLayout(const Options& options, const LayoutInput& input) noexcept
{
	const auto count = std::max<std::int64_t>(0, input.lineCount);
	const auto visible = std::clamp<std::int64_t>(input.editorVisibleLines, 0, count);
	const int height = std::max(0, input.height);
	if (count == 0 || height == 0) return { count, 0, 0, visible, height, 1, false, 0 };

	// Keep the DPI projection separate from the persisted scale (1..3).
	const int scale = input.deviceScale > 0 ? std::min(input.deviceScale, 64) : options.Scale();
	const int rowHeight = (options.RenderCharacters() ? 2 : 3) * scale;
	if (options.Sizing() == Size::Proportional) {
		const auto span = std::min<std::int64_t>(count, 1 + (height - 1) / rowHeight);
		const auto maximumFirst = count - span;
		const auto maximumEditorTop = count - visible;
		const auto top = std::clamp(input.editorTopLine, std::int64_t{ 0 }, maximumEditorTop);
		const auto first = maximumFirst > 0 && maximumEditorTop > 0
			? (top * maximumFirst + maximumEditorTop / 2) / maximumEditorTop : 0;
		return { count, first, span, visible, height, rowHeight, false, input.editorTopLine };
	}
	if (options.Sizing() == Size::Fit && count <= height / rowHeight) {
		return { count, 0, count, visible, height, rowHeight, false, input.editorTopLine };
	}
	const bool sampled = count > height;
	const int fillHeight = sampled ? 1 : height / static_cast<int>(count);
	return { count, 0, count, visible, height, fillHeight, sampled, input.editorTopLine };
}

[[nodiscard]] constexpr int PreferredWidthDip(const Options& options) noexcept
{
	return options.MaxColumn() * options.Scale() + 8;
}

} // namespace minimap
