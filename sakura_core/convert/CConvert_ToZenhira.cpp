/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <memory>
#include "CConvert_ToZenhira.h"
#include "convert_util.h"
#include "mem/CNativeW.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//!できる限り全角ひらがなにする
bool CConvert_ToZenhira::DoConvert(CNativeW* pcData)
{
	//半カナ→全角カナ
	auto pBuf = std::make_unique_for_overwrite<wchar_t[]>(pcData->GetStringLength()+1); //文字数が減ることはあっても増えることは無いので、これでＯＫ
	int nBufLen = 0;
	Convert_HankataToZenkata(pcData->GetStringPtr(), pcData->GetStringLength(), pBuf.get(), &nBufLen);

	//全カナ→全角ひらがな
	Convert_ZenkataToZenhira(pBuf.get(), nBufLen);

	//半角英数→全角英数
	Convert_HaneisuToZeneisu(pBuf.get(), nBufLen);

	//設定
	pcData->SetString(pBuf.get(), nBufLen);

	//バッファ解放

	return true;
}
