/*!	@file
	@brief CEditViewクラスのgrep関連コマンド処理系関数群

	@author genta
	@date	2005/01/10 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, Moca
	Copyright (C) 2003, MIK
	Copyright (C) 2005, genta
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/
#include "StdAfx.h"
#include "view/CEditView.h"
#include "doc/CEditDoc.h"
#include "_main/CControlTray.h"
#include "charset/charcode.h"
#include "window/CEditWnd.h"
#include "cxx/WindowMessage.hpp"
#include "apiwrap/StdApi.h"
#include "sakura_rc.h"
#include <sakura/shareddata/SharedDataCapabilities.h>

/*!
	コマンドコードの変換(grep mode時)
*/
void CEditView::TranslateCommand_grep(
	EFunctionCode&	nCommand,
	[[maybe_unused]] bool&			bRedraw,
	cxx::WindowMessage::Long&			lparam1,
	[[maybe_unused]] cxx::WindowMessage::Long&			lparam2,
	[[maybe_unused]] cxx::WindowMessage::Long&			lparam3,
	[[maybe_unused]] cxx::WindowMessage::Long&			lparam4
)
{
	if (!GetDocument()->IsGrepMode())
		return;

	if( nCommand == F_WCHAR ){
		const auto searchSettings = legacy::shareddata::OpenSharedDataCapabilities(*Frame().GetShareData()).SearchSettings().Snapshot();
		//	Jan. 23, 2005 genta 文字判定忘れ
		if( WCODE::IsLineDelimiter((wchar_t)lparam1, searchSettings.EnablesExtendedEol())
				&& searchSettings.TagJumpOnReturn() ){
			nCommand = F_TAGJUMP;
			lparam1 = ApiWrap::GetKeyState_Control()?1:0;
		}
	}
}
