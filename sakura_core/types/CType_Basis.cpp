/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "types/CType.h"
#include "doc/CDocOutline.h"
#include "view/colors/EColorIndexType.h"
#include "config/app_constants.h"

void CType_Basis::InitTypeConfigImp(LanguageDefaults defaults)
{
	//名前と拡張子
	defaults.Identify(L"基本", L"");

	//設定
	defaults.WrapWidth(CKetaXInt(MAXLINEKETAS));			// 折り返し桁数
	defaults.OutlineParser(OUTLINE_TEXT);					// アウトライン解析方法
	defaults.ShowColor(COLORIDX_SSTRING, false);	// シングルクォーテーション文字列を色分け表示しない	//Oct. 17, 2000 JEPRO
	defaults.ShowColor(COLORIDX_WSTRING, false);	// ダブルクォーテーション文字列を色分け表示しない	//Sept. 4, 2000 JEPRO
}
