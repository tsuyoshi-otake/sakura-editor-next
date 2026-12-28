/*!	@file
	@brief キーワード補完

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, asa-o
	Copyright (C) 2003, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CHOKANMGR_0CB0AF1A_1F22_482E_9221_B9FAE4F0D8A0_H_
#define SAKURA_CHOKANMGR_0CB0AF1A_1F22_482E_9221_B9FAE4F0D8A0_H_
#pragma once

#include <Windows.h>
#include "dlg/CDialog.h"
#include "util/container.h"
#include "mem/CNativeW.h"

/*! @brief キーワード補完

	@date 2003.06.25 Moca ファイル内からの補完機能を追加
*/
class CHokanMgr final : public CModelessViewDialog
{
public:
	[[nodiscard]] cxx::WindowMessage::Handle DoModeless(HINSTANCE instance,
		cxx::WindowMessage::Handle parent, CEditView& source);
	void Hide( void );
	/* 初期化 */
	size_t Search(
		const POINT*	ppoWin,
		int				nWinHeight,
		int				nColumnWidth,
		const wchar_t*	pszCurWord,
		const WCHAR*	pszHokanFile,
		bool			bHokanLoHiCase,			// 入力補完機能：英大文字小文字を同一視する 2001/06/19 asa-o
		bool			bHokanByFile,			// 編集中データから候補を探す。 2003.06.23 Moca
		int				nHokanType,
		bool			bHokanByKeyword,
		CNativeW*		pcmemHokanWord = nullptr	// 補完候補が１つのときこれに格納 2001/06/19 asa-o
	);
	void HokanSearchByKeyword(
		const wchar_t*	pszCurWord,
		bool 			bHokanLoHiCase,
		vector_ex<std::wstring>& 	vKouho
	);
	BOOL DoHokan(int nVKey);

	INT_PTR DispatchEvent(cxx::WindowMessage::Handle dialog, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value) override;
	BOOL OnMinMaxInfo(MINMAXINFO& limits) override;
	BOOL OnSize(bool maximized) override;
	BOOL OnLbnSelChange(ControlSource control) override;

	int KeyProc(cxx::WindowMessage::Word key, cxx::WindowMessage::Long keyData);

//	2001/06/18 asa-o
	void ShowTip();	// 補完ウィンドウで選択中の単語にキーワードヘルプの表示

	static bool AddKouhoUnique(vector_ex<std::wstring>&, const std::wstring&);

private:
	[[nodiscard]] CEditView* ResolveCompletionTarget(const CEditView* expected) const noexcept;
	POINT m_poWin{};

protected:
	/*
	||  実装ヘルパ関数
	*/
	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add
};
#endif /* SAKURA_CHOKANMGR_0CB0AF1A_1F22_482E_9221_B9FAE4F0D8A0_H_ */
