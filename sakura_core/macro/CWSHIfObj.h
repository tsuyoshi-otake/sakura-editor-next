/*!	@file
	@brief WSHインターフェースオブジェクト基本クラス

	@date 2009.10.29 syat CWSH.hから切り出し

*/
/*
	Copyright (C) 2002, 鬼, genta
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CWSHIFOBJ_7C4DEA59_C6E2_4814_9209_8818D90096DE_H_
#define SAKURA_CWSHIFOBJ_7C4DEA59_C6E2_4814_9209_8818D90096DE_H_
#pragma once

#include "_os/OleTypes.h"
#include "macro/CIfObj.h"
#include "macro/CWSH.h" // CWSHClient::List, ListIter
#include "macro/CSMacroMgr.h" // MacroFuncInfo, MacroFuncInfoArray

#include <ActivScp.h>

class CEditView;

/* CWSHIfObj - プラグインやマクロに公開するオブジェクト
 * 使用上の注意:
 *   1. ヒープ所有のオブジェクトは to_com_pointer(std::make_unique<T>(...)) で作る。
 *      最後の Release で TComImpl が所有するインスタンスを破棄する。
 *   2. AddInterfaceObject は独自に参照を取得する。List に格納する間は呼び出し元で参照を維持する。
 *   3. 新しいIfObjを作る時はCWSHIfObjを継承し、以下の4つをオーバーライドすること。
 *      GetMacroCommandInfo, GetMacroFuncInfo, HandleCommand, HandleFunction
 */
class CWSHIfObj
: public CIfObj
{
public:
	// 型定義
	using List = std::list<CWSHIfObj*>;

	// コンストラクタは流用する
	using CIfObj::CIfObj;

	void ReadyMethods(int flags);

protected:
	// 操作
	//	2007.07.20 genta : flags追加
	//  2009.09.05 syat CWSHManagerから移動
	void ReadyCommands(MacroFuncInfoArray info, int flags);

	HRESULT MacroCommand(int ID, DISPPARAMS *Arguments, VARIANT* Result, CEditView& view);

	// 非実装提供
	virtual MacroFuncInfoArray GetMacroCommandInfo() const = 0;	//コマンド情報を取得する
	virtual MacroFuncInfoArray GetMacroFuncInfo() const = 0;	//関数情報を取得する

	//関数を処理する
	virtual bool HandleFunction([[maybe_unused]] CEditView* View, [[maybe_unused]] EFunctionCode ID, [[maybe_unused]] VARIANT *Arguments, [[maybe_unused]] const int ArgSize, [[maybe_unused]] VARIANT &Result)
	{
		return false;
	}

	//コマンドを処理する
	virtual bool HandleCommand([[maybe_unused]] CEditView* View, [[maybe_unused]] EFunctionCode ID, [[maybe_unused]] LPCWSTR* Arguments, [[maybe_unused]] const int* ArgLengths, [[maybe_unused]] const int ArgSize)
	{
		return false;
	}

};

#endif /* SAKURA_CWSHIFOBJ_7C4DEA59_C6E2_4814_9209_8818D90096DE_H_ */
