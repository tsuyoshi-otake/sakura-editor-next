/*!	@file
	@brief オープンダイアログ用ファイル拡張子管理

	@author MIK
	@date 2003.5.12
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <string.h>
#include <stdlib.h>
#include "basis/CFileExt.h"
#include "env/CDocTypeManager.h"

bool CFileExt::AppendExt( const WCHAR *pszName, const WCHAR *pszExt )
{
	std::wstring workExt = CDocTypeManager::ConvertTypesExtToDlgExt(pszExt, nullptr);
	if (workExt.empty()) {
		return false;
	}
	return AppendExtRaw( pszName, workExt.c_str() );
}

bool CFileExt::AppendExtRaw( const WCHAR *pszName, const WCHAR *pszExt )
{
	if( nullptr == pszName || pszName[0] == L'\0' ) return false;
	if( nullptr == pszExt  || pszExt[0] == L'\0' ) return false;

	m_vFileExtInfo.emplace_back(pszName, pszExt);
	return true;
}

const WCHAR *CFileExt::GetName( int nIndex )
{
	if( nIndex < 0 || nIndex >= GetCount() ) return nullptr;

	return m_vFileExtInfo[nIndex].Name();
}

const WCHAR *CFileExt::GetExt( int nIndex )
{
	if( nIndex < 0 || nIndex >= GetCount() ) return nullptr;

	return m_vFileExtInfo[nIndex].Pattern();
}

const WCHAR *CFileExt::GetExtFilter( void )
{
	CreateExtFilter(m_vstrFilter);
	return m_vstrFilter.data();
}

void CFileExt::SFileExtInfo::AppendFilterPair(std::vector<WCHAR>& output) const
{
	// The dialog requires a display string and a separate pattern, each
	// terminated by NUL. Append directly to the owning filter buffer.
	output.insert(output.end(), m_name.begin(), m_name.end());
	output.push_back(L' ');
	output.push_back(L'(');
	output.insert(output.end(), m_pattern.begin(), m_pattern.end());
	output.push_back(L')');
	output.push_back(L'\0');
	output.insert(output.end(), m_pattern.begin(), m_pattern.end());
	output.push_back(L'\0');
}

void CFileExt::CreateExtFilter(std::vector<WCHAR>& output) const
{
	output.clear();
	for (const auto& entry : m_vFileExtInfo) entry.AppendFilterPair(output);
	if( 0 == GetCount() ){
		output.push_back( L'\0' );
	}
	output.push_back( L'\0' );
}
