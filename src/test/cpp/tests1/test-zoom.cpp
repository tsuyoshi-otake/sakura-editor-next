/*! @file */
/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <algorithm>
#include "util/zoom.h"
#include "view/MiniMapOverview.h"
#include "workbench/WorkbenchZoom.h"

TEST( WorkbenchZoom, StepsClampsResetsAndScalesDpi )
{
	EXPECT_EQ(110, workbench::AdjustZoomPercent(100, 1));
	EXPECT_EQ(90, workbench::AdjustZoomPercent(100, -1));
	EXPECT_EQ(100, workbench::AdjustZoomPercent(170, 0));
	EXPECT_EQ(200, workbench::AdjustZoomPercent(200, 1));
	EXPECT_EQ(70, workbench::AdjustZoomPercent(70, -1));
	EXPECT_EQ(144U, workbench::ScaleDpi(120, 120));
}

TEST( MiniMapOverview, MapsEntireDocumentAndViewportConsistently )
{
	EXPECT_EQ(0, minimap::LineToPixel(0, 1000, 200));
	EXPECT_EQ(100, minimap::LineToPixel(500, 1000, 200));
	EXPECT_EQ(200, minimap::LineToPixel(1000, 1000, 200));
	EXPECT_EQ(0, minimap::PixelToLine(-1, 1000, 200));
	EXPECT_EQ(500, minimap::PixelToLine(100, 1000, 200));
	EXPECT_EQ(995, minimap::PixelToLine(199, 1000, 200));

	const auto viewport = minimap::ViewportToPixels(500, 550, 1000, 200);
	EXPECT_EQ(100, viewport.top);
	EXPECT_EQ(110, viewport.bottom);
	const auto onePixelViewport = minimap::ViewportToPixels(4, 5, 100000, 200);
	EXPECT_EQ(onePixelViewport.top + 1, onePixelViewport.bottom);
}

TEST(MiniMapOverview, EmptySurfaceAndEmptyLineSpanHaveNoProjection)
{
	constexpr minimap::Layout empty;
	static_assert(empty.LineToY(1) == 0);
	static_assert(empty.YToLine(1) == 0);
	const auto fill = minimap::Options::FromSettings({ .size = L"fill" });
	for (const auto& layout : {
		minimap::CalculateLayout(fill, { .lineCount = 0, .height = 200 }),
		minimap::CalculateLayout(fill, { .lineCount = 400, .height = 0 }),
		minimap::Layout{ 400, 2, 0, 1, 8, 1, true, 2 },
		minimap::Layout{ 400, 2, 4, 1, -1, 0, true, 2 },
		minimap::Layout{ 400, 500, 10, 1, 8, 1, true, 500 } }) {
		EXPECT_EQ(0, layout.LineToY(1));
		EXPECT_EQ(0, layout.YToLine(-1));
		EXPECT_EQ(0, layout.CenteredEditorTopForY(12));
		EXPECT_EQ(minimap::ViewportPixels{}, layout.viewport);
	}
}

TEST(MiniMapOverview, SampledOffsetsShareTheWholeDocumentProjectionAtBothEdges)
{
	constexpr minimap::Layout onePixel{ 100, 10, 40, 3, 1, 1, true, 10 };
	static_assert(onePixel.LineToY(9) == 0);
	static_assert(onePixel.LineToY(50) == 1);
	static_assert(onePixel.YToLine(100) == 10);
	EXPECT_EQ(1, onePixel.viewport.Height());

	constexpr minimap::Layout window{ 100, 80, 40, 5, 8, 1, true, 95 };
	EXPECT_EQ(20, window.visibleLineSpan);
	EXPECT_EQ(100, window.LastLineExclusive());
	for (int y = -1; y <= 9; ++y) {
		EXPECT_EQ(80 + minimap::PixelToLine(y, 20, 8), window.YToLine(y));
	}
	for (int line = 79; line <= 101; ++line) {
		EXPECT_EQ(minimap::LineToPixel(line - 80, 20, 8), window.LineToY(line));
	}
}

TEST( MiniMapOverview, ProportionalLayoutBoundsWorkToTheVisiblePixelBudget )
{
	minimap::Options options;
	const auto top = minimap::CalculateLayout(options, {
		.lineCount = 10000, .editorTopLine = 0, .editorVisibleLines = 50, .height = 600 });
	EXPECT_EQ(0, top.firstLine);
	EXPECT_EQ(300, top.visibleLineSpan);
	EXPECT_EQ(2, top.lineHeight);
	EXPECT_FALSE(top.sampled);
	EXPECT_EQ(0, top.viewport.top);
	EXPECT_EQ(100, top.viewport.bottom);

	const auto middle = minimap::CalculateLayout(options, {
		.lineCount = 10000, .editorTopLine = 5000, .editorVisibleLines = 50, .height = 600 });
	EXPECT_GT(middle.firstLine, 4800);
	EXPECT_LT(middle.firstLine, 5000);
	EXPECT_GE(middle.viewport.top, 0);
	EXPECT_LE(middle.viewport.bottom, middle.height);
	EXPECT_EQ(5000, middle.YToLine(middle.LineToY(5000)));
}

TEST( MiniMapOverview, FitAndFillUseStableWholeDocumentMappings )
{
	const auto fitOptions = minimap::Options::FromSettings({ .size = L"fit" });
	const auto fit = minimap::CalculateLayout(fitOptions, {
		.lineCount = 100, .editorTopLine = 25, .editorVisibleLines = 10, .height = 600 });
	EXPECT_EQ(2, fit.lineHeight);
	EXPECT_FALSE(fit.sampled);
	EXPECT_EQ(50, fit.viewport.top);
	EXPECT_EQ(70, fit.viewport.bottom);

	const auto fillOptions = minimap::Options::FromSettings({ .size = L"fill" });
	const auto fill = minimap::CalculateLayout(fillOptions, {
		.lineCount = 100, .editorTopLine = 25, .editorVisibleLines = 10, .height = 600 });
	EXPECT_EQ(6, fill.lineHeight);
	EXPECT_EQ(150, fill.viewport.top);
	EXPECT_EQ(210, fill.viewport.bottom);

	const auto sampled = minimap::CalculateLayout(fillOptions, {
		.lineCount = 100000, .editorTopLine = 50000, .editorVisibleLines = 100, .height = 500 });
	EXPECT_TRUE(sampled.sampled);
	EXPECT_EQ(250, sampled.viewport.top);
	EXPECT_EQ(50000, sampled.YToLine(sampled.LineToY(50100)));
	EXPECT_EQ(49950, sampled.CenteredEditorTopForY(250));
}

TEST( MiniMapOverview, SettingsClampLogicalScaleWithoutLimitingDevicePixels )
{
	const auto options = minimap::Options::FromSettings({
		.autohide = L"scroll", .size = L"unknown", .maxColumn = -1, .scale = 10 });
	EXPECT_EQ(minimap::AutoHide::Scroll, options.AutoHideMode());
	EXPECT_EQ(minimap::Size::Proportional, options.Sizing());
	EXPECT_EQ(1, options.MaxColumn());
	EXPECT_EQ(3, options.Scale());
	const auto zoomed = minimap::CalculateLayout(options,
		{ .lineCount = 50, .height = 120, .deviceScale = 6 });
	EXPECT_EQ(12, zoomed.lineHeight);
	EXPECT_EQ(10, zoomed.visibleLineSpan);
	EXPECT_EQ(11, minimap::PreferredWidthDip(options));

	const auto slider = minimap::ApplyContextCommand(options, minimap::ContextCommand::SliderAlways);
	EXPECT_TRUE(options.HasSamePaneLayout(slider));
	EXPECT_FALSE(options.HasSamePaneLayout(
		minimap::ApplyContextCommand(slider, minimap::ContextCommand::SideLeft)));
}

TEST( MiniMapOverview, PreferredWidthMatchesUpstreamColumnScaleContract )
{
	minimap::Options options;
	EXPECT_EQ(128, minimap::PreferredWidthDip(options));
	options = minimap::Options::FromSettings({ .maxColumn = 80, .scale = 3 });
	EXPECT_EQ(248, minimap::PreferredWidthDip(options));
}

TEST( MiniMapOverview, ContextMenuCommandsApplyTheVsCodeSettingModel )
{
	minimap::Options options;
	options = minimap::ApplyContextCommand(
		options, minimap::ContextCommand::ToggleRenderCharacters);
	EXPECT_FALSE(options.RenderCharacters());
	options = minimap::ApplyContextCommand(options, minimap::ContextCommand::SizeFill);
	EXPECT_EQ(minimap::Size::Fill, options.Sizing());
	options = minimap::ApplyContextCommand(options, minimap::ContextCommand::SliderAlways);
	EXPECT_EQ(minimap::ShowSlider::Always, options.SliderVisibility());
	options = minimap::ApplyContextCommand(options, minimap::ContextCommand::SideLeft);
	EXPECT_EQ(minimap::Side::Left, options.Placement());
	options = minimap::ApplyContextCommand(options, minimap::ContextCommand::ToggleEnabled);
	EXPECT_FALSE(options.Enabled());
}

TEST( MiniMapOverview, CompositionOnlySettingsRetainTheOverviewRaster )
{
	minimap::Options original;
	auto changed = minimap::Options::FromSettings({
		.autohide = L"mouseover", .side = L"left", .showSlider = L"always" });
	EXPECT_TRUE(minimap::HasSameOverviewRendering(original, changed));
	changed = minimap::ApplyContextCommand(changed, minimap::ContextCommand::ToggleRenderCharacters);
	EXPECT_FALSE(minimap::HasSameOverviewRendering(original, changed));
}

TEST( MiniMapOverview, ViewportOnlyMovementRetainsTheOverviewIdentity )
{
	minimap::Options options;
	for (const auto size : { L"fill", L"fit" }) {
		options = minimap::Options::FromSettings({ .size = size });
		const auto top = minimap::CalculateLayout(options, {
			.lineCount = 100, .editorTopLine = 0, .editorVisibleLines = 10, .height = 600 });
		const auto scrolled = minimap::CalculateLayout(options, {
			.lineCount = 100, .editorTopLine = 25, .editorVisibleLines = 10, .height = 600 });

		EXPECT_NE(top.viewport, scrolled.viewport);
		EXPECT_TRUE(minimap::HasSameOverviewIdentity(top, scrolled));
	}
}

TEST( MiniMapOverview, ProportionalOverviewIdentityTracksItsRasterWindow )
{
	minimap::Options options;
	const auto top = minimap::CalculateLayout(options, {
		.lineCount = 10000, .editorTopLine = 0, .editorVisibleLines = 50, .height = 600 });
	const auto scrolled = minimap::CalculateLayout(options, {
		.lineCount = 10000, .editorTopLine = 5000, .editorVisibleLines = 50, .height = 600 });

	EXPECT_NE(top.firstLine, scrolled.firstLine);
	EXPECT_NE(top.viewport, scrolled.viewport);
	EXPECT_FALSE(minimap::HasSameOverviewIdentity(top, scrolled));
}

/*!
	@brief 設定値の正当性判定
*/
bool ZoomSettingIsValid( const ZoomSetting& zoomSetting )
{
	return (zoomSetting.m_nValueMin <= zoomSetting.m_nValueMax)
		&& (0.0 <= zoomSetting.m_nValueUnit)
		&& std::is_sorted( zoomSetting.m_vZoomFactors.begin(), zoomSetting.m_vZoomFactors.end() );
}

/*!
 * @brief ZoomSetting構造体のテスト
 */
TEST( zoom, ZoomSetting )
{
	// 不正な引数 - テーブルが昇順になっていない
	EXPECT_EQ( false, ZoomSettingIsValid( ZoomSetting( {0.0, 2.0, 1.0}, 0.0, 0.0, 1.0 ) ) );

	// 不正な引数 - 最大最小があべこべ
	EXPECT_EQ( false, ZoomSettingIsValid( ZoomSetting( {1.0}, 1.0, 0.0, 1.0 ) ) );

	// 不正な引数 - 解像度が負数
	EXPECT_EQ( false, ZoomSettingIsValid( ZoomSetting( {1.0}, 0.0, 0.0, -1.0 ) ) );

	// 正しい引数 - テーブルに同一値が含まれる
	EXPECT_EQ( true, ZoomSettingIsValid( ZoomSetting( {0.0, 1.0, 1.0, 2.0}, 0.0, 0.0, 1.0 ) ) );

	// 正しい引数 - 解像度が0
	EXPECT_EQ( true, ZoomSettingIsValid( ZoomSetting( {0.0}, 0.0, 0.0, 0.0 ) ) );
}

/*!
 * @brief GetZoomedValue関数のテスト - 引数チェック
 */
TEST( zoom, GetZoomedValue_CheckArguments )
{
	// ズーム設定が不正
	EXPECT_EQ( false, GetZoomedValue( ZoomSetting( {1.0}, 1.0, 0.0, 0.0 ), 100.0, 1.0, 1, nullptr, nullptr ) );

	// ズームステップが0
	EXPECT_EQ( false, GetZoomedValue( ZoomSetting( {0.5, 1.0, 1.5}, 0.0, 200.0, 0.0 ), 100.0, 1.0, 0, nullptr, nullptr ) );

	// 出力引数はnullptrを許容
	EXPECT_EQ( true, GetZoomedValue( ZoomSetting( {0.5, 1.0, 1.5}, 0.0, 200.0, 0.0 ), 100.0, 1.0, 1, nullptr, nullptr ) );
}

/*!
 * @brief GetZoomedValue関数のテスト - 基本的な拡大/縮小
 */
TEST( zoom, GetZoomedValue_ZoomUpDown )
{
	const ZoomSetting setting_50_150_10( {0.1, 0.9, 0.95, 1.0, 1.05, 1.1, 2.0}, 50.0, 150.0, 10.0 );
	const ZoomSetting setting_5_300_10( {0.1, 0.9, 0.95, 1.0, 1.05, 1.1, 2.0}, 5.0, 300.0, 10.0 );
	const ZoomSetting setting_5_300_0( {0.1, 0.9, 0.95, 1.0, 1.05, 1.1, 2.0}, 5.0, 300.0, 0.0 );
	double nValue = 0.0;
	double nZoom = 0.0;

	// 拡大 - 変化が最小単位以上となるまで拡大(2ステップ分)
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, 1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 110.0, nValue );
	EXPECT_DOUBLE_EQ( 1.1, nZoom );

	// 拡大 - 指定通り
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, 2, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 110.0, nValue );
	EXPECT_DOUBLE_EQ( 1.1, nZoom );

	// 拡大 - 最大値による丸め込み
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, 3, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 150.0, nValue );
	EXPECT_DOUBLE_EQ( 1.5, nZoom );

	// 拡大 - ズームテーブル末尾の倍率を適用
	EXPECT_EQ( true, GetZoomedValue( setting_5_300_10, 100.0, 1.0, 4, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 200.0, nValue );
	EXPECT_DOUBLE_EQ( 2.0, nZoom );

	// 縮小 - 変化が最小単位以上となるまで縮小(2ステップ分)
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, -1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 90.0, nValue );
	EXPECT_DOUBLE_EQ( 0.9, nZoom );

	// 縮小 - 指定通り
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, -2, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 90.0, nValue );
	EXPECT_DOUBLE_EQ( 0.9, nZoom );

	// 縮小 - 最小値による丸め込み
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 1.0, -3, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 50.0, nValue );
	EXPECT_DOUBLE_EQ( 0.5, nZoom );

	// 縮小 - ズームテーブル先頭の倍率を適用
	EXPECT_EQ( true, GetZoomedValue( setting_5_300_10, 100.0, 1.0, -4, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 10.0, nValue );
	EXPECT_DOUBLE_EQ( 0.1, nZoom );

	// 拡大 - 最小単位なし
	EXPECT_EQ( true, GetZoomedValue( setting_5_300_0, 1.1, 1.0, 1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( nValue, 1.155 );
	EXPECT_DOUBLE_EQ( nZoom, 1.05 );
}

/*!
 * @brief GetZoomedValue関数のテスト - 基準値が上限/下限の範囲外
 */
TEST( zoom, GetZoomedValue_OutOfRange )
{
	const ZoomSetting setting_50_150_10( {0.1, 0.9, 0.95, 1.0, 1.05, 1.1, 2.0}, 50.0, 150.0, 10.0 );
	double nValue = 0.0;
	double nZoom = 0.0;

	// 上限値を超える値から拡大 -> ズーム不可
	EXPECT_EQ( false, GetZoomedValue( setting_50_150_10, 200.0, 1.0, 1, &nValue, &nZoom ) );

	// 上限値を超える値から縮小 -> 上限値を上回る状態で縮小
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 200.0, 1.0, -1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 190.0, nValue );
	EXPECT_DOUBLE_EQ( 0.95, nZoom );

	// 下限値を超える値から縮小 -> ズーム不可
	EXPECT_EQ( false, GetZoomedValue( setting_50_150_10, 10.0, 1.0, -1, &nValue, &nZoom ) );

	// 下限値を超える値から拡大 -> 下限値を下回る状態で拡大(変化が最小単位以上となるまで拡大(3ステップ分))
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 10.0, 1.0, 1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 20.0, nValue );
	EXPECT_DOUBLE_EQ( 2.0, nZoom );
}

/*!
 * @brief GetZoomedValue関数のテスト - 開始ズーム値がズームテーブルの範囲外
 */
TEST( zoom, GetZoomedValue_OutOfZoomTable )
{
	const ZoomSetting setting_50_150_10( {0.1, 0.9, 0.95, 1.0, 1.05, 1.1, 2.0}, 50.0, 150.0, 10.0 );
	double nValue = 0.0;
	double nZoom = 0.0;

	// ズームテーブル上限を上回る倍率から拡大 -> ズーム不可
	EXPECT_EQ( false, GetZoomedValue( setting_50_150_10, 100.0, 2.5, 1, &nValue, &nZoom ) );

	// ズームテーブル上限を上回る倍率から縮小 -> ズームテーブル末尾の倍率を適用
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 2.5, -1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 200.0, nValue );
	EXPECT_DOUBLE_EQ( 2.0, nZoom );

	// ズームテーブル下限を下回る倍率から縮小 -> ズーム不可
	EXPECT_EQ( false, GetZoomedValue( setting_50_150_10, 100.0, 0.08, -1, &nValue, &nZoom ) );

	// ズームテーブル下限を下回る倍率から拡大 -> ズームテーブル先頭の倍率を適用
	EXPECT_EQ( true, GetZoomedValue( setting_50_150_10, 100.0, 0.08, 1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 10.0, nValue );
	EXPECT_DOUBLE_EQ( 0.1, nZoom );
}

/*!
 * @brief GetZoomedValue関数のテスト - 縮小時の固有動作を狙ったテスト
 */
TEST( zoom, GetZoomedValue_FindingOneMoreChange )
{
	const ZoomSetting setting_0_100_10( {0.97, 0.98, 0.99, 1.0}, 0.0, 100.0, 10.0 );
	double nValue = 0.0;
	double nZoom = 0.0;
	// 探している最中にテーブル先頭まで到達
	EXPECT_EQ( true, GetZoomedValue( setting_0_100_10, 100.0, 1.0, -1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 90.0, nValue );
	EXPECT_DOUBLE_EQ( 0.97, nZoom );

	const ZoomSetting setting_95_100_10( {0.97, 0.98, 0.99, 1.0}, 95.0, 100.0, 10.0 );
	// 下限値に当たる
	EXPECT_EQ( true, GetZoomedValue( setting_95_100_10, 100.0, 1.0, -1, &nValue, &nZoom ) );
	EXPECT_DOUBLE_EQ( 95.0, nValue );
	EXPECT_DOUBLE_EQ( 0.95, nZoom );
}
