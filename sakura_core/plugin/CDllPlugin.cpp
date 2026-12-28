/*!	@file
	@brief DLLプラグインクラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "plugin/CDllPlugin.h"
#include "macro/CMacroManagerBase.h"
#include "view/CEditView.h"
#include "util/tchar_convert.h"
#include "CSelectLang.h"

namespace {

constexpr wchar_t kX86ModuleUnsupportedMessage[] =
	L"32-bit modules cannot be used with the x64 version of Sakura Editor NEXT.\n"
	L"Install and select the x64 version of the module.";

} // namespace

CDllPlugin::~CDllPlugin() = default;

// プラグの生成
// CPlugの代わりにCDllPlugを作成する
std::unique_ptr<CPlug> CDllPlugin::CreatePlug( CPlugin& plugin, PlugId id, std::wstring sJack, std::wstring sHandler, std::wstring sLabel )
{
	return std::make_unique<CDllPlug>(plugin, id, std::move(sJack), std::move(sHandler), std::move(sLabel));
}

// プラグイン定義ファイルの読み込み
bool CDllPlugin::ReadPluginDef( CDataProfile *cProfile, CDataProfile *cProfileMlang )
{
	ReadPluginDefCommon( cProfile, cProfileMlang );

	//DLL名の読み込み
	cProfile->IOProfileData( PII_DLL, PII_DLL_NAME, m_sDllName );

	//プラグの読み込み
	ReadPluginDefPlug( cProfile, cProfileMlang );

	//コマンドの読み込み
	ReadPluginDefCommand( cProfile, cProfileMlang );

	//オプション定義の読み込み	// 2010/3/24 Uchi
	ReadPluginDefOption( cProfile, cProfileMlang );

	//文字列定義の読み込み
	ReadPluginDefString( cProfile, cProfileMlang );

	return true;
}

// プラグ実行
bool CDllPlugin::InvokePlug( CEditView* view, CPlug& plug_raw, [[maybe_unused]] CWSHIfObj::List& params )
{
	if (!view) return false;
	std::wstring dllPath = GetFilePath( m_sDllName );
	EDllResult resInit = InitDll( dllPath.c_str() );
	if( resInit != DLL_SUCCESS ){
		if (resInit == DLL_MACHINE_MISMATCH) {
			::MYMESSAGEBOX( view->GetPaneWindow(), MB_OK | MB_ICONEXCLAMATION,
				LS(STR_DLLPLG_TITLE), L"%s", kX86ModuleUnsupportedMessage );
			return false;
		}
		::MYMESSAGEBOX( view->GetPaneWindow(), MB_OK, LS(STR_DLLPLG_TITLE), LS(STR_DLLPLG_INIT_ERR1), dllPath.c_str(), m_sName.c_str() );
		return false;
	}

	CDllPlug& plug = *(static_cast<CDllPlug*>(&plug_raw));
	if( ! plug.m_handler ){
		//DLL関数の取得
		ImportTable imp[2] = {
			{ &plug.m_handler, to_achar( plug.m_sHandler.c_str() ) },
			{ nullptr, nullptr }
		};
		if( ! RegisterEntries( imp ) ){
//			DWORD err = GetLastError();
			::MYMESSAGEBOX( nullptr, MB_OK, LS(STR_DLLPLG_TITLE), LS(STR_DLLPLG_INIT_ERR2) );
			return false;
		}
	}
	return CMacroManagerBase::InvokeInView(*view, [&] {
		plug.m_handler();
		return true;
	});
}
