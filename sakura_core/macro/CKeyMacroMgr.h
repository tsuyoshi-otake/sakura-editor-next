/*!	@file
	@brief キーボードマクロ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, aroka
	Copyright (C) 2002, YAZAKI, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CKEYMACROMGR_998F55D6_230A_4D86_B17C_A9ED9BCAA39C_H_
#define SAKURA_CKEYMACROMGR_998F55D6_230A_4D86_B17C_A9ED9BCAA39C_H_
#pragma once

#include <memory>

#include <vector>
#include "cxx/WindowMessage.hpp"
#include "CMacroManagerBase.h"
#include "Funccode_enum.h"

class CMacro;

//#define MAX_STRLEN			70
//#define MAX_KEYMACRONUM		10000
/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
//! キーボードマクロ
/*!
	キーボードマクロクラス
*/
class CKeyMacroMgr : public CMacroManagerBase
{
	using Me = CKeyMacroMgr;

public:
	/*
	||  Constructors
	*/
	CKeyMacroMgr();
	CKeyMacroMgr(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CKeyMacroMgr(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CKeyMacroMgr() override;

	/*
	||  Attributes & Operations
	*/
	void ClearAll( void );				/* キーマクロのバッファをクリアする */
	void Append( EFunctionCode nFuncID, const cxx::WindowMessage::Long* lParams, const CEditView* pcEditView );		/* キーマクロのバッファにデータ追加 */
	
	/* キーボードマクロをまとめて取り扱う */
	BOOL SaveKeyMacro( HINSTANCE hInstance, const WCHAR* pszPath) const;	/* CMacroの列を、キーボードマクロに保存 */
	//@@@2002.2.2 YAZAKI PPA.DLLアリ/ナシ共存のためvirtualに。
	//	2007.07.20 genta flags追加
	bool ExecKeyMacro( class CEditView* pcEditView, int flags ) const override;	/* キーボードマクロの実行 */
	BOOL LoadKeyMacro( HINSTANCE hInstance, const WCHAR* pszPath) override;		/* キーボードマクロをファイルから読み込む */
	BOOL LoadKeyMacroStr( HINSTANCE hInstance, const WCHAR* pszCode) override;	/* キーボードマクロを文字列から読み込む */
	
	// Apr. 29, 2002 genta
	static std::unique_ptr<CMacroManagerBase> Creator(const WCHAR* ext);
	static void declare(void);

private:
	std::vector<CMacro> m_commands;
};
#endif /* SAKURA_CKEYMACROMGR_998F55D6_230A_4D86_B17C_A9ED9BCAA39C_H_ */
