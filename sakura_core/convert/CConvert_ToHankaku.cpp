/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <memory>
#include "CConvert_ToHankaku.h"
#include "convert_util.h"
#include "mem/CNativeW.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//!半角にできるものは全部半角に変換
bool CConvert_ToHankaku::DoConvert(CNativeW* pcData)
{
	//全角→半角
	auto pBuf = std::make_unique_for_overwrite<wchar_t[]>(pcData->GetStringLength()*2+1); //濁点等の影響で、最大2倍にまで膨れ上がる可能性があるので、2倍のバッファを確保
	int nDstLen = 0;
	Convert_ToHankaku(pcData->GetStringPtr(), pcData->GetStringLength(), pBuf.get(), &nDstLen);
	pcData->SetString(pBuf.get(), nDstLen);

	return true;
}
