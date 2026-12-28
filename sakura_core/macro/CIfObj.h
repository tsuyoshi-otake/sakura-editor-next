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
#ifndef SAKURA_CIFOBJ_12FF5D67_757D_47E3_A7B3_E9896AAA6BB4_H_
#define SAKURA_CIFOBJ_12FF5D67_757D_47E3_A7B3_E9896AAA6BB4_H_
#pragma once

#include <span>
#include "_os/OleTypes.h"
#include "cxx/TComImpl.hpp"

class CEditView;

//WSH一般

class CIfObj;
typedef HRESULT (CIfObj::*CIfObjMethod)(int ID, DISPPARAMS *Arguments, VARIANT* Result, CEditView& view);

//CIfObjが必要とするWSHClientのインターフェース
class IWSHClient
{
public:
	virtual CEditView& View() const noexcept = 0;
};

//スクリプトに渡されるオブジェクト

class CIfObj : public cxx::TComImpl<IDispatch>
{
public:
	// 型定義
	static constexpr size_t MaxArguments = 8;
	struct CMethodInfo
	{
		CMethodInfo(CIfObjMethod method, int id) noexcept
			: Desc{}, Name{}, Method(method), Arguments{}, ID(id) {}

		FUNCDESC Desc;
		wchar_t Name[64];
		const CIfObjMethod Method;
		ELEMDESC Arguments[MaxArguments + 1];
		const int ID;
	};
	using CMethodInfoList = std::vector<CMethodInfo>;

	// コンストラクタ・デストラクタ
protected:
	CIfObj(std::wstring_view name, bool isGlobal);

public:
	~CIfObj() override;

	// フィールド・アクセサ
	const std::wstring::value_type* Name() const { return this->m_sName.c_str(); } // インターフェースオブジェクト名
	bool IsGlobal() const { return this->m_isGlobal; } //オブジェクト名の省略可否
	IWSHClient* Owner() const { return this->m_Owner; } // オーナーIWSHClient
	std::wstring m_sName;
	bool m_isGlobal;

protected:
	void AddMethod(const wchar_t* name, int id, std::span<const VARTYPE> argumentTypes,
		VARTYPE resultType, CIfObjMethod method);

public:
	// 実装
	IFACEMETHODIMP GetIDsOfNames(
		REFIID riid,
		OLECHAR FAR* FAR* rgszNames,
		UINT cNames,
		LCID lcid,
		DISPID FAR* rgdispid
	) override;
	IFACEMETHODIMP Invoke(
		DISPID dispidMember,
		REFIID riid,
		LCID lcid,
		WORD wFlags,
		DISPPARAMS FAR* pdispparams,
		VARIANT FAR* pvarResult,
		EXCEPINFO FAR* pexcepinfo,
		UINT FAR* puArgErr
	) override;
	IFACEMETHODIMP GetTypeInfo(
		/* [in] */ UINT iTInfo,
		/* [in] */ LCID lcid,
		/* [out] */ ITypeInfo __RPC_FAR *__RPC_FAR *ppTInfo
	) override;
	IFACEMETHODIMP GetTypeInfoCount(
		/* [out] */ UINT __RPC_FAR *pctinfo
	) override;

private:
	friend class CWSHClient;
	// The client owns one COM reference while connected. A retained external
	// reference must not carry the previous invocation's view beyond teardown.
	IWSHClient *m_Owner = nullptr;
	bool m_wasConnected = false; // Never bind retained COM references to a later invocation.

	// メンバ変数
	CMethodInfoList m_Methods{};			//メソッド情報リスト
	cxx::com_pointer<ITypeInfo> m_TypeInfo = nullptr;
};

#endif /* SAKURA_CIFOBJ_12FF5D67_757D_47E3_A7B3_E9896AAA6BB4_H_ */
