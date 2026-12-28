/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include "theme/CColorThemeRegistry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace {
using theme::ColorRole;

void ExpectParsedColor(std::wstring_view value, theme::ThemeColor expected)
{
	const auto parsed = theme::CColorThemeRegistry::ParseColor(value);
	ASSERT_TRUE(parsed.has_value());
	EXPECT_EQ(expected, *parsed);
}

TEST(CColorThemeRegistry, RegistersBuiltinThemesThroughTheVsCodeProjectionPath)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::CThemeService;
	using theme::ThemeMode;
	using theme::ThemeColor;

	CColorThemeRegistry registry;
	ASSERT_TRUE(registry.RegisterBuiltinThemes());
	const auto themes = registry.Themes();
	ASSERT_EQ(2U, themes.size());

	const auto darkInfo = std::find_if(themes.begin(), themes.end(), [](const auto& info) {
		return info.id == L"sakura.default-dark";
	});
	const auto lightInfo = std::find_if(themes.begin(), themes.end(), [](const auto& info) {
		return info.id == L"sakura.default-light";
	});
	ASSERT_NE(themes.end(), darkInfo);
	ASSERT_NE(themes.end(), lightInfo);
	EXPECT_EQ(L"Sakura Default Dark", darkInfo->label);
	EXPECT_EQ(L"Sakura Default Light", lightInfo->label);
	EXPECT_EQ(ColorThemeKind::Dark, darkInfo->kind);
	EXPECT_EQ(ColorThemeKind::Light, lightInfo->kind);

	const auto dark = registry.Load(L"sakura.default-dark");
	ASSERT_TRUE(dark.Succeeded()) << dark.Diagnostic().data();
	ASSERT_NE(nullptr, dark.Theme());
	EXPECT_EQ((ThemeColor{ 0x1E, 0x1E, 0x1E, 0xFF }), dark.Theme()->colors.at(L"editor.background"));
	EXPECT_EQ((ThemeColor{ 0x40, 0x40, 0x40, 0xFF }),
		dark.Theme()->colors.at(L"editorIndentGuide.background1"));
	EXPECT_FALSE(dark.Theme()->TokenColors().empty());
	ASSERT_TRUE(dark.Theme()->syntaxPalette.For(theme::ThemeSyntaxTokenKind::Comment).Foreground().has_value());
	EXPECT_EQ((ThemeColor{ 0x6A, 0x99, 0x55, 0xFF }), *dark.Theme()->syntaxPalette.For(theme::ThemeSyntaxTokenKind::Comment).Foreground());
	ASSERT_TRUE(dark.Theme()->syntaxPalette.For(theme::ThemeSyntaxTokenKind::String).Foreground().has_value());
	EXPECT_EQ((ThemeColor{ 0xCE, 0x91, 0x78, 0xFF }), *dark.Theme()->syntaxPalette.For(theme::ThemeSyntaxTokenKind::String).Foreground());
	EXPECT_TRUE(dark.Theme()->semanticTokenColors.empty());
	EXPECT_FALSE(dark.Theme()->semanticHighlighting);
	EXPECT_EQ(CThemeService::PaletteFor(ThemeMode::Dark), dark.Theme()->palette);

	const auto light = registry.Load(L"Sakura Default Light");
	ASSERT_TRUE(light.Succeeded()) << light.Diagnostic().data();
	ASSERT_NE(nullptr, light.Theme());
	EXPECT_EQ((ThemeColor{ 0xFF, 0xFF, 0xFF, 0xFF }), light.Theme()->colors.at(L"editor.background"));
	EXPECT_EQ((ThemeColor{ 0xF8, 0xF8, 0xF8, 0xFF }), light.Theme()->colors.at(L"sideBar.background"));
	EXPECT_EQ((ThemeColor{ 0x00, 0x5F, 0xB8, 0xFF }), light.Theme()->colors.at(L"focusBorder"));
	EXPECT_EQ((ThemeColor{ 0xE8, 0xE8, 0xE8, 0xFF }),
		light.Theme()->colors.at(L"list.activeSelectionBackground"));
	EXPECT_FALSE(light.Theme()->TokenColors().empty());
	EXPECT_TRUE(light.Theme()->semanticTokenColors.empty());
	EXPECT_FALSE(light.Theme()->semanticHighlighting);
	EXPECT_EQ(CThemeService::PaletteFor(ThemeMode::Light), light.Theme()->palette);
	EXPECT_EQ((ThemeColor{ 0xF8, 0xF8, 0xF8 }), light.Theme()->palette.Color(ColorRole::QuickInputBackground));
	EXPECT_EQ((ThemeColor{ 0xFF, 0xFF, 0xFF }), light.Theme()->palette.Color(ColorRole::InputBackground));
	EXPECT_EQ((ThemeColor{ 0xCE, 0xCE, 0xCE }), light.Theme()->palette.Color(ColorRole::InputBorder));
	EXPECT_EQ((ThemeColor{ 0xE8, 0xE8, 0xE8 }), light.Theme()->palette.Color(ColorRole::ListActiveSelectionBackground));
	EXPECT_EQ((ThemeColor{ 0x00, 0x00, 0x00 }), light.Theme()->palette.Color(ColorRole::ListActiveSelectionForeground));
	EXPECT_EQ((ThemeColor{ 0xF2, 0xF2, 0xF2 }), light.Theme()->palette.Color(ColorRole::ListHoverBackground));
	EXPECT_EQ((ThemeColor{ 0x00, 0x5F, 0xB8 }), light.Theme()->palette.Color(ColorRole::ListFocusAndSelectionOutline));
	EXPECT_EQ((ThemeColor{ 0x00, 0x00, 0x00, 0x00 }), light.Theme()->palette.Color(ColorRole::ScrollbarBackground));
	EXPECT_EQ((ThemeColor{ 0x64, 0x64, 0x64, 0x66 }), light.Theme()->palette.Color(ColorRole::ScrollbarSliderBackground));
	EXPECT_EQ((ThemeColor{ 0x64, 0x64, 0x64, 0xB3 }),
		light.Theme()->palette.Color(ColorRole::ScrollbarSliderHoverBackground));
	EXPECT_EQ((ThemeColor{ 0x00, 0x00, 0x00, 0x99 }),
		light.Theme()->palette.Color(ColorRole::ScrollbarSliderActiveBackground));
	EXPECT_EQ((ThemeColor{ 0x33, 0x33, 0x33, 0x33 }),
		light.Theme()->palette.Color(ColorRole::EditorWhitespaceForeground));
	EXPECT_EQ((ThemeColor{ 0xD3, 0xD3, 0xD3 }),
		light.Theme()->palette.Color(ColorRole::EditorIndentGuideBackground));

	// Registration is idempotent, including the stable picker order.
	ASSERT_TRUE(registry.RegisterBuiltinThemes());
	EXPECT_EQ(themes, registry.Themes());
	EXPECT_EQ(L"Sakura Default Dark", themes.front().label);
	EXPECT_EQ(L"Sakura Default Light", themes.back().label);
	registry.Clear();
	EXPECT_TRUE(registry.Themes().empty());
}

TEST(CColorThemeRegistry, PickerEntriesCompareTheExactLabelIdAndKind)
{
	using theme::ColorThemeInfo;
	using theme::ColorThemeKind;
	const ColorThemeInfo dark(L"theme", L"Example", ColorThemeKind::Dark);
	EXPECT_EQ(dark, ColorThemeInfo(L"theme", L"Example", ColorThemeKind::Dark));
	EXPECT_NE(dark, ColorThemeInfo(L"theme", L"EXAMPLE", ColorThemeKind::Dark));
	EXPECT_NE(dark, ColorThemeInfo(L"other", L"Example", ColorThemeKind::Dark));
	EXPECT_NE(dark, ColorThemeInfo(L"theme", L"Example", ColorThemeKind::Light));
}

TEST(CColorThemeRegistry, SavedModeFallbackAndPreviewHaveSeparateFailureContracts)
{
	using theme::CColorThemeRegistry;
	using theme::ThemeMode;
	CColorThemeRegistry registry;
	EXPECT_FALSE(registry.LoadConfigured({}, ThemeMode::Dark).Succeeded());
	ASSERT_TRUE(registry.RegisterBuiltinThemes());
	const auto preview = registry.Load(L"missing");
	EXPECT_FALSE(preview.Succeeded());
	EXPECT_EQ(nullptr, preview.Theme());
	EXPECT_EQ(L"color theme was not found: missing", preview.Diagnostic());
	EXPECT_FALSE(registry.Load(L"SAKURA.DEFAULT-LIGHT").Succeeded());
	const auto fallback = registry.LoadConfigured(L"missing", ThemeMode::Light);
	ASSERT_TRUE(fallback.Succeeded());
	EXPECT_EQ(theme::ColorThemeKind::Light, fallback.Theme()->info.kind);
	const auto empty = registry.LoadConfigured({}, ThemeMode::Dark);
	ASSERT_TRUE(empty.Succeeded());
	EXPECT_EQ(theme::ColorThemeKind::Dark, empty.Theme()->info.kind);

	auto explicitChoice = registry.LoadConfigured(L"sAkUrA DeFaUlT LiGhT", ThemeMode::Dark);
	ASSERT_TRUE(explicitChoice.Succeeded());
	EXPECT_TRUE(explicitChoice.Diagnostic().empty());
	const auto* original = explicitChoice.Theme();
	registry.Clear();
	EXPECT_FALSE(registry.Load(L"sakura.default-light").Succeeded());
	auto retained = std::move(explicitChoice).TakeTheme();
	ASSERT_EQ(original, retained.get());
	EXPECT_EQ(theme::ColorThemeKind::Light, retained->info.kind);
	ASSERT_FALSE(retained->TokenColors().empty());
	const auto* scopes = retained->TokenColors().data();
	const auto tokens = std::move(*retained).TakeTokenColors();
	EXPECT_EQ(scopes, tokens.data());
	EXPECT_FALSE(explicitChoice.Succeeded());
	ASSERT_TRUE(registry.RegisterBuiltinThemes());
	EXPECT_TRUE(registry.Load(L"sakura.default-light").Succeeded());
}

TEST(CColorThemeRegistry, ScopeViewsPreservePropertyOrderAndSemanticPriority)
{
	using theme::CColorThemeRegistry;
	using theme::ThemeColor;
	const ThemeColor first{ 1, 2, 3, 255 };
	const ThemeColor later{ 4, 5, 6, 255 };
	const ThemeColor semantic{ 7, 8, 9, 255 };
	const std::vector<theme::ThemeTokenColorRule> rules{
		{ { L"source.cpp,  EnTiTy.NaMe.FuNcTiOn.cpp\tSTRING.REGEXP" }, first, later, L"BoLd uNdErLiNe" },
		{ { L"function.extra, functionish" }, later, {}, L"Italic" },
		{ { L"stringish" }, semantic, {}, L"" },
	};
	const theme::ColorThemeSnapshot::ColorMap names{ { L"METHOD.declaration", semantic } };
	auto styles = CColorThemeRegistry::ProjectSyntaxPalette(rules, names, false);
	EXPECT_EQ(&styles.For(theme::ThemeSyntaxTokenKind::Invalid),
		&styles.For(static_cast<theme::ThemeSyntaxTokenKind>(255)));
	EXPECT_EQ(first, styles.For(theme::ThemeSyntaxTokenKind::Regexp).Foreground());
	EXPECT_TRUE(styles.For(theme::ThemeSyntaxTokenKind::Regexp).Bold());
	EXPECT_TRUE(styles.For(theme::ThemeSyntaxTokenKind::Regexp).Underline());
	EXPECT_FALSE(styles.For(theme::ThemeSyntaxTokenKind::String).Foreground().has_value());
	EXPECT_EQ(later, styles.For(theme::ThemeSyntaxTokenKind::Function).Foreground());
	EXPECT_EQ(later, styles.For(theme::ThemeSyntaxTokenKind::Function).Background());
	EXPECT_FALSE(styles.For(theme::ThemeSyntaxTokenKind::Function).Bold());
	EXPECT_FALSE(styles.For(theme::ThemeSyntaxTokenKind::Function).Underline());
	styles = CColorThemeRegistry::ProjectSyntaxPalette(rules, names, true);
	EXPECT_EQ(semantic, styles.For(theme::ThemeSyntaxTokenKind::Function).Foreground());
	EXPECT_EQ(later, styles.For(theme::ThemeSyntaxTokenKind::Function).Background());
}

TEST(CColorThemeRegistry, ParsesVsCodeColorForms)
{
	using theme::CColorThemeRegistry;
	using theme::ThemeColor;

	ExpectParsedColor(L"#1234", ThemeColor{ 0x11, 0x22, 0x33, 0x44 });
	ExpectParsedColor(L"#11223380", ThemeColor{ 0x11, 0x22, 0x33, 0x80 });
	ExpectParsedColor(L"rgba(10, 20, 30, 0.5)", ThemeColor{ 10, 20, 30, 128 });
	ExpectParsedColor(L"rgb(10,20,30)", ThemeColor{ 10, 20, 30, 0xFF });
	ExpectParsedColor(L"transparent", ThemeColor{ 0, 0, 0, 0 });
	EXPECT_FALSE(CColorThemeRegistry::ParseColor(L"#12").has_value());
	ExpectParsedColor(L"  TrAnSpArEnT\t", ThemeColor{ 0, 0, 0, 0 });
	ExpectParsedColor(L" #aBf ", ThemeColor{ 0xAA, 0xBB, 0xFF, 0xFF });
	EXPECT_FALSE(CColorThemeRegistry::ParseColor(L"rgb(256,0,0)").has_value());
	EXPECT_FALSE(CColorThemeRegistry::ParseColor(L"rgba(1,2,3,1.1)").has_value());
	const std::wstring_view clipped = L"xrgb(10,20,30)";
	EXPECT_FALSE(CColorThemeRegistry::ParseColor(clipped.substr(1, 10)).has_value());
}

TEST(CColorThemeRegistry, PreservesScrollbarAlphaUntilTheOwningSurfaceIsKnown)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	const std::map<std::wstring, ThemeColor, std::less<>> colors{
		{ L"scrollbar.background", ThemeColor{ 0x12, 0x34, 0x56, 0x20 } },
		{ L"scrollbarSlider.background", ThemeColor{ 0x21, 0x43, 0x65, 0x40 } },
		{ L"scrollbarSlider.hoverBackground", ThemeColor{ 0x32, 0x54, 0x76, 0x80 } },
		{ L"scrollbarSlider.activeBackground", ThemeColor{ 0x43, 0x65, 0x87, 0xC0 } },
	};
	const auto palette = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, colors);

	EXPECT_EQ((ThemeColor{ 0x12, 0x34, 0x56, 0x20 }), palette.Color(ColorRole::ScrollbarBackground));
	EXPECT_EQ((ThemeColor{ 0x21, 0x43, 0x65, 0x40 }), palette.Color(ColorRole::ScrollbarSliderBackground));
	EXPECT_EQ((ThemeColor{ 0x32, 0x54, 0x76, 0x80 }), palette.Color(ColorRole::ScrollbarSliderHoverBackground));
	EXPECT_EQ((ThemeColor{ 0x43, 0x65, 0x87, 0xC0 }), palette.Color(ColorRole::ScrollbarSliderActiveBackground));
}

TEST(CColorThemeRegistry, ProjectsExplicitMinimapTokensAndDerivesSliderFallbacks)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	const std::map<std::wstring, ThemeColor, std::less<>> fallbackColors{
		{ L"editor.background", ThemeColor{ 0x10, 0x20, 0x30, 0xFF } },
		{ L"scrollbarSlider.background", ThemeColor{ 0x21, 0x43, 0x65, 0x40 } },
		{ L"scrollbarSlider.hoverBackground", ThemeColor{ 0x32, 0x54, 0x76, 0x80 } },
		{ L"scrollbarSlider.activeBackground", ThemeColor{ 0x43, 0x65, 0x87, 0xC0 } },
	};
	auto palette = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, fallbackColors);
	EXPECT_EQ((ThemeColor{ 0x10, 0x20, 0x30, 0xFF }), palette.Color(ColorRole::MinimapBackground));
	EXPECT_EQ((ThemeColor{ 0x21, 0x43, 0x65, 0x20 }), palette.Color(ColorRole::MinimapSliderBackground));
	EXPECT_EQ((ThemeColor{ 0x32, 0x54, 0x76, 0x40 }), palette.Color(ColorRole::MinimapSliderHoverBackground));
	EXPECT_EQ((ThemeColor{ 0x43, 0x65, 0x87, 0x60 }), palette.Color(ColorRole::MinimapSliderActiveBackground));

	const std::map<std::wstring, ThemeColor, std::less<>> explicitColors{
		{ L"minimap.background", ThemeColor{ 0xAA, 0xBB, 0xCC, 0xFF } },
		{ L"minimap.foregroundOpacity", ThemeColor{ 0, 0, 0, 0x80 } },
		{ L"minimapSlider.background", ThemeColor{ 1, 2, 3, 0x70 } },
	};
	palette = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, explicitColors);
	EXPECT_EQ((ThemeColor{ 0xAA, 0xBB, 0xCC, 0xFF }), palette.Color(ColorRole::MinimapBackground));
	EXPECT_EQ(0x80, palette.Color(ColorRole::MinimapForegroundOpacity).Alpha());
	EXPECT_EQ((ThemeColor{ 1, 2, 3, 0x70 }), palette.Color(ColorRole::MinimapSliderBackground));
}

TEST(CColorThemeRegistry, PreservesEditorWhitespaceAlphaUntilTheEditorCanvasIsKnown)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	const std::map<std::wstring, ThemeColor, std::less<>> colors{
		{ L"editorWhitespace.foreground", ThemeColor{ 0x12, 0x34, 0x56, 0x40 } },
	};
	const auto palette = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, colors);

	EXPECT_EQ((ThemeColor{ 0x12, 0x34, 0x56, 0x40 }), palette.Color(ColorRole::EditorWhitespaceForeground));
}

TEST(CColorThemeRegistry, ProjectsTheStableIndentGuideTokenAndDeprecatedFallback)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	const auto deprecated = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"editorIndentGuide.background", ThemeColor{ 1, 2, 3, 0x80 } },
	});
	EXPECT_EQ((ThemeColor{ 1, 2, 3, 0x80 }), deprecated.Color(ColorRole::EditorIndentGuideBackground));

	const auto stable = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"editorIndentGuide.background", ThemeColor{ 1, 2, 3, 0x80 } },
		{ L"editorIndentGuide.background1", ThemeColor{ 4, 5, 6, 0x90 } },
	});
	EXPECT_EQ((ThemeColor{ 4, 5, 6, 0x90 }), stable.Color(ColorRole::EditorIndentGuideBackground));
}

// #416: upstream registers `list.dropBetweenBackground` as `iconForeground`.
TEST(CColorThemeRegistry, ProjectsTheListDropLineFromItsTokenOrTheIconForeground)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	EXPECT_EQ((ThemeColor{ 0xC5, 0xC5, 0xC5 }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {}).Color(ColorRole::ListDropBetweenBackground));
	EXPECT_EQ((ThemeColor{ 0x42, 0x42, 0x42 }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, {}).Color(ColorRole::ListDropBetweenBackground));
	const auto icon = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"icon.foreground", ThemeColor{ 0x10, 0x20, 0x30 } },
	});
	EXPECT_EQ((ThemeColor{ 0x10, 0x20, 0x30 }), icon.Color(ColorRole::ListDropBetweenBackground));
	const auto explicitLine = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"icon.foreground", ThemeColor{ 0x10, 0x20, 0x30 } },
		{ L"list.dropBetweenBackground", ThemeColor{ 0x40, 0x50, 0x60 } },
	});
	EXPECT_EQ((ThemeColor{ 0x40, 0x50, 0x60 }), explicitLine.Color(ColorRole::ListDropBetweenBackground));
}

// #415: upstream registers per-kind `list.dropBackground` defaults and Dark
// Modern's theme JSON overrides it, while `terminal.dropBackground` defaults to
// `editorGroup.dropBackground` and keeps its overlay alpha.
TEST(CColorThemeRegistry, ProjectsDropBackgroundsFromTheirTokensAndFallbacks)
{
	using theme::CColorThemeRegistry;
	using theme::ColorThemeKind;
	using theme::ThemeColor;

	EXPECT_EQ((ThemeColor{ 0x06, 0x2F, 0x4A }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {}).Color(ColorRole::ListDropBackground));
	EXPECT_EQ((ThemeColor{ 0xD6, 0xEB, 0xFF }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, {}).Color(ColorRole::ListDropBackground));
	const auto row = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"list.dropBackground", ThemeColor{ 0x38, 0x3B, 0x3D } },
	});
	EXPECT_EQ((ThemeColor{ 0x38, 0x3B, 0x3D }), row.Color(ColorRole::ListDropBackground));

	// `terminal.dropBackground` falls back to `editorGroup.dropBackground` and
	// keeps its alpha for the translucent overlay window.
	EXPECT_EQ((ThemeColor{ 0x53, 0x59, 0x5D, 0x80 }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {}).Color(ColorRole::TerminalDropBackground));
	EXPECT_EQ((ThemeColor{ 0x26, 0x77, 0xCB, 0x2E }),
		CColorThemeRegistry::ProjectPalette(ColorThemeKind::Light, {}).Color(ColorRole::TerminalDropBackground));
	const auto group = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"editorGroup.dropBackground", ThemeColor{ 0x10, 0x20, 0x30, 0x40 } },
	});
	EXPECT_EQ((ThemeColor{ 0x10, 0x20, 0x30, 0x40 }), group.Color(ColorRole::TerminalDropBackground));
	const auto terminal = CColorThemeRegistry::ProjectPalette(ColorThemeKind::Dark, {
		{ L"editorGroup.dropBackground", ThemeColor{ 0x10, 0x20, 0x30, 0x40 } },
		{ L"terminal.dropBackground", ThemeColor{ 0x40, 0x50, 0x60, 0x70 } },
	});
	EXPECT_EQ((ThemeColor{ 0x40, 0x50, 0x60, 0x70 }), terminal.Color(ColorRole::TerminalDropBackground));
}


} // namespace
