/*! @file */
/*
	Copyright (C) 2007, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_STDCONTROL_57A7282D_B9F0_4642_ABFF_48B6D715CCA7_H_
#define SAKURA_STDCONTROL_57A7282D_B9F0_4642_ABFF_48B6D715CCA7_H_
#pragma once

/*
2007.09.17 kobake
内部コードがWCHARなので、検索キーワードなどもWCHARで保持する。
そのため、検索ダイアログのコンボボックスなどに、WCHARを設定する場面が出てくる。
UNICODE版では問題無いが、ANSI版では設定の前にコード変換する必要がある。
呼び出し側で変換しても良いが、頻度が多いので、WCHARを直接受け取るAPIラップ関数を提供する。

また、SendMessageの直接呼び出しは、どうしてもWPARAM,LPARAMへの強制キャストが生じるため、
コンパイラの型チェックが働かず、wchar_t, charの混在するソースコードの中ではバグの温床になりやすい。
そういった意味でも、このファイル内のラップ関数を使うことを推奨する。
*/

#include "cxx/WindowMessage.hpp"
#include <span>
#include <string>
#include <windows.h>
#include <Commctrl.h>
#include <shlwapi.h>
#include "mem/CNativeW.h"
#include <vector>

namespace ApiWrap{

	//! Move siblings without painting an intermediate geometry. The owner redraws
	//! after all placements. If a deferred operation fails, replay the full batch.
	template<int Capacity>
	class ChildWindowLayout final {
	public:
		void Place(cxx::WindowMessage::Handle child, int x, int y, int width, int height) noexcept
		{
			if (!child || m_count == Capacity) return;
			m_positions[m_count++] = {child, nullptr, x, y, width, height,
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW};
		}

		void Apply() const
		{
			if (m_count == 0) return;
			auto batch = ::BeginDeferWindowPos(m_count);
			for (int index = 0; batch && index < m_count; ++index) {
				const auto& p = m_positions[index];
				batch = ::DeferWindowPos(batch, p.hwnd, p.hwndInsertAfter, p.x, p.y, p.cx, p.cy, p.flags);
			}
			if (batch && ::EndDeferWindowPos(batch)) return;

			for (int index = 0; index < m_count; ++index) {
				const auto& p = m_positions[index];
				::SetWindowPos(p.hwnd, p.hwndInsertAfter, p.x, p.y, p.cx, p.cy, p.flags);
			}
		}

	private:
		WINDOWPOS m_positions[Capacity]{};
		int m_count = 0;
	};

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      ウィンドウ共通                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	inline BOOL Wnd_SetText(cxx::WindowMessage::Handle hwnd, const WCHAR* str)
	{
		return SetWindowText(hwnd, str);
	}

	/*!
		@brief Window テキストを設定する
		@param[in]  hwnd	ウィンドウハンドル
		@param[in]  str		ウィンドウテキスト
	*/
	inline BOOL Wnd_SetText(cxx::WindowMessage::Handle hwnd, const CNativeW& str)
	{
		return SetWindowText(hwnd, str.GetStringPtr());
	}

	/*!
		@brief Window テキストを取得する
		@param[in]  hWnd	ウィンドウハンドル
		@param[out] strText	ウィンドウテキストを受け取る変数
		@return		成功した場合 true
		@return		失敗した場合 false
	*/
	bool Wnd_GetText( cxx::WindowMessage::Handle hWnd, std::wstring& strText );

	/*!
		@brief Window テキストを取得する
		@param[in]  hwnd	ウィンドウハンドル
		@param[out] str		ウィンドウテキスト
		@return		成功した場合 true
		@return		失敗した場合 false
	*/
	bool Wnd_GetText(cxx::WindowMessage::Handle window, CNativeW& text);

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      コンボボックス                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//! A bounded destination must include the terminator. Item data retains pointer width.
	int Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, std::span<WCHAR> text) noexcept;
	bool Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, std::wstring& text);
	bool Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, CNativeW& text);

	inline int Combo_AddString(cxx::WindowMessage::Handle control, const WCHAR* text)
	{
		return cxx::WindowMessage::Send<int>(control, CB_ADDSTRING, 0, text);
	}
	inline int Combo_DeleteString(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<int>(control, CB_DELETESTRING, index);
	}
	inline int Combo_FindStringExact(cxx::WindowMessage::Handle control, int start, const WCHAR* text)
	{
		return cxx::WindowMessage::Send<int>(control, CB_FINDSTRINGEXACT, start, text);
	}
	inline int Combo_GetCount(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, CB_GETCOUNT);
	}
	inline int Combo_GetCurSel(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, CB_GETCURSEL);
	}
	inline int Combo_SetCurSel(cxx::WindowMessage::Handle control, size_t index) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETCURSEL, index);
	}
	inline LRESULT Combo_GetItemData(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<>(control, CB_GETITEMDATA, index);
	}
	inline int Combo_SetItemData(cxx::WindowMessage::Handle control, int index, int data)
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETITEMDATA, index, data);
	}
	inline int Combo_SetItemData(cxx::WindowMessage::Handle control, int index, const void* data)
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETITEMDATA, index, data);
	}
	inline int Combo_InsertString(cxx::WindowMessage::Handle control, size_t index, const WCHAR* text) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, CB_INSERTSTRING, index, text);
	}
	inline int Combo_LimitText(cxx::WindowMessage::Handle control, size_t limit) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, CB_LIMITTEXT, limit);
	}
	inline int Combo_ResetContent(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, CB_RESETCONTENT);
	}
	inline int Combo_SetEditSel(cxx::WindowMessage::Handle control, int first, int last)
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETEDITSEL, 0, MAKELPARAM(first, last));
	}
	inline int Combo_SetExtendedUI(cxx::WindowMessage::Handle control, UINT flags)
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETEXTENDEDUI, flags);
	}
	inline BOOL Combo_ShowDropdown(cxx::WindowMessage::Handle control, BOOL show)
	{
		return cxx::WindowMessage::Send<BOOL>(control, CB_SHOWDROPDOWN, show);
	}
	inline int Combo_SetDroppedWidth(cxx::WindowMessage::Handle control, int width)
	{
		return cxx::WindowMessage::Send<int>(control, CB_SETDROPPEDWIDTH, width);
	}
	inline BOOL Combo_GetDroppedState(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<BOOL>(control, CB_GETDROPPEDSTATE);
	}
	inline void Combo_GetEditSel(cxx::WindowMessage::Handle control, DWORD& first, DWORD& last)
	{
		cxx::WindowMessage::Send<void>(control, CB_GETEDITSEL, &first, &last);
	}
	inline void Combo_SHAutoComplete( cxx::WindowMessage::Handle hwndCombo, DWORD dwFlags )
	{
		COMBOBOXINFO comboInfo{};
		comboInfo.cbSize = sizeof(comboInfo);
		if (::GetComboBoxInfo(hwndCombo, &comboInfo) && comboInfo.hwndItem)
		{
			SHAutoComplete(comboInfo.hwndItem, dwFlags);
		}
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      リストボックス                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	bool List_GetText( cxx::WindowMessage::Handle hList, int nIndex, std::wstring& strText );
	int List_GetText(cxx::WindowMessage::Handle hwndList, size_t nIndex, std::span<WCHAR> buffer) noexcept;
	inline int List_AddString(cxx::WindowMessage::Handle control, _In_z_ LPCWSTR text) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, LB_ADDSTRING, 0, text);
	}
	inline int List_AddItemData(cxx::WindowMessage::Handle control, int data)
	{
		return cxx::WindowMessage::Send<int>(control, LB_ADDSTRING, 0, data);
	}
	inline int List_DeleteString(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<int>(control, LB_DELETESTRING, index);
	}
	inline int List_GetCaretIndex(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETCARETINDEX);
	}
	inline int List_GetCount(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETCOUNT);
	}
	inline int List_GetCurSel(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETCURSEL);
	}
	inline int List_SetCurSel(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<int>(control, LB_SETCURSEL, index);
	}
	inline LRESULT List_GetItemData(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<>(control, LB_GETITEMDATA, index);
	}
	inline int List_SetItemData(cxx::WindowMessage::Handle control, int index, int data)
	{
		return cxx::WindowMessage::Send<int>(control, LB_SETITEMDATA, index, data);
	}
	inline int List_SetItemData(cxx::WindowMessage::Handle control, int index, const void* data)
	{
		return cxx::WindowMessage::Send<int>(control, LB_SETITEMDATA, index, data);
	}
	inline int List_GetItemRect(cxx::WindowMessage::Handle control, int index, RECT* rect)
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETITEMRECT, index, rect);
	}
	inline int List_GetTopIndex(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETTOPINDEX);
	}
	inline int List_InsertItemData(cxx::WindowMessage::Handle control, int index, int data)
	{
		return cxx::WindowMessage::Send<int>(control, LB_INSERTSTRING, index, data);
	}
	inline int List_InsertString(cxx::WindowMessage::Handle control, int index, const WCHAR* text)
	{
		return cxx::WindowMessage::Send<int>(control, LB_INSERTSTRING, index, text);
	}
	inline BOOL List_ResetContent(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<BOOL>(control, LB_RESETCONTENT);
	}
	inline void List_SetHorizontalExtent(cxx::WindowMessage::Handle control, int width)
	{
		cxx::WindowMessage::Send<void>(control, LB_SETHORIZONTALEXTENT, width);
	}
	inline int List_GetItemHeight(cxx::WindowMessage::Handle control, size_t index) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, LB_GETITEMHEIGHT, index);
	}
	inline int List_SetItemHeight(cxx::WindowMessage::Handle control, size_t index, int height) noexcept
	{
		return cxx::WindowMessage::Send<int>(control, LB_SETITEMHEIGHT, index, MAKELPARAM(height, 0));
	}
	inline int List_SetTopIndex(cxx::WindowMessage::Handle control, int index)
	{
		return cxx::WindowMessage::Send<int>(control, LB_SETTOPINDEX, index);
	}

	// エディット、ボタン、スタティック
	inline void EditCtl_LimitText(cxx::WindowMessage::Handle control, size_t limit) noexcept
	{
		cxx::WindowMessage::Send<void>(control, EM_LIMITTEXT, limit);
	}
	inline void EditCtl_ReplaceSel(cxx::WindowMessage::Handle control, const WCHAR* text)
	{
		cxx::WindowMessage::Send<void>(control, EM_REPLACESEL, 0, text);
	}
	inline int BtnCtl_GetCheck(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, BM_GETCHECK);
	}
	inline void BtnCtl_SetCheck(cxx::WindowMessage::Handle control, int check)
	{
		cxx::WindowMessage::Send<void>(control, BM_SETCHECK, check);
	}
	inline HICON StCtl_SetIcon(cxx::WindowMessage::Handle control, HICON icon)
	{
		return cxx::WindowMessage::Send<HICON>(control, STM_SETICON, icon);
	}

	// ダイアログ項目
	inline BOOL DlgItem_SetText(cxx::WindowMessage::Handle hwndDlg, int nIDDlgItem, const WCHAR* str)
	{
		return SetDlgItemText(hwndDlg, nIDDlgItem, str);
	}

	bool DlgItem_GetText( cxx::WindowMessage::Handle hDlg, int nIDDlgItem, std::wstring& strText );
	UINT DlgItem_GetText(cxx::WindowMessage::Handle hwndDlg, int nIDDlgItem, WCHAR* pszText, size_t nMaxCount) noexcept;

	bool TreeView_GetItemTextVector(cxx::WindowMessage::Handle hwndTree, TVITEM& item, std::vector<WCHAR>& vecStr);
	void TreeView_ExpandAll( cxx::WindowMessage::Handle, bool, int nMaxDepth = 100 );
}
#endif /* SAKURA_STDCONTROL_57A7282D_B9F0_4642_ABFF_48B6D715CCA7_H_ */
