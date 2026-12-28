/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <memory>
#include "CConvert_Trim.h"
#include "convert_util.h"
#include "basis/CEol.h"
#include "charset/charcode.h"
#include "util/string_ex2.h"
#include "mem/CNativeW.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*! TRIM Step2
	ConvMemory から 戻ってきた後の処理．
	CMemory.cppのなかに置かないほうが良いかなと思ってこちらに置きました．
	
	@author hor
	@date 2001.12.03 hor    新規作成
	@date 2007.10.18 kobake CConvert_Trimに移動
*/
bool CConvert_Trim::DoConvert(CNativeW* pcData)
{
	const wchar_t*	pLine;
	int			nLineLen;
	int			nBgn;
	int			nPosDes;
	CEol		cEol;

	nBgn = 0;
	nPosDes = 0;
	/* 変換後に必要なバイト数を調べる */
	while( nullptr != ( pLine = GetNextLineW( pcData->GetStringPtr(), pcData->GetStringLength(), &nLineLen, &nBgn, &cEol, m_bExtEol ) ) ){ // 2002/2/10 aroka CMemory変更
		if( 0 < nLineLen ){
			nPosDes += nLineLen;
		}
		nPosDes += cEol.GetLen();
	}
	if( 0 >= nPosDes ){
		return true;
	}
	auto pDes = std::make_unique_for_overwrite<wchar_t[]>(nPosDes + 1);
	nBgn = 0;
	nPosDes = 0;
	// LTRIM
	if( m_bLeft ){
		while( nullptr != ( pLine = GetNextLineW( pcData->GetStringPtr(), pcData->GetStringLength(), &nLineLen, &nBgn, &cEol, m_bExtEol ) ) ){ // 2002/2/10 aroka CMemory変更
			if( 0 < nLineLen ){
				int start = 0;
				while (start < nLineLen && WCODE::IsBlank(pLine[start])) ++start;
				const int count = nLineLen - start;
				if (count > 0) {
					wmemcpy(&pDes[nPosDes], pLine + start, count);
					nPosDes += count;
				}
			}
			wmemcpy( &pDes[nPosDes], cEol.GetValue2(), cEol.GetLen() );
			nPosDes += cEol.GetLen();
		}
	}
	// RTRIM
	else{
		while( nullptr != ( pLine = GetNextLineW( pcData->GetStringPtr(), pcData->GetStringLength(), &nLineLen, &nBgn, &cEol, m_bExtEol ) ) ){ // 2002/2/10 aroka CMemory変更
			if( 0 < nLineLen ){
				// 2005.10.11 ryoji 右から遡るのではなく左から探すように修正（"ａ@" の右２バイトが全角空白と判定される問題の対処）
				int end = 0;
				for (int i = 0; i < nLineLen;) {
					const int units = CNativeW::GetSizeOfChar(pLine, nLineLen, i);
					if (!WCODE::IsBlank(pLine[i])) end = i + units;
					i += units;
				}
				if (end > 0) {
					wmemcpy(&pDes[nPosDes], pLine, end);
					nPosDes += end;
				}
			}
			wmemcpy( &pDes[nPosDes], cEol.GetValue2(), cEol.GetLen() );
			nPosDes += cEol.GetLen();
		}
	}
	pDes[nPosDes] = L'\0';

	pcData->SetString( pDes.get(), nPosDes );
	return true;
}
