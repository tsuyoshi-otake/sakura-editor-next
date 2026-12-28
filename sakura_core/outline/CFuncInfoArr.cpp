/*!	@file
	@brief アウトライン解析 データ配列

	@author Norio Nakatani
	@date	1998/06/23 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI, aroka
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "outline/CFuncInfoArr.h"
#include "outline/CFuncInfo.h"

CFuncInfoArr::CFuncInfoArr() = default;
CFuncInfoArr::~CFuncInfoArr() = default;

void CFuncInfoArr::Empty()
{
	m_funcInfoArr.clear();
	m_AppendTextArr.clear();
	m_nAppendTextLenMax = 0;
	return;
}

/* 0<=の指定番号のデータを返す */
/* データがない場合はNULLを返す */
const CFuncInfo* CFuncInfoArr::GetAt(size_t nIdx) const noexcept
{
	if (m_funcInfoArr.size() <= nIdx) {
		return nullptr;
	}
	return m_funcInfoArr[nIdx].get();
}

void CFuncInfoArr::AppendData(std::unique_ptr<CFuncInfo> entry)
{
	m_funcInfoArr.push_back(std::move(entry));
}

/*! 配列の最後にデータを追加する

	@date 2002.04.01 YAZAKI 深さ導入
*/
void CFuncInfoArr::AppendData(
	CLogicInt		nFuncLineCRLF,		//!< 関数のある行(CRLF単位)
	CLogicInt		nFuncColCRLF,		//!< 関数のある桁(CRLF単位)
	CLayoutInt		nFuncLineLAYOUT,	//!< 関数のある行(折り返し単位)
	CLayoutInt		nFuncColLAYOUT,		//!< 関数のある桁(折り返し単位)
	const WCHAR*	pszFuncName,		//!< 関数名
	const WCHAR*	pszFileName,		//!< ファイル名
	int				nInfo,				//!< 付加情報
	int				nDepth				//!< 深さ
)
{
	AppendData(std::make_unique<CFuncInfo>(nFuncLineCRLF, nFuncColCRLF, nFuncLineLAYOUT,
		nFuncColLAYOUT, pszFuncName, pszFileName, nInfo, nDepth));
}

void CFuncInfoArr::DUMP( void )
{
#ifdef _DEBUG
	int i;
	MYTRACE( L"=============================\n" );
	for( i = 0; i < GetNum(); i++ ){
		MYTRACE( L"[%d]------------------\n", i );
		MYTRACE( L"m_nFuncLineCRLF\t\t=%d\n", int(m_funcInfoArr[i]->m_nFuncLineCRLF) );
		MYTRACE( L"m_nFuncLineLAYOUT\t=%d\n", int(m_funcInfoArr[i]->m_nFuncLineLAYOUT) );
		MYTRACE( L"m_cmemFuncName	=[%s]\n", m_funcInfoArr[i]->m_cmemFuncName.GetStringPtr() );
		MYTRACE( L"m_cmemFileName	=[%s]\n",
			(m_funcInfoArr[i]->m_cmemFileName.GetStringPtr() ? m_funcInfoArr[i]->m_cmemFileName.GetStringPtr() : L"NULL") );
		MYTRACE( L"m_nInfo			=%d\n", m_funcInfoArr[i]->m_nInfo );
	}
	MYTRACE( L"=============================\n" );
#endif
}

void CFuncInfoArr::SetAppendText( int info, std::wstring s, bool overwrite )
{
	if( m_AppendTextArr.find( info ) == m_AppendTextArr.end() ){
		// キーが存在しない場合、追加する
		std::pair<int, std::wstring> pair(info, s);
		m_AppendTextArr.insert( pair );
		if( m_nAppendTextLenMax < (int)s.length() ){
			m_nAppendTextLenMax = (int)s.length();
		}
	}else{
		// キーが存在する場合、値を書き換える
		if( overwrite ){
			m_AppendTextArr[ info ] = std::move(s);
		}
	}
}

std::wstring CFuncInfoArr::GetAppendText(int info) const
{
	const auto found = m_AppendTextArr.find(info);
	return found != m_AppendTextArr.end() ? found->second : std::wstring{};
}
