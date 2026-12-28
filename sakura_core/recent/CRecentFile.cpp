/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "recent/CRecentFile.h"
#include "config/maxdata.h"

/*
	アイテムの比較要素を取得する。

	@note	取得後のポインタはユーザー管理の構造体にキャストして参照してください。
*/
const WCHAR* CRecentFile::GetItemText( int nIndex ) const
{
	return GetItem(nIndex)->Path();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           生成                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

CRecentFile::CRecentFile()
{
	auto& history = GetShareData()->History();
	Create(
		history.m_fiMRUArr,
		EditInfo::PathCapacity,
		&history.m_nMRUArrNum,
		history.m_bMRUArrFavorite,
		MAX_MRU,
		&(GetShareData()->EditCommonSettings().m_sGeneral.m_nMRUArrNum_MAX)
	);
}

bool CRecentFile::DataToReceiveType( const EditInfo** dst, const EditInfo* src ) const
{
	*dst = src;
	return true;
}

bool CRecentFile::TextToDataType( EditInfo* dst, LPCWSTR pszText ) const
{
	return dst && pszText && dst->TrySetPath(pszText);
}

int CRecentFile::CompareItem( const EditInfo* p1, const EditInfo* p2 ) const
{
	return _wcsicmp(p1->Path(), p2->Path());
}

void CRecentFile::CopyItem( EditInfo* dst, const EditInfo* src ) const
{
	*dst = *src;
}

bool CRecentFile::ValidateReceiveType( const EditInfo* ) const
{
	return true;
}

size_t CRecentFile::GetTextMaxLength() const
{
	return m_nTextMaxLength;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                   固有インターフェース                      //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

int CRecentFile::FindItemByPath(const WCHAR* pszPath) const
{
	int n = GetItemCount();
	for(int i=0;i<n;i++){
		if(_wcsicmp(GetItem(i)->Path(),pszPath)==0)return i;
	}
	return -1;
}
