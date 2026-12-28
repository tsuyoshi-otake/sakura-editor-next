/*!	@file
	@brief WSHプラグインクラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CWSHPLUGIN_C424AA2D_B0A3_4170_9566_7F316368EDAF_H_
#define SAKURA_CWSHPLUGIN_C424AA2D_B0A3_4170_9566_7F316368EDAF_H_
#pragma once

#include "plugin/CPlugin.h"
#include "macro/CWSHManager.h"

#define PII_WSH						L"Wsh"			//WSHセクション
#define PII_WSH_USECACHE			L"UseCache"		//読み込んだスクリプトを再利用する

class CWSHPlug final :
	public CPlug
{
	using Me = CWSHPlug;

public:
	CWSHPlug( CPlugin& plugin, PlugId id, std::wstring sJack, std::wstring sHandler, std::wstring sLabel ) :
		CPlug( plugin, id, std::move(sJack), std::move(sHandler), std::move(sLabel) )
	{
	}
	CWSHPlug(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CWSHPlug(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CWSHPlug() override = default;
	std::unique_ptr<CWSHMacroManager> m_Wsh;
};

class CWSHPlugin final :
	public CPlugin
{
	using Me = CWSHPlugin;

	//コンストラクタ
public:
	explicit CWSHPlugin( const std::wstring& sBaseDir ) : CPlugin( sBaseDir ) {
		m_bUseCache = false;
	}
	CWSHPlugin(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CWSHPlugin(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;

	//デストラクタ
public:
	~CWSHPlugin(void) override;

	//操作
	//CPlugインスタンスの作成。ReadPluginDefPlug/Command から呼ばれる。
	std::unique_ptr<CPlug> CreatePlug( CPlugin& plugin, PlugId id, std::wstring sJack, std::wstring sHandler, std::wstring sLabel ) override
	{
		return std::make_unique<CWSHPlug>(plugin, id, std::move(sJack), std::move(sHandler), std::move(sLabel));
	}

	//実装
public:
	bool ReadPluginDef( CDataProfile *cProfile, CDataProfile *cProfileMlang ) override;
	bool ReadPluginOption( CDataProfile *cProfile ) override;
	bool InvokePlug( CEditView* view, CPlug& plug, CWSHIfObj::List& params ) override;

	//メンバ変数
private:
	bool m_bUseCache;
};
#endif /* SAKURA_CWSHPLUGIN_C424AA2D_B0A3_4170_9566_7F316368EDAF_H_ */
