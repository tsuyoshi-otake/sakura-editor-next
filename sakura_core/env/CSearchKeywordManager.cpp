/*! @file */
/*
	2008.05.18 kobake CShareData から分離
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "DLLSHAREDATA.h"

#include "CSearchKeywordManager.h"
#include "recent/CRecentSearch.h"
#include "recent/CRecentReplace.h"
#include "recent/CRecentGrepFile.h"
#include "recent/CRecentGrepFolder.h"
#include "recent/CRecentExcludeFile.h"
#include "recent/CRecentExcludeFolder.h"

// 履歴の借用は AppendItem の式の終了時に解放する。検索・置換は
// 重複などで件数が変わらなくても操作ごとにシーケンスを更新する。
/*!	m_aSearchKeysにpszSearchKeyを追加する。
	YAZAKI
*/
void CSearchKeywordManager::AddToSearchKeyArr( const wchar_t* pszSearchKey )
{
	(void)CRecentSearch{}.AppendItem(pszSearchKey);
	++m_pShareData->EditCommonSettings().m_sSearch.m_nSearchKeySequence;
}

/*!	m_aReplaceKeysにpszReplaceKeyを追加する
	YAZAKI
*/
void CSearchKeywordManager::AddToReplaceKeyArr( const wchar_t* pszReplaceKey )
{
	(void)CRecentReplace{}.AppendItem(pszReplaceKey);
	++m_pShareData->EditCommonSettings().m_sSearch.m_nReplaceKeySequence;
}

/*!	m_aGrepFilesにpszGrepFileを追加する
	YAZAKI
*/
void CSearchKeywordManager::AddToGrepFileArr( const WCHAR* pszGrepFile )
{
	(void)CRecentGrepFile{}.AppendItem(pszGrepFile);
}

/*!	m_aGrepFolders にpszGrepFolder を追加する
	YAZAKI
*/
void CSearchKeywordManager::AddToGrepFolderArr( const WCHAR* pszGrepFolder )
{
	(void)CRecentGrepFolder{}.AppendItem(pszGrepFolder);
}

/*!	m_aExcludeFilesにpszExcludeFileを追加する
*/
void CSearchKeywordManager::AddToExcludeFileArr(const WCHAR* pszExcludeFile)
{
	(void)CRecentExcludeFile{}.AppendItem(pszExcludeFile);
}

/*!	m_aExcludeFolders.size()にpszExcludeFolderを追加する
*/
void CSearchKeywordManager::AddToExcludeFolderArr(const WCHAR* pszExcludeFolder)
{
	(void)CRecentExcludeFolder{}.AppendItem(pszExcludeFolder);
}
