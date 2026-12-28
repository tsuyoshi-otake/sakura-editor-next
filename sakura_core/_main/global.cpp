/*!	@file
	@brief 文字列共通定義

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, MIK, Stonee, jepro
	Copyright (C) 2002, KK
	Copyright (C) 2003, MIK
	Copyright (C) 2005, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "_main/global.h"

#include "_main/CCommandLine.h"
#include "_main/CNormalProcess.h"
#include "basis/CErrorInfo.h"
#include "config/app_constants.h"
#include "window/CEditWnd.h"
#include "version.h"

#ifdef DEV_VERSION
#pragma message("-------------------------------------------------------------------------------------")
#pragma message("---  This is a Dev version and under development. Be careful to use this version. ---")
#pragma message("-------------------------------------------------------------------------------------")
#endif

/*!
	アプリ名を取得します。

	@date 2007/09/21 kobake 整理
 */
LPCWSTR GetAppName( void )
{
	// The Windows 11 workbench is branded consistently in the title bar,
	// About dialog, task switcher, and parameter expansion. Build qualifiers
	// belong in the version field rather than the product name.
	return L"Sakura Editor NEXT";
}

/*! 選択領域描画用パラメータ */
const COLORREF	SELECTEDAREA_RGB = RGB( 255, 255, 255 );
const int		SELECTEDAREA_ROP2 = R2_XORPEN;

HINSTANCE G_AppInstance()
{
	const auto process = CProcess::getInstance();
	return process ? process->GetProcessInstance() : ::GetModuleHandleW(nullptr);
}

/*!
 * 起動時に指定されたプロファイル名を取得する
 */
LPCWSTR GetProfileName() noexcept
{
	const auto cmdline = CCommandLine::getInstance();
	return cmdline ? cmdline->GetProfileName() : L"";
}

/*!
 * コンストラクタ
 */
SSearchOption::SSearchOption() noexcept
	: SSearchOption(false, false, false)
{
}

/*!
 * コンストラクタ(値指定)
 */
SSearchOption::SSearchOption(bool regularExpression, bool matchCase, bool wholeWords) noexcept
	: m_regularExpression(regularExpression)
	, m_matchCase(matchCase)
	, m_wholeWords(wholeWords)
{
}

//! リセットする(全部falseにする)
void SSearchOption::Reset() noexcept
{
	*this = SSearchOption{};
}
