/*!	@file
	@brief 分割ボックスウィンドウクラス

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, aroka
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CSPLITBOXWND_D85ABC4D_AF8F_4B42_B1E5_BA066925314E_H_
#define SAKURA_CSPLITBOXWND_D85ABC4D_AF8F_4B42_B1E5_BA066925314E_H_
#pragma once

class CEditView;

#include "cxx/WindowMessage.hpp"

#include "CWnd.h"

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief 分割ボックスウィンドウクラス
*/
class CSplitBoxWnd final : public CWnd
{
public:
	/*
	||  Constructors
	*/
	enum class Orientation { Vertical, Horizontal };
	CSplitBoxWnd(const CEditView& view, Orientation orientation);
	cxx::WindowMessage::Handle Create(HINSTANCE hInstance);

//	LRESULT DispatchEvent( HWND, UINT, WPARAM, LPARAM );	/* メッセージディスパッチャ */

private:
	const CEditView& m_view;
	const bool m_bVertical;
	int m_nDragPosY = 0;
	int m_nDragPosX = 0;
protected:
	/* 仮想関数 */

	/* 仮想関数 メッセージ処理 詳しくは実装を参照 */
	LRESULT OnPaint(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) override;/* 描画処理 */
	LRESULT OnLButtonDown(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) override;// WM_LBUTTONDOWN
	LRESULT OnMouseMove(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) override;// WM_MOUSEMOVE
	LRESULT OnLButtonUp(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) override;//WM_LBUTTONUP
	LRESULT OnLButtonDblClk(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) override;//WM_LBUTTONDBLCLK
};
#endif /* SAKURA_CSPLITBOXWND_D85ABC4D_AF8F_4B42_B1E5_BA066925314E_H_ */
