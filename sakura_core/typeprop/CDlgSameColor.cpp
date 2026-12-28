/*! @file
	@brief 文字色／背景色統一ダイアログ

	@author ryoji
	@date 2006/04/26 作成
*/
/*
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CDlgSameColor.h"
#include "types/CType.h"
#include "view/colors/EColorIndexType.h"
#include "uiparts/CGraphics.h"
#include "util/shell.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"

static const DWORD p_helpids[] = {	// 2006.10.10 ryoji
	IDOK,						HIDOK_SAMECOLOR,						// OK
	IDCANCEL,					HIDCANCEL_SAMECOLOR,					// キャンセル
	IDC_BUTTON_HELP,			HIDC_BUTTON_SAMECOLOR_HELP,				// ヘルプ
	IDC_LIST_COLORS,			HIDC_LIST_SAMECOLOR_COLORS,				// 変更対象の色
	IDC_BUTTON_SELALL,			HIDC_BUTTON_SAMECOLOR_SELALL,			// 全チェック
	IDC_BUTTON_SELNOTING,		HIDC_BUTTON_SAMECOLOR_SELNOTING,		// 全解除
	IDC_LIST_ITEMINFO,			HIDC_LIST_SAMECOLOR_ITEMINFO,			// 選択中の色に対応する項目のリスト
	IDC_STATIC_COLOR,			HIDC_STATIC_COLOR,						// 統一色
	0, 0
};

LPVOID CDlgSameColor::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}

BOOL CDlgSameColor::OnLbnSelChange(ControlSource control)
{
	if (control.id != IDC_LIST_COLORS || control.sender != GetItemHwnd(control.id)) return FALSE;
	ShowItems(control.sender);
	return TRUE;
}

HBRUSH CDlgSameColor::OnListBoxColor(cxx::WindowMessage::Handle source, HDC dc)
{
	if (source != GetItemHwnd(IDC_LIST_ITEMINFO)) return nullptr;
	::SetTextColor(dc, ::GetSysColor(COLOR_WINDOWTEXT));
	::SetBkMode(dc, TRANSPARENT);
	return ::GetSysColorBrush(COLOR_BTNFACE);
}

bool CDlgSameColor::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	SColorAttr::Channel channel, STypeConfig& types, COLORREF replacement)
{
	if (GetHwnd()) return false;
	m_channel = channel;
	m_replacement = replacement;
	m_rows.clear();
	m_labels.clear();
	m_selected.clear();
	const bool text = channel == SColorAttr::Channel::Text;
	const auto excluded = text ? COLOR_ATTRIB_NO_TEXT : COLOR_ATTRIB_NO_BACK;
	const auto& colors = types.Syntax().Colors();
	for (int index = 0; index < COLORIDX_LAST; ++index) {
		if (g_ColorAttributeArr[index].fAttribute & excluded) continue;
		const auto& item = colors[index];
		const COLORREF color = item.Colors().Value(channel);
		if (color == replacement) continue;
		auto [group, added] = m_labels.try_emplace(color);
		if (added) m_rows.push_back(color);
		group->second.emplace_back(item.Name());
	}
	if (CDialog::DoModal(instance, parent, IDD_SAMECOLOR) != IDOK) return false;
	for (const auto color : m_selected) types.ReplaceColor(channel, color, replacement);
	return true;
}

BOOL CDlgSameColor::OnInitDialog()
{
	const auto result = CDialog::OnInitDialog();
	const auto sample = GetItemHwnd(IDC_STATIC_COLOR);
	const auto list = GetItemHwnd(IDC_LIST_COLORS);
	if (!::SetWindowSubclass(sample, ColorControlProc, IDC_STATIC_COLOR, m_replacement)
		|| !::SetWindowSubclass(list, ColorControlProc, IDC_LIST_COLORS, 0)) {
		CloseDialog(IDCANCEL);
		return FALSE;
	}
	::SetWindowTextW(GetHwnd(), LS(m_channel == SColorAttr::Channel::Text ? STR_DLGSMCLR_BTN1 : STR_DLGSMCLR_BTN2));
	for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
		const auto label = std::to_wstring(m_rows[i]);
		if (ApiWrap::List_AddString(list, label.c_str()) != i ||
			ApiWrap::List_SetItemData(list, i, FALSE) == LB_ERR) {
			CloseDialog(IDCANCEL);
			return FALSE;
		}
	}
	if (!m_rows.empty()) {
		ApiWrap::List_SetCurSel(list, 0);
		ShowItems(list);
	}
	return result;
}

BOOL CDlgSameColor::OnBnClicked(int id)
{
	if (id == IDC_BUTTON_HELP) {
		MyWinHelp(GetHwnd(), HELP_CONTEXT, HLP000316);
		return TRUE;
	}
	const auto list = GetItemHwnd(IDC_LIST_COLORS);
	const int count = ApiWrap::List_GetCount(list);
	if (id == IDC_BUTTON_SELALL || id == IDC_BUTTON_SELNOTING) {
		for (int i = 0; i < count; ++i) ApiWrap::List_SetItemData(list, i, id == IDC_BUTTON_SELALL);
		::InvalidateRect(list, nullptr, TRUE);
		return TRUE;
	}
	if (id == IDOK) {
		m_selected.clear();
		if (static_cast<size_t>(count) != m_rows.size()) return CDialog::OnBnClicked(IDCANCEL);
		for (int i = 0; i < count; ++i) {
			const auto checked = ApiWrap::List_GetItemData(list, i);
			if (checked == LB_ERR) return CDialog::OnBnClicked(IDCANCEL);
			if (checked) m_selected.push_back(m_rows[i]);
		}
	}
	return CDialog::OnBnClicked(id);
}

/*! WM_DRAWITEM 処理
	@date 2006.04.26 ryoji 新規作成
*/
BOOL CDlgSameColor::OnDrawItem(const DRAWITEMSTRUCT& item)
{
	if (item.CtlID != IDC_LIST_COLORS || item.hwndItem != GetItemHwnd(IDC_LIST_COLORS)
		|| item.itemID >= m_rows.size()) return TRUE;
	CGraphics gr(item.hDC);
	const auto cr = m_rows[item.itemID];

	// アイテム矩形塗りつぶし
	::MyFillRect( gr, item.rcItem, COLOR_WINDOW );

	// アイテムが選択状態
	if( item.itemState & ODS_SELECTED ){
		auto highlight = item.rcItem;
		highlight.left += highlight.bottom - highlight.top;
		::MyFillRect( gr, highlight, COLOR_HIGHLIGHT );
	}

	// アイテムにフォーカスがある
	if( item.itemState & ODS_FOCUS ){
		::DrawFocusRect( gr, &item.rcItem );
	}

	// チェックボックス表示
	RECT rc = CheckBoxRect(item.rcItem);
	UINT uState =  DFCS_BUTTONCHECK | DFCS_FLAT;
	if (item.itemData != 0)
		uState |= DFCS_CHECKED;		// チェック状態
	::DrawFrameControl( gr, &rc, DFC_BUTTON, uState );

	// 色見本矩形
	rc = item.rcItem;
	rc.left += rc.bottom - rc.top + 2;
	rc.top += 2;
	rc.bottom -= 2;
	rc.right -= 2;
	gr.SetBrushColor( cr );
	gr.SetPen( ::GetSysColor(COLOR_3DSHADOW) );
	::RoundRect( gr, rc.left, rc.top, rc.right, rc.bottom , 5, 5 );

	return TRUE;
}

void CDlgSameColor::ShowItems(cxx::WindowMessage::Handle list)
{
	const auto info = GetItemHwnd(IDC_LIST_ITEMINFO);
	ApiWrap::List_ResetContent(info);
	const auto row = static_cast<size_t>(ApiWrap::List_GetCaretIndex(list));
	if (row >= m_rows.size()) return;
	for (const auto& label : m_labels.at(m_rows[row])) ApiWrap::List_AddString(info, label.c_str());
}

RECT CDlgSameColor::CheckBoxRect(RECT row) noexcept
{
	row.top += 2;
	row.bottom -= 2;
	row.left += 2;
	row.right = row.left + row.bottom - row.top;
	return row;
}

LRESULT CALLBACK CDlgSameColor::ColorControlProc(cxx::WindowMessage::Handle control, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR id, DWORD_PTR color)
{
	if (message == WM_NCDESTROY) {
		::RemoveWindowSubclass(control, ColorControlProc, id);
	} else if (id == IDC_STATIC_COLOR) {
		RECT bounds{};
		if (message == WM_PAINT) {
			PAINTSTRUCT paint{};
			const auto dc = ::BeginPaint(control, &paint);
			if (dc && ::GetClientRect(control, &bounds)) {
				::InflateRect(&bounds, -2, -2);
				CGraphics graphics(dc);
				graphics.SetBrushColor(static_cast<COLORREF>(color));
				graphics.SetPen(::GetSysColor(COLOR_3DSHADOW));
				::RoundRect(graphics, bounds.left, bounds.top, bounds.right, bounds.bottom, 5, 5);
			}
			::EndPaint(control, &paint);
			return 0;
		}
		if (message == WM_ERASEBKGND) {
			const auto dc = reinterpret_cast<HDC>(word);
			const auto brush = cxx::WindowMessage::Send<HBRUSH>(::GetParent(control), WM_CTLCOLORSTATIC, dc, control);
			if (dc && brush && ::GetClientRect(control, &bounds) && ::FillRect(dc, &bounds, brush)) return 1;
		}
	} else if (id == IDC_LIST_COLORS) {
		int row = LB_ERR;
		RECT bounds{};
		if (message == WM_LBUTTONUP) {
			const auto hit = cxx::WindowMessage::Send<DWORD>(control, LB_ITEMFROMPOINT, 0, value);
			const int candidate = LOWORD(hit);
			if (!HIWORD(hit) && ApiWrap::List_GetItemRect(control, candidate, &bounds) != LB_ERR) {
				const auto check = CheckBoxRect(bounds);
				if (::PtInRect(&check, MessagePoint(value))) row = candidate;
			}
		} else if (message == WM_KEYUP && word == VK_SPACE) {
			row = ApiWrap::List_GetCaretIndex(control);
		}
		if (row != LB_ERR) {
			const auto checked = ApiWrap::List_GetItemData(control, row);
			if (checked != LB_ERR && ApiWrap::List_SetItemData(control, row, !checked) != LB_ERR) {
				::InvalidateRect(control, message == WM_LBUTTONUP ? &bounds : nullptr, TRUE);
			}
		}
	}
	return ::DefSubclassProc(control, message, word, value);
}
