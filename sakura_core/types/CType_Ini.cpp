/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "types/CType.h"
#include "view/colors/EColorIndexType.h"

/* 設定ファイル */
//Nov. 9, 2000 JEPRO Windows標準のini, inf, cnfファイルとsakuraキーワード設定ファイル.kwd, 色設定ファイル.col も読めるようにする
void CType_Ini::InitTypeConfigImp(LanguageDefaults defaults)
{
	//名前と拡張子
	defaults.Identify(L"設定ファイル", L"ini,inf,cnf,kwd,col");
	
	//設定
	defaults.LineComment( 0, L"//", -1 );				/* 行コメントデリミタ */
	defaults.LineComment( 1, L";", -1 );				/* 行コメントデリミタ2 */
	defaults.OutlineParser(OUTLINE_TEXT);					/* アウトライン解析方法 */
	defaults.ShowColor(COLORIDX_SSTRING, false);	//シングルクォーテーション文字列を色分け表示しない
	defaults.ShowColor(COLORIDX_WSTRING, false);	//ダブルクォーテーション文字列を色分け表示しない
}
