/*!	@file
	@brief Drag & Drop

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani, Yebisuya Sugoroku
	Copyright (C) 2002, aroka
	Copyright (C) 2008, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDROPTARGET_365C215D_E844_49BD_8E96_549970AE0A50_H_
#define SAKURA_CDROPTARGET_365C215D_E844_49BD_8E96_549970AE0A50_H_
#pragma once

#include <Unknwn.h>
#include <vector>
#include "cxx/TComImpl.hpp"
#include "cxx/WindowMessage.hpp"
#include "util/os.h"

class CDropTarget;
class CEditWnd;	// 2008.06.20 ryoji
class CEditView;// 2002/2/3 aroka ヘッダー軽量化

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
class CYbInterfaceBase
{
	using Me = CYbInterfaceBase;

protected:
	CYbInterfaceBase();
	CYbInterfaceBase(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CYbInterfaceBase(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CYbInterfaceBase();
	static HRESULT QueryInterfaceImpl( IUnknown*, REFIID, REFIID, void** );
};

template<class BASEINTERFACE>
class CYbInterfaceImpl : public BASEINTERFACE, public CYbInterfaceBase
{
private:
	static REFIID m_owniid;
public:
	// The view or synchronous drag operation owns this object. COM calls
	// borrow it; only the separately returned enumerator owns its references.
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override
	{
		return QueryInterfaceImpl(this, m_owniid, riid, ppvObj);
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
	ULONG STDMETHODCALLTYPE Release() override { return 0; }
};

class CDropTarget : public CYbInterfaceImpl<IDropTarget>
{
	using Me = CDropTarget;

public:
	/*
	||  Constructors
	*/
	explicit CDropTarget( CEditWnd* );	// 2008.06.20 ryoji
	explicit CDropTarget( CEditView* );
	CDropTarget(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CDropTarget(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CDropTarget();
	/*
	||  Attributes & Operations
	*/
private: // 2002/2/10 aroka アクセス権変更
	CEditWnd*		m_pcEditWnd = nullptr;	// 2008.06.20 ryoji
	cxx::WindowMessage::Handle m_hWnd_DropTarget = nullptr;
	CEditView*		m_pcEditView = nullptr;
public:
	BOOL			Register_DropTarget(cxx::WindowMessage::Handle hWnd);
	BOOL			Revoke_DropTarget( void );
	HRESULT STDMETHODCALLTYPE DragEnter(LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect) override;
	HRESULT STDMETHODCALLTYPE DragOver(DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect) override;
	HRESULT STDMETHODCALLTYPE DragLeave() override;
	HRESULT STDMETHODCALLTYPE Drop(LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect) override;
protected:
	/*
	||  実装ヘルパ関数
	*/
};

class CDropSource : public CYbInterfaceImpl<IDropSource> {
private:
	BOOL m_bLeft;
public:
	explicit CDropSource( BOOL bLeft ):m_bLeft( bLeft ){}

	HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL bEscapePressed, DWORD dwKeyState) override;
	HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD dropEffect) override;

	DWORD	DoDragDrop(LPDATAOBJECT pDataObject, DWORD dwDesiredEffects);
};

class CDataObject : public CYbInterfaceImpl<IDataObject> {
private:
	friend class CEnumFORMATETC;	// 2008.03.26 ryoji

	struct Format {
		const CLIPFORMAT id;
		const std::vector<BYTE> bytes;
	};
	const Format* FindFormat(CLIPFORMAT id) const noexcept;
	std::vector<Format> m_formats;

public:
	CDataObject (LPCWSTR lpszText, size_t nTextLen, BOOL bColumnSelect )
	{
		SetText( lpszText, nTextLen, bColumnSelect );
	}
	void	SetText( LPCWSTR lpszText, size_t nTextLen, BOOL bColumnSelect );

	HRESULT STDMETHODCALLTYPE GetData(LPFORMATETC, LPSTGMEDIUM) override;
	HRESULT STDMETHODCALLTYPE GetDataHere(LPFORMATETC, LPSTGMEDIUM) override;
	HRESULT STDMETHODCALLTYPE QueryGetData(LPFORMATETC) override;
	HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(LPFORMATETC, LPFORMATETC) override;
	HRESULT STDMETHODCALLTYPE SetData(LPFORMATETC, LPSTGMEDIUM, BOOL) override;
	HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override;
	HRESULT STDMETHODCALLTYPE DAdvise(LPFORMATETC, DWORD, LPADVISESINK, LPDWORD) override;
	HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override;
	HRESULT STDMETHODCALLTYPE EnumDAdvise(LPENUMSTATDATA*) override;

	CDataObject(const CDataObject&) = delete;
	CDataObject& operator=(const CDataObject&) = delete;
	CDataObject(CDataObject&&) = delete;
	CDataObject& operator=(CDataObject&&) = delete;
};

//! CEnumFORMATETC クラス
//	2008.03.26 ryoji 新規作成
class CEnumFORMATETC final : public cxx::TComImpl<IEnumFORMATETC> {
private:
	size_t m_nIndex = 0;
	std::vector<CLIPFORMAT> m_formats;
public:
	explicit CEnumFORMATETC(const CDataObject* source);
	HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) override;
	HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override;
	HRESULT STDMETHODCALLTYPE Reset() override;
	HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppenum) override;
};
#endif /* SAKURA_CDROPTARGET_365C215D_E844_49BD_8E96_549970AE0A50_H_ */
