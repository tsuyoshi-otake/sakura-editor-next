/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "theme/CThemeService.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace theme {

//! The four values used by VS Code's ColorThemeKind API and theme manifests.
enum class ColorThemeKind : std::uint8_t {
	Light,
	Dark,
	HighContrast,
	HighContrastLight,
};

//! The picker and a resolved snapshot each own their labels. Clearing the
//! registry cannot invalidate either value.
struct ColorThemeInfo final {
	ColorThemeInfo(std::wstring_view themeId, std::wstring_view themeLabel, ColorThemeKind themeKind)
		: id(themeId), label(themeLabel), kind(themeKind) {}

	const std::wstring id;
	const std::wstring label;
	const ColorThemeKind kind;

	// The picker compares complete display entries. Case folding belongs
	// only to the registry's fallback lookup by saved label.
	[[nodiscard]] bool operator==(const ColorThemeInfo& other) const noexcept
	{
		return id == other.id && label == other.label && kind == other.kind;
	}
};

//! Publish the parsed colors and their projections together. Only the raw
//! scopes are transferred once, when the window commits the resolved theme.
class ColorThemeSnapshot final {
public:
	using ColorMap = std::map<std::wstring, ThemeColor, std::less<>>;
	ColorThemeSnapshot(std::wstring_view id, std::wstring_view label, ColorThemeKind kind,
		ColorMap&& colors, std::vector<ThemeTokenColorRule>&& tokens,
		ColorMap&& semanticColors, bool enableSemantic);

	const ColorThemeInfo info;
	const ColorMap colors;
	const ColorMap semanticTokenColors;
	const bool semanticHighlighting;
	const ThemePalette palette;
	const ThemeSyntaxPalette syntaxPalette;

	[[nodiscard]] const std::vector<ThemeTokenColorRule>& TokenColors() const & noexcept { return m_tokenColors; }
	const std::vector<ThemeTokenColorRule>& TokenColors() const && = delete;
	[[nodiscard]] std::vector<ThemeTokenColorRule> TakeTokenColors() && noexcept { return std::move(m_tokenColors); }

private:
	std::vector<ThemeTokenColorRule> m_tokenColors;
};

class ColorThemeLoadResult final {
public:
	[[nodiscard]] bool Succeeded() const noexcept { return m_theme != nullptr; }
	[[nodiscard]] const ColorThemeSnapshot* Theme() const & noexcept { return m_theme.get(); }
	[[nodiscard]] std::unique_ptr<ColorThemeSnapshot> TakeTheme() && noexcept { return std::move(m_theme); }
	[[nodiscard]] std::wstring_view Diagnostic() const & noexcept;
	const ColorThemeSnapshot* Theme() const && = delete;
	std::wstring_view Diagnostic() const && = delete;

private:
	friend class CColorThemeRegistry;
	ColorThemeLoadResult() = default;
	std::unique_ptr<ColorThemeSnapshot> m_theme;
	std::wstring m_diagnostic;
};

//! Window-local registry for Sakura's bundled color themes.
class CColorThemeRegistry final {
public:
	CColorThemeRegistry() = default;
	CColorThemeRegistry(const CColorThemeRegistry&) = delete;
	CColorThemeRegistry& operator=(const CColorThemeRegistry&) = delete;

	//! Enable both embedded documents in this window. Repeated calls are idempotent.
	[[nodiscard]] bool RegisterBuiltinThemes() noexcept;
	void Clear() noexcept;

	[[nodiscard]] std::vector<ColorThemeInfo> Themes() const;
	//! Resolves by stable theme id first, then by the user-facing label.
	//! Label matching is case-insensitive.
	[[nodiscard]] ColorThemeLoadResult Load(std::wstring_view idOrLabel) const noexcept;
	//! Persisted settings fall back to the saved mode. A picker preview must
	//! instead use Load directly so an unknown choice cannot replace the active theme.
	[[nodiscard]] ColorThemeLoadResult LoadConfigured(std::wstring_view selected, ThemeMode saved) const noexcept;
	//! Stable IDs used when no explicit workbench.colorTheme setting exists.
	[[nodiscard]] static constexpr std::wstring_view BuiltinThemeId(ThemeMode mode) noexcept
	{
		return mode == ThemeMode::Light ? L"sakura.default-light" : L"sakura.default-dark";
	}

	//! Supports VS Code's documented #RGB/#RGBA/#RRGGBB/#RRGGBBAA values and the
	//! common transparent/rgb()/rgba() forms found in published themes.
	[[nodiscard]] static std::optional<ThemeColor> ParseColor(std::wstring_view value) noexcept;
	[[nodiscard]] static ThemeMode ModeForKind(ColorThemeKind kind) noexcept;
	//! Maps the standard VS Code workbench color IDs into Sakura's semantic palette.
	[[nodiscard]] static ThemePalette ProjectPalette(
		ColorThemeKind kind, const std::map<std::wstring, ThemeColor, std::less<>>& colors) noexcept;
	//! Maps standard TextMate scopes and semantic token names into the native
	//! renderer's typed categories. The mapping is intentionally fail-closed for
	//! scopes that do not have a Sakura equivalent.
	[[nodiscard]] static ThemeSyntaxPalette ProjectSyntaxPalette(
		const std::vector<ThemeTokenColorRule>& tokenColors,
		const std::map<std::wstring, ThemeColor, std::less<>>& semanticTokenColors,
		bool semanticHighlighting) noexcept;

private:
	bool m_registered = false;
};

} // namespace theme
