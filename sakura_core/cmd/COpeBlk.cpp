/*!	@file
	@brief 編集操作要素ブロック

	@author Norio Nakatani
	@date 1998/06/09 新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include <stdlib.h>
#include "cmd/COpeBlk.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//               コンストラクタ・デストラクタ                  //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

COpeBlk::COpeBlk()
{
	m_refCount = 0;
}

COpeBlk::~COpeBlk() = default;

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/* 操作の追加 */
bool COpeBlk::AppendOpe( std::unique_ptr<COpe> pcOpe )
{
	if(pcOpe->Before().HasNegative() || pcOpe->After().HasNegative()){
		TopErrorMessage( nullptr,
			L"COpeBlk::AppendOpe() error.\n"
			L"Bug.\n"
			L"pcOpe->Before() = %d,%d\n"
			L"pcOpe->After() = %d,%d\n",
			int(pcOpe->Before().x),
			int(pcOpe->Before().y),
			int(pcOpe->After().x),
			int(pcOpe->After().y)
		);
	}

	/* 配列のメモリサイズを調整 */
	m_ppCOpeArr.push_back(std::move(pcOpe));
	return true;
}

/* 操作を返す */
COpe* COpeBlk::GetOpe( int nIndex )
{
	if( nIndex < 0 || GetNum() <= nIndex ){
		return nullptr;
	}
	return m_ppCOpeArr[nIndex].get();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         デバッグ                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/* 編集操作要素ブロックのダンプ */
void COpeBlk::DUMP( void )
{
#ifdef _DEBUG
	int i;
	int size = GetNum();
	for( i = 0; i < size; ++i ){
		MYTRACE( L"\tCOpeBlk.m_ppCOpeArr[%d]----\n", i );
		m_ppCOpeArr[i]->DUMP();
	}
#endif
}
