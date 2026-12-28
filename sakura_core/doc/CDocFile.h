/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDOCFILE_E6C44A51_14C1_4D5E_BE03_70E617EF0E89_H_
#define SAKURA_CDOCFILE_E6C44A51_14C1_4D5E_BE03_70E617EF0E89_H_
#pragma once

#include "io/CFile.h"
#include "util/file.h"
#include "charset/charset.h"
#include <utility>

class CEditDoc;

//####本来はここにあるべきでは無い
struct SFileInfo{
	friend class CDocFile;
private:
	ECodeType	eCharCode;
	bool		bBomExist;
	ECodeType	eCharCodeLoad;
	bool		bBomExistLoad;
	CFileTime	cFileTime;

public:
	SFileInfo()
		: eCharCode(CODE_DEFAULT), bBomExist(false), eCharCodeLoad(CODE_DEFAULT), bBomExistLoad(false)
	{
		cFileTime.ClearFILETIME();
	}
	void	SetCodeSet(ECodeType eSet, bool bBom)	{ eCharCode = eCharCodeLoad = eSet; bBomExist = bBomExistLoad = bBom; }	//!< 文字コードセットを設定
	void	SetFileTime( const FILETIME& Time )			{ cFileTime.SetFILETIME( Time ); }
	bool Matches(const SFileInfo& other) const noexcept
	{
		return eCharCode == other.eCharCode && bBomExist == other.bBomExist &&
			eCharCodeLoad == other.eCharCodeLoad && bBomExistLoad == other.bBomExistLoad &&
			::CompareFileTime(&cFileTime.GetFILETIME(), &other.cFileTime.GetFILETIME()) == 0;
	}
};

class CDocFile : public CFile{
public:
	explicit CDocFile(CEditDoc* pcDoc) : m_pcDocRef(pcDoc) {}
	ECodeType GetLoadedCodeSet() const noexcept { return m_sFileInfo.eCharCodeLoad; }

	void			SetCodeSet(ECodeType eCodeSet , bool bBomExist)	{ m_sFileInfo.SetCodeSet(eCodeSet, bBomExist); }	//!< 文字コードセットを設定
	void			SetCodeSetChg(ECodeType eCodeSet , bool bBomExist)	{ m_sFileInfo.eCharCode = eCodeSet; m_sFileInfo.bBomExist = bBomExist; }	//!< 文字コードセットを設定(文字コード指定用)
	ECodeType		GetCodeSet() const			{ return m_sFileInfo.eCharCode; }		//!< 文字コードセットを取得
	void			SetBomDefoult()				{ m_sFileInfo.bBomExist= CCodeTypeName( m_sFileInfo.eCharCode ).IsBomDefOn(); }	//!< BOM付加のデフォルト値を設定する
	void			CancelChgCodeSet()			{ m_sFileInfo.eCharCode = m_sFileInfo.eCharCodeLoad; m_sFileInfo.bBomExist = m_sFileInfo.bBomExistLoad; }		//!< 文字コードセット1の変更をキャンセルする
	bool			IsBomExist() const			{ return m_sFileInfo.bBomExist; }		//!< 保存時にBOMを付加するかどうかを取得
	bool			IsChgCodeSet() const;		//!< 文字コードセットが変更されたか？

	[[nodiscard]] const CFileTime& GetFileTime() const noexcept { return m_sFileInfo.cFileTime; }
	void RefreshFileTime() { GetLastWriteTimestamp(GetFilePath(), &m_sFileInfo.cFileTime); }
	// Detection while opening a file establishes the baseline as well as the
	// current BOM. Changing the save encoding must keep that baseline intact.
	void SetLoadedBom(bool bom) noexcept { m_sFileInfo.bBomExist = m_sFileInfo.bBomExistLoad = bom; }
	[[nodiscard]] SFileInfo CaptureFileInfo() const noexcept { return m_sFileInfo; }
	void SwapRevertFileInfo(SFileInfo& staged) noexcept { std::swap(m_sFileInfo, staged); }
	void			ClearFileTime()				{ m_sFileInfo.cFileTime.ClearFILETIME(); }
	bool			IsFileTimeZero() const		{ return m_sFileInfo.cFileTime.IsZero(); }	// 新規ファイル？
	const SYSTEMTIME	GetFileSysTime() const	{ return m_sFileInfo.cFileTime.GetSYSTEMTIME(); }
	void			SetFileTime( const FILETIME& Time )	{ m_sFileInfo.cFileTime.SetFILETIME( Time ); }

	const WCHAR*	GetFileName() const{ return GetFileTitlePointer(GetFilePath()); }	//!< ファイル名(パスなし)を取得
	const WCHAR*	GetSaveFilePath(void) const;
	void			SetSaveFilePath(LPCWSTR pszPath){ m_szSaveFilePath.Assign(pszPath); }
private:
	CEditDoc* const m_pcDocRef;
	SFileInfo	m_sFileInfo;
	CFilePath	m_szSaveFilePath;	/* 保存時のファイルのパス（マクロ用） */	// 2006.09.04 ryoji
};
#endif /* SAKURA_CDOCFILE_E6C44A51_14C1_4D5E_BE03_70E617EF0E89_H_ */
