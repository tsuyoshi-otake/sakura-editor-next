/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_EDITINFO_27D29614_33E6_4D60_B4B1_05115049CD16_H_
#define SAKURA_EDITINFO_27D29614_33E6_4D60_B4B1_05115049CD16_H_
#pragma once

#include "basis/SakuraBasis.h"
#include "config/maxdata.h"
#include "charset/charset.h"
#include <string_view>

/*!
 * ファイル情報
 *
 * @date 2002.03.07 genta m_szDocType追加
 * @date 2003.01.26 aroka m_nWindowSizeX/Y m_nWindowOriginX/Y追加
 *
 * @note この構造体は DLLSHAREDATA に含まれるため、
 *   プロセス間共有できない型のメンバを追加してはならない。
 */
struct EditInfo {
	EditInfo() noexcept;
	[[nodiscard]] const wchar_t* Path() const noexcept { return m_szPath; }
	[[nodiscard]] ECodeType Encoding() const noexcept { return m_nCharCode; }
	[[nodiscard]] bool HasBom() const noexcept { return m_bBom; }
	[[nodiscard]] const wchar_t* DocType() const noexcept { return m_szDocType; }
	[[nodiscard]] int TypeId() const noexcept { return m_nTypeId; }
	[[nodiscard]] CLayoutPoint ViewOrigin() const noexcept { return { m_nViewLeftCol, m_nViewTopLine }; }
	[[nodiscard]] const CLogicPoint& Caret() const noexcept { return m_ptCursor; }
	[[nodiscard]] bool IsModified() const noexcept { return m_bIsModified; }
	[[nodiscard]] bool IsGrep() const noexcept { return m_bIsGrep; }
	[[nodiscard]] const wchar_t* GrepKey() const noexcept { return m_szGrepKey; }
	[[nodiscard]] bool IsDebug() const noexcept { return m_bIsDebug; }
	[[nodiscard]] const wchar_t* Bookmarks() const noexcept { return m_szMarkLines; }
	[[nodiscard]] SIZE WindowSize() const noexcept { return { m_nWindowSizeX, m_nWindowSizeY }; }
	[[nodiscard]] POINT WindowOrigin() const noexcept { return { m_nWindowOriginX, m_nWindowOriginY }; }

	// Paths are identities. Reject unrepresentable names instead of storing a
	// truncated path that could refer to another file.
	static constexpr int PathCapacity = _MAX_PATH;
	[[nodiscard]] bool TrySetPath(std::wstring_view path) noexcept;
	void SetEncoding(ECodeType encoding, bool bom) noexcept;
	void SetDocType(std::wstring_view name) noexcept;
	void SetTypeId(int id) noexcept { m_nTypeId = id; }
	void SetViewOrigin(const CLayoutPoint& origin) noexcept;
	void SetCaret(const CLogicPoint& caret) noexcept { m_ptCursor = caret; }
	void SetModified(bool modified) noexcept { m_bIsModified = modified; }
	void SetWindowMode(bool grep, std::wstring_view key, bool debug) noexcept;
	void SetBookmarks(std::wstring_view marks) noexcept;
	void SetWindowSize(SIZE size) noexcept;
	void SetWindowOrigin(POINT origin) noexcept;

private:
	// Keep this order and the fixed-width buffers for the shared-memory record.
	//ファイル
	WCHAR		m_szPath[PathCapacity] = {};				//!< ファイル名
	ECodeType	m_nCharCode = CODE_AUTODETECT;			//!< 文字コード種別
	bool		m_bBom = false;							//!< BOM(GetFileInfo)
	WCHAR		m_szDocType[MAX_DOCTYPE_LEN + 1] = {};	//!< 文書タイプ
	int 		m_nTypeId = -1;							//!< 文書タイプ(MRU)

	//表示域
	CLayoutInt	m_nViewTopLine = CLayoutInt(-1);		//!< 表示域の一番上の行(0開始)
	CLayoutInt	m_nViewLeftCol = CLayoutInt(-1);		//!< 表示域の一番左の桁(0開始)

	//キャレット
	CLogicPoint m_ptCursor = {-1, -1};					//!< キャレット位置

	//各種状態
	bool		m_bIsModified = false;					//!< 変更フラグ

	//GREPモード
	bool		m_bIsGrep = false;						//!< Grepのウィンドウか
	wchar_t		m_szGrepKey[1024] = {};

	//デバッグモニタ (アウトプットウィンドウ) モード
	bool		m_bIsDebug = false;						//!< デバッグモニタモード (アウトプットウィンドウ) か

	//ブックマーク情報
	wchar_t		m_szMarkLines[MAX_MARKLINES_LEN + 1] = {};	//!< ブックマークの物理行リスト

	//ウィンドウ
	int			m_nWindowSizeX = -1;					//!< ウィンドウ  幅(ピクセル数)
	int			m_nWindowSizeY = -1;					//!< ウィンドウ  高さ(ピクセル数)
	int			m_nWindowOriginX = CW_USEDEFAULT;		//!< ウィンドウ  物理位置(ピクセル数・マイナス値も有効)
	int			m_nWindowOriginY = CW_USEDEFAULT;		//!< ウィンドウ  物理位置(ピクセル数・マイナス値も有効)

};
#endif /* SAKURA_EDITINFO_27D29614_33E6_4D60_B4B1_05115049CD16_H_ */
