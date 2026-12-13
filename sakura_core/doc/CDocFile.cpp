/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CDocFile.h"
#include "CEditDoc.h"

bool CDocFile::IsChgCodeSet() const
{
	// Remote resources have a version token in the editor, no Win32 timestamp.
	return (!IsFileTimeZero() || (m_pcDocRef && m_pcDocRef->IsRemoteDocument()))
		&& (m_sFileInfo.eCharCode != m_sFileInfo.eCharCodeLoad || m_sFileInfo.bBomExist != m_sFileInfo.bBomExistLoad);
}

/*
	保存時のファイルのパス（マクロ用）の取得

	2017/5/17 CFile.hから移動
*/
const WCHAR* CDocFile::GetSaveFilePath(void) const
{
	if (m_szSaveFilePath.IsValidPath()) {
		return m_szSaveFilePath;
	}
	else {
		return GetFilePath();
	}
}
