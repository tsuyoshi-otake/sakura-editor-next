/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include "cxx/WindowMessage.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace theme {

//! Persisted user preference.  High Contrast is intentionally not represented here.
enum class ThemeMode : std::uint8_t {
	Light,
	Dark,
};

//! An sRGB color.  This remains independent of COLORREF so palette selection is pure.
struct ThemeColor final {
	constexpr ThemeColor() noexcept = default;
	constexpr ThemeColor(std::uint8_t red, std::uint8_t green, std::uint8_t blue, std::uint8_t alpha = 0xFF) noexcept
		: m_red(red), m_green(green), m_blue(blue), m_alpha(alpha) {}

	[[nodiscard]] constexpr std::uint8_t Red() const noexcept { return m_red; }
	[[nodiscard]] constexpr std::uint8_t Green() const noexcept { return m_green; }
	[[nodiscard]] constexpr std::uint8_t Blue() const noexcept { return m_blue; }
	[[nodiscard]] constexpr std::uint8_t Alpha() const noexcept { return m_alpha; }
	[[nodiscard]] constexpr ThemeColor WithAlpha(std::uint8_t alpha) const noexcept
	{
		return { m_red, m_green, m_blue, alpha };
	}
	[[nodiscard]] constexpr bool operator==(const ThemeColor& other) const noexcept
	{
		return m_red == other.m_red && m_green == other.m_green
			&& m_blue == other.m_blue && m_alpha == other.m_alpha;
	}
	//! GDI consumers receive the sRGB channels only. Preserve opacity on the
	//! value until its renderer knows the surface for compositing.
	[[nodiscard]] constexpr COLORREF ToColorRef() const noexcept
	{
		return RGB(m_red, m_green, m_blue);
	}

private:
	std::uint8_t m_red = 0;
	std::uint8_t m_green = 0;
	std::uint8_t m_blue = 0;
	std::uint8_t m_alpha = 0xFF;
};

//! Composites one VS Code theme color over an opaque native surface.
//! Scrollbar slider tokens deliberately retain their alpha until the owning
//! surface is known, because the same slider is painted over Editor, Side Bar,
//! Panel, Markdown preview, and Quick Input backgrounds.
[[nodiscard]] constexpr ThemeColor CompositeThemeColor(
	ThemeColor foreground, ThemeColor background) noexcept
{
	if (foreground.Alpha() == 0xFF) return foreground;
	if (foreground.Alpha() == 0) return background.WithAlpha(0xFF);
	const auto blend = [alpha = foreground.Alpha()](unsigned ink, unsigned surface) {
		return static_cast<std::uint8_t>((ink * alpha + surface * (255U - alpha) + 127U) / 255U);
	};
	return {
		blend(foreground.Red(), background.Red()),
		blend(foreground.Green(), background.Green()),
		blend(foreground.Blue(), background.Blue()),
	};
}

//! The complete set of colors used by Sakura-owned workbench chrome.
enum class ColorRole : std::uint8_t {
	Canvas,
	Panel,
	Raised,
	Border,
	PrimaryText,
	SecondaryText,
	//! VS Code `descriptionForeground`. GDI text has no alpha channel, so the CSS
	//! `transparent(foreground, 0.7)` token is composited over `canvas` at design time.
	DescriptionText,
	//! VS Code `disabledForeground`, composited over `canvas` for the same reason.
	DisabledText,
	Accent,
	//! Text drawn over the system highlight/accent color (COLOR_HIGHLIGHTTEXT in High Contrast).
	HighlightText,
	TitleBar,
	ActivityBar,
	Danger,
	Warning,
	//! VS Code `panel.background`, distinct from the Primary/Secondary Side Bar.
	//! Existing consumers that only know the legacy panel role continue to use `panel`.
	BottomPanel,
	//! VS Code `sideBar.background`, used by both Primary and Secondary Side Bar
	//! hosts; Explorer receives it while located in the Primary Side Bar.
	//! This is separate from `bottomPanel` because Side Bar and Panel are distinct Parts.
	SideBar,
	//! VS Code `terminal.background`. The Terminal ViewContainer belongs to the
	//! Panel; color-theme projection falls back to the resolved `bottomPanel` role
	//! when this optional token is absent.
	TerminalBackground,
	//! VS Code `editorGutter.background`; falls back to `editor.background`.
	EditorGutterBackground,
	//! VS Code `editorLineNumber.foreground`.
	EditorLineNumberForeground,
	//! VS Code `editorLineNumber.activeForeground`.
	EditorLineNumberActiveForeground,
	//! VS Code `diffEditor.insertedLineBackground`, whose registered default is the
	//! shared `defaultInsertColor` = `rgba(155, 185, 85, .2)` for both dark and
	//! light. GDI has no alpha, so it is composited over `canvas` at design time.
	DiffInsertedLineBackground,
	//! VS Code `diffEditor.removedLineBackground`, registered default
	//! `defaultRemoveColor` = `rgba(255, 0, 0, .2)`, composited the same way.
	DiffRemovedLineBackground,
	//! VS Code `diffEditor.diagonalFill` (`#cccccc33` dark, `#22222233` light):
	//! the hatch drawn where one side of a side-by-side diff has no line at all.
	DiffDiagonalFill,
	//! VS Code `editor.findMatchHighlightBackground`, which the Search view's result
	//! rows use to highlight the matched span. Its registered dark default is
	//! `#EA5C0055`; GDI has no alpha channel, so the token is composited over
	//! `sideBar` at design time exactly as the diff line tokens are.
	SearchMatchHighlightBackground,
	//! VS Code `button.background`. `media/updateTitleBarEntry.css` paints the
	//! actionable ("prominent") title-bar Update button with
	//! `--vscode-button-background` / `--vscode-button-foreground` and hovers it
	//! with `--vscode-button-hoverBackground`, so the Update indicator needs the
	//! button role rather than the badge role. The dark fallback keeps Sakura's
	//! product accent; the bundled Light theme supplies VS Code Light Modern's
	//! `#005FB8` explicitly.
	ButtonBackground,
	//! VS Code `button.foreground`.
	ButtonForeground,
	//! VS Code `button.hoverBackground`, registered upstream as
	//! `lighten(button.background, 0.2)` for dark and `darken(..., 0.2)` for light.
	ButtonHoverBackground,
	//! VS Code `activityBarBadge.background`. The badge is its own role: it is not
	//! `accent` (which answers "what does focus look like") and not `button.*`
	//! (which answers "what does an actionable control look like"). `accent` may
	//! already have consumed this key as its fourth fallback candidate, which is a
	//! different question from this one. Upstream's dark default is `#007ACC`.
	ActivityBarBadgeBackground,
	//! VS Code `activityBarBadge.foreground`, whose registered default is `#FFFFFF`
	//! for every theme kind.
	ActivityBarBadgeForeground,
	/*!
		@brief The Git extension's `gitDecoration.*` roles, in its own declared order.

		These are contributed by the built-in Git extension rather than registered by
		the workbench, so their defaults are that extension's `contributes.colors`
		values verbatim rather than a Sakura brand color. A theme overriding one of
		them is overriding a Git key, not a workbench key, which is why they are named
		after the provider and not after the surface that paints them.
	*/
	GitAddedResourceForeground,
	GitModifiedResourceForeground,
	GitDeletedResourceForeground,
	GitRenamedResourceForeground,
	GitStageModifiedResourceForeground,
	GitStageDeletedResourceForeground,
	GitUntrackedResourceForeground,
	GitIgnoredResourceForeground,
	GitConflictingResourceForeground,
	GitSubmoduleResourceForeground,
	//! VS Code `quickInput.background`, used by Command Palette and Quick Pick.
	QuickInputBackground,
	//! VS Code `input.background` for single-line text fields.
	InputBackground,
	//! VS Code `input.border` for single-line text fields.
	InputBorder,
	//! VS Code `list.activeSelectionBackground`, kept separate from focus/accent.
	ListActiveSelectionBackground,
	//! VS Code `list.activeSelectionForeground`.
	ListActiveSelectionForeground,
	//! VS Code `list.hoverBackground`.
	ListHoverBackground,
	//! VS Code `list.focusAndSelectionOutline`.
	ListFocusAndSelectionOutline,
	//! VS Code `scrollbar.background`. `transparent` leaves the owning surface visible.
	ScrollbarBackground,
	//! VS Code `scrollbarSlider.background`. Alpha is resolved over the owning surface.
	ScrollbarSliderBackground,
	//! VS Code `scrollbarSlider.hoverBackground`.
	ScrollbarSliderHoverBackground,
	//! VS Code `scrollbarSlider.activeBackground` used while the thumb is dragged.
	ScrollbarSliderActiveBackground,
	//! VS Code `editorWhitespace.foreground`. Alpha is resolved over `canvas` by
	//! editor decoration consumers so a theme switch cannot retain a legacy
	//! type-specific background behind tabs, spaces, or EOL marks.
	EditorWhitespaceForeground,
	//! VS Code `minimap.background`; falls back to `editor.background`.
	MinimapBackground,
	//! VS Code `minimap.foregroundOpacity`; only alpha participates in rendering.
	MinimapForegroundOpacity,
	//! VS Code `minimapSlider.*`. Defaults are 50% of the corresponding scrollbar
	//! slider alpha and remain raw until painted over the minimap background.
	MinimapSliderBackground,
	MinimapSliderHoverBackground,
	MinimapSliderActiveBackground,
	//! VS Code `editorIndentGuide.background1`. It stays raw until the editor
	//! paints it over the current line background and extension decorations.
	EditorIndentGuideBackground,
	//! VS Code `list.dropBetweenBackground`, the 1px line a list drag draws at
	//! its insertion gap (#416). Upstream defaults it to `icon.foreground`,
	//! whose registered dark value is #C5C5C5 and light value #424242.
	ListDropBetweenBackground,
	//! VS Code `list.dropBackground`, the wash a list paints on the row a dragged
	//! item hovers over (#415). Upstream registers dark `#062F4A` and light
	//! `#D6EBFF` with no High Contrast value, so High Contrast takes the system
	//! selection/highlight color instead: a row being dragged over must stay
	//! visible, and no chosen theme wash is guaranteed to. Dark Modern's theme
	//! JSON overrides it with `#383B3D`.
	ListDropBackground,
	//! VS Code `terminal.dropBackground`, the overlay a terminal paints while a
	//! drag is over it (#415). Upstream defaults it to
	//! `editorGroup.dropBackground` (dark `#53595D` at alpha 0.5, light `#2677CB`
	//! at alpha 0.18). The consumer is a translucent overlay window, so like the
	//! minimapSlider roles it keeps its alpha and the registry must not
	//! composite it away.
	TerminalDropBackground,
	Count,
};

//! Each published palette is a value. Readers see a complete set of roles.
//! Only projection from a theme file needs mutable access to resolve later
//! fallback colors against earlier roles in the same candidate.
struct ThemePalette final {
	constexpr ThemePalette() noexcept
	{
		Resolve(ColorRole::BottomPanel) = { 0x25, 0x25, 0x26 };
		Resolve(ColorRole::SideBar) = { 0x25, 0x25, 0x26 };
		Resolve(ColorRole::TerminalBackground) = { 0x25, 0x25, 0x26 };
		Resolve(ColorRole::EditorGutterBackground) = { 0x1E, 0x1E, 0x1E };
		Resolve(ColorRole::EditorLineNumberForeground) = { 0x85, 0x85, 0x85 };
		Resolve(ColorRole::EditorLineNumberActiveForeground) = { 0xCC, 0xCC, 0xCC };
		Resolve(ColorRole::DiffInsertedLineBackground) = { 0x37, 0x3D, 0x29 };
		Resolve(ColorRole::DiffRemovedLineBackground) = { 0x4B, 0x18, 0x18 };
		Resolve(ColorRole::DiffDiagonalFill) = { 0x41, 0x41, 0x41 };
		Resolve(ColorRole::SearchMatchHighlightBackground) = { 0x66, 0x37, 0x19 };
		Resolve(ColorRole::ButtonBackground) = { 0x1F, 0x8A, 0xD2 };
		Resolve(ColorRole::ButtonForeground) = { 0xFF, 0xFF, 0xFF };
		Resolve(ColorRole::ButtonHoverBackground) = { 0x3F, 0xA1, 0xE3 };
		Resolve(ColorRole::ActivityBarBadgeBackground) = { 0x00, 0x7A, 0xCC };
		Resolve(ColorRole::ActivityBarBadgeForeground) = { 0xFF, 0xFF, 0xFF };
		Resolve(ColorRole::GitAddedResourceForeground) = { 0x81, 0xB8, 0x8B };
		Resolve(ColorRole::GitModifiedResourceForeground) = { 0xE2, 0xC0, 0x8D };
		Resolve(ColorRole::GitDeletedResourceForeground) = { 0xC7, 0x4E, 0x39 };
		Resolve(ColorRole::GitRenamedResourceForeground) = { 0x73, 0xC9, 0x91 };
		Resolve(ColorRole::GitStageModifiedResourceForeground) = { 0xE2, 0xC0, 0x8D };
		Resolve(ColorRole::GitStageDeletedResourceForeground) = { 0xC7, 0x4E, 0x39 };
		Resolve(ColorRole::GitUntrackedResourceForeground) = { 0x73, 0xC9, 0x91 };
		Resolve(ColorRole::GitIgnoredResourceForeground) = { 0x8C, 0x8C, 0x8C };
		Resolve(ColorRole::GitConflictingResourceForeground) = { 0xE4, 0x67, 0x6B };
		Resolve(ColorRole::GitSubmoduleResourceForeground) = { 0x8D, 0xB9, 0xE2 };
		Resolve(ColorRole::QuickInputBackground) = { 0x25, 0x25, 0x26 };
		Resolve(ColorRole::InputBackground) = { 0x3C, 0x3C, 0x3C };
		Resolve(ColorRole::InputBorder) = { 0x3C, 0x3C, 0x3C };
		Resolve(ColorRole::ListActiveSelectionBackground) = { 0x09, 0x47, 0x71 };
		Resolve(ColorRole::ListActiveSelectionForeground) = { 0xFF, 0xFF, 0xFF };
		Resolve(ColorRole::ListHoverBackground) = { 0x2A, 0x2D, 0x2E };
		Resolve(ColorRole::ListFocusAndSelectionOutline) = { 0x1F, 0x8A, 0xD2 };
		Resolve(ColorRole::ScrollbarBackground) = { 0x00, 0x00, 0x00, 0x00 };
		Resolve(ColorRole::ScrollbarSliderBackground) = { 0x79, 0x79, 0x79, 0x66 };
		Resolve(ColorRole::ScrollbarSliderHoverBackground) = { 0x64, 0x64, 0x64, 0xB3 };
		Resolve(ColorRole::ScrollbarSliderActiveBackground) = { 0xBF, 0xBF, 0xBF, 0x66 };
		Resolve(ColorRole::EditorWhitespaceForeground) = { 0xE3, 0xE4, 0xE2, 0x29 };
		Resolve(ColorRole::MinimapBackground) = { 0x1E, 0x1E, 0x1E };
		Resolve(ColorRole::MinimapForegroundOpacity) = { 0x00, 0x00, 0x00, 0xFF };
		Resolve(ColorRole::MinimapSliderBackground) = { 0x79, 0x79, 0x79, 0x33 };
		Resolve(ColorRole::MinimapSliderHoverBackground) = { 0x64, 0x64, 0x64, 0x59 };
		Resolve(ColorRole::MinimapSliderActiveBackground) = { 0xBF, 0xBF, 0xBF, 0x33 };
		Resolve(ColorRole::EditorIndentGuideBackground) = { 0x40, 0x40, 0x40 };
		Resolve(ColorRole::ListDropBetweenBackground) = { 0xC5, 0xC5, 0xC5 };
		Resolve(ColorRole::ListDropBackground) = { 0x06, 0x2F, 0x4A };
		Resolve(ColorRole::TerminalDropBackground) = { 0x53, 0x59, 0x5D, 0x80 };
	}
	constexpr ThemePalette(std::initializer_list<std::pair<ColorRole, ThemeColor>> colors) noexcept
		: ThemePalette()
	{
		Apply(colors);
	}

	[[nodiscard]] constexpr ThemeColor Color(ColorRole role) const noexcept
	{
		const auto slot = static_cast<std::size_t>(role);
		return slot < m_colors.size() ? m_colors[slot] : ThemeColor{};
	}

	[[nodiscard]] constexpr ThemePalette WithColors(
		std::initializer_list<std::pair<ColorRole, ThemeColor>> colors) const noexcept
	{
		auto revised = *this;
		revised.Apply(colors);
		return revised;
	}

	[[nodiscard]] constexpr bool operator==(const ThemePalette& other) const noexcept
	{
		return m_colors == other.m_colors;
	}

private:
	friend class CColorThemeRegistry;
	[[nodiscard]] constexpr ThemeColor& Resolve(ColorRole role) noexcept
	{
		return m_colors[static_cast<std::size_t>(role)];
	}
	constexpr void Apply(std::initializer_list<std::pair<ColorRole, ThemeColor>> colors) noexcept
	{
		for (const auto& [role, color] : colors) {
			if (role < ColorRole::Count) Resolve(role) = color;
		}
	}
	std::array<ThemeColor, static_cast<std::size_t>(ColorRole::Count)> m_colors{};
};

//! Coarse native editor categories projected from VS Code TextMate/semantic scopes.
//! The legacy renderer has no TextMate scope tree, so this is deliberately a
//! typed category boundary rather than a claim of full grammar compatibility.
enum class ThemeSyntaxTokenKind : std::uint8_t {
	Comment,
	String,
	Number,
	Keyword,
	Type,
	Function,
	Variable,
	Constant,
	Regexp,
	Tag,
	Attribute,
	Invalid,
};

//! One VS Code TextMate tokenColors rule retained for grammar-aware rendering.
//! The selectors and settings belong to the same declaration. A matching
//! token can retain the raw font style after the active theme changes.
class ThemeTokenColorRule final {
public:
	ThemeTokenColorRule(std::vector<std::wstring> scopes, std::optional<ThemeColor> foreground,
		std::optional<ThemeColor> background, std::wstring fontStyle)
		: m_scopes(std::move(scopes)), m_foreground(foreground), m_background(background)
	{
		if (!fontStyle.empty()) m_fontStyle = std::make_shared<const std::wstring>(std::move(fontStyle));
	}

	[[nodiscard]] const std::vector<std::wstring>& Scopes() const noexcept { return m_scopes; }
	[[nodiscard]] std::optional<ThemeColor> Foreground() const noexcept { return m_foreground; }
	[[nodiscard]] std::optional<ThemeColor> Background() const noexcept { return m_background; }
	[[nodiscard]] std::wstring_view FontStyle() const noexcept
	{
		return m_fontStyle ? std::wstring_view(*m_fontStyle) : std::wstring_view{};
	}

private:
	friend class ScopeColorMatch;
	std::vector<std::wstring> m_scopes;
	std::optional<ThemeColor> m_foreground;
	std::optional<ThemeColor> m_background;
	std::shared_ptr<const std::wstring> m_fontStyle;
};

class ThemeSyntaxStyle final {
public:
	[[nodiscard]] constexpr std::optional<ThemeColor> Foreground() const noexcept { return m_foreground; }
	[[nodiscard]] constexpr std::optional<ThemeColor> Background() const noexcept { return m_background; }
	[[nodiscard]] constexpr bool Bold() const noexcept { return m_bold; }
	[[nodiscard]] constexpr bool Underline() const noexcept { return m_underline; }
	[[nodiscard]] constexpr bool operator==(const ThemeSyntaxStyle& other) const noexcept
	{
		return m_foreground == other.m_foreground && m_background == other.m_background
			&& m_bold == other.m_bold && m_underline == other.m_underline;
	}

private:
	friend class ThemeSyntaxPalette;
	std::optional<ThemeColor> m_foreground;
	std::optional<ThemeColor> m_background;
	bool m_bold = false;
	bool m_underline = false;
};

//! Only the projection pass can overlay rules. Renderers consume complete
//! styles by category, including the Invalid fallback for unknown values.
class ThemeSyntaxPalette final {
public:
	[[nodiscard]] constexpr const ThemeSyntaxStyle& For(ThemeSyntaxTokenKind kind) const noexcept
	{
		return m_styles[Index(kind)];
	}

	[[nodiscard]] constexpr bool operator==(const ThemeSyntaxPalette& other) const noexcept
	{
		return m_styles == other.m_styles;
	}

private:
	friend class CColorThemeRegistry;
	static constexpr std::size_t kFallback = static_cast<std::size_t>(ThemeSyntaxTokenKind::Invalid);
	static constexpr std::size_t Index(ThemeSyntaxTokenKind kind) noexcept
	{
		const auto index = static_cast<std::size_t>(kind);
		return index <= kFallback ? index : kFallback;
	}
	void Overlay(ThemeSyntaxTokenKind kind, const ThemeTokenColorRule& rule) noexcept;
	void SetSemanticForeground(ThemeSyntaxTokenKind kind, ThemeColor color) noexcept
	{
		m_styles[Index(kind)].m_foreground = color;
	}
	std::array<ThemeSyntaxStyle, kFallback + 1> m_styles{};
};

//! Font role used by the native workbench chrome and GDI terminal renderer.
enum class ThemeFontKind : std::uint8_t {
	Chrome,
	Editor,
	Terminal,
};

//! The first family is tried before the fallback.  Point size is in typographic points.
struct ThemeFontSpec {
	constexpr ThemeFontSpec() noexcept : ThemeFontSpec(L"", L"", 9, FW_NORMAL, false) {}
	constexpr ThemeFontSpec(const wchar_t* preferred, const wchar_t* fallback,
		int points, int fontWeight, bool fixed) noexcept
		: preferredFamily(preferred), fallbackFamily(fallback)
		, pointSize(points), weight(fontWeight), fixedPitch(fixed) {}

	const wchar_t* const preferredFamily;
	const wchar_t* const fallbackFamily;
	const int pointSize;
	const int weight;
	const bool fixedPitch;
};

//! An owning HFONT.  Recreate is explicit so every DPI transition has a single owner.
class CThemeFont final {
public:
	CThemeFont() noexcept = default;
	~CThemeFont() noexcept;
	CThemeFont(const CThemeFont&) = delete;
	CThemeFont& operator=(const CThemeFont&) = delete;
	CThemeFont(CThemeFont&& other) noexcept;
	CThemeFont& operator=(CThemeFont&& other) noexcept;

	//! Replaces this font using the supplied physical DPI.  Returns false without replacing on failure.
	[[nodiscard]] bool Recreate(ThemeFontKind kind, UINT dpi, int pointSize = 0) noexcept;
	//! Same as Recreate, obtaining the current per-window DPI with GetDpiForWindow.
	[[nodiscard]] bool RecreateForWindow(ThemeFontKind kind, cxx::WindowMessage::Handle window, int pointSize = 0) noexcept;
	void Reset() noexcept;
	[[nodiscard]] HFONT Get() const noexcept { return m_font; }
	[[nodiscard]] UINT Dpi() const noexcept { return m_dpi; }

private:
	HFONT m_font = nullptr;
	UINT m_dpi = 0;
};

class CThemeService final {
public:
	CThemeService() = delete;

	//! New profiles are dark; callers preserve an explicitly saved bDarkMode value.
	[[nodiscard]] static constexpr ThemeMode DefaultMode() noexcept { return ThemeMode::Dark; }
	//! Pure, deterministic Sakura palette selection for a persisted mode.
	[[nodiscard]] static constexpr ThemePalette PaletteFor(ThemeMode mode) noexcept;
	//! Pure selection hook for tests and callers that already acquired system high-contrast colors.
	[[nodiscard]] static constexpr ThemePalette SelectPalette(
		ThemeMode savedMode,
		bool highContrastActive,
		const ThemePalette& highContrastPalette
	) noexcept;
	//! Queries SPI_GETHIGHCONTRAST. Failure is treated as not active.
	[[nodiscard]] static bool IsHighContrastActive() noexcept;
	//! Builds a palette from system colors. This never writes or changes the saved ThemeMode.
	[[nodiscard]] static ThemePalette HighContrastPalette() noexcept;
	//! Uses the system palette only while High Contrast is active.
	[[nodiscard]] static ThemePalette EffectivePalette(ThemeMode savedMode) noexcept;
	//! Installs the currently selected VS Code color-theme projection for this
	//! editor process. High Contrast still takes precedence at read time.
	static void SetActiveColorThemePalette(const ThemePalette& palette) noexcept;
	static void ClearActiveColorThemePalette() noexcept;
	[[nodiscard]] static bool HasActiveColorThemePalette() noexcept;
	//! Returns the process-local color-theme projection without copying. High
	//! Contrast suppresses this overlay so the legacy accessibility path remains
	//! authoritative. The pointer is invalidated by the next theme application.
	[[nodiscard]] static const ThemePalette* ActiveColorThemePalette() noexcept;
	//! Installs the projected token/semantic colors for the selected VS Code theme.
	//! High Contrast suppresses this overlay at read time, like the palette overlay.
	static void SetActiveColorThemeSyntaxPalette(const ThemeSyntaxPalette& palette) noexcept;
	static void ClearActiveColorThemeSyntaxPalette() noexcept;
	[[nodiscard]] static bool HasActiveColorThemeSyntaxPalette() noexcept;
	//! Returns the process-local projected syntax palette without copying. The
	//! pointer is valid until the next theme application on the UI thread.
	[[nodiscard]] static const ThemeSyntaxPalette* ActiveColorThemeSyntaxPalette() noexcept;
	[[nodiscard]] static ThemeSyntaxPalette EffectiveSyntaxPalette(ThemeMode savedMode) noexcept;
	//! Installs and exposes the selected theme's unprojected TextMate scope rules.
	//! High Contrast suppresses these rules so system colors remain authoritative.
	static void SetActiveColorThemeTokenColors(std::vector<ThemeTokenColorRule> tokenColors);
	static void ClearActiveColorThemeTokenColors() noexcept;
	[[nodiscard]] static const std::vector<ThemeTokenColorRule>* ActiveColorThemeTokenColors() noexcept;
	//! Preferred/fallback font policy. Creation verifies installed faces at runtime.
	[[nodiscard]] static constexpr ThemeFontSpec FontSpec(ThemeFontKind kind) noexcept;
	//! Resolves the preferred family when installed, otherwise returns the fallback family.
	[[nodiscard]] static const wchar_t* ResolveFontFamily(ThemeFontKind kind) noexcept;
	//! The active color theme's ColorThemeKind is Light.  VS Code emits a file icon
	//! theme's `light` section under the `.vs` body class alone, so this predicate --
	//! not "the background is bright" -- is what selects it, and High Contrast Light
	//! keeps the base section.  The composition root evaluates the kind while it
	//! applies the theme and publishes the answer here, because CColorThemeRegistry.h
	//! declares ColorThemeKind and already includes this header.
	static void SetActiveColorThemeLightKind(bool lightKind) noexcept { s_activeColorThemeLightKind = lightKind; }
	[[nodiscard]] static bool IsActiveColorThemeLightKind() noexcept { return s_activeColorThemeLightKind; }

private:
	//! One writer, CEditWnd::ApplyWorkbenchTheme, which assigns it on every path,
	//! and readers on paint paths.  A single predicate stays beside its accessors
	//! instead of joining the two optional palette overlays in the .cpp.
	inline static bool s_activeColorThemeLightKind = false;
};

constexpr ThemePalette CThemeService::PaletteFor(ThemeMode mode) noexcept
{
	if (mode == ThemeMode::Light) {
		constexpr ThemePalette palette{
			{ ColorRole::Canvas, { 0xFF, 0xFF, 0xFF } }, // editor.background
			{ ColorRole::Panel, { 0xF8, 0xF8, 0xF8 } }, // panel.background / workbench chrome
			{ ColorRole::Raised, { 0xF2, 0xF2, 0xF2 } }, // list.hoverBackground / raised surface
			{ ColorRole::Border, { 0xE5, 0xE5, 0xE5 } }, // shared VS Code Light Modern border
			{ ColorRole::PrimaryText, { 0x3B, 0x3B, 0x3B } }, // foreground
			{ ColorRole::SecondaryText, { 0x3B, 0x3B, 0x3B } }, // sideBar.foreground / descriptionForeground
			{ ColorRole::DescriptionText, { 0x3B, 0x3B, 0x3B } }, // VS Code Light Modern descriptionForeground
			{ ColorRole::DisabledText, { 0xB0, 0xB0, 0xB0 } }, // #61616180 composited over the white editor canvas
			{ ColorRole::Accent, { 0x00, 0x5F, 0xB8 } }, // VS Code Light Modern focus / active blue
			{ ColorRole::HighlightText, { 0xFF, 0xFF, 0xFF } }, // highlighted text
			{ ColorRole::TitleBar, { 0xF8, 0xF8, 0xF8 } }, // titleBar.activeBackground
			{ ColorRole::ActivityBar, { 0xF8, 0xF8, 0xF8 } }, // activityBar.background
			{ ColorRole::Danger, { 0xF8, 0x51, 0x49 } }, // VS Code Light Modern errorForeground
			{ ColorRole::Warning, { 0xBF, 0x88, 0x00 } }, // notificationsWarningIcon.foreground
			{ ColorRole::BottomPanel, { 0xF8, 0xF8, 0xF8 } }, // panel.background
			{ ColorRole::SideBar, { 0xF8, 0xF8, 0xF8 } }, // sideBar.background
			{ ColorRole::TerminalBackground, { 0xF8, 0xF8, 0xF8 } }, // terminal.background fallback: panel.background
			{ ColorRole::EditorGutterBackground, { 0xFF, 0xFF, 0xFF } }, // editorGutter.background fallback: editor.background
			{ ColorRole::EditorLineNumberForeground, { 0x6E, 0x76, 0x81 } }, // editorLineNumber.foreground
			{ ColorRole::EditorLineNumberActiveForeground, { 0x17, 0x11, 0x84 } }, // editorLineNumber.activeForeground
			{ ColorRole::DiffInsertedLineBackground, { 0xEB, 0xF1, 0xDD } }, // rgba(155,185,85,.2) over the white editor canvas
			{ ColorRole::DiffRemovedLineBackground, { 0xFF, 0xCC, 0xCC } }, // rgba(255,0,0,.2) over the white editor canvas
			{ ColorRole::DiffDiagonalFill, { 0xD3, 0xD3, 0xD3 } }, // #22222233 over the white editor canvas
			{ ColorRole::SearchMatchHighlightBackground, { 0xF3, 0xC4, 0xA6 } }, // #EA5C0055 over the #F8F8F8 side bar
			{ ColorRole::ButtonBackground, { 0x00, 0x5F, 0xB8 } }, // button.background
			{ ColorRole::ButtonForeground, { 0xFF, 0xFF, 0xFF } }, // button.foreground
			{ ColorRole::ButtonHoverBackground, { 0x02, 0x58, 0xA8 } }, // button.hoverBackground: VS Code Light Modern
			{ ColorRole::ActivityBarBadgeBackground, { 0x00, 0x5F, 0xB8 } }, // activityBarBadge.background
			{ ColorRole::ActivityBarBadgeForeground, { 0xFF, 0xFF, 0xFF } }, // activityBarBadge.foreground
			// The Git extension's registered `light` defaults, verbatim.
			{ ColorRole::GitAddedResourceForeground, { 0x58, 0x7C, 0x0C } }, // gitDecoration.addedResourceForeground
			{ ColorRole::GitModifiedResourceForeground, { 0x89, 0x55, 0x03 } }, // gitDecoration.modifiedResourceForeground
			{ ColorRole::GitDeletedResourceForeground, { 0xAD, 0x07, 0x07 } }, // gitDecoration.deletedResourceForeground
			{ ColorRole::GitRenamedResourceForeground, { 0x00, 0x71, 0x00 } }, // gitDecoration.renamedResourceForeground
			{ ColorRole::GitStageModifiedResourceForeground, { 0x89, 0x55, 0x03 } }, // gitDecoration.stageModifiedResourceForeground
			{ ColorRole::GitStageDeletedResourceForeground, { 0xAD, 0x07, 0x07 } }, // gitDecoration.stageDeletedResourceForeground
			{ ColorRole::GitUntrackedResourceForeground, { 0x00, 0x71, 0x00 } }, // gitDecoration.untrackedResourceForeground
			{ ColorRole::GitIgnoredResourceForeground, { 0x8E, 0x8E, 0x90 } }, // gitDecoration.ignoredResourceForeground
			{ ColorRole::GitConflictingResourceForeground, { 0xAD, 0x07, 0x07 } }, // gitDecoration.conflictingResourceForeground
			{ ColorRole::GitSubmoduleResourceForeground, { 0x12, 0x58, 0xA7 } }, // gitDecoration.submoduleResourceForeground
			{ ColorRole::QuickInputBackground, { 0xF8, 0xF8, 0xF8 } }, // quickInput.background
			{ ColorRole::InputBackground, { 0xFF, 0xFF, 0xFF } }, // input.background
			{ ColorRole::InputBorder, { 0xCE, 0xCE, 0xCE } }, // input.border
			{ ColorRole::ListActiveSelectionBackground, { 0xE8, 0xE8, 0xE8 } }, // list.activeSelectionBackground
			{ ColorRole::ListActiveSelectionForeground, { 0x00, 0x00, 0x00 } }, // list.activeSelectionForeground
			{ ColorRole::ListHoverBackground, { 0xF2, 0xF2, 0xF2 } }, // list.hoverBackground
			{ ColorRole::ListFocusAndSelectionOutline, { 0x00, 0x5F, 0xB8 } }, // list.focusAndSelectionOutline
			{ ColorRole::ScrollbarBackground, { 0x00, 0x00, 0x00, 0x00 } }, // scrollbar.background: transparent
			{ ColorRole::ScrollbarSliderBackground, { 0x64, 0x64, 0x64, 0x66 } }, // scrollbarSlider.background: #646464 at 40%
			{ ColorRole::ScrollbarSliderHoverBackground, { 0x64, 0x64, 0x64, 0xB3 } }, // scrollbarSlider.hoverBackground: #646464 at 70%
			{ ColorRole::ScrollbarSliderActiveBackground, { 0x00, 0x00, 0x00, 0x99 } }, // scrollbarSlider.activeBackground: black at 60%
			{ ColorRole::EditorWhitespaceForeground, { 0x33, 0x33, 0x33, 0x33 } }, // editorWhitespace.foreground
			{ ColorRole::MinimapBackground, { 0xFF, 0xFF, 0xFF } },
			{ ColorRole::MinimapForegroundOpacity, { 0x00, 0x00, 0x00, 0xFF } },
			{ ColorRole::MinimapSliderBackground, { 0x64, 0x64, 0x64, 0x33 } },
			{ ColorRole::MinimapSliderHoverBackground, { 0x64, 0x64, 0x64, 0x59 } },
			{ ColorRole::MinimapSliderActiveBackground, { 0x00, 0x00, 0x00, 0x4C } },
			{ ColorRole::EditorIndentGuideBackground, { 0xD3, 0xD3, 0xD3 } },
			{ ColorRole::ListDropBetweenBackground, { 0x42, 0x42, 0x42 } },
			// `list.dropBackground`'s registered light default.
			{ ColorRole::ListDropBackground, { 0xD6, 0xEB, 0xFF } },
			// `editorGroup.dropBackground`'s registered light default: #2677CB at 0.18.
			{ ColorRole::TerminalDropBackground, { 0x26, 0x77, 0xCB, 0x2E } },
		};
		return palette;
	}
	constexpr ThemePalette dark{
		{ ColorRole::Canvas, { 0x1E, 0x1E, 0x1E } }, // canvas: classic editor charcoal
		{ ColorRole::Panel, { 0x25, 0x25, 0x26 } }, // panel: distinguish chrome from the editor surface
		{ ColorRole::Raised, { 0x2A, 0x2D, 0x2E } }, // raised / hover
		{ ColorRole::Border, { 0x45, 0x45, 0x45 } }, // border
		{ ColorRole::PrimaryText, { 0xCC, 0xCC, 0xCC } }, // primary text
		{ ColorRole::SecondaryText, { 0x96, 0x96, 0x96 } }, // secondary text
		{ ColorRole::DescriptionText, { 0x98, 0x98, 0x98 } }, // description text: transparent(#CCCCCC, 0.7) over the #1E1E1E canvas
		{ ColorRole::DisabledText, { 0x75, 0x75, 0x75 } }, // disabled text: #CCCCCC80 composited over the same canvas
		{ ColorRole::Accent, { 0x1F, 0x8A, 0xD2 } }, // focus / active status
		{ ColorRole::HighlightText, { 0xFF, 0xFF, 0xFF } }, // highlighted text
		{ ColorRole::TitleBar, { 0x3C, 0x3C, 0x3C } }, // active title bar
		{ ColorRole::ActivityBar, { 0x33, 0x33, 0x33 } }, // activity bar
		{ ColorRole::Danger, { 0xC4, 0x2B, 0x1C } }, // destructive hover
		{ ColorRole::Warning, { 0xCC, 0xA7, 0x00 } }, // notificationsWarningIcon.foreground
		{ ColorRole::BottomPanel, { 0x25, 0x25, 0x26 } }, // panel.background
		{ ColorRole::SideBar, { 0x29, 0x31, 0x34 } }, // sideBar.background
		{ ColorRole::TerminalBackground, { 0x25, 0x25, 0x26 } }, // terminal.background fallback: panel.background
		{ ColorRole::EditorGutterBackground, { 0x1E, 0x1E, 0x1E } }, // editorGutter.background fallback: editor.background
		{ ColorRole::EditorLineNumberForeground, { 0x85, 0x85, 0x85 } }, // editorLineNumber.foreground
		{ ColorRole::EditorLineNumberActiveForeground, { 0xCC, 0xCC, 0xCC } }, // editorLineNumber.activeForeground
		{ ColorRole::DiffInsertedLineBackground, { 0x37, 0x3D, 0x29 } }, // diffEditor.insertedLineBackground: rgba(155,185,85,.2) over the dark canvas
		{ ColorRole::DiffRemovedLineBackground, { 0x4B, 0x18, 0x18 } }, // diffEditor.removedLineBackground: rgba(255,0,0,.2) over the dark canvas
		{ ColorRole::DiffDiagonalFill, { 0x41, 0x41, 0x41 } }, // diffEditor.diagonalFill: #cccccc33 over the dark canvas
		{ ColorRole::SearchMatchHighlightBackground, { 0x66, 0x37, 0x19 } }, // editor.findMatchHighlightBackground: #EA5C0055 over the dark sideBar
		{ ColorRole::ButtonBackground, { 0x1F, 0x8A, 0xD2 } }, // button.background: the Sakura dark accent, not VS Code's #0E639C
		{ ColorRole::ButtonForeground, { 0xFF, 0xFF, 0xFF } }, // button.foreground
		{ ColorRole::ButtonHoverBackground, { 0x3F, 0xA1, 0xE3 } }, // button.hoverBackground: lighten(button.background, 0.2) as upstream registers it for dark
		{ ColorRole::ActivityBarBadgeBackground, { 0x00, 0x7A, 0xCC } }, // activityBarBadge.background
		{ ColorRole::ActivityBarBadgeForeground, { 0xFF, 0xFF, 0xFF } }, // activityBarBadge.foreground
		// The Git extension's registered `dark` defaults, verbatim.
		{ ColorRole::GitAddedResourceForeground, { 0x81, 0xB8, 0x8B } }, // gitDecoration.addedResourceForeground
		{ ColorRole::GitModifiedResourceForeground, { 0xE2, 0xC0, 0x8D } }, // gitDecoration.modifiedResourceForeground
		{ ColorRole::GitDeletedResourceForeground, { 0xC7, 0x4E, 0x39 } }, // gitDecoration.deletedResourceForeground
		{ ColorRole::GitRenamedResourceForeground, { 0x73, 0xC9, 0x91 } }, // gitDecoration.renamedResourceForeground
		{ ColorRole::GitStageModifiedResourceForeground, { 0xE2, 0xC0, 0x8D } }, // gitDecoration.stageModifiedResourceForeground
		{ ColorRole::GitStageDeletedResourceForeground, { 0xC7, 0x4E, 0x39 } }, // gitDecoration.stageDeletedResourceForeground
		{ ColorRole::GitUntrackedResourceForeground, { 0x73, 0xC9, 0x91 } }, // gitDecoration.untrackedResourceForeground
		{ ColorRole::GitIgnoredResourceForeground, { 0x8C, 0x8C, 0x8C } }, // gitDecoration.ignoredResourceForeground
		{ ColorRole::GitConflictingResourceForeground, { 0xE4, 0x67, 0x6B } }, // gitDecoration.conflictingResourceForeground
		{ ColorRole::GitSubmoduleResourceForeground, { 0x8D, 0xB9, 0xE2 } }, // gitDecoration.submoduleResourceForeground
		{ ColorRole::QuickInputBackground, { 0x25, 0x25, 0x26 } }, // quickInput.background
		{ ColorRole::InputBackground, { 0x3C, 0x3C, 0x3C } }, // input.background
		{ ColorRole::InputBorder, { 0x3C, 0x3C, 0x3C } }, // input.border
		{ ColorRole::ListActiveSelectionBackground, { 0x09, 0x47, 0x71 } }, // list.activeSelectionBackground
		{ ColorRole::ListActiveSelectionForeground, { 0xFF, 0xFF, 0xFF } }, // list.activeSelectionForeground
		{ ColorRole::ListHoverBackground, { 0x2A, 0x2D, 0x2E } }, // list.hoverBackground
		{ ColorRole::ListFocusAndSelectionOutline, { 0x1F, 0x8A, 0xD2 } }, // list.focusAndSelectionOutline
		{ ColorRole::ScrollbarBackground, { 0x00, 0x00, 0x00, 0x00 } }, // scrollbar.background: transparent
		{ ColorRole::ScrollbarSliderBackground, { 0x79, 0x79, 0x79, 0x66 } }, // scrollbarSlider.background: #797979 at 40%
		{ ColorRole::ScrollbarSliderHoverBackground, { 0x64, 0x64, 0x64, 0xB3 } }, // scrollbarSlider.hoverBackground: #646464 at 70%
		{ ColorRole::ScrollbarSliderActiveBackground, { 0xBF, 0xBF, 0xBF, 0x66 } }, // scrollbarSlider.activeBackground: #BFBFBF at 40%
		{ ColorRole::EditorWhitespaceForeground, { 0xE3, 0xE4, 0xE2, 0x29 } }, // editorWhitespace.foreground
	};
	return dark;
}

constexpr ThemePalette CThemeService::SelectPalette(
	ThemeMode savedMode,
	bool highContrastActive,
	const ThemePalette& highContrastPalette
) noexcept
{
	return highContrastActive ? highContrastPalette : PaletteFor(savedMode);
}

constexpr ThemeFontSpec CThemeService::FontSpec(ThemeFontKind kind) noexcept
{
	switch (kind) {
	case ThemeFontKind::Chrome:
		return { L"Segoe UI Variable", L"Segoe UI", 8, FW_NORMAL, false };
	case ThemeFontKind::Editor:
		// VS Code's Windows editor density is approximately 14 device pixels at 100% DPI.
		return { L"Consolas", L"Cascadia Mono", 10, FW_NORMAL, true };
	case ThemeFontKind::Terminal:
	default:
		// VS Code's terminal defaults to a normal weight.  FW_LIGHT makes small
		// rasterized strokes disappear before ClearType can make them readable.
		return { L"Cascadia Mono", L"Consolas", 9, FW_NORMAL, true };
	}
}

} // namespace theme
