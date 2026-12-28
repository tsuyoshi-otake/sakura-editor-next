/*!	@file
	@brief WSHプラグインクラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "plugin/CWSHPlugin.h"
#include "plugin/CPluginIfObj.h"
#include "macro/CWSHManager.h"
#include "CSelectLang.h"

CWSHPlugin::~CWSHPlugin() = default;

//プラグイン定義ファイルを読み込む
bool CWSHPlugin::ReadPluginDef( CDataProfile *cProfile, CDataProfile *cProfileMlang )
{
	ReadPluginDefCommon( cProfile, cProfileMlang );

	//WSHセクションの読み込み
	cProfile->IOProfileData<bool>( PII_WSH, PII_WSH_USECACHE, m_bUseCache );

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

//オプションファイルを読み込む
bool CWSHPlugin::ReadPluginOption( [[maybe_unused]] CDataProfile *cProfile )
{
	return true;
}

//プラグを実行する
bool CWSHPlugin::InvokePlug( CEditView* view, CPlug& plug, CWSHIfObj::List& params )
{
	if (!view) return false;
	CWSHPlug& wshPlug = static_cast<CWSHPlug&>( plug );
	std::unique_ptr<CWSHMacroManager> loaded;
	auto* pWsh = wshPlug.m_Wsh.get();

	if( !m_bUseCache || wshPlug.m_Wsh == nullptr ){
		CFilePath path( plug.m_cPlugin.GetFilePath( plug.m_sHandler ).c_str() );

		loaded = CWSHMacroManager::CreateForExtension(path.GetExt(true));
		pWsh = loaded.get();
		if( pWsh == nullptr ){ return false; }

		BOOL bLoadResult = pWsh->LoadKeyMacro( G_AppInstance(), path );
		if ( !bLoadResult ){
			ErrorMessage( nullptr, LS(STR_WSHPLUG_LOADMACRO), static_cast<const WCHAR*>(path) );
			return false;
		}

	}

	auto owner = CWSHIfObj::to_com_pointer(std::make_unique<CPluginIfObj>(*this, plug.m_id));
	auto& plugin = *static_cast<CPluginIfObj*>(owner.GetInterfacePtr());
	const bool result = pWsh->ExecPlugin(*view, FA_NONRECORD | FA_FROMMACRO, plugin, params);

	if (m_bUseCache && loaded) wshPlug.m_Wsh = std::move(loaded);
	return result;
}
