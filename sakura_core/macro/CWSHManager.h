/*!	@file
	@brief WSH Manager

	@author 鬼, genta
	@date 2002年4月28日,5月3日,5月5日,5月6日,5月13日,5月16日
	@date 2002.08.25 genta CWSH.hより分離

	@par TODO
	@li 未知のエンジンに対応できるようCMacroFactoryを変更 → 要議論
	@li CEditView::HandleCommandを使う → CMacro::HandleCommandでもなにかやってるようなのでいじらない方が？
	@li vector::reserveを使う → CSMacroMgrで個数が宣言されて無いので見送り
	@li 再描画の代わりにShowEditCaret → protectedですよー
*/
/*
	Copyright (C) 2002, 鬼, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.

*/

#ifndef SAKURA_CWSHMANAGER_35D4F066_36AC_4CE5_910E_D705F0D814E2_H_
#define SAKURA_CWSHMANAGER_35D4F066_36AC_4CE5_910E_D705F0D814E2_H_
#pragma once

#include <memory>

#include <Windows.h>
#include <string>
#include <string_view>
#include "macro/CSMacroMgr.h"
#include "macro/CMacroManagerBase.h"
#include "macro/CWSHIfObj.h"
class CEditView;

typedef void (*EngineCallback)(wchar_t *Ext, char *EngineName);

class CWSHMacroManager final : public CMacroManagerBase
{
public:
	explicit CWSHMacroManager(std::wstring_view engineName);
	~CWSHMacroManager() override;

	//	2007.07.20 genta : flags追加
	bool ExecKeyMacro(CEditView *EditView, int flags) const override;
	BOOL LoadKeyMacro(HINSTANCE hInstance, const WCHAR* pszPath) override;
	BOOL LoadKeyMacroStr(HINSTANCE hInstance, const WCHAR* pszCode) override;

	static std::unique_ptr<CMacroManagerBase> Creator(const WCHAR* FileExt);
	static std::unique_ptr<CWSHMacroManager> CreateForExtension(const WCHAR* extension);
	static void declare();

	//! Borrow plugin interfaces only while this call is executing. A cached
	//! manager retains the script, never a caller's interface or view.
	bool ExecPlugin(CEditView& view, int flags, CWSHIfObj& plugin, const CWSHIfObj::List& params) const;

private:
	bool Execute(CEditView& view, int flags, CWSHIfObj* plugin, const CWSHIfObj::List& params) const;
	std::wstring m_Source;
	std::wstring m_EngineName;
};
#endif /* SAKURA_CWSHMANAGER_35D4F066_36AC_4CE5_910E_D705F0D814E2_H_ */
