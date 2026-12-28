/*!	@file
	@brief プラグイン管理クラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CPLUGINMANAGER_CE705DAD_1876_4B21_9052_07A9BFD292DE_H_
#define SAKURA_CPLUGINMANAGER_CE705DAD_1876_4B21_9052_07A9BFD292DE_H_
#pragma once

#include <list>
#include <string>

#include "cxx/WindowMessage.hpp"
#include "env/CSakuraEnvironment.h"	//env::ShareDataClient
#include "plugin/CPlugin.h"
#include "util/design_template.h"

class CPluginManager final : public TSakuraSingleton<CPluginManager>, private env::ShareDataClient {
public:
	CPluginManager();

	// 操作
	bool LoadAllPlugin(CommonSetting* common = nullptr);				//全プラグインを読み込む
	void UnloadAllPlugin();				//全プラグインを解放する
	//! One invocation borrows the draft settings and its owner page. A false
	//! result for an archive also includes updating an already installed plugin.
	bool SearchNewPlugin(CommonSetting& common, cxx::WindowMessage::Handle owner);
	bool InstZipPlugin(CommonSetting& common, cxx::WindowMessage::Handle owner, const std::wstring& archive);
	CPlugin* GetPlugin( int id );		//プラグインを取得する
	static void UninstallPlugin( CommonSetting& common, int id );		//プラグインを削除する

private:
	std::unique_ptr<CPlugin> LoadPlugin( const WCHAR* pszPluginDir, const WCHAR* pszPluginName, const WCHAR* pszLangName );	//プラグインを読み込む
	static bool RegisterPlugin( const CPlugin* plugin );	//プラグインをCJackManagerに登録する
	static bool UnRegisterPlugin( const CPlugin* plugin );	//プラグインのCJackManagerの登録を解除する

	//属性
public:
	//pluginsフォルダーのパス
	// Roots are fixed at construction. Borrow only while the manager lives.
	[[nodiscard]] const std::wstring& GetBaseDir() const & noexcept { return m_sBaseDir; }
	[[nodiscard]] const std::wstring& GetExePluginDir() const & noexcept { return m_sExePluginDir; }
	const std::wstring& GetBaseDir() const && = delete;
	const std::wstring& GetExePluginDir() const && = delete;

	// メンバ変数
private:
	CPlugin::List m_plugins;
	std::wstring m_sBaseDir;			//pluginsフォルダーのパス
	std::wstring m_sExePluginDir;		//Exeフォルダー配下pluginsフォルダーのパス
};

#endif /* SAKURA_CPLUGINMANAGER_CE705DAD_1876_4B21_9052_07A9BFD292DE_H_ */
