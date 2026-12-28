/*!	@file
	@brief 表示用文字列等の取得

	機能名，機能分類，機能番号などの変換．設定画面での表示用文字列を用意する．

	@author genta
	@date Oct. 1, 2001
*/
/*
	Copyright (C) 2001, genta
	Copyright (C) 2002, aroka
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CFUNCLOOKUP_9470508D_849D_463F_B507_7843D4D85B4A_H_
#define SAKURA_CFUNCLOOKUP_9470508D_849D_463F_B507_7843D4D85B4A_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include <functional>
#include <optional>
#include <string_view>
#include <type_traits>
#include "_main/global.h"
#include "config/maxdata.h"
#include "func/Funccode.h"
struct CommonSetting;

//! Shared settings store the name, file and reload policy in this order.
//! Commit a complete row so UI text buffers cannot alias the live table.
struct MacroRec {
	[[nodiscard]] static MacroRec From(std::wstring_view name, std::wstring_view file, bool reload) noexcept;
	[[nodiscard]] const wchar_t* Name() const noexcept { return m_szName; }
	[[nodiscard]] const wchar_t* File() const noexcept { return m_szFile; }
	[[nodiscard]] bool ReloadWhenExecute() const noexcept { return m_bReloadWhenExecute; }
	[[nodiscard]] bool IsEnabled() const noexcept { return m_szFile[0] != L'\0'; }
	[[nodiscard]] const wchar_t* GetTitle() const noexcept { return *m_szName ? m_szName : m_szFile; }

private:
	WCHAR m_szName[MACRONAME_MAX]{};
	WCHAR m_szFile[_MAX_PATH + 1]{};
	bool m_bReloadWhenExecute = false;
};
static_assert(std::is_standard_layout_v<MacroRec> && std::is_trivially_copyable_v<MacroRec>);

/*!
	@brief 表示用文字列等の取得

	機能，機能分類と位置，機能番号，文字列などの対応を集約する．
*/
class CFuncLookup {

public:
	// Built-in commands are available before binding. Macro and custom menu
	// names come from the same settings draft or document mapping.
	void Bind(const CommonSetting& settings) noexcept { m_settings = std::cref(settings); }
	void Bind(CommonSetting&&) = delete;

	EFunctionCode Pos2FuncCode( int category, int position, bool bGetUnavailable = true ) const;	// 2007.10.31 ryoji bGetUnavailableパラメータ追加
	bool Pos2FuncName( int category, int position, WCHAR* ptr, size_t size ) const;
	bool Funccode2Name( int funccode, WCHAR* ptr, size_t size ) const ;
	static const WCHAR* Category2Name( int category );
	const WCHAR* Custmenu2Name( int index, LPWSTR buf, size_t size ) const;

	static void SetCategory2Combo(cxx::WindowMessage::Handle combo);
	void SetListItem(cxx::WindowMessage::Handle list, int category) const;
	
	[[nodiscard]] static int GetCategoryCount() noexcept {
		return nsFuncCode::nFuncKindNum + 3;	//分類＋外部マクロ＋カスタムメニュー＋プラグイン
	}
	
	static int GetItemCount(int category);

private:
	std::optional<std::reference_wrapper<const CommonSetting>> m_settings;
};

/* [EOF] */
#endif /* SAKURA_CFUNCLOOKUP_9470508D_849D_463F_B507_7843D4D85B4A_H_ */
