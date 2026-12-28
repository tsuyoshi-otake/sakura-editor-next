/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_COMMONCONTROL_27CF9891_7D70_469F_8AC4_155FA493D7CC_H_
#define SAKURA_COMMONCONTROL_27CF9891_7D70_469F_8AC4_155FA493D7CC_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include <span>
#include <CommCtrl.h> // コモンコントロール

namespace ApiWrap
{
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      ステータスバー                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	inline bool StatusBar_SetText(cxx::WindowMessage::Handle control, int partAndStyle, const WCHAR* text)
	{
		return cxx::WindowMessage::Send<bool>(control, SB_SETTEXTW, partAndStyle, text);
	}
	inline LRESULT StatusBar_GetTextLength(cxx::WindowMessage::Handle control, int part)
	{
		return cxx::WindowMessage::Send<>(control, SB_GETTEXTLENGTHW, part);
	}
	inline bool StatusBar_GetText(cxx::WindowMessage::Handle control, int part, std::span<WCHAR> text)
	{
		// SB_GETTEXT does not accept a buffer length. Never request owner-drawn data as text.
		const auto info = StatusBar_GetTextLength(control, part);
		if ((HIWORD(info) & SBT_OWNERDRAW) || text.size() <= LOWORD(info)) return false;
		text.front() = L'\0';
		const auto reply = cxx::WindowMessage::Send(control, SB_GETTEXTW, part, text.data());
		return LOWORD(reply) == LOWORD(info) && HIWORD(reply) == HIWORD(info);
	}
	inline bool StatusBar_GetRect(cxx::WindowMessage::Handle control, int part, RECT& rect)
	{
		return cxx::WindowMessage::Send<bool>(control, SB_GETRECT, part, &rect);
	}
	inline bool StatusBar_SetParts(cxx::WindowMessage::Handle control, std::span<const int> edges)
	{
		if (edges.empty() || edges.size() > 256) return false;
		return cxx::WindowMessage::Send<bool>(control, SB_SETPARTS, edges.size(), edges.data());
	}

	// ホットキー
	inline LRESULT HotKey_GetHotKey(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<>(control, HKM_GETHOTKEY);
	}
	inline void HotKey_SetHotKey(cxx::WindowMessage::Handle control, DWORD key, DWORD modifiers)
	{
		cxx::WindowMessage::Send<void>(control, HKM_SETHOTKEY, MAKEWORD(key, modifiers));
	}

	// プログレスバー
	inline int Progress_SetRange(cxx::WindowMessage::Handle control, int minimum, int maximum)
	{
		return cxx::WindowMessage::Send<int>(control, PBM_SETRANGE, 0, MAKELPARAM(minimum, maximum));
	}
	inline int Progress_SetPos(cxx::WindowMessage::Handle control, int position)
	{
		return cxx::WindowMessage::Send<int>(control, PBM_SETPOS, position);
	}
	inline void Progress_SetMarquee(cxx::WindowMessage::Handle control, BOOL enabled, int updateTime)
	{
		cxx::WindowMessage::Send<void>(control, PBM_SETMARQUEE, enabled, updateTime);
	}

	// リバー
	inline bool Rebar_InsertBand(cxx::WindowMessage::Handle control, int index, const REBARBANDINFO& info)
	{
		return cxx::WindowMessage::Send<bool>(control, RB_INSERTBANDW, index, &info);
	}
	inline bool Rebar_SetbarInfo(cxx::WindowMessage::Handle control, const REBARINFO& info)
	{
		return cxx::WindowMessage::Send<bool>(control, RB_SETBARINFO, 0, &info);
	}

	// ツールバー
	inline bool Toolbar_AddButton(cxx::WindowMessage::Handle control, const TBBUTTON& button)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_ADDBUTTONSW, 1, &button);
	}
	inline void Toolbar_ButtonStructSize(cxx::WindowMessage::Handle control)
	{
		cxx::WindowMessage::Send<void>(control, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON));
	}
	inline DWORD Toolbar_GetButtonSize(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<DWORD>(control, TB_GETBUTTONSIZE);
	}
	inline bool Toolbar_GetItemRect(cxx::WindowMessage::Handle control, int index, RECT* rect)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_GETITEMRECT, index, rect);
	}
	inline int Toolbar_GetRows(cxx::WindowMessage::Handle control)
	{
		return cxx::WindowMessage::Send<int>(control, TB_GETROWS);
	}
	inline int Toolbar_Hittest(cxx::WindowMessage::Handle control, const POINT* point)
	{
		return cxx::WindowMessage::Send<int>(control, TB_HITTEST, 0, point);
	}
	inline bool Toolbar_SetButtonInfo(cxx::WindowMessage::Handle control, int command, const TBBUTTONINFO* info)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_SETBUTTONINFOW, command, info);
	}
	inline bool Toolbar_SetButtonSize(cxx::WindowMessage::Handle control, int width, int height)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_SETBUTTONSIZE, 0, MAKELPARAM(width, height));
	}
	inline DWORD Toolbar_SetExtendedStyle(cxx::WindowMessage::Handle control, DWORD styles)
	{
		return cxx::WindowMessage::Send<DWORD>(control, TB_SETEXTENDEDSTYLE, 0, styles);
	}
	inline int Toolbar_GetState(cxx::WindowMessage::Handle control, int command)
	{
		return cxx::WindowMessage::Send<int>(control, TB_GETSTATE, command);
	}
	inline bool Toolbar_SetState(cxx::WindowMessage::Handle control, int command, WORD state)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_SETSTATE, command, state);
	}
	inline HIMAGELIST Toolbar_SetImageList(cxx::WindowMessage::Handle control, int index, HIMAGELIST images)
	{
		return cxx::WindowMessage::Send<HIMAGELIST>(control, TB_SETIMAGELIST, index, images);
	}
	inline HIMAGELIST Toolbar_SetDisabledImageList(cxx::WindowMessage::Handle control, int index, HIMAGELIST images)
	{
		return cxx::WindowMessage::Send<HIMAGELIST>(control, TB_SETDISABLEDIMAGELIST, index, images);
	}
	inline bool Toolbar_SetBitmapSize(cxx::WindowMessage::Handle control, int width, int height)
	{
		return cxx::WindowMessage::Send<bool>(control, TB_SETBITMAPSIZE, 0, MAKELPARAM(width, height));
	}

	// ツールチップ
	inline bool Tooltip_AddTool(cxx::WindowMessage::Handle control, const TOOLINFO* info)
	{
		return cxx::WindowMessage::Send<bool>(control, TTM_ADDTOOLW, 0, info);
	}
	inline int Tooltip_SetMaxTipWidth(cxx::WindowMessage::Handle control, int width)
	{
		return cxx::WindowMessage::Send<int>(control, TTM_SETMAXTIPWIDTH, 0, width);
	}
	inline void Tooltip_UpdateTipText(cxx::WindowMessage::Handle control, const TOOLINFO* info)
	{
		cxx::WindowMessage::Send<void>(control, TTM_UPDATETIPTEXTW, 0, info);
	}
	inline void Tooltip_Activate(cxx::WindowMessage::Handle control, BOOL enable)
	{
		cxx::WindowMessage::Send<void>(control, TTM_ACTIVATE, enable);
	}
}

#endif /* SAKURA_COMMONCONTROL_27CF9891_7D70_469F_8AC4_155FA493D7CC_H_ */
