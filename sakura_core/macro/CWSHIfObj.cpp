/*!	@file
	@brief WSHインターフェースオブジェクト基本クラス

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
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>
#include <memory>
#include "macro/CWSHIfObj.h"
#include "macro/CSMacroMgr.h" // MacroFuncInfo
#include "Funccode_enum.h" // EFunctionCode::FA_FROMMACRO

//コマンド・関数を準備する
void CWSHIfObj::ReadyMethods(int flags)
{
	//	 2007.07.20 genta : コマンドに混ぜ込むフラグを渡す
	ReadyCommands(GetMacroCommandInfo(), flags | FA_FROMMACRO );
	ReadyCommands(GetMacroFuncInfo(), 0);
	/* CWSHIfObjを継承したサブクラスからReadyMethodsを呼び出した場合、
	 * サブクラスのGetMacroCommandInfo,GetMacroFuncInfoが呼び出される。 */
}

/** WSHマクロエンジンへコマンド登録を行う

	@date 2007.07.20 genta flags追加．flagはコマンド登録段階で混ぜておく．
*/
void CWSHIfObj::ReadyCommands(MacroFuncInfoArray Info, int flags)
{
	while(Info->m_nFuncID != -1)	// Aug. 29, 2002 genta 番人の値が変更されたのでここも変更
	{
		const int ArgCount = Info->m_pData ? Info->m_pData->m_nArgMinSize
			: static_cast<int>(std::ranges::count_if(Info->m_varArguments, [](VARTYPE type) {
				return type != VT_EMPTY;
			}));
		if (ArgCount < 0 || static_cast<size_t>(ArgCount) > MaxArguments) {
			throw std::invalid_argument("invalid macro method argument count");
		}
		std::array<VARTYPE, MaxArguments> arguments{};
		for (int i = 0; i < ArgCount; ++i) {
			arguments[i] = Info->DeclaredArgumentType(i);
		}
		//	2007.07.21 genta : flagを加えた値を登録する
		this->AddMethod(
			Info->m_pszFuncName,
			(Info->m_nFuncID | flags),
			std::span{arguments}.first(static_cast<size_t>(ArgCount)),
			Info->m_varResult,
			reinterpret_cast<CIfObjMethod>(&CWSHIfObj::MacroCommand)
			/* CWSHIfObjを継承したサブクラスからReadyCommandsを呼び出した場合、
			 * サブクラスのMacroCommandが呼び出される。 */
		);
		++Info;
	}
}

/*!
	マクロコマンドの実行

	@date 2005.06.27 zenryaku 戻り値の受け取りが無くてもエラーにせずに関数を実行する
	@date 2013.06.07 Moca 5つ以上の引数の時ずれるのを修正。NULを含む文字列対応
*/
HRESULT CWSHIfObj::MacroCommand(int IntID, DISPPARAMS *Arguments, VARIANT* Result, CEditView& view)
{
	const int ArgCount = static_cast<int>(Arguments->cArgs);

	const EFunctionCode ID = static_cast<EFunctionCode>(IntID);
	//	2007.07.22 genta : コマンドは下位16ビットのみ
	if(LOWORD(ID) >= F_FUNCTION_FIRST)
	{
		VARIANT ret; // 2005.06.27 zenryaku 戻り値の受け取りが無くても関数を実行する
		VariantInit(&ret);

		// 2011.3.18 syat 引数の順序を正しい順にする
		auto rgvargParam = std::make_unique<VARIANTARG[]>(ArgCount);
		for(int I = 0; I < ArgCount; I++){
			::VariantInit(&rgvargParam[ArgCount - I - 1]);
			::VariantCopy(&rgvargParam[ArgCount - I - 1], &Arguments->rgvarg[I]);
		}

		// 2009.9.5 syat HandleFunctionはサブクラスでオーバーライドする
		bool r = HandleFunction(&view, ID, rgvargParam.get(), ArgCount, ret);
		if(Result) {::VariantCopyInd(Result, &ret);}
		VariantClear(&ret);
		for(int I = 0; I < ArgCount; I++){
			::VariantClear(&rgvargParam[I]);
		}
		return r ? S_OK : E_FAIL;
	}
	else
	{
		// DISPPARAMS の引数順を戻す。未指定と変換失敗は nullptr と空文字で区別する。
		const int slots = t_max(static_cast<int>(MaxArguments), ArgCount);
		std::vector<std::wstring> values(ArgCount);
		std::vector<const WCHAR*> args(slots);
		std::vector<int> lengths(slots);
		for (int i = 0; i < ArgCount; ++i) {
			const int index = ArgCount - i - 1;
			Variant converted;
			if (VariantChangeType(&converted.Data, &Arguments->rgvarg[i], 0, VT_BSTR) == S_OK) {
				values[index].assign(converted.StringValue(), ::SysStringLen(converted.Data.bstrVal));
			}
			args[index] = values[index].c_str();
			lengths[index] = static_cast<int>(values[index].size());
		}
		HandleCommand(&view, ID, args.data(), lengths.data(), ArgCount);
		return S_OK;
	}
}
