/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <memory>
#include "CConvert_HankataToZenkata.h"
#include "convert_util.h"
#include "mem/CNativeW.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//!半角カナ→全角カナ
bool CConvert_HankataToZenkata::DoConvert(CNativeW* pcData)
{
	//半角カナ→全角カナ
	auto pBuf = std::make_unique_for_overwrite<wchar_t[]>(pcData->GetStringLength()+1); //文字数が減ることはあっても増えることは無いので、これでＯＫ
	int nDstLen = 0;
	Convert_HankataToZenkata(pcData->GetStringPtr(), pcData->GetStringLength(), pBuf.get(), &nDstLen);
	pcData->SetString(pBuf.get(), nDstLen);

	return true;
}
