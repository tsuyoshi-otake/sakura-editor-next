/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CTYPESUPPORT_D3B23860_9050_4422_B610_1A9E6A053736_H_
#define SAKURA_CTYPESUPPORT_D3B23860_9050_4422_B610_1A9E6A053736_H_
#pragma once

#include "uiparts/CGraphics.h"
#include "doc/CEditDoc.h"
#include "view/CEditView.h"
#include "view/CViewFont.h"
#include "view/colors/CColorStrategy.h"
#include "theme/CThemeService.h"

[[nodiscard]] constexpr bool IsThemeEditorWhitespaceColor(EColorIndexType index) noexcept
{
	switch (index) {
	case COLORIDX_TAB:
	case COLORIDX_SPACE:
	case COLORIDX_ZENSPACE:
	case COLORIDX_CTRLCODE:
	case COLORIDX_EOL:
		return true;
	default:
		return false;
	}
}

//2007.08.28 kobake 追加
/*!タイプサポートクラス
	今のところタイプ別設定の色情報取得の補助
*/
class CTypeSupport{
	using Me = CTypeSupport;

	static const COLORREF INVALID_COLOR=0xFFFFFFFF; //無効な色定数

public:
	CTypeSupport(const CEditView* pEditView, EColorIndexType eColorIdx)
	: m_pFontset(&pEditView->GetFontset())
	, m_nColorIdx(ToColorInfoArrIndex(eColorIdx))
	{
		assert(0 <= m_nColorIdx);
		m_pTypes = &pEditView->m_pcEditDoc->m_cDocType.GetDocumentAttribute();
		m_pColorInfoArr = &m_pTypes->Syntax().Colors()[m_nColorIdx];

		m_gr = nullptr;
	}
	CTypeSupport(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CTypeSupport(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	virtual ~CTypeSupport()
	{
		if(m_gr){
			RewindGraphicsState(*m_gr);
		}
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           取得                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//!前景色(文字色)
	COLORREF GetTextColor() const
	{
		if (const auto* palette = theme::CThemeService::ActiveColorThemePalette()) {
			if (m_nColorIdx == ToColorInfoArrIndex(COLORIDX_TEXT)) {
				return palette->Color(theme::ColorRole::PrimaryText).ToColorRef();
			}
			if (IsThemeEditorWhitespaceColor(static_cast<EColorIndexType>(m_nColorIdx))) {
				return theme::CompositeThemeColor(
					palette->Color(theme::ColorRole::EditorWhitespaceForeground), palette->Color(theme::ColorRole::Canvas)).ToColorRef();
			}
			if (m_nColorIdx == ToColorInfoArrIndex(COLORIDX_RULER)) {
				return palette->Color(theme::ColorRole::EditorLineNumberForeground).ToColorRef();
			}
		}
		return m_pColorInfoArr->Colors().Text();
	}

	//!背景色
	COLORREF GetBackColor() const
	{
		if (const auto* palette = theme::CThemeService::ActiveColorThemePalette()) {
			if (m_nColorIdx == ToColorInfoArrIndex(COLORIDX_TEXT)) {
				return palette->Color(theme::ColorRole::Canvas).ToColorRef();
			}
			if (IsThemeEditorWhitespaceColor(static_cast<EColorIndexType>(m_nColorIdx))) {
				return palette->Color(theme::ColorRole::Canvas).ToColorRef();
			}
			if (m_nColorIdx == ToColorInfoArrIndex(COLORIDX_RULER)) {
				return palette->Color(theme::ColorRole::EditorGutterBackground).ToColorRef();
			}
		}
		return m_pColorInfoArr->Colors().Background();
	}

	//!表示するかどうか
	bool IsDisp() const
	{
		return m_pColorInfoArr->Visible();
	}

	//!太字かどうか
	bool IsBoldFont() const
	{
		return m_pColorInfoArr->Font().Bold();
	}

	//!下線を持つかどうか
	bool HasUnderLine() const
	{
		return m_pColorInfoArr->Font().Underline();
	}

	const ColorInfo& GetColorInfo() const
	{
		return *m_pColorInfoArr;
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           描画                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	void FillBack(CGraphics& gr,const RECT& rc)
	{
		gr.FillSolidMyRect(rc, GetBackColor());
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           設定                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	SFONT GetTypeFont()
	{
		return m_pFontset->ChooseFont(0, m_pColorInfoArr->Font());
	}
	void SetGraphicsState_WhileThisObj(CGraphics& gr)
	{
		if(m_gr){
			RewindGraphicsState(*m_gr);
		}

		m_gr = &gr;

		//テキスト色
		gr.PushTextBackColor(GetBackColor());
		gr.PushTextForeColor(GetTextColor());

		//フォント
		gr.PushMyFont(GetTypeFont());
	}
	void RewindGraphicsState(CGraphics& gr)
	{
		if(m_gr){
			gr.PopTextBackColor();
			gr.PopTextForeColor();
			gr.PopMyFont();
			m_gr = nullptr;
		}
	}

private:
	const CViewFont*		m_pFontset;
	const STypeConfig*		m_pTypes;
	int						m_nColorIdx;
	const ColorInfo*		m_pColorInfoArr;

	CGraphics* m_gr;        //設定を変更したHDC
};
#endif /* SAKURA_CTYPESUPPORT_D3B23860_9050_4422_B610_1A9E6A053736_H_ */
