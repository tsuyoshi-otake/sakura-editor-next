/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include "theme/CThemeService.h"
#include "types/CTypeSupport.h"
#include "view/figures/CFigureStrategy.h"
#include "window/EditorTestSuite.hpp"

namespace theme {
namespace {

class VisibleWhitespaceBackgroundProbe final : public CFigureSpace {
public:
	[[nodiscard]] static COLORREF Resolve(
		EColorIndexType current, EColorIndexType underlying,
		COLORREF paintedBackground, COLORREF fallback) noexcept
	{
		return ResolveVisibleWhitespaceBackground(
			current, underlying, paintedBackground, fallback);
	}

	bool Match(const wchar_t*, int) const override { return false; }
	void DispSpace(CGraphics&, DispPos*, CEditView*, bool) const override { }
	EColorIndexType GetColorIdx() const override { return COLORIDX_SPACE; }
};

TEST(CThemeService, CompositingKeepsRawOpacityAndReturnsOpaqueChannels)
{
	constexpr ThemeColor ink{ 255, 0, 101, 128 };
	constexpr ThemeColor canvas{ 0, 255, 101, 27 };
	static_assert(CompositeThemeColor(ink, canvas) == ThemeColor{ 128, 127, 101 });
	EXPECT_EQ(canvas.WithAlpha(255), CompositeThemeColor(ink.WithAlpha(0), canvas));
	EXPECT_EQ(ink.WithAlpha(255), CompositeThemeColor(ink.WithAlpha(255), canvas));
	EXPECT_EQ(128, ink.Alpha());
	EXPECT_EQ(27, canvas.Alpha());
}

TEST(CThemeService, SurfaceOverridesPreserveUnrelatedRolesAndTheOriginalPalette)
{
	constexpr auto original = CThemeService::PaletteFor(ThemeMode::Dark);
	constexpr auto revised = original.WithColors({
		{ ColorRole::Panel, { 10, 20, 30 } },
		{ ColorRole::MinimapSliderBackground, { 40, 50, 60, 79 } },
	});
	static_assert(revised != original);
	EXPECT_EQ((ThemeColor{ 10, 20, 30 }), revised.Color(ColorRole::Panel));
	EXPECT_EQ((ThemeColor{ 40, 50, 60, 79 }), revised.Color(ColorRole::MinimapSliderBackground));
	EXPECT_EQ(original.Color(ColorRole::SideBar), revised.Color(ColorRole::SideBar));
	EXPECT_EQ(original.Color(ColorRole::BottomPanel), revised.Color(ColorRole::BottomPanel));
	EXPECT_EQ(original, CThemeService::PaletteFor(ThemeMode::Dark));
}

TEST(CThemeService, DarkPaletteMatchesWorkbenchTokensExactly)
{
	constexpr ThemePalette expected{
		{ ColorRole::Canvas, { 0x1E, 0x1E, 0x1E } },
		{ ColorRole::Panel, { 0x25, 0x25, 0x26 } },
		{ ColorRole::Raised, { 0x2A, 0x2D, 0x2E } },
		{ ColorRole::Border, { 0x45, 0x45, 0x45 } },
		{ ColorRole::PrimaryText, { 0xCC, 0xCC, 0xCC } },
		{ ColorRole::SecondaryText, { 0x96, 0x96, 0x96 } },
		{ ColorRole::DescriptionText, { 0x98, 0x98, 0x98 } },
		{ ColorRole::DisabledText, { 0x75, 0x75, 0x75 } },
		{ ColorRole::Accent, { 0x1F, 0x8A, 0xD2 } },
		{ ColorRole::HighlightText, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::TitleBar, { 0x3C, 0x3C, 0x3C } },
		{ ColorRole::ActivityBar, { 0x33, 0x33, 0x33 } },
		{ ColorRole::Danger, { 0xC4, 0x2B, 0x1C } },
		{ ColorRole::Warning, { 0xCC, 0xA7, 0x00 } },
		{ ColorRole::BottomPanel, { 0x25, 0x25, 0x26 } },
		{ ColorRole::SideBar, { 0x29, 0x31, 0x34 } },
		{ ColorRole::TerminalBackground, { 0x25, 0x25, 0x26 } },
		{ ColorRole::EditorGutterBackground, { 0x1E, 0x1E, 0x1E } },
		{ ColorRole::EditorLineNumberForeground, { 0x85, 0x85, 0x85 } },
		{ ColorRole::EditorLineNumberActiveForeground, { 0xCC, 0xCC, 0xCC } },
		{ ColorRole::DiffInsertedLineBackground, { 0x37, 0x3D, 0x29 } },
		{ ColorRole::DiffRemovedLineBackground, { 0x4B, 0x18, 0x18 } },
		{ ColorRole::DiffDiagonalFill, { 0x41, 0x41, 0x41 } },
		// `editor.findMatchHighlightBackground` (#EA5C0055) composited over each mode's own
		// sideBar, which is the surface the Search view draws its match highlight on.
		{ ColorRole::SearchMatchHighlightBackground, { 0x66, 0x37, 0x19 } },
		// The dark button role: the Sakura dark accent with lighten(accent, 0.2) as its hover.
		// These equal the ThemePalette member initializers, so omitting them would still pass
		// while asserting nothing about what the registry actually produces.
		{ ColorRole::ButtonBackground, { 0x1F, 0x8A, 0xD2 } },
		{ ColorRole::ButtonForeground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::ButtonHoverBackground, { 0x3F, 0xA1, 0xE3 } },
		{ ColorRole::ActivityBarBadgeBackground, { 0x00, 0x7A, 0xCC } },
		{ ColorRole::ActivityBarBadgeForeground, { 0xFF, 0xFF, 0xFF } },
		// The Git extension's registered `dark` gitDecoration defaults, verbatim and in
		// EFileDecorationColor order: added, modified, deleted, renamed, stageModified,
		// stageDeleted, untracked, ignored, conflicting, submodule.
		{ ColorRole::GitAddedResourceForeground, { 0x81, 0xB8, 0x8B } },
		{ ColorRole::GitModifiedResourceForeground, { 0xE2, 0xC0, 0x8D } },
		{ ColorRole::GitDeletedResourceForeground, { 0xC7, 0x4E, 0x39 } },
		{ ColorRole::GitRenamedResourceForeground, { 0x73, 0xC9, 0x91 } },
		{ ColorRole::GitStageModifiedResourceForeground, { 0xE2, 0xC0, 0x8D } },
		{ ColorRole::GitStageDeletedResourceForeground, { 0xC7, 0x4E, 0x39 } },
		{ ColorRole::GitUntrackedResourceForeground, { 0x73, 0xC9, 0x91 } },
		{ ColorRole::GitIgnoredResourceForeground, { 0x8C, 0x8C, 0x8C } },
		{ ColorRole::GitConflictingResourceForeground, { 0xE4, 0x67, 0x6B } },
		{ ColorRole::GitSubmoduleResourceForeground, { 0x8D, 0xB9, 0xE2 } },
		{ ColorRole::QuickInputBackground, { 0x25, 0x25, 0x26 } },
		{ ColorRole::InputBackground, { 0x3C, 0x3C, 0x3C } },
		{ ColorRole::InputBorder, { 0x3C, 0x3C, 0x3C } },
		{ ColorRole::ListActiveSelectionBackground, { 0x09, 0x47, 0x71 } },
		{ ColorRole::ListActiveSelectionForeground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::ListHoverBackground, { 0x2A, 0x2D, 0x2E } },
		{ ColorRole::ListFocusAndSelectionOutline, { 0x1F, 0x8A, 0xD2 } },
		{ ColorRole::ScrollbarBackground, { 0x00, 0x00, 0x00, 0x00 } },
		{ ColorRole::ScrollbarSliderBackground, { 0x79, 0x79, 0x79, 0x66 } },
		{ ColorRole::ScrollbarSliderHoverBackground, { 0x64, 0x64, 0x64, 0xB3 } },
		{ ColorRole::ScrollbarSliderActiveBackground, { 0xBF, 0xBF, 0xBF, 0x66 } },
		{ ColorRole::EditorWhitespaceForeground, { 0xE3, 0xE4, 0xE2, 0x29 } },
	};
	EXPECT_EQ(expected, CThemeService::PaletteFor(ThemeMode::Dark));
	EXPECT_EQ(ThemeMode::Dark, CThemeService::DefaultMode());

	// VS Code colors the watermark shortcut list with descriptionForeground, whose dark value is
	// transparent(foreground #CCCCCC, 0.7). Composited over the #1E1E1E editor canvas that is
	// 0.7 * 0xCC + 0.3 * 0x1E = 151.8, which rounds to the 0x98 channel value asserted above.
	constexpr ThemePalette dark = CThemeService::PaletteFor(ThemeMode::Dark);
	static_assert(dark.Color(ColorRole::DescriptionText).Red() == 0x98 && dark.Color(ColorRole::DescriptionText).Green() == 0x98
		&& dark.Color(ColorRole::DescriptionText).Blue() == 0x98);
	EXPECT_EQ(RGB(0x98, 0x98, 0x98), dark.Color(ColorRole::DescriptionText).ToColorRef());
}

TEST(CThemeService, LightPaletteMatchesWorkbenchTokensExactly)
{
	constexpr ThemePalette expected{
		{ ColorRole::Canvas, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::Panel, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::Raised, { 0xF2, 0xF2, 0xF2 } },
		{ ColorRole::Border, { 0xE5, 0xE5, 0xE5 } },
		{ ColorRole::PrimaryText, { 0x3B, 0x3B, 0x3B } },
		{ ColorRole::SecondaryText, { 0x3B, 0x3B, 0x3B } },
		{ ColorRole::DescriptionText, { 0x3B, 0x3B, 0x3B } },
		{ ColorRole::DisabledText, { 0xB0, 0xB0, 0xB0 } },
		{ ColorRole::Accent, { 0x00, 0x5F, 0xB8 } },
		{ ColorRole::HighlightText, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::TitleBar, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::ActivityBar, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::Danger, { 0xF8, 0x51, 0x49 } },
		{ ColorRole::Warning, { 0xBF, 0x88, 0x00 } },
		{ ColorRole::BottomPanel, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::SideBar, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::TerminalBackground, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::EditorGutterBackground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::EditorLineNumberForeground, { 0x6E, 0x76, 0x81 } },
		{ ColorRole::EditorLineNumberActiveForeground, { 0x17, 0x11, 0x84 } },
		{ ColorRole::DiffInsertedLineBackground, { 0xEB, 0xF1, 0xDD } },
		{ ColorRole::DiffRemovedLineBackground, { 0xFF, 0xCC, 0xCC } },
		{ ColorRole::DiffDiagonalFill, { 0xD3, 0xD3, 0xD3 } },
		// `editor.findMatchHighlightBackground` (#EA5C0055) composited over each mode's own
		// sideBar, which is the surface the Search view draws its match highlight on.
		{ ColorRole::SearchMatchHighlightBackground, { 0xF3, 0xC4, 0xA6 } },
		// The Light Modern workbench uses the same blue family for focus and buttons.
		{ ColorRole::ButtonBackground, { 0x00, 0x5F, 0xB8 } },
		{ ColorRole::ButtonForeground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::ButtonHoverBackground, { 0x02, 0x58, 0xA8 } },
		{ ColorRole::ActivityBarBadgeBackground, { 0x00, 0x5F, 0xB8 } },
		{ ColorRole::ActivityBarBadgeForeground, { 0xFF, 0xFF, 0xFF } },
		// The Git extension's registered `light` gitDecoration defaults, verbatim and in
		// EFileDecorationColor order. Spelled out because the ThemePalette member
		// initializers hold the dark values, which would make this assertion vacuous.
		{ ColorRole::GitAddedResourceForeground, { 0x58, 0x7C, 0x0C } },
		{ ColorRole::GitModifiedResourceForeground, { 0x89, 0x55, 0x03 } },
		{ ColorRole::GitDeletedResourceForeground, { 0xAD, 0x07, 0x07 } },
		{ ColorRole::GitRenamedResourceForeground, { 0x00, 0x71, 0x00 } },
		{ ColorRole::GitStageModifiedResourceForeground, { 0x89, 0x55, 0x03 } },
		{ ColorRole::GitStageDeletedResourceForeground, { 0xAD, 0x07, 0x07 } },
		{ ColorRole::GitUntrackedResourceForeground, { 0x00, 0x71, 0x00 } },
		{ ColorRole::GitIgnoredResourceForeground, { 0x8E, 0x8E, 0x90 } },
		{ ColorRole::GitConflictingResourceForeground, { 0xAD, 0x07, 0x07 } },
		{ ColorRole::GitSubmoduleResourceForeground, { 0x12, 0x58, 0xA7 } },
		{ ColorRole::QuickInputBackground, { 0xF8, 0xF8, 0xF8 } },
		{ ColorRole::InputBackground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::InputBorder, { 0xCE, 0xCE, 0xCE } },
		{ ColorRole::ListActiveSelectionBackground, { 0xE8, 0xE8, 0xE8 } },
		{ ColorRole::ListActiveSelectionForeground, { 0x00, 0x00, 0x00 } },
		{ ColorRole::ListHoverBackground, { 0xF2, 0xF2, 0xF2 } },
		{ ColorRole::ListFocusAndSelectionOutline, { 0x00, 0x5F, 0xB8 } },
		{ ColorRole::ScrollbarBackground, { 0x00, 0x00, 0x00, 0x00 } },
		{ ColorRole::ScrollbarSliderBackground, { 0x64, 0x64, 0x64, 0x66 } },
		{ ColorRole::ScrollbarSliderHoverBackground, { 0x64, 0x64, 0x64, 0xB3 } },
		{ ColorRole::ScrollbarSliderActiveBackground, { 0x00, 0x00, 0x00, 0x99 } },
		{ ColorRole::EditorWhitespaceForeground, { 0x33, 0x33, 0x33, 0x33 } },
		{ ColorRole::MinimapBackground, { 0xFF, 0xFF, 0xFF } },
		{ ColorRole::MinimapForegroundOpacity, { 0x00, 0x00, 0x00, 0xFF } },
		{ ColorRole::MinimapSliderBackground, { 0x64, 0x64, 0x64, 0x33 } },
		{ ColorRole::MinimapSliderHoverBackground, { 0x64, 0x64, 0x64, 0x59 } },
		{ ColorRole::MinimapSliderActiveBackground, { 0x00, 0x00, 0x00, 0x4C } },
		{ ColorRole::EditorIndentGuideBackground, { 0xD3, 0xD3, 0xD3 } },
		// #416: `list.dropBetweenBackground` defaults to the light `icon.foreground`.
		{ ColorRole::ListDropBetweenBackground, { 0x42, 0x42, 0x42 } },
		// #415: `list.dropBackground` registers #D6EBFF upstream for light themes.
		{ ColorRole::ListDropBackground, { 0xD6, 0xEB, 0xFF } },
		// #415: `terminal.dropBackground` defaults to `editorGroup.dropBackground`,
		// whose registered light value is #2677CB at 0.18 alpha; the role keeps its
		// alpha because the consumer is a translucent overlay window.
		{ ColorRole::TerminalDropBackground, { 0x26, 0x77, 0xCB, 0x2E } },
	};
	EXPECT_EQ(expected, CThemeService::PaletteFor(ThemeMode::Light));
	EXPECT_EQ((ThemeColor{ 0xC5, 0xC5, 0xC5 }),
		CThemeService::PaletteFor(ThemeMode::Dark).Color(ColorRole::ListDropBetweenBackground));
	EXPECT_EQ((ThemeColor{ 0x06, 0x2F, 0x4A }),
		CThemeService::PaletteFor(ThemeMode::Dark).Color(ColorRole::ListDropBackground));
	EXPECT_EQ((ThemeColor{ 0x53, 0x59, 0x5D, 0x80 }),
		CThemeService::PaletteFor(ThemeMode::Dark).Color(ColorRole::TerminalDropBackground));
}

class StatusBarThemeTest : public ::testing::Test, public ::window::EditorTestSuite {
protected:
	void SetUp() override { ASSERT_NO_FATAL_FAILURE(SetUpEditor()); }
	void TearDown() override { TearDownEditor(); }
};

TEST_F(StatusBarThemeTest, OwnerDrawnStatusTextUsesTheForegroundForTheAccentBackground)
{
	auto& bar = pcEditWnd->m_cStatusBar;
	for (const auto mode : { ThemeMode::Light, ThemeMode::Dark }) {
		auto palette = CThemeService::PaletteFor(mode);
		bar.SetPalette(palette);
		EXPECT_EQ(palette.Color(ColorRole::HighlightText).ToColorRef(), bar.GetTextColor());
		palette = palette.WithColors({ { ColorRole::HighlightText, { 0xDA, 0xF2, 0xFF } } });
		bar.SetPalette(palette);
		EXPECT_EQ(palette.Color(ColorRole::HighlightText).ToColorRef(), bar.GetTextColor());
	}
}

TEST(CThemeService, EditorWhitespaceRolesUseTheVsCodeTokenOverTheEditorCanvas)
{
	constexpr ThemePalette light = CThemeService::PaletteFor(ThemeMode::Light);
	constexpr ThemeColor resolved = CompositeThemeColor(light.Color(ColorRole::EditorWhitespaceForeground), light.Color(ColorRole::Canvas));
	static_assert(resolved == ThemeColor{ 0xD6, 0xD6, 0xD6 });

	EXPECT_TRUE(IsThemeEditorWhitespaceColor(COLORIDX_TAB));
	EXPECT_TRUE(IsThemeEditorWhitespaceColor(COLORIDX_SPACE));
	EXPECT_TRUE(IsThemeEditorWhitespaceColor(COLORIDX_ZENSPACE));
	EXPECT_TRUE(IsThemeEditorWhitespaceColor(COLORIDX_CTRLCODE));
	EXPECT_TRUE(IsThemeEditorWhitespaceColor(COLORIDX_EOL));
	EXPECT_FALSE(IsThemeEditorWhitespaceColor(COLORIDX_TEXT));
	EXPECT_FALSE(IsThemeEditorWhitespaceColor(COLORIDX_EOF));
}

TEST(CThemeService, VisibleWhitespaceKeepsThePaintedSyntaxBackgroundAcrossScrollRepaints)
{
	CThemeService::ClearActiveColorThemePalette();
	const COLORREF fallback = RGB(0x1E, 0x1E, 0x1E);
	const COLORREF paintedSyntaxBackground = RGB(0xFA, 0xFB, 0xFC);

	const auto light = CThemeService::PaletteFor(ThemeMode::Light);
	CThemeService::SetActiveColorThemePalette(light);
	EXPECT_EQ(paintedSyntaxBackground, VisibleWhitespaceBackgroundProbe::Resolve(
		COLORIDX_KEYWORD1, COLORIDX_KEYWORD1, paintedSyntaxBackground, fallback));

	EXPECT_EQ(fallback, VisibleWhitespaceBackgroundProbe::Resolve(
		COLORIDX_SELECT, COLORIDX_KEYWORD1, paintedSyntaxBackground, fallback));
	EXPECT_EQ(fallback, VisibleWhitespaceBackgroundProbe::Resolve(
		COLORIDX_SEARCH, COLORIDX_SEARCH, paintedSyntaxBackground, fallback));

	CThemeService::ClearActiveColorThemePalette();
	EXPECT_EQ(fallback, VisibleWhitespaceBackgroundProbe::Resolve(
		COLORIDX_KEYWORD1, COLORIDX_KEYWORD1, paintedSyntaxBackground, fallback));
}

TEST(CThemeService, HighContrastOverlayDoesNotChangeSavedModeSelection)
{
	constexpr ThemePalette highContrast{
		{ ColorRole::Canvas, { 1, 2, 3 } },
		{ ColorRole::Panel, { 4, 5, 6 } },
		{ ColorRole::Raised, { 7, 8, 9 } },
		{ ColorRole::Border, { 10, 11, 12 } },
		{ ColorRole::PrimaryText, { 13, 14, 15 } },
		{ ColorRole::SecondaryText, { 16, 17, 18 } },
		{ ColorRole::DescriptionText, { 19, 20, 21 } },
		{ ColorRole::DisabledText, { 22, 23, 24 } },
		{ ColorRole::Accent, { 25, 26, 27 } },
		{ ColorRole::HighlightText, { 28, 29, 30 } },
		{ ColorRole::TitleBar, { 31, 32, 33 } },
		{ ColorRole::ActivityBar, { 34, 35, 36 } },
		{ ColorRole::Danger, { 37, 38, 39 } },
		{ ColorRole::Warning, { 40, 41, 42 } },
		{ ColorRole::BottomPanel, { 43, 44, 45 } },
		{ ColorRole::SideBar, { 46, 47, 48 } },
		{ ColorRole::TerminalBackground, { 49, 50, 51 } },
		{ ColorRole::EditorGutterBackground, { 52, 53, 54 } },
		{ ColorRole::EditorLineNumberForeground, { 55, 56, 57 } },
		{ ColorRole::EditorLineNumberActiveForeground, { 58, 59, 60 } },
		{ ColorRole::DiffInsertedLineBackground, { 61, 62, 63 } },
		{ ColorRole::DiffRemovedLineBackground, { 64, 65, 66 } },
		{ ColorRole::DiffDiagonalFill, { 67, 68, 69 } },
		{ ColorRole::SearchMatchHighlightBackground, { 70, 71, 72 } },
	};
	EXPECT_EQ(highContrast, CThemeService::SelectPalette(ThemeMode::Dark, true, highContrast));
	EXPECT_EQ(CThemeService::PaletteFor(ThemeMode::Light),
		CThemeService::SelectPalette(ThemeMode::Light, false, highContrast));
}

TEST(CThemeService, HighContrastTerminalBackgroundUsesThePanelFace)
{
	const ThemePalette highContrast = CThemeService::HighContrastPalette();
	EXPECT_EQ(highContrast.Color(ColorRole::BottomPanel), highContrast.Color(ColorRole::TerminalBackground));
	EXPECT_EQ(highContrast.Color(ColorRole::Canvas), highContrast.Color(ColorRole::EditorGutterBackground));
	EXPECT_EQ(highContrast.Color(ColorRole::PrimaryText), highContrast.Color(ColorRole::EditorLineNumberForeground));
	EXPECT_EQ(highContrast.Color(ColorRole::PrimaryText), highContrast.Color(ColorRole::EditorLineNumberActiveForeground));
	EXPECT_EQ(highContrast.Color(ColorRole::PrimaryText), highContrast.Color(ColorRole::EditorWhitespaceForeground));
	EXPECT_EQ(highContrast.Color(ColorRole::PrimaryText), highContrast.Color(ColorRole::EditorIndentGuideBackground));
	EXPECT_EQ(highContrast.Color(ColorRole::PrimaryText), highContrast.Color(ColorRole::ListDropBetweenBackground));
	EXPECT_EQ(highContrast.Color(ColorRole::Accent), highContrast.Color(ColorRole::ListDropBackground));
	EXPECT_EQ((ThemeColor{ highContrast.Color(ColorRole::Accent).Red(), highContrast.Color(ColorRole::Accent).Green(),
		highContrast.Color(ColorRole::Accent).Blue(), 0x80 }), highContrast.Color(ColorRole::TerminalDropBackground));
}

TEST(CThemeService, ActiveColorThemePalettePublishesEditorProjectionWithoutCopying)
{
	CThemeService::ClearActiveColorThemePalette();
	EXPECT_EQ(nullptr, CThemeService::ActiveColorThemePalette());
	const auto light = CThemeService::PaletteFor(ThemeMode::Light);
	CThemeService::SetActiveColorThemePalette(light);
	const auto* active = CThemeService::ActiveColorThemePalette();
	ASSERT_NE(nullptr, active);
	EXPECT_EQ(light.Color(ColorRole::Canvas), active->Color(ColorRole::Canvas));
	EXPECT_EQ(light.Color(ColorRole::PrimaryText), active->Color(ColorRole::PrimaryText));
	CThemeService::ClearActiveColorThemePalette();
}

TEST(CThemeService, FontPolicyPrefersNativeWindowsElevenFamilies)
{
	const auto chrome = CThemeService::FontSpec(ThemeFontKind::Chrome);
	EXPECT_STREQ(L"Segoe UI Variable", chrome.preferredFamily);
	EXPECT_STREQ(L"Segoe UI", chrome.fallbackFamily);
	EXPECT_EQ(8, chrome.pointSize);
	EXPECT_FALSE(chrome.fixedPitch);

	const auto editor = CThemeService::FontSpec(ThemeFontKind::Editor);
	EXPECT_STREQ(L"Consolas", editor.preferredFamily);
	EXPECT_STREQ(L"Cascadia Mono", editor.fallbackFamily);
	EXPECT_EQ(10, editor.pointSize);
	EXPECT_TRUE(editor.fixedPitch);

	const auto terminal = CThemeService::FontSpec(ThemeFontKind::Terminal);
	EXPECT_STREQ(L"Cascadia Mono", terminal.preferredFamily);
	EXPECT_STREQ(L"Consolas", terminal.fallbackFamily);
	EXPECT_EQ(9, terminal.pointSize);
	EXPECT_EQ(FW_NORMAL, terminal.weight);
	EXPECT_TRUE(terminal.fixedPitch);
}

} // namespace
} // namespace theme
