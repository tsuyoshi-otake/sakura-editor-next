/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CAppMode.h"
#include "window/CEditWnd.h"
#include "env/CSakuraEnvironment.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/shareddata/SharedDataCapabilities.h>

void CAppMode::OnAfterSave([[maybe_unused]] const SSaveInfo& sSaveInfo)
{
	m_bViewMode = false;	/* ビューモード */

	// 名前を付けて保存から再ロードが除去された分の不足処理を追加（ANSI版との差異）	// 2009.08.12 ryoji
	if( IsDebugMode() ){
		SetDebugModeOFF();	// アウトプットウィンドウは通常ウィンドウ化
	}
}

//! デバッグモニタモードに設定
void CAppMode::SetDebugModeON()
{
	const auto shared = legacy::shareddata::RequireSharedDataCapabilities();
	const auto previous = shared.WindowEndpoints().Snapshot().DebugWindow();
	if (IsSakuraMainWindow(cxx::WindowMessage::Sender(previous))) return;

	auto& editor = *CEditWnd::getInstance();
	shared.WindowEndpointWriter().SetDebugWindow(cxx::WindowMessage::ToWord(editor.GetHwnd()));
	m_bDebugMode = true;
	this->SetViewMode(false);	// ビューモード	// 2001/06/23 N.Nakatani アウトプット窓への出力テキストの追加F_ADDTAIL_Wが抑止されるのでとりあえずビューモードは辞めました
	editor.UpdateCaption();
}

// 2005.06.24 Moca
//! デバックモニタモードの解除
void CAppMode::SetDebugModeOFF()
{
	const auto shared = legacy::shareddata::RequireSharedDataCapabilities();
	auto& editor = *CEditWnd::getInstance();
	const auto owner = cxx::WindowMessage::ToWord(editor.GetHwnd());
	if (!shared.WindowEndpointWriter().ReleaseDebugWindow(owner)) return;
	m_bDebugMode = false;
	editor.UpdateCaption();
}
