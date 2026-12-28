/*!	@file
	@brief メニュー管理＆表示

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, genta
	Copyright (C) 2002, YAZAKI, MIK, aroka
	Copyright (C) 2003, MIK
	Copyright (C) 2005, aroka, genta
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CMENUDRAWER_F2B94603_89D1_4064_A93E_3634A0A6FAD4_H_
#define SAKURA_CMENUDRAWER_F2B94603_89D1_4064_A93E_3634A0A6FAD4_H_
#pragma once

#include "Funccode_enum.h"
#include "env/CSakuraEnvironment.h"	//env::ShareDataClient
#include "cxx/ResourceHolder.hpp"

#include <string_view>
#include <unordered_map>
#include <vector>

class CMenuDrawer;

class CImageListMgr;// 2002/2/10 aroka
struct DLLSHAREDATA;

//#define MAX_MENUPOS	10
//	Jul. 2, 2005 genta : マクロをたくさん登録すると上限を超えてしまうので
//	初期値の300から増やす
// #define MAX_MENUITEMS	400 // 2011.11.23 Moca 上限撤廃

//ツールバーの拡張	//@@@ 2002.06.15 MIK
#define TBSTYLE_COMBOBOX	((BYTE)0x40)	//ツールバーにコンボボックス

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief メニュー表示＆管理

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
	@date 20050809 aroka クラス外部からアクセスされないメンバはprivateにした。
*/
class CMenuDrawer final : private env::ShareDataClient
{
	using Me = CMenuDrawer;

public:
	/*
	||  Constructors
	*/
	CMenuDrawer();
	CMenuDrawer(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CMenuDrawer(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CMenuDrawer();
	void Create(HINSTANCE resources, CImageListMgr& icons);

	/*
	||  Attributes & Operations
	*/
	void ResetContents( void );
	void MyAppendMenu( HMENU hMenu, int nFlag, UINT_PTR nFuncId, const WCHAR*     pszLabel, const WCHAR*     pszKey, BOOL bAddKeyStr = TRUE, int nForceIconId = -1 );	/* メニュー項目を追加 */	//お気に入り	//@@@ 2003.04.08 MIK	// add pszKey	2010/5/17 Uchi
	void MyAppendMenuSep( HMENU hMenu, int nFlag, int nFuncId, const WCHAR* pszLabel, BOOL bAddKeyStr = TRUE, int nForceIconId = -1 )
	{
		MyAppendMenu(hMenu,nFlag,nFuncId,pszLabel,L"",bAddKeyStr,nForceIconId);
	}
	[[nodiscard]] LRESULT OnMenuChar(HMENU menu, wchar_t key) const;
	int FindToolbarNoFromCommandId( int idCommand, bool bOnlyFunc = true )const; // ツールバーNoの取得

	void ResetPluginIcons();
	void AddPluginToolButton(int command, const wchar_t* iconPath);

	TBBUTTON getButton( int nToolBarNo ) const; // 20050809 aroka
	void AddToolButton( int iBitmap, int iCommand );	//ツールバーボタンを追加する 2009.11.14 syat
	
	// iBitmapに対応する定数
	static const int TOOLBAR_ICON_MACRO_INTERNAL = 384;		//外部マクロ既定アイコン
	static const int TOOLBAR_ICON_PLUGCOMMAND_DEFAULT = 283;//プラグインコマンド既定アイコン
	// m_tbMyButtonのindexに対応する定数
	static const int TOOLBAR_BUTTON_F_SEPARATOR = 0;		//セパレータ（ダミー）
	static const int TOOLBAR_BUTTON_F_TOOLBARWRAP = 384;	//ツールバー折返しアイコン（ダミー）

private:
	void DeleteCompDC();
	int FindIndexFromCommandId( int idCommand, bool bOnlyFunc = true ) const;  /* ツールバーIndexの取得 */// 20050809 aroka
	int GetIconIdByFuncId( int nIndex ) const;
	WCHAR	GetAccelCharFromLabel(std::wstring_view label) const;
	int ToolbarNoToIndex( int nToolbarNo ) const;

	HINSTANCE		m_hInstance = nullptr;
	CImageListMgr* m_pcIcons = nullptr; // Borrowed from the creating frame or tray.

//@@@ 2002.01.03 YAZAKI m_tbMyButtonなどをCShareDataからCMenuDrawerへ移動したことによる修正。
//2009.11.14 syat プラグインコマンド動的追加のためvector化
	std::vector<TBBUTTON>	m_tbMyButton;	/* ツールバーのボタン */
	int				m_nMyButtonNum;
	int				m_nMyButtonFixSize;	// 固定部分の最大数
	
	// As before, the first item registered for a command defines its mnemonic.
	std::unordered_map<UINT, wchar_t> m_accelerators;
	int				m_nMenuHeight = 0;
	int				m_nMenuFontHeight = 0;
	HFONT			m_hFontMenu = nullptr;
	HBITMAP			m_hCompBitmap = nullptr;
	HBITMAP			m_hCompBitmapOld = nullptr;
	HDC				m_hCompDC = nullptr;
	int				m_nCompBitmapHeight = 0;
	int				m_nCompBitmapWidth = 0;
	std::vector<cxx::ResourceHolder<&::DeleteObject, HBITMAP>> m_dibs;

//@@@ 2002.01.03 YAZAKI m_tbMyButtonなどをCShareDataからCMenuDrawerへ移動したことによる修正。
	static void SetTBBUTTONVal( TBBUTTON* ptb, int iBitmap, int idCommand,
						 BYTE fsState, BYTE fsStyle, DWORD_PTR dwData,
						 INT_PTR iString );	/* TBBUTTON構造体にデータをセット */
};

#endif /* SAKURA_CMENUDRAWER_F2B94603_89D1_4064_A93E_3634A0A6FAD4_H_ */
