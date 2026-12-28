/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "CViewFont.h"
#include "uiparts/CGraphics.h"
#include "env/DLLSHAREDATA.h"
#include "util/window.h"

/*! フォント作成
*/
void CViewFont::CreateFonts( const LOGFONT *plf )
{
	LOGFONT	lf;
	const auto settings = legacy::shareddata::RequireSharedDataCapabilities().Settings();
	int miniSize = ::DpiScaleX(settings.MiniMapFontSize());
	int quality = settings.MiniMapFontQuality();
	int outPrec = OUT_TT_ONLY_PRECIS;	// FixedSys等でMiniMapのフォントが小さくならない修正

	/* フォント作成 */
	lf = *plf;
	if( m_bMiniMap ){
		lf.lfHeight = miniSize;
		lf.lfQuality = BYTE(quality);
		lf.lfOutPrecision = BYTE(outPrec);
	}
	m_hFont_HAN = CreateFontIndirect( &lf );
	m_LogFont = lf;

	/* 太字フォント作成 */
	lf = *plf;
	if( m_bMiniMap ){
		lf.lfHeight = miniSize;
		lf.lfQuality = BYTE(quality);
		lf.lfOutPrecision = BYTE(outPrec);
	}
	lf.lfWeight += 300;
	if( 1000 < lf.lfWeight ){
		lf.lfWeight = 1000;
	}
	m_hFont_HAN_BOLD = CreateFontIndirect( &lf );

	/* 下線フォント作成 */
	lf = *plf;
	if( m_bMiniMap ){
		lf.lfHeight = miniSize;
		lf.lfQuality = BYTE(quality);
		lf.lfOutPrecision = BYTE(outPrec);
	}
	
	lf.lfUnderline = TRUE;
	m_hFont_HAN_UL = CreateFontIndirect( &lf );

	/* 太字下線フォント作成 */
	lf = *plf;
	if( m_bMiniMap ){
		lf.lfHeight = miniSize;
		lf.lfQuality = BYTE(quality);
		lf.lfOutPrecision = BYTE(outPrec);
	}
	lf.lfUnderline = TRUE;
	lf.lfWeight += 300;
	if( 1000 < lf.lfWeight ){
		lf.lfWeight = 1000;
	}
	m_hFont_HAN_BOLD_UL = CreateFontIndirect( &lf );
}

/*! フォント削除
*/
void CViewFont::DeleteFonts()
{
	DeleteObject( m_hFont_HAN );
	DeleteObject( m_hFont_HAN_BOLD );
	DeleteObject( m_hFont_HAN_UL );
	DeleteObject( m_hFont_HAN_BOLD_UL );
}

/*! フォントを選ぶ
	@param sFontAttr 太字と下線の組み合わせ
*/
HFONT CViewFont::ChooseFontHandle( [[maybe_unused]] int fontNo, SFontAttr sFontAttr ) const
{
	assert( fontNo == 0 );
	if( sFontAttr.Bold() ){	/* 太字か */
		if( sFontAttr.Underline() ){	/* 下線か */
			return m_hFont_HAN_BOLD_UL;
		}else{
			return m_hFont_HAN_BOLD;
		}
	}else{
		if( sFontAttr.Underline() ){	/* 下線か */
			return m_hFont_HAN_UL;
		}else{
			return m_hFont_HAN;
		}
	}
}

SFONT CViewFont::ChooseFont(int fontNo, SFontAttr attributes) const
{
	return { attributes, ChooseFontHandle(fontNo, attributes) };
}
