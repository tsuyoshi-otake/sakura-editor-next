/*!	@file
	@brief MessageBox用関数

	@author Norio Nakatani

	@date 2013/03/03 Uchi Debug1.hから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_MESSAGEBOXF_542C25FF_34EB_4920_AC1A_DA32919E101B_H_
#define SAKURA_MESSAGEBOXF_542C25FF_34EB_4920_AC1A_DA32919E101B_H_
#pragma once

#include <tchar.h>
#include "cxx/WindowMessage.hpp"

#include <cstdarg>

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                 メッセージボックス：実装                    //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//2007.10.02 kobake メッセージボックスの使用はデバッグ時に限らないので、「Debug～」という名前を廃止
#undef MessageBox
#define MessageBox Wrap_MessageBox
int Wrap_MessageBox(cxx::WindowMessage::Handle hWnd, LPCWSTR lpText, LPCWSTR lpCaption, UINT uType);

// Formatted messages borrow a supplied owner. Only a missing owner falls
// back to the process window. Standard-error output returns 0 without a dialog.
int VMessageBoxF( cxx::WindowMessage::Handle hwndOwner, UINT uType, LPCWSTR lpCaption, LPCWSTR lpText, va_list& v );
int MessageBoxF ( cxx::WindowMessage::Handle hwndOwner, UINT uType, LPCWSTR lpCaption, LPCWSTR lpText, ... );

//                ユーザー用メッセージボックス                   //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//デバッグ用メッセージボックス
#define MYMESSAGEBOX MessageBoxF

//一般の警告音
#define DefaultBeep()   ::MessageBeep(MB_OK)

//エラー：赤丸に「×」[OK]
int ErrorMessage   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopErrorMessage(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);	//(TOPMOST)
#define ErrorBeep()     ::MessageBeep(MB_ICONSTOP)

//警告：三角に「！」[OK]
int WarningMessage   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopWarningMessage(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
#define WarningBeep()   ::MessageBeep(MB_ICONEXCLAMATION)

//情報：青丸に「i」[OK]
int InfoMessage   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopInfoMessage(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
#define InfoBeep()      ::MessageBeep(MB_ICONINFORMATION)

//確認：吹き出しの「？」 [はい][いいえ] 戻り値:IDYES,IDNO
int ConfirmMessage   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopConfirmMessage(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
#define ConfirmBeep()   ::MessageBeep(MB_ICONQUESTION)

//三択：吹き出しの「？」 [はい][いいえ][キャンセル]  戻り値:ID_YES,ID_NO,ID_CANCEL
int Select3Message   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopSelect3Message(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);

//その他メッセージ表示用ボックス[OK]
int OkMessage   (cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
int TopOkMessage(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);

//タイプ指定メッセージ表示用ボックス
int CustomMessage   (cxx::WindowMessage::Handle hwnd, UINT uType, LPCWSTR format, ...);
int TopCustomMessage(cxx::WindowMessage::Handle hwnd, UINT uType, LPCWSTR format, ...);	//(TOPMOST)

//作者に教えて欲しいエラー
int PleaseReportToAuthor(cxx::WindowMessage::Handle hwnd, LPCWSTR format, ...);
#endif /* SAKURA_MESSAGEBOXF_542C25FF_34EB_4920_AC1A_DA32919E101B_H_ */
