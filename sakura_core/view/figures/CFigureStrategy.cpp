/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "view/CEditView.h" // SColorStrategyInfo
#include "view/CViewFont.h"
#include "CFigureStrategy.h"
#include "doc/layout/CLayout.h"
#include "charset/charcode.h"
#include "debug/StartupTrace.h"
#include "types/CTypeSupport.h"
#include "apiwrap/StdApi.h"

namespace
{
CStartupTrace::NonBlockTextCategory ClassifyNonBlockText(const wchar_t code, const int utf16Length) noexcept
{
	if (utf16Length != 1) {
		return CStartupTrace::NonBlockTextCategory::SurrogatePair;
	}
	if ((0x0300 <= code && code <= 0x036f)
		|| (0x1ab0 <= code && code <= 0x1aff)
		|| (0x1dc0 <= code && code <= 0x1dff)
		|| (0x20d0 <= code && code <= 0x20ff)
		|| (0x302a <= code && code <= 0x302f)
		|| (0x3099 <= code && code <= 0x309a)
		|| (0xfe00 <= code && code <= 0xfe0f)
		|| (0xfe20 <= code && code <= 0xfe2f)) {
		return CStartupTrace::NonBlockTextCategory::CombiningOrVariation;
	}
	if (0x3000 <= code && code <= 0x303f) {
		return CStartupTrace::NonBlockTextCategory::CjkSymbolsAndPunctuation;
	}
	if (0x2000 <= code && code <= 0x206f) {
		return CStartupTrace::NonBlockTextCategory::GeneralPunctuation;
	}
	if (0x0080 <= code && code <= 0x024f) {
		return CStartupTrace::NonBlockTextCategory::LatinExtended;
	}
	return CStartupTrace::NonBlockTextCategory::OtherBmp;
}
}

bool CFigure_Text::IsBlockRenderableCodeUnit(const wchar_t code) noexcept
{
	// Keep combining marks, variation selectors, multi-unit characters, and
	// paired vertical kana marks out of shared runs.  The punctuation ranges
	// below contain spacing characters used between otherwise block-safe
	// Japanese text, so treating them as block-safe avoids one GDI call per
	// punctuation mark without changing font, color, or clipping boundaries.
	return (0x20 <= code && code <= 0x7f) // ASCII
		|| (0x2e80 <= code && code <= 0x2fdf) // CJK radicals
		|| code == 0x3001 // ideographic comma
		|| code == 0x3002 // ideographic full stop
		|| (0x3008 <= code && code <= 0x301f) // CJK brackets, dash, and quotation marks
		|| code == 0x3030 // wavy dash
		|| (0x3041 <= code && code <= 0x3096) // Hiragana
		|| (0x30a1 <= code && code <= 0x30fa) // Katakana, excluding combining marks
		|| code == 0x30a0 // Katakana-Hiragana double hyphen
		|| (0x30fb <= code && code <= 0x30ff) // Katakana punctuation and spacing marks
		|| (0x3400 <= code && code <= 0x4dbf) // CJK Unified Ideographs Extension A
		|| (0x4e00 <= code && code <= 0x9fff) // CJK Unified Ideographs
		|| (0xf900 <= code && code <= 0xfaff) // CJK Compatibility Ideographs
		|| (0xff01 <= code && code <= 0xff5e) // Fullwidth ASCII
		|| (0xff61 <= code && code <= 0xff9f); // Halfwidth Katakana
}

FigureRenderType CFigure_Text::GetRenderType(const SColorStrategyInfo* pInfo)
{
	const auto* line = pInfo->GetDocLine();
	const auto* text = line->GetPtr();
	const int nIdx = pInfo->GetPosInLogic();
	const int nLength =	CNativeW::GetSizeOfChar(
						text,
						line->GetLengthWithoutEOL(),
						nIdx
					);
	const int fontNo = (nLength == 2 ? WCODE::GetFontNo2(text[nIdx], text[nIdx+1]):
			WCODE::GetFontNo(text[nIdx]));
	FigureRenderType nType = 0;
	if(nLength == 1){
		const wchar_t code = text[nIdx];
		// IsBlockRenderableCodeUnit() is the wider of the two block predicates:
		// it also admits the CJK bracket, dash, and quotation range that sits
		// between otherwise block-safe Japanese text.
		if(IsBlockRenderableCodeUnit(code)){
			nType = 1;
		}
	}
	if (pInfo->CollectStartupPaintMetrics() && nType == 0) {
		CStartupTrace::AccumulateFirstContentNonBlockText(
			ClassifyNonBlockText(text[nIdx], nLength));
	}
	return (fontNo << 1) | nType;
}

bool CFigure_Text::IsBlockSafeCodeUnit(const wchar_t code) noexcept
{
	// Unshaped characters which can share one ExtTextOut call.  Keep this list
	// deliberately narrower than Unicode blocks containing combining marks.
	return (0x20 <= code && code <= 0x7f) // ASCII
		|| code == 0x3001 // IDEOGRAPHIC COMMA
		|| code == 0x3002 // IDEOGRAPHIC FULL STOP
		|| (0x2E80 <= code && code <= 0x2FDF) // 漢字部首
		|| (0x3041 <= code && code <= 0x3096) // ひらがな
		|| (0x30A1 <= code && code <= 0x30FA) // カタカナ(合成用濁点などを除く)
		|| (0x3400 <= code && code <= 0x4DBF) // CJK統合漢字拡張A
		|| (0x4E00 <= code && code <= 0x9FFF) // CJK統合漢字
		|| (0xF900 <= code && code <= 0xFAFF) // CJK互換漢字
		|| (0xFF01 <= code && code <= 0xFF5E) // 全角ASCII
		|| (0xFF61 <= code && code <= 0xFF9F); // 半角カナ
}

int CFigure_Text::FowardChars(SColorStrategyInfo* pInfo)
{
	const auto* line = pInfo->GetDocLine();
	const auto* text = line->GetPtr();
	int nIdx = pInfo->GetPosInLogic();
	int nLength =	CNativeW::GetSizeOfChar(	// サロゲートペア対策	2008.10.12 ryoji
						text,
						line->GetLengthWithoutEOL(),
						nIdx
					);
	pInfo->AdvanceInLogic(CLogicInt(nLength));
	if (!pInfo->CollectStartupPaintMetrics()) {
		return pInfo->View().GetTextMetrics().CalcTextWidth3(text + nIdx, nLength);
	}
	LARGE_INTEGER begin{};
	::QueryPerformanceCounter(&begin);
	const int width = pInfo->View().GetTextMetrics().CalcTextWidth3(
		text + nIdx, nLength);
	LARGE_INTEGER end{};
	::QueryPerformanceCounter(&end);
	CStartupTrace::AccumulateFirstContentAdvanceWidth(end.QuadPart - begin.QuadPart, nLength);
	return width;
}

bool CFigure_Text::DrawImpBlock(SColorStrategyInfo* pInfo, int nPos, int nLength)
{
	const auto* line = pInfo->GetDocLine();
	const auto* text = line->GetPtr();
	int nIdx = nPos;
	bool bTrans = pInfo->View().IsBkBitmap() && CTypeSupport(&pInfo->View(), COLORIDX_TEXT).GetBackColor() == GetBkColor(pInfo->Graphics());
	int nLengthFirst = CNativeW::GetSizeOfChar(
						text,
						line->GetLengthWithoutEOL(),
						nPos
					);

	// 先頭の文字のフォントを採用する。フォント判別は上位で行う必要がある
	int fontNo = (nLengthFirst == 2 ? WCODE::GetFontNo2(text[nIdx], text[nIdx+1]):
			WCODE::GetFontNo(text[nIdx]));
	if (pInfo->CollectStartupPaintMetrics()) {
		CStartupTrace::AccumulateFirstContentTextBlock(nLength, fontNo != 0);
	}
	if( fontNo ){
		CTypeSupport cCurrentType(&pInfo->View(), pInfo->GetCurrentColor());	// 周辺の色（現在の指定色/選択色）
		CTypeSupport cCurrentType2(&pInfo->View(), pInfo->GetCurrentColor2());	// 周辺の色（現在の指定色）
		bool blendColor = pInfo->GetCurrentColor() != pInfo->GetCurrentColor2() && cCurrentType.GetTextColor() == cCurrentType.GetBackColor();
		const SFontAttr attributes{ (blendColor ? cCurrentType2.IsBoldFont() : cCurrentType.IsBoldFont()), (blendColor ? cCurrentType2.HasUnderLine() : cCurrentType.HasUnderLine()) };
		const auto sFont = pInfo->View().GetFontset().ChooseFont(fontNo, attributes);
		pInfo->Graphics().PushMyFont(sFont);
	}
	int nHeightMargin = pInfo->View().GetTextMetrics().GetCharHeightMarginByFontNo(fontNo);
	pInfo->View().GetTextDrawer().DispText(
		pInfo->Graphics(),
		&pInfo->Position(),
		nHeightMargin,
		&text[nIdx],
		nLength,
		bTrans,
		pInfo->CollectStartupPaintMetrics()
	);
	if( fontNo ){
		pInfo->Graphics().PopMyFont();
	}
	// pInfo->AdvanceInLogic(CLogicInt(nLength)); ここでは進めない
	return true;
}

bool CFigure_Text::DrawImp(SColorStrategyInfo* pInfo)
{
	const auto* line = pInfo->GetDocLine();
	const auto* text = line->GetPtr();
	// 1文字前提
	const int nLength = CNativeW::GetSizeOfChar(	// 行末以外はここでスキャン位置を１字進める
		text,
		line->GetLengthWithoutEOL(),
		pInfo->GetPosInLogic()
		);
	DrawImpBlock(pInfo, pInfo->GetPosInLogic(), nLength);
	pInfo->AdvanceInLogic(CLogicInt(nLength));
	return true;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         描画統合                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      CFigureSpace                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
bool CFigureSpace::DrawImp(SColorStrategyInfo* pInfo)
{
	bool bTrans = DrawImp_StyleSelect(pInfo);
	DispPos sPos(pInfo->Position());	// 現在位置を覚えておく
	DispSpace(pInfo->Graphics(), &pInfo->Position(), &pInfo->View(), bTrans);	// 空白描画
	DrawImp_StylePop(pInfo);
	DrawImp_DrawUnderline(pInfo, sPos);
	// 1文字前提
	// 行末以外はここでスキャン位置を１字進める
	const auto* line = pInfo->GetDocLine();
	pInfo->AdvanceInLogic(CNativeW::GetSizeOfChar(
		line->GetPtr(), line->GetLengthWithoutEOL(), pInfo->GetPosInLogic()));
	return true;
}

bool CFigureSpace::DrawImp_StyleSelect(SColorStrategyInfo* pInfo)
{
	// この DrawImp はここ（基本クラス）でデフォルト動作を実装しているが
	// 仮想関数なので派生クラス側のオーバーライドで個別に仕様変更可能
	CEditView* pcView = &pInfo->View();

	CTypeSupport cCurrentType(pcView, pInfo->GetCurrentColor());	// 周辺の色（現在の指定色/選択色）
	CTypeSupport cCurrentType2(pcView, pInfo->GetCurrentColor2());	// 周辺の色（現在の指定色）
	CTypeSupport cTextType(pcView, COLORIDX_TEXT);				// テキストの指定色
	CTypeSupport cSpaceType(pcView, GetDispColorIdx());	// 空白の指定色
	CTypeSupport cCurrentTypeBg(pcView, pInfo->GetCurrentColorBg());

	// 空白記号類は特に明示指定した部分以外はなるべく周辺の指定に合わせるようにしてみた	// 2009.05.30 ryoji
	// 例えば、下線を指定していない場合、正規表現キーワード内なら正規表現キーワード側の下線指定に従うほうが自然な気がする。
	// （そのほうが空白記号の「表示」をチェックしていない場合の表示に近い）
	//
	// 前景色・背景色の扱い
	// ・通常テキストとは異なる色が指定されている場合は空白記号の側の指定色を使う
	// ・通常テキストと同じ色が指定されている場合は周辺の色指定に合わせる
	// 太字の扱い
	// ・空白記号か周辺のどちらか一方でも太字指定されていれば「前景色・背景色の扱い」で決定した前景色で太字にする
	// 下線の扱い
	// ・空白記号で下線指定されていれば「前景色・背景色の扱い」で決定した前景色で下線を引く
	// ・空白記号で下線指定されておらず周辺で下線指定されていれば周辺の前景色で下線を引く
	// [選択]レンダリング中
	// ・混合色の場合は従来通り。
	COLORREF crText;
	COLORREF crBack;
	bool blendColor = pInfo->GetCurrentColor() != pInfo->GetCurrentColor2() && cCurrentType.GetTextColor() == cCurrentType.GetBackColor(); // 選択混合色
	bool bBold;
	if( blendColor ){
		const CTypeSupport& cCurrentType3 = (cCurrentType2.GetBackColor() == cTextType.GetBackColor() ? cCurrentTypeBg: cCurrentType2);
		const CTypeSupport& cText = cSpaceType.GetTextColor() == cTextType.GetTextColor() ? cCurrentType2 : cSpaceType;
		const CTypeSupport& cBack = cSpaceType.GetBackColor() == cTextType.GetBackColor() ? cCurrentType3 : cSpaceType;
		crText = pcView->GetTextColorByColorInfo2(cCurrentType.GetColorInfo(), cText.GetColorInfo());
		crBack = pcView->GetBackColorByColorInfo2(cCurrentType.GetColorInfo(), cBack.GetColorInfo());
		bBold = cCurrentType2.IsBoldFont();
	}else{
		const CTypeSupport& cCurrentType1 = (cCurrentType.GetBackColor() == cTextType.GetBackColor() ? cCurrentTypeBg: cCurrentType);
		const CTypeSupport& cText = cSpaceType.GetTextColor() == cTextType.GetTextColor() ? cCurrentType : cSpaceType;
		const CTypeSupport& cBack = cSpaceType.GetBackColor() == cTextType.GetBackColor() ? cCurrentType1 : cSpaceType;
		crText = cText.GetTextColor();
		crBack = cBack.GetBackColor();
		bBold = cCurrentType.IsBoldFont();
	}
	crBack = ResolveVisibleWhitespaceBackground(
		pInfo->GetCurrentColor(), pInfo->GetCurrentColor2(),
		::GetBkColor(pInfo->Graphics()), crBack);
	//cSpaceType.SetGraphicsState_WhileThisObj(pInfo->gr);

	pInfo->Graphics().PushTextForeColor(crText);
	pInfo->Graphics().PushTextBackColor(crBack);
	// Figureが下線指定ならこちらで下線を指定。元の色のほうが下線指定なら、DrawImp_DrawUnderlineで下線だけ指定
	const SFontAttr attributes{ cSpaceType.IsBoldFont() || bBold, cSpaceType.HasUnderLine() };
	const auto sFont = pInfo->View().GetFontset().ChooseFont(0, attributes);
	pInfo->Graphics().PushMyFont(sFont);
	bool bTrans = pcView->IsBkBitmap() && cTextType.GetBackColor() == crBack;
	return bTrans;
}

COLORREF CFigureSpace::ResolveVisibleWhitespaceBackground(
	EColorIndexType current, EColorIndexType underlying,
	COLORREF paintedBackground, COLORREF fallback) noexcept
{
	if (theme::CThemeService::ActiveColorThemePalette() == nullptr) {
		return fallback;
	}
	// A different underlying style already requires the explicit background.
	if (current != underlying || current == COLORIDX_SELECT
		|| (COLORIDX_SEARCH <= current && current <= COLORIDX_SEARCHTAIL)) {
		return fallback;
	}
	// SetCurrentColor has already projected TextMate foreground/background tokens
	// into this DC. Reuse that resolved surface instead of the legacy type
	// background, which may still contain the previously selected dark theme.
	return paintedBackground;
}

void CFigureSpace::DrawImp_StylePop(SColorStrategyInfo* pInfo)
{
	pInfo->Graphics().PopTextForeColor();
	pInfo->Graphics().PopTextBackColor();
	pInfo->Graphics().PopMyFont();
}

void CFigureSpace::DrawImp_DrawUnderline(SColorStrategyInfo* pInfo, DispPos& sPos)
{
	CEditView* pcView = &pInfo->View();

	CTypeSupport cCurrentType(pcView, pInfo->GetCurrentColor());	// 周辺の色
	bool blendColor = pInfo->GetCurrentColor() != pInfo->GetCurrentColor2() && cCurrentType.GetTextColor() == cCurrentType.GetBackColor(); // 選択混合色

	CTypeSupport colorStyle(pcView, blendColor ? pInfo->GetCurrentColor2() : pInfo->GetCurrentColor());	// 周辺の色
	CTypeSupport cSpaceType(pcView, GetDispColorIdx());	// 空白の指定色

	if( !cSpaceType.HasUnderLine() && colorStyle.HasUnderLine() )
	{
		int fontNo = WCODE::GetFontNo(' ');
		// 下線を周辺の前景色で描画する
		const SFontAttr attributes{ false, true };
		const auto sFont = pInfo->View().GetFontset().ChooseFont(fontNo, attributes);
		pInfo->Graphics().PushMyFont(sFont);

		int nHeightMargin = pInfo->View().GetTextMetrics().GetCharHeightMarginByFontNo(fontNo);
		CLayoutXInt nColLength = CLayoutXInt(pInfo->Position().GetDrawCol() - sPos.GetDrawCol());
		int nSpWidth = pcView->GetTextMetrics().CalcTextWidth3(L" ", 1);
		int nLength = (Int)(nColLength + nSpWidth - 1) / nSpWidth;
		const std::wstring spaces(nLength, L' ');
		const std::vector<int> advances(nLength, nSpWidth);
		RECT rcClip2;
		rcClip2.left = sPos.GetDrawPos().x;
		rcClip2.right = rcClip2.left + (Int)(nColLength); // 前提条件：CLayoutInt == px
		if( rcClip2.left < pcView->GetTextArea().GetAreaLeft() ){
			rcClip2.left = pcView->GetTextArea().GetAreaLeft();
		}
		rcClip2.top = sPos.GetDrawPos().y;
		rcClip2.bottom = sPos.GetDrawPos().y + sPos.GetCharHeight();
		::ExtTextOut(
			pInfo->Graphics(),
			sPos.GetDrawPos().x,
			sPos.GetDrawPos().y + nHeightMargin,
			ApiWrap::ExtTextOutOption() & ~(ETO_OPAQUE),
			&rcClip2,
			spaces.data(),
			nLength,
			advances.data()
		);
		pInfo->Graphics().PopMyFont();
	}
}
