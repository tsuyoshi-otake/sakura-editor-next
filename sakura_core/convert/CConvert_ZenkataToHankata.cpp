/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <memory>
#include "CConvert_ZenkataToHankata.h"
#include "convert_util.h"
#include "mem/CNativeW.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//!全角カナ→半角カナ
bool CConvert_ZenkataToHankata::DoConvert(CNativeW* pcData)
{
	//全角カタカナ→半角カタカナ
	auto pBuf = std::make_unique_for_overwrite<wchar_t[]>(pcData->GetStringLength()*2+1); //濁点等の影響で、最大2倍にまで膨れ上がる可能性があるので、2倍のバッファを確保
	int nBufLen = 0;
	Convert_ZenkataToHankata(pcData->GetStringPtr(), pcData->GetStringLength(), pBuf.get(), &nBufLen);
	pcData->SetString(pBuf.get(), nBufLen);

	return true;
}
