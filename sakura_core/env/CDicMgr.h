/*!	@file
	@brief CDicMgrクラス定義

	@author Norio Nakatani
	@date	1998/11/05 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDICMGR_70378DC4_733D_4F64_8D2A_E23C548E19EB_H_
#define SAKURA_CDICMGR_70378DC4_733D_4F64_8D2A_E23C548E19EB_H_
#pragma once

#include <Windows.h>
#include "util/container.h"
#include "_main/global.h"

class CNativeW;

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
class CDicMgr
{
public:
	// 一致しなければ出力先は変更しない。呼出側が結果を所有する。
	static bool Search(const wchar_t* key, int compareLength, CNativeW& matchedKey,
		CNativeW& meaning, const WCHAR* dictionaryPath, int& line);
	static int HokanSearch( const wchar_t* pszKey, bool bHokanLoHiCase,
							vector_ex<std::wstring>& vKouho, int nMaxKouho,
							const WCHAR* pszKeyWordFile );
};
#endif /* SAKURA_CDICMGR_70378DC4_733D_4F64_8D2A_E23C548E19EB_H_ */
