/*!	@file
	@brief 表示用文字列等の取得

	機能名，機能分類，機能番号などの変換．設定画面での表示用文字列を用意する．

	@author genta
	@date Oct.  1, 2001 マクロ
	@date Oct. 15, 2001 カスタムメニュー
*/
/*
	Copyright (C) 2001, genta
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "func/CFuncLookup.h"
#include "env/CommonSetting.h"
#include "plugin/CJackManager.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"

MacroRec MacroRec::From(std::wstring_view name, std::wstring_view file, bool reload) noexcept
{
	MacroRec record{};
	name.copy(record.m_szName, std::size(record.m_szName) - 1);
	file.copy(record.m_szFile, std::size(record.m_szFile) - 1);
	record.m_bReloadWhenExecute = reload;
	return record;
}

//	オフセット値
const int LUOFFSET_MACRO = 0;
const int LUOFFSET_CUSTMENU = 1;
const int LUOFFSET_PLUGIN = 2;

/*!	@brief 分類中の位置に対応する機能番号を返す．

	@param category [in] 分類番号 (0-)
	@param position [in] 分類中のindex (0-)
	@param bGetUnavailable [in] 未登録マクロでも機能番号を返す

	@retval 機能番号

	@date 2007.11.02 ryoji bGetUnavailableパラメータ追加
*/
EFunctionCode CFuncLookup::Pos2FuncCode( int category, int position, bool bGetUnavailable ) const
{
	if( category < 0 || position < 0 )
		return F_DISABLE;

	if( category < nsFuncCode::nFuncKindNum ){
		if( position < nsFuncCode::pnFuncListNumArr[category] )
			return nsFuncCode::ppnFuncListArr[category][position];
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_MACRO ){
		//	キー割り当てマクロ
		if( position < MAX_CUSTMACRO ){
			if( bGetUnavailable || (m_settings && m_settings->get().m_sMacro.m_MacroTable[position].IsEnabled()) )
				return (EFunctionCode)(F_USERMACRO_0 + position);
		}
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_CUSTMENU ){
		//	カスタムメニュー
		if( position == 0 )
			return F_MENU_RBUTTON;
		else if( position < MAX_CUSTOM_MENU )
			return (EFunctionCode)(F_CUSTMENU_BASE + position);
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_PLUGIN ){
		//	プラグイン
		return CJackManager::getInstance()->GetCommandCode( position );
	}
	return F_DISABLE;
}

/*!	@brief 分類中の位置に対応する機能名称を返す．

	@retval true 指定された機能番号は定義されている
	@retval false 指定された機能番号は未定義

	@date 2007.11.02 ryoji 処理を簡素化
*/
bool CFuncLookup::Pos2FuncName(
	int		category,	//!< [in]  分類番号 (0-)
	int		position,	//!< [in]  分類中のindex (0-)
	WCHAR*	ptr,		//!< [out] 文字列を格納するバッファの先頭
	size_t	size		//!< [in]  文字列を格納するバッファのサイズ
) const
{
	const auto bufsize = int(size);

	int funccode = Pos2FuncCode( category, position );
	return Funccode2Name( funccode, ptr, bufsize );
}

/*!	@brief 機能番号に対応する機能名称を返す．

	@param funccode [in] 機能番号
	@param ptr [out] 文字列を格納するバッファの先頭
	@param bufsize [in] 文字列を格納するバッファのサイズ

	@retval true 指定された機能番号は定義されている
	@retval false 指定された機能番号は未定義

	@date 2007.11.02 ryoji 未登録マクロも文字列を格納．戻り値の意味を変更（文字列は必ず格納）．
*/
bool CFuncLookup::Funccode2Name( int funccode, WCHAR* ptr, size_t size ) const
{
	const auto bufsize = int(size);

	LPCWSTR pszStr = nullptr;

	assert( ptr != nullptr );
	assert( bufsize >= 1 );

	if( F_USERMACRO_0 <= funccode && funccode < F_USERMACRO_0 + (int)MAX_CUSTMACRO ){
		int position = funccode - F_USERMACRO_0;
		if( m_settings && m_settings->get().m_sMacro.m_MacroTable[position].IsEnabled() ){
			const WCHAR *p = m_settings->get().m_sMacro.m_MacroTable[position].GetTitle();
			wcsncpy_s( ptr, bufsize, p, _TRUNCATE );
		}else{
			_snwprintf_s( ptr, bufsize, _TRUNCATE, LS(STR_ERR_DLGFUNCLKUP03), position );
		}
		return true;
	}
	else if( funccode == F_MENU_RBUTTON ){
		Custmenu2Name( 0, ptr, bufsize );
		ptr[bufsize-1] = L'\0';
		return true;
	}
	else if( F_CUSTMENU_1 <= funccode && funccode < F_CUSTMENU_BASE + MAX_CUSTOM_MENU ){	// MAX_CUSTMACRO->MAX_CUSTOM_MENU	2010/3/14 Uchi
		Custmenu2Name( funccode - F_CUSTMENU_BASE, ptr, bufsize );
		ptr[bufsize-1] = L'\0';
		return true;
	}
	else if( F_MENU_FIRST <= funccode && funccode < F_MENU_NOT_USED_FIRST ){
		if( ( pszStr = LS( funccode ) )[0] != L'\0' ){
			auto_strcpy_s(ptr, bufsize, pszStr);
			return true;	// 定義されたコマンド
		}
	}
	else if( F_PLUGCOMMAND_FIRST <= funccode && funccode < F_PLUGCOMMAND_LAST ){
		if( CJackManager::getInstance()->GetCommandName( funccode, ptr, bufsize ) > 0 ){
			return true;	// プラグインコマンド
		}
	}

	// 未定義コマンド(または現在のプロセスではロードされていないプラグインなど)
	if( ( pszStr = LS( funccode ) )[0] != L'\0' ){
		auto_strcpy_s(ptr, bufsize, pszStr);
		return false;
	}

	// なにかコピーしないとループ処理などで一つ前の名前になることがあるので(-- 不明 --)をコピーしておく
	if( ( pszStr = LS( F_DISABLE ) )[0] != L'\0' ){
		auto_strcpy_s(ptr, bufsize, pszStr);
		return false;
	}
	// リソース全死亡ガード
	auto_strcpy_s(ptr, bufsize, L"unknown");

	return false;
}

/*!	@brief 機能分類番号に対応する機能名称を返す．

	@param category [in] 機能分類番号
	
	@return NULL 分類名称．取得に失敗したらNULL．
*/
const WCHAR* CFuncLookup::Category2Name( int category )
{
	if( category < 0 )
		return nullptr;

	if( category < nsFuncCode::nFuncKindNum ){
		return LS( nsFuncCode::ppszFuncKind[category] );
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_MACRO ){
		return LS( STR_ERR_DLGFUNCLKUP01 );
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_CUSTMENU ){
		return LS( STR_ERR_DLGFUNCLKUP02 );
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_PLUGIN ){
		return LS( STR_ERR_DLGFUNCLKUP19 );
	}
	return nullptr;
}

void CFuncLookup::SetCategory2Combo(cxx::WindowMessage::Handle combo)
{
	if (!combo) return;
	ApiWrap::Combo_ResetContent(combo);
	for (int category = 0; category < GetCategoryCount(); ++category) {
		ApiWrap::Combo_AddString(combo, Category2Name(category));
	}
}

void CFuncLookup::SetListItem(cxx::WindowMessage::Handle list, int category) const
{
	if (!list) return;
	ApiWrap::List_ResetContent(list);
	const int count = GetItemCount(category);
	for (int position = 0; position < count; ++position) {
		const auto code = Pos2FuncCode(category, position);
		if (code == F_DISABLE) continue;
		WCHAR label[256]{};
		Funccode2Name(code, label, std::size(label));
		ApiWrap::List_AddString(list, label);
	}
}

/*!
	指定分類中の機能数を取得する．
	
	@param category [in] 機能分類番号
*/
int CFuncLookup::GetItemCount(int category)
{
	if( category < 0 )
		return 0;

	if( category < nsFuncCode::nFuncKindNum ){
		return nsFuncCode::pnFuncListNumArr[category];
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_MACRO ){
		//	マクロ
		return MAX_CUSTMACRO;
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_CUSTMENU ){
		//	カスタムメニュー
		return MAX_CUSTOM_MENU;
	}
	else if( category == nsFuncCode::nFuncKindNum + LUOFFSET_PLUGIN ){
		//	プラグインコマンド
		return CJackManager::getInstance()->GetCommandCount();
	}
	return 0;
}

/*!	@brief 番号に対応するカスタムメニュー名称を返す．

	@param index [in] カスタムメニュー番号
	
	@return NULL 分類名称．取得に失敗したらNULL．
*/
const WCHAR* CFuncLookup::Custmenu2Name( int index, LPWSTR buf, size_t size ) const
{

	if( index < 0 || CUSTMENU_INDEX_FOR_TABWND < index )
		return nullptr;

	// 共通設定で名称を設定していればそれを返す
	if (m_settings) {
		const auto& name = m_settings->get().m_sCustomMenu.m_szCustMenuNameArr[index];
		if (*name) {
			::wcsncpy_s(buf, size, name, _TRUNCATE);
			return name;
		}
	}

	// 共通設定で未設定の場合、リソースのデフォルト名を返す
	if( index == 0 ){
		::wcsncpy_s(buf, size, LS(STR_CUSTMENU_RIGHT_CLICK), _TRUNCATE);
		return buf;
	}
	else if( index == CUSTMENU_INDEX_FOR_TABWND ){
		::wcsncpy_s(buf, size, LS(STR_CUSTMENU_TAB), _TRUNCATE);
		return buf;
	}
	else {
		_swprintf( buf, LS( STR_CUSTMENU_CUSTOM ), index );
		return buf;
	}
}
