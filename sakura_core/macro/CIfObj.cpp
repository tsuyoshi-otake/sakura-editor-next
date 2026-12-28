/*!	@file
	@brief WSHインターフェースオブジェクト基本クラス

	@date 2009.10.29 syat CWSH.cppから切り出し

	@par TODO
	@li GetIDsOfNamesの最適化 → std::mapを使えば楽そう…しかし私はSTLに疎いので(;_;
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
#include "macro/CIfObj.h"
#include <cwchar>
#include <stdexcept>

#include "debug/Debug1.h"
#include "debug/Debug2.h"

//トレースメッセージ有無
#if defined( _DEBUG )
#define TEST
#endif

/////////////////////////////////////////////
//スクリプトに渡されるオブジェクトの型情報
class CIfObjTypeInfo : public cxx::TComImpl<ITypeInfo>
{
private:
	using Base = cxx::TComImpl<ITypeInfo>;
	using Me = CIfObjTypeInfo;

	// ITypeInfo は IDispatch の解放後も参照される。構築後は配列を移動しない。
	CIfObj::CMethodInfoList m_Methods;
	std::wstring m_sName;
	TYPEATTR m_TypeAttr{};

public:
	// 生成関数
	template<typename... Args>
	static com_pointer_type make_instance(Args&&... args)
		requires std::constructible_from<CIfObjTypeInfo, Args...>
	{
		return Base::template make_instance<CIfObjTypeInfo>(std::forward<Args>(args)...);
	}

	CIfObjTypeInfo(const CIfObj::CMethodInfoList& methods, std::wstring_view sName);

	HRESULT STDMETHODCALLTYPE GetTypeAttr(
					/* [out] */ [[maybe_unused]] TYPEATTR __RPC_FAR *__RPC_FAR *ppTypeAttr) override
	{
#ifdef TEST
		DEBUG_TRACE( L"GetTypeAttr\n" );
#endif
		if (!ppTypeAttr) return E_POINTER;
		*ppTypeAttr = &m_TypeAttr;
		return S_OK;
	}
        
	HRESULT STDMETHODCALLTYPE GetTypeComp(
					/* [out] */ [[maybe_unused]] ITypeComp __RPC_FAR *__RPC_FAR *ppTComp) override
	{
#ifdef TEST
		DEBUG_TRACE( L"GetTypeComp\n" );
#endif
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetFuncDesc(
				/* [in] */ UINT index,
				/* [out] */ FUNCDESC __RPC_FAR *__RPC_FAR *ppFuncDesc) override;

	/* [local] */ HRESULT STDMETHODCALLTYPE GetVarDesc(
	    /* [in] */ [[maybe_unused]] UINT index,
	    /* [out] */ [[maybe_unused]] VARDESC __RPC_FAR *__RPC_FAR *ppVarDesc) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetNames(
	    /* [in] */ MEMBERID memid,
	    /* [length_is][size_is][out] */ BSTR __RPC_FAR *rgBstrNames,
	    /* [in] */ UINT cMaxNames,
	    /* [out] */ UINT __RPC_FAR *pcNames) override;

	HRESULT STDMETHODCALLTYPE GetRefTypeOfImplType(
	    /* [in] */ [[maybe_unused]] UINT index,
	    /* [out] */ [[maybe_unused]] HREFTYPE __RPC_FAR *pRefType) override
	{
		return E_NOTIMPL;
	}

	HRESULT STDMETHODCALLTYPE GetImplTypeFlags(
	    /* [in] */ [[maybe_unused]] UINT index,
	    /* [out] */ [[maybe_unused]] INT __RPC_FAR *pImplTypeFlags) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetIDsOfNames(
	    /* [size_is][in] */ [[maybe_unused]] LPOLESTR __RPC_FAR *rgszNames,
	    /* [in] */ [[maybe_unused]] UINT cNames,
	    /* [size_is][out] */ [[maybe_unused]] MEMBERID __RPC_FAR *pMemId) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE Invoke(
	    /* [in] */ [[maybe_unused]] PVOID pvInstance,
	    /* [in] */ [[maybe_unused]] MEMBERID memid,
	    /* [in] */ [[maybe_unused]] WORD wFlags,
	    /* [out][in] */ [[maybe_unused]] DISPPARAMS __RPC_FAR *pDispParams,
	    /* [out] */ [[maybe_unused]] VARIANT __RPC_FAR *pVarResult,
	    /* [out] */ [[maybe_unused]] EXCEPINFO __RPC_FAR *pExcepInfo,
	    /* [out] */ [[maybe_unused]] UINT __RPC_FAR *puArgErr) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetDocumentation(
	    /* [in] */ MEMBERID memid,
	    /* [out] */ BSTR __RPC_FAR *pBstrName,
	    /* [out] */ BSTR __RPC_FAR *pBstrDocString,
	    /* [out] */ DWORD __RPC_FAR *pdwHelpContext,
	    /* [out] */ BSTR __RPC_FAR *pBstrHelpFile) override
	{
		//	Feb. 08, 2004 genta
		//	とりあえず全部NULLを返す (情報無し)
		//	2014.02.12 各パラメータを設定するように
		if( memid == -1 ){
			if( pBstrName ){
				*pBstrName = SysAllocString( m_sName.c_str() );
			}
		}else if( 0 <= memid && memid < (int)m_Methods.size() ){
			if( pBstrName ){
				*pBstrName = SysAllocString( m_Methods[memid].Name );
			}
		}else{
			return TYPE_E_ELEMENTNOTFOUND;
		}
		if( pBstrDocString ){
			*pBstrDocString = SysAllocString(L"");
		}
		if( pdwHelpContext ){
			*pdwHelpContext = 0;
		}
		if( pBstrHelpFile ){
			*pBstrHelpFile = SysAllocString(L"");
		}
		return S_OK;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetDllEntry(
	    /* [in] */ [[maybe_unused]] MEMBERID memid,
	    /* [in] */ [[maybe_unused]] INVOKEKIND invKind,
	    /* [out] */ [[maybe_unused]] BSTR __RPC_FAR *pBstrDllName,
	    /* [out] */ [[maybe_unused]] BSTR __RPC_FAR *pBstrName,
	    /* [out] */ [[maybe_unused]] WORD __RPC_FAR *pwOrdinal) override
	{
		return E_NOTIMPL;
	}

	HRESULT STDMETHODCALLTYPE GetRefTypeInfo(
	    /* [in] */ [[maybe_unused]] HREFTYPE hRefType,
	    /* [out] */ [[maybe_unused]] ITypeInfo __RPC_FAR *__RPC_FAR *ppTInfo) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE AddressOfMember(
	    /* [in] */ [[maybe_unused]] MEMBERID memid,
	    /* [in] */ [[maybe_unused]] INVOKEKIND invKind,
	    /* [out] */ [[maybe_unused]] PVOID __RPC_FAR *ppv) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE CreateInstance(
	    /* [in] */ [[maybe_unused]] IUnknown __RPC_FAR *pUnkOuter,
	    /* [in] */ [[maybe_unused]] REFIID riid,
	    /* [iid_is][out] */ [[maybe_unused]] PVOID __RPC_FAR *ppvObj) override
	{
		return E_NOTIMPL;
	}

	HRESULT STDMETHODCALLTYPE GetMops(
	    /* [in] */ [[maybe_unused]] MEMBERID memid,
	    /* [out] */ [[maybe_unused]] BSTR __RPC_FAR *pBstrMops) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ HRESULT STDMETHODCALLTYPE GetContainingTypeLib(
	    /* [out] */ [[maybe_unused]] ITypeLib __RPC_FAR *__RPC_FAR *ppTLib,
	    /* [out] */ [[maybe_unused]] UINT __RPC_FAR *pIndex) override
	{
		return E_NOTIMPL;
	}

	/* [local] */ void STDMETHODCALLTYPE ReleaseTypeAttr(
					/* [in] */ [[maybe_unused]] TYPEATTR __RPC_FAR *pTypeAttr) override
	{
	}

	/* [local] */ void STDMETHODCALLTYPE ReleaseFuncDesc(
					/* [in] */ [[maybe_unused]] FUNCDESC __RPC_FAR *pFuncDesc) override
	{
	}

	/* [local] */ void STDMETHODCALLTYPE ReleaseVarDesc(
				/* [in] */ [[maybe_unused]] VARDESC __RPC_FAR *pVarDesc) override
	{
	}
};

CIfObjTypeInfo::CIfObjTypeInfo(const CIfObj::CMethodInfoList& methods, std::wstring_view sName)
	: m_Methods(methods)
	, m_sName(sName)
{
	for (auto& entry : m_Methods) {
		entry.Desc.lprgelemdescParam = entry.Arguments;
	}
	m_TypeAttr.cImplTypes = 0; //親クラスのITypeInfoの数
	m_TypeAttr.cFuncs = (WORD)m_Methods.size();
}

HRESULT STDMETHODCALLTYPE CIfObjTypeInfo::GetFuncDesc( 
			/* [in] */ UINT index,
			/* [out] */ FUNCDESC __RPC_FAR *__RPC_FAR *ppFuncDesc)
{
#ifdef TEST
	DEBUG_TRACE( L"GetFuncDesc\n" );
#endif
	if (!ppFuncDesc) return E_POINTER;
	*ppFuncDesc = nullptr;
	if (index >= m_Methods.size()) return TYPE_E_ELEMENTNOTFOUND;
	*ppFuncDesc = &m_Methods[index].Desc;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE CIfObjTypeInfo::GetNames( 
    /* [in] */ MEMBERID memid,
    /* [length_is][size_is][out] */ BSTR __RPC_FAR *rgBstrNames,
    /* [in] */ UINT cMaxNames,
    /* [out] */ UINT __RPC_FAR *pcNames)
{
#ifdef TEST
		DEBUG_TRACE( L"GetNames\n" );
#endif
	if (!pcNames) return E_POINTER;
	*pcNames = 0;
	if (memid < 0 || static_cast<size_t>(memid) >= m_Methods.size()) return TYPE_E_ELEMENTNOTFOUND;
	if (!cMaxNames) return S_OK;
	if (!rgBstrNames) return E_POINTER;
	*rgBstrNames = SysAllocString(m_Methods[memid].Name);
	if (!*rgBstrNames) return E_OUTOFMEMORY;
	*pcNames = 1;
	return S_OK;
}

/////////////////////////////////////////////
//インターフェースオブジェクト

//コンストラクタ
CIfObj::CIfObj(std::wstring_view name, bool isGlobal)
	: m_sName(name)
	, m_isGlobal(isGlobal)
{
}

//デストラクタ
CIfObj::~CIfObj() = default;
	
//IDispatch実装
HRESULT STDMETHODCALLTYPE CIfObj::Invoke(
				DISPID dispidMember,
				[[maybe_unused]] REFIID riid,
				[[maybe_unused]] LCID lcid,
				[[maybe_unused]] WORD wFlags,
				DISPPARAMS FAR* pdispparams,
				VARIANT FAR* pvarResult,
				[[maybe_unused]] EXCEPINFO FAR* pexcepinfo,
				[[maybe_unused]] UINT FAR* puArgErr)
{
	if (static_cast<unsigned>(dispidMember) >= m_Methods.size()) return E_UNEXPECTED;
	if (!m_Owner) return CO_E_OBJNOTCONNECTED;
	const auto& method = m_Methods[dispidMember];
	return (this->*method.Method)(method.ID, pdispparams, pvarResult, m_Owner->View());
}

HRESULT STDMETHODCALLTYPE CIfObj::GetTypeInfo( 
				/* [in] */ UINT iTInfo,
				/* [in] */ [[maybe_unused]] LCID lcid,
				/* [out] */ ITypeInfo __RPC_FAR *__RPC_FAR *ppTInfo)
{
	if (!ppTInfo) return E_POINTER;
	*ppTInfo = nullptr;
	if (iTInfo != 0) return DISP_E_BADINDEX;
	if (!m_TypeInfo) {
		try {
			m_TypeInfo = CIfObjTypeInfo::make_instance(m_Methods, m_sName);
		} catch (const std::bad_alloc&) {
			return E_OUTOFMEMORY;
		}
	}
		
	(*ppTInfo) = m_TypeInfo;
	(*ppTInfo)->AddRef();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE CIfObj::GetTypeInfoCount( 
				/* [out] */ UINT __RPC_FAR *pctinfo)
{
	if (!pctinfo) return E_POINTER;
	*pctinfo = 1;
	return S_OK;
}

#ifdef __BORLANDC__
#pragma argsused
#endif
HRESULT STDMETHODCALLTYPE CIfObj::GetIDsOfNames(
  [[maybe_unused]] REFIID riid,
  OLECHAR FAR* FAR* rgszNames,
  UINT cNames,
  [[maybe_unused]] LCID lcid,
  DISPID FAR* rgdispid)
{
	for(unsigned i = 0; i < cNames; ++i)
	{
#ifdef TEST
		//大量にメッセージが出るので注意。
		//DEBUG_TRACE( L"GetIDsOfNames: %ls\n", rgszNames[i] );
#endif
		size_t nSize = m_Methods.size();
		for(size_t j = 0; j < nSize; ++j)
		{
			//	Nov. 10, 2003 FILE Win9Xでは、[lstrcmpiW]が無効のため、[_wcsicmp]に修正
			if(_wcsicmp(rgszNames[i], m_Methods[j].Name) == 0)
			{
				rgdispid[i] = (int)j;
				goto Found;
			}
		}
		return DISP_E_UNKNOWNNAME;
		Found:
		;
	}
	return S_OK;
}

//型情報にメソッドを追加する
void CIfObj::AddMethod(const wchar_t* name, int id, std::span<const VARTYPE> argumentTypes,
	VARTYPE resultType, CIfObjMethod method)
{
	CMethodInfo entry{ method, id };
	if (argumentTypes.size() >= std::size(entry.Arguments) || std::wcslen(name) >= std::size(entry.Name)) {
		throw std::invalid_argument("invalid macro method signature");
	}
	entry.Desc.invkind = INVOKE_FUNC;
	entry.Desc.cParams = static_cast<SHORT>(argumentTypes.size() + 1); // 戻り値を含む
	wcscpy_s(entry.Name, std::size(entry.Name), name);
	for (size_t i = 0; i < argumentTypes.size(); ++i) {
		entry.Arguments[i].tdesc.vt = argumentTypes[argumentTypes.size() - i - 1];
		entry.Arguments[i].paramdesc.wParamFlags = PARAMFLAG_FIN;
	}
	entry.Arguments[argumentTypes.size()].tdesc.vt = resultType;
	entry.Arguments[argumentTypes.size()].paramdesc.wParamFlags = PARAMFLAG_FRETVAL;
	// 公開済みの型情報は保持者に残し、次回要求時に新しい一覧を作る。
	m_Methods.push_back(entry);
	m_TypeInfo = nullptr;
}
