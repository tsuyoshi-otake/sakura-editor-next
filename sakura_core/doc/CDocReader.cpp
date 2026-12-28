/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CDocReader.h"
#include <cstdlib>
#include <limits>
#include "logic/CDocLine.h"
#include "logic/CDocLineMgr.h"
#include "CSelectLang.h"

/* 全行データを返す
	改行コードは、CRLFに統一される。
	@retval 全行データ。freeで解放しなければならない。
	@note   Debug版のテストにのみ使用している。
*/
wchar_t* CDocReader::GetAllData(int* pnDataLen)
{
	*pnDataLen = 0;
	// Preserve the caller's free() contract and int character count. Budget
	// two CRLF units per line plus the final NUL before allocating anything.
	constexpr int limit = (std::numeric_limits<int>::max)() - 1;
	int nDataLen = 0;
	const auto* pDocLine = m_pcDocLineMgr->GetDocLineTop();
	while( nullptr != pDocLine ){
		const int length = pDocLine->GetLengthWithoutEOL();
		if (length < 0 || length > limit - nDataLen - 2) {
			TopErrorMessage(nullptr, LS(STR_ERR_DLGDOCLM6), limit);
			return nullptr;
		}
		// Oct. 7, 2002 YAZAKI
		nDataLen += length + 2;
		pDocLine = pDocLine->GetNextLine();
	}

	auto* pData = static_cast<wchar_t*>(std::malloc((nDataLen + 1) * sizeof(wchar_t)));
	if( nullptr == pData ){
		TopErrorMessage( nullptr, LS(STR_ERR_DLGDOCLM6), nDataLen + 1 );
		return nullptr;
	}
	pDocLine = m_pcDocLineMgr->GetDocLineTop();

	nDataLen = 0;
	while( nullptr != pDocLine ){
		//	Oct. 7, 2002 YAZAKI
		const int nLineLen = pDocLine->GetLengthWithoutEOL();
		if( 0 < nLineLen ){
			wmemcpy( &pData[nDataLen], pDocLine->GetPtr(), nLineLen );
			nDataLen += nLineLen;
		}
		pData[nDataLen++] = L'\r';
		pData[nDataLen++] = L'\n';
		pDocLine = pDocLine->GetNextLine();
	}
	pData[nDataLen] = L'\0';
	*pnDataLen = nDataLen;
	return pData;
}

const wchar_t* CDocReader::GetLineStr( CLogicInt nLine, CLogicInt* pnLineLen )
{
	// 2002/2/10 aroka CMemory のメンバ変数に直接アクセスしない
	return CDocLine::GetDocLineStrWithEOL_Safe(m_pcDocLineMgr->GetLine(nLine), pnLineLen);
}

/*!
	指定された行番号の文字列と改行コードを除く長さを取得
	
	@author Moca
	@date 2003.06.22
*/
const wchar_t* CDocReader::GetLineStrWithoutEOL( CLogicInt nLine, int* pnLineLen )
{
	const CDocLine* pDocLine = m_pcDocLineMgr->GetLine( nLine );
	if( nullptr == pDocLine ){
		*pnLineLen = 0;
		return nullptr;
	}
	*pnLineLen = pDocLine->GetLengthWithoutEOL();
	return pDocLine->GetPtr();
}

/*! 順アクセスモード：先頭行を得る

	@param pnLineLen [out] 行の長さが返る。
	@return 1行目の先頭へのポインタ。
	データが1行もないときは、長さ0、ポインタNULLが返る。

*/
const wchar_t* CDocReader::GetFirstLinrStr( int* pnLineLen )
{
	const auto* line = m_pcDocLineMgr->GetLine(CLogicInt(0));
	if( !line ){
		*pnLineLen = 0;
		return nullptr;
	}
	return line->GetDocLineStrWithEOL(pnLineLen);
}

/*!
	順アクセスモード：次の行を得る

	@param pnLineLen [out] 行の長さが返る。
	@return 次行の先頭へのポインタ。
	行をまだ取得していない場合と、終端に達した場合はNULLが返る。

*/
const wchar_t* CDocReader::GetNextLinrStr( int* pnLineLen )
{
	const auto* line = m_pcDocLineMgr->ReadNextLine();
	if( !line ){
		*pnLineLen = 0;
		return nullptr;
	}
	return line->GetDocLineStrWithEOL(pnLineLen);
}
