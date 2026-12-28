/*!	@file
	@brief キーボードマクロ

	CMacroのインスタンスひとつが、1コマンドになる。

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, 鬼
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CMACRO_E1ABA5D8_7ACF_417B_A668_A7AD9714118A_H_
#define SAKURA_CMACRO_E1ABA5D8_7ACF_417B_A668_A7AD9714118A_H_
#pragma once

#include <span>
#include <string>
#include <utility>
#include <vector>
#include "cxx/WindowMessage.hpp"
#include <ObjIdl.h>  // VARIANT等
#include <oleauto.h>
#include "func/Funccode.h"

class CTextOutputStream;
class CEditView;

//! キーボードマクロの1コマンド。引数は記録時にコピーし、保存時に文字列だけを引用する。
class CMacro
{
	using Me = CMacro;

public:
	/*
	||  Constructors
	*/
	explicit CMacro( EFunctionCode nFuncID );	//	機能IDを指定して初期化
	CMacro(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CMacro(Me&&) noexcept = default;
	Me& operator = (Me&&) noexcept = default;
	// 2007.07.20 genta : flags追加
	bool Exec( CEditView* pcEditView, int flags ) const; //2007.09.30 kobake const追加
	void Save( HINSTANCE hInstance, CTextOutputStream& out ) const; //2007.09.30 kobake const追加
	
	void AddLParam( const cxx::WindowMessage::Long* lParam, const CEditView* pcEditView  );	//@@@ 2002.2.2 YAZAKI pcEditViewも渡す
	void AddStringParam( const WCHAR* szParam, int nLength = -1 );
	void AddIntParam( const cxx::WindowMessage::Long nParam );

	// 省略可能な引数にも固定の参照位置がある。未指定の位置は nullptr と長さ 0。
	static constexpr int MaxArguments = 8;
	static bool HandleCommand( CEditView *View, EFunctionCode ID, const WCHAR* Argument[], const int ArgLengths[], const int ArgSize );
	// PPA と Python からの変換結果。COM が要求する連続配置を保ち、
	// 引数の変換途中に失敗したときも BSTR を含む全要素を解放する。
	class FunctionArguments final {
	public:
		FunctionArguments() noexcept
		{
			for (auto& value : m_values) ::VariantInit(&value);
		}
		~FunctionArguments()
		{
			for (auto& value : m_values) ::VariantClear(&value);
		}
		FunctionArguments(const FunctionArguments&) = delete;
		FunctionArguments& operator=(const FunctionArguments&) = delete;
		[[nodiscard]] std::span<VARIANT> Values() noexcept { return m_values; }
	private:
		VARIANT m_values[MaxArguments];
	};

	static bool HandleFunction( CEditView *View, EFunctionCode ID, VARIANT *Arguments, const int ArgSize, VARIANT &Result);
	//2009.10.29 syat HandleCommandとHandleFunctionの引数を少しそろえた

private:
	class Parameter {
	public:
		explicit Parameter(std::wstring value) : m_text(std::move(value)), m_quoted(true) {}
		explicit Parameter(int value) : m_text(std::to_wstring(value)), m_quoted(false) {}

		const std::wstring& Text() const noexcept { return m_text; }
		bool Quoted() const noexcept { return m_quoted; }

	private:
		std::wstring m_text;
		bool m_quoted;
	};

	EFunctionCode m_nFuncID;
	std::vector<Parameter> m_params;
};
#endif /* SAKURA_CMACRO_E1ABA5D8_7ACF_417B_A668_A7AD9714118A_H_ */
