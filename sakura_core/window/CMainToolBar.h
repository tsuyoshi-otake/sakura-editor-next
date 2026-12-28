/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CMAINTOOLBAR_FEA7E388_DFEC_4E15_94CC_90A7E779797B_H_
#define SAKURA_CMAINTOOLBAR_FEA7E388_DFEC_4E15_94CC_90A7E779797B_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include "recent/CRecentSearch.h"

class CEditWnd;
class CImageListMgr;

class CMainToolBar{
public:
	explicit CMainToolBar(CEditWnd* pOwner);

	void Create( CImageListMgr* pcIcons );

	//作成・破棄
	void CreateToolBar( void );		//!< ツールバー作成
	void DestroyToolBar( void );	//!< ツールバー破棄

	//メッセージ
	bool EatMessage(MSG* msg);		//!< メッセージ処理。なんか処理したなら true を返す。
	void ProcSearchBox( MSG* );		//!< 検索コンボボックスのメッセージ処理

	//イベント
	void OnToolbarTimer( void );	//!< タイマーの処理 20060128 aroka
	void UpdateToolbar( void );		//!< ツールバーの表示を更新する		// 2008.09.23 nasukoji

	//共有データとの同期
	void AcceptSharedSearchKey();

	//取得
	// The toolbar owns all three children. Layout uses the rebar when it hosts the buttons.
	[[nodiscard]] cxx::WindowMessage::Handle GetLayoutHwnd() const noexcept
	{
		return m_hwndReBar ? m_hwndReBar : m_hwndToolBar;
	}
	[[nodiscard]] cxx::WindowMessage::Handle GetToolbarHwnd() const noexcept { return m_hwndToolBar; }
	[[nodiscard]] cxx::WindowMessage::Handle GetRebarHwnd() const noexcept { return m_hwndReBar; }
	[[nodiscard]] cxx::WindowMessage::Handle GetSearchHwnd() const noexcept { return m_hwndSearchBox; }
	size_t GetSearchKey(std::wstring& buffer); //!< 検索キーを取得。戻り値は検索キーの文字数。

	//操作
	void SetFocusSearchBox( void ) const;		/* ツールバー検索ボックスへフォーカスを移動 */	// 2006.06.04 yukihane

private:
	CEditWnd*	m_pOwner;
	cxx::WindowMessage::Handle m_hwndToolBar = nullptr;

	//子ウィンドウ
	cxx::WindowMessage::Handle m_hwndReBar = nullptr;		//!< Rebar ウィンドウ	//@@@ 2006.06.17 ryoji
	cxx::WindowMessage::Handle m_hwndSearchBox = nullptr;	//!< 検索コンボボックス

	//フォント
	HFONT		m_hFontSearchBox = nullptr;	//!< 検索コンボボックスのフォント

	CRecentSearch			m_cRecentSearch;
	CImageListMgr*			m_pcIcons = nullptr;
	HIMAGELIST				m_hImageList = nullptr;
	HIMAGELIST				m_hDisabledImageList = nullptr;
};
#endif /* SAKURA_CMAINTOOLBAR_FEA7E388_DFEC_4E15_94CC_90A7E779797B_H_ */
