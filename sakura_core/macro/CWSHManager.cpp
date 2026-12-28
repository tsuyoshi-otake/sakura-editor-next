/*!	@file
	@brief WSH Manager

	@date 2009.10.29 syat CWSH.cppから切り出し
*/
/*
	Copyright (C) 2002, 鬼, genta
	Copyright (C) 2003, FILE
	Copyright (C) 2004, genta
	Copyright (C) 2005, FILE, zenryaku
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "macro/CWSHManager.h"
#include "macro/CWSH.h"
#include "macro/CEditorIfObj.h"
#include "view/CEditView.h"
#include "io/CTextStream.h"
#include "util/os.h"
#include "macro/CMacroFactory.h"

static void MacroError(BSTR Description, BSTR Source, const CEditView& view)
{
	MessageBox(view.GetHwnd(), Description, Source, MB_ICONERROR);
}

CWSHMacroManager::CWSHMacroManager(std::wstring_view engineName) : m_EngineName(engineName)
{
}

CWSHMacroManager::~CWSHMacroManager()
{
}

/** WSHマクロの実行

	@param EditView [in] 操作対象EditView
	
	@date 2007.07.20 genta : flags追加
*/
bool CWSHMacroManager::ExecKeyMacro(CEditView *EditView, int flags) const
{
	return EditView && Execute(*EditView, flags, nullptr, {});
}

bool CWSHMacroManager::ExecPlugin(
	CEditView& view, int flags, CWSHIfObj& plugin, const CWSHIfObj::List& params) const
{
	return InvokeInView(view, [&] { return Execute(view, flags, &plugin, params); });
}

bool CWSHMacroManager::Execute(
	CEditView& view, int flags, CWSHIfObj* plugin, const CWSHIfObj::List& params) const
{
	CWSHClient engine(m_EngineName.c_str(), MacroError, view);
	if (!engine.IsValid()) return false;

	// Connect before preparing methods so a reentrant call cannot mutate an
	// interface that still belongs to its caller. The engine unwinds partial
	// registration on failure, independent of whether this script is cached.
	const auto connect = [&](CWSHIfObj* object) {
		if (!engine.AddInterfaceObject(object)) return false;
		object->ReadyMethods(flags);
		return true;
	};
	auto editor = CWSHIfObj::to_com_pointer(std::make_unique<CEditorIfObj>());
	if (!connect(static_cast<CEditorIfObj*>(editor.GetInterfacePtr()))) return false;
	if (plugin && !connect(plugin)) return false;
	for (auto* parameter : params) {
		if (!connect(parameter)) return false;
	}
	return engine.Execute(m_Source);
}

/*!
	WSHマクロの読み込み（ファイルから）

	@param hInstance [in] インスタンスハンドル(未使用)
	@param pszPath   [in] ファイルのパス
*/
BOOL CWSHMacroManager::LoadKeyMacro([[maybe_unused]] HINSTANCE hInstance, const WCHAR* pszPath)
{
	//ソース読み込み -> m_Source
	m_Source.clear();
	
	CTextInputStream in(pszPath);
	if(!in)
		return FALSE;

	while(in){
		m_Source+=in.ReadLineW()+L"\r\n";
	}
	return TRUE;
}

/*!
	WSHマクロの読み込み（文字列から）

	@param hInstance [in] インスタンスハンドル(未使用)
	@param pszCode   [in] マクロコード
*/
BOOL CWSHMacroManager::LoadKeyMacroStr([[maybe_unused]] HINSTANCE hInstance, const WCHAR* pszCode)
{
	//ソース読み込み -> m_Source
	m_Source = pszCode;
	return TRUE;
}

std::unique_ptr<CMacroManagerBase> CWSHMacroManager::Creator(const WCHAR* FileExt)
{
	return CreateForExtension(FileExt);
}

std::unique_ptr<CWSHMacroManager> CWSHMacroManager::CreateForExtension(const WCHAR* extension)
{
	if (!extension || !*extension) return nullptr;
	const auto key = std::wstring(L".") + extension;
	WCHAR fileType[1024]{}, engineName[1024]{};
	if (!ReadRegistry(HKEY_CLASSES_ROOT, key.c_str(), nullptr, fileType, std::size(fileType))) return nullptr;
	const auto engineKey = std::wstring(fileType) + L"\\ScriptEngine";
	if (!ReadRegistry(HKEY_CLASSES_ROOT, engineKey.c_str(), nullptr, engineName, std::size(engineName))) return nullptr;
	return std::make_unique<CWSHMacroManager>(engineName);
}

void CWSHMacroManager::declare()
{
	//暫定
	CMacroFactory::getInstance()->RegisterCreator(Creator);
}
