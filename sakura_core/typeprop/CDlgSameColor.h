/*!	@file
	@brief 文字色／背景色統一ダイアログ

	@author ryoji
	@date 2006/04/26 作成
*/
/*
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGSAMECOLOR_181C0F46_A420_4A62_A543_FE2B88C20FBE_H_
#define SAKURA_CDLGSAMECOLOR_181C0F46_A420_4A62_A543_FE2B88C20FBE_H_
#pragma once

#include "dlg/CDialog.h"
#include "types/CType.h"
#include <unordered_map>
#include <vector>

/*!	@brief 文字色／背景色統一ダイアログ

	タイプ別設定のカラー設定で，文字色／背景色統一の対象色を指定するために補助的に
	使用されるダイアログボックス
*/
class CDlgSameColor final : public CDialog
{
public:
	//! Only accepted colors are applied. No pointer to the editable settings is
	//! retained across modal callbacks.
	bool DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, SColorAttr::Channel channel,
		STypeConfig& types, COLORREF replacement);

private:
	LPVOID GetHelpIdTable( void ) override;
	BOOL OnLbnSelChange(ControlSource control) override;
	HBRUSH OnListBoxColor(cxx::WindowMessage::Handle source, HDC dc) override;
	BOOL OnInitDialog() override;			//!< WM_INITDIALOG 処理
	BOOL OnBnClicked( int wID ) override;							//!< BN_CLICKED 処理
	BOOL OnDrawItem(const DRAWITEMSTRUCT& item) override;	//!< WM_DRAWITEM 処理
	void ShowItems(cxx::WindowMessage::Handle list);
	static LRESULT CALLBACK ColorControlProc(cxx::WindowMessage::Handle control, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR id, DWORD_PTR color);
	static RECT CheckBoxRect(RECT row) noexcept;

	SColorAttr::Channel m_channel = SColorAttr::Channel::Text;
	COLORREF m_replacement = 0;
	std::vector<COLORREF> m_rows;
	std::unordered_map<COLORREF, std::vector<std::wstring>> m_labels;
	std::vector<COLORREF> m_selected;
};
#endif /* SAKURA_CDLGSAMECOLOR_181C0F46_A420_4A62_A543_FE2B88C20FBE_H_ */
