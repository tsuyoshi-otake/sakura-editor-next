/*!	@file
	@brief MessageBox用関数

	@author Norio Nakatani

	@date 2002/01/17 aroka 型の修正
	@date 2013/03/03 Uchi Debug1.cppから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, aroka
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "MessageBoxF.h"

#include <iostream>

#include "_main/CProcess.h"
#include "util/string_ex.h"
#include "CSelectLang.h"
#include "config/app_constants.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                 メッセージボックス：実装                    //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
namespace {

// Keep both strings stable throughout MessageBoxEx's nested message loop.
// Formatted messages already own their text and need no second copy.
int ShowMessage(cxx::WindowMessage::Handle owner, UINT style, LPCWSTR title, const std::wstring* text)
{
	if (::GetStdHandle(STD_ERROR_HANDLE)) {
		std::clog << (text ? wcstou8s(text->c_str()) : "") << std::endl;
		return 0;
	}
	const std::wstring caption = title ? title : L"";
	return ::MessageBoxExW(owner, text ? text->c_str() : nullptr, title ? caption.c_str() : nullptr,
		style, CSelectLang::getDefaultLangId());
}

} // namespace

int Wrap_MessageBox(cxx::WindowMessage::Handle owner, LPCWSTR text, LPCWSTR caption, UINT style)
{
	if (!text) return ShowMessage(owner, style, caption, nullptr);
	const std::wstring snapshot(text);
	return ShowMessage(owner, style, caption, &snapshot);
}

/*!
	書式付きメッセージボックス

	引数で与えられた情報をダイアログボックスで表示する．
	デバッグ目的以外でも使用できる．
*/
int VMessageBoxF(
	cxx::WindowMessage::Handle hwndOwner,	//!< [in] オーナーウィンドウのハンドル
	UINT		uType,		//!< [in] メッセージボックスのスタイル (MessageBoxと同じ形式)
	LPCWSTR		lpCaption,	//!< [in] メッセージボックスのタイトル
	LPCWSTR		lpText,		//!< [in] 表示するテキスト。printf仕様の書式指定が可能。
	va_list&	v			//!< [in,out] 引数リスト
)
{
	const auto text = vstrprintf(lpText, v);
	if (!hwndOwner) {
		if (const auto* process = CProcess::getInstance()) hwndOwner = process->GetMainWindow();
	}
	return ShowMessage(hwndOwner, uType, lpCaption, &text);
}

int MessageBoxF(cxx::WindowMessage::Handle hwndOwner, UINT uType, LPCWSTR lpCaption, LPCWSTR lpText, ...)
{
	va_list v;
	va_start(v,lpText);
	int nRet = VMessageBoxF(hwndOwner, uType, lpCaption, lpText, v);
	va_end(v);
	return nRet;
}

//エラー：赤丸に「×」[OK]
int ErrorMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONSTOP, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopErrorMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONSTOP | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//警告：三角に「i」
int WarningMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONEXCLAMATION, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopWarningMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONEXCLAMATION | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//情報：青丸に「i」
int InfoMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONINFORMATION, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopInfoMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONINFORMATION | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//確認：吹き出しの「？」 戻り値:ID_YES,ID_NO
int ConfirmMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_YESNO | MB_ICONQUESTION, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopConfirmMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_YESNO | MB_ICONQUESTION | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//三択：吹き出しの「？」 戻り値:ID_YES,ID_NO,ID_CANCEL
int Select3Message(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_YESNOCANCEL | MB_ICONQUESTION, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopSelect3Message(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_YESNOCANCEL | MB_ICONQUESTION | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//その他メッセージ表示用ボックス
int OkMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopOkMessage(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//タイプ指定メッセージ表示用ボックス
int CustomMessage(cxx::WindowMessage::Handle owner, UINT uType, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, uType, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}

int TopCustomMessage(cxx::WindowMessage::Handle owner, UINT uType, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, uType | MB_TOPMOST, GSTR_APPNAME, format, arguments);
	va_end(arguments);
	return result;
}


//作者に教えて欲しいエラー
int PleaseReportToAuthor(cxx::WindowMessage::Handle owner, LPCWSTR format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	const int result = VMessageBoxF(owner, MB_OK | MB_ICONSTOP | MB_TOPMOST, LS(STR_ERR_DLGDOCLMN1), format, arguments);
	va_end(arguments);
	return result;
}
