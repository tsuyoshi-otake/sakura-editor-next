/*!	@file
	@brief Outlineオブジェクト

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_COUTLINEIFOBJ_F8D635A3_FB5F_4619_95B8_BE6A557A518C_H_
#define SAKURA_COUTLINEIFOBJ_F8D635A3_FB5F_4619_95B8_BE6A557A518C_H_
#pragma once

#include "macro/CWSHIfObj.h"
#include "outline/CFuncInfoArr.h"
#include "outline/CFuncInfo.h"	// FUNCINFO_INFOMASK

class COutlineIfObj : public CWSHIfObj {
	// 型定義
	enum FuncId {
		F_OL_COMMAND_FIRST = 0,					//↓コマンドは以下に追加する
		F_OL_ADDFUNCINFO,						//アウトライン解析に追加する
		F_OL_ADDFUNCINFO2,						//アウトライン解析に追加する（深さ指定）
		F_OL_SETTITLE,							//アウトラインダイアログタイトルを指定
		F_OL_SETLISTTYPE,						//アウトラインリスト種別を指定
		F_OL_SETLABEL,							//ラベル文字列を指定
		F_OL_ADDFUNCINFO3,						//アウトライン解析に追加する（ファイル名）
		F_OL_ADDFUNCINFO4,						//アウトライン解析に追加する（深さ指定、ファイル名）
		F_OL_FUNCTION_FIRST = F_FUNCTION_FIRST	//↓関数は以下に追加する
	};

	// コンストラクタ
public:
	explicit COutlineIfObj( CFuncInfoArr& cFuncInfoArr )
		: CWSHIfObj( L"Outline", false )
		, m_nListType( OUTLINE_PLUGIN )
		, m_cFuncInfoArr( cFuncInfoArr )
	{
	}

	// デストラクタ
public:
	~COutlineIfObj() override = default;

	// 解析結果と同じ呼出しで選択された表示方法を、ダイアログ側の値にコピーする。
	void ApplyPresentation(int& listType, std::wstring& title) const
	{
		title = m_sOutlineTitle;
		listType = m_nListType;
	}

	// 実装
public:
	//コマンド情報を取得する
	MacroFuncInfoArray GetMacroCommandInfo() const override { return m_MacroFuncInfoCommandArr; }
	//関数情報を取得する
	MacroFuncInfoArray GetMacroFuncInfo() const override { return m_MacroFuncInfoArr; }

	//コマンドを処理する
	bool HandleCommand(CEditView* View, EFunctionCode ID, LPCWSTR* Arguments, const int* ArgLengths, const int ArgSize) override
	{
		switch ( LOWORD(ID) ) 
		{
		case F_OL_ADDFUNCINFO:			//アウトライン解析に追加する
		case F_OL_ADDFUNCINFO2:			//アウトライン解析に追加する（深さ指定）
		case F_OL_ADDFUNCINFO3:			//アウトライン解析に追加する（ファイル名）
		case F_OL_ADDFUNCINFO4:			//アウトライン解析に追加する（ファイル名/深さ指定）
			{
				const auto command = LOWORD(ID);
				const bool withFile = command == F_OL_ADDFUNCINFO3 || command == F_OL_ADDFUNCINFO4;
				const bool withDepth = command == F_OL_ADDFUNCINFO2 || command == F_OL_ADDFUNCINFO4;
				const int required = withFile ? 5 : 4;
				if (!Arguments || ArgSize < required) return false;
				for (int i = 0; i < required; ++i) {
					if (!Arguments[i]) return false;
				}
				CLogicPoint ptLogic(_wtoi(Arguments[1]) - 1, _wtoi(Arguments[0]) - 1);
				CLayoutPoint ptLayout;
				if (ptLogic.x < 0 || ptLogic.y < 0) {
					ptLayout.x = (Int)ptLogic.x;
					ptLayout.y = (Int)ptLogic.y;
				} else {
					if (!View) return false;
					View->GetDocument()->m_cLayoutMgr.LogicToLayout(ptLogic, &ptLayout);
				}
				const int parameter = _wtoi(Arguments[3]);
				const int depth = withDepth ? (parameter & FUNCINFO_INFOMASK) : 0;
				m_cFuncInfoArr.AppendData(ptLogic.GetY() + 1, ptLogic.GetX() + 1,
					ptLayout.GetY() + 1, ptLayout.GetX() + 1, Arguments[2],
					withFile ? Arguments[4] : nullptr, parameter - depth, depth);
			}
			break;
		case F_OL_SETTITLE:				//アウトラインダイアログタイトルを指定
			if (!Arguments || ArgSize < 1 || !Arguments[0]) return false;
			m_sOutlineTitle = Arguments[0];
			break;
		case F_OL_SETLISTTYPE:			//アウトラインリスト種別を指定
			if (!Arguments || ArgSize < 1 || !Arguments[0]) return false;
			m_nListType = (EOutlineType)_wtol(Arguments[0]);
			break;
		case F_OL_SETLABEL:				//ラベル文字列を指定
			if (!Arguments || ArgSize < 2 || !Arguments[0] || !Arguments[1]) return false;
			{
				std::wstring sLabel = Arguments[1];
				m_cFuncInfoArr.SetAppendText( _wtol(Arguments[0]), sLabel, true );
			}
			break;

		default:
			return CWSHIfObj::HandleCommand(View, ID, Arguments, ArgLengths, ArgSize);
		}
		return true;
	}

private:
	std::wstring m_sOutlineTitle;
	EOutlineType m_nListType;
	CFuncInfoArr& m_cFuncInfoArr;
	static const MacroFuncInfo m_MacroFuncInfoCommandArr[];	// コマンド情報(戻り値なし)
	static const MacroFuncInfo m_MacroFuncInfoArr[];	// 関数情報(戻り値あり)
};

inline constexpr VARTYPE g_OutlineIfObj_MacroArgEx_s[] = {VT_BSTR};
inline constexpr MacroFuncInfoEx g_OutlineIfObj_FuncInfoEx_s = {5, 5, g_OutlineIfObj_MacroArgEx_s};

//コマンド情報
inline const MacroFuncInfo COutlineIfObj::m_MacroFuncInfoCommandArr[] =
{
	//ID									関数名							引数										戻り値の型	m_pszData
	{EFunctionCode(F_OL_ADDFUNCINFO),		L"AddFuncInfo",				{VT_I4, VT_I4, VT_BSTR, VT_I4},				VT_EMPTY,	nullptr }, //アウトライン解析に追加する
	{EFunctionCode(F_OL_ADDFUNCINFO2),		L"AddFuncInfo2",			{VT_I4, VT_I4, VT_BSTR, VT_I4},				VT_EMPTY,	nullptr }, //アウトライン解析に追加する（深さ指定）
	{EFunctionCode(F_OL_SETTITLE),			L"SetTitle",				{VT_BSTR, VT_EMPTY, VT_EMPTY, VT_EMPTY},	VT_EMPTY,	nullptr },	//アウトラインダイアログタイトルを指定
	{EFunctionCode(F_OL_SETLISTTYPE),		L"SetListType",				{VT_I4, VT_EMPTY, VT_EMPTY, VT_EMPTY},		VT_EMPTY,	nullptr }, //アウトラインリスト種別を指定
	{EFunctionCode(F_OL_SETLABEL),			L"SetLabel",				{VT_I4, VT_BSTR, VT_EMPTY, VT_EMPTY},		VT_EMPTY,	nullptr }, //ラベル文字列を指定
	{EFunctionCode(F_OL_ADDFUNCINFO3),		L"AddFuncInfo3",			{VT_I4, VT_I4, VT_BSTR, VT_I4},				VT_EMPTY,	&g_OutlineIfObj_FuncInfoEx_s }, //アウトライン解析に追加する（ファイル名）
	{EFunctionCode(F_OL_ADDFUNCINFO4),		L"AddFuncInfo4",			{VT_I4, VT_I4, VT_BSTR, VT_I4},				VT_EMPTY,	&g_OutlineIfObj_FuncInfoEx_s }, //アウトライン解析に追加する（ファイル名、深さ指定）

	//	終端
	{F_INVALID,	nullptr, {VT_EMPTY, VT_EMPTY, VT_EMPTY, VT_EMPTY},	VT_EMPTY,	nullptr}
};

//関数情報
inline const MacroFuncInfo COutlineIfObj::m_MacroFuncInfoArr[] =
{
	//ID									関数名							引数										戻り値の型	m_pszData
	//	終端
	{F_INVALID,	nullptr, {VT_EMPTY, VT_EMPTY, VT_EMPTY, VT_EMPTY},	VT_EMPTY,	nullptr}
};
#endif /* SAKURA_COUTLINEIFOBJ_F8D635A3_FB5F_4619_95B8_BE6A557A518C_H_ */
