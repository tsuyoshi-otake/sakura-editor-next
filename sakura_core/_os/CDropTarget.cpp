/*!	@file
	@brief Drag & Drop

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani, Yebisuya Sugoroku
	Copyright (C) 2002, aroka
	Copyright (C) 2008, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CDropTarget.h"
#include <algorithm>
#include <iterator>
#include <stdexcept>
#include "window/CEditWnd.h"	// 2008.06.20 ryoji
#include "view/CEditView.h"// 2002/2/3 aroka
#include "_main/global.h"
#include "CClipboard.h"
#include "CSelectLang.h"

// 2009.01.08 ryoji OLE の初期化と終了は WinMain の OleSession が所有する。
CYbInterfaceBase::CYbInterfaceBase() = default;
CYbInterfaceBase::~CYbInterfaceBase() = default;

HRESULT CYbInterfaceBase::QueryInterfaceImpl(
	IUnknown*	pThis,
	REFIID		owniid,
	REFIID		riid,
	void**		ppvObj
)
{
	if (!ppvObj) return E_POINTER;
	if( riid == IID_IUnknown || riid == owniid ){
		pThis->AddRef();
		*ppvObj = pThis;
		return S_OK;
	}
	*ppvObj = nullptr;
	return E_NOINTERFACE;
}

/////////////////////////////////////////

#define DECLARE_YB_INTERFACEIMPL( BASEINTERFACE ) \
template<> REFIID CYbInterfaceImpl<BASEINTERFACE>::m_owniid = IID_##BASEINTERFACE;

DECLARE_YB_INTERFACEIMPL( IDataObject )
DECLARE_YB_INTERFACEIMPL( IDropSource )
DECLARE_YB_INTERFACEIMPL( IDropTarget )

CDropTarget::CDropTarget( CEditWnd* pCEditWnd )
	: m_pcEditWnd(pCEditWnd)	// 2008.06.20 ryoji
{
}

CDropTarget::CDropTarget( CEditView* pCEditView )
	: m_pcEditView(pCEditView)
{
}

CDropTarget::~CDropTarget()
{
	Revoke_DropTarget();
	return;
}

BOOL CDropTarget::Register_DropTarget(cxx::WindowMessage::Handle hWnd)
{
	if( FAILED( ::RegisterDragDrop( hWnd, this ) ) ){
		TopWarningMessage( hWnd, LS(STR_ERR_DLGDRPTGT1) );
		return FALSE;
	}
	m_hWnd_DropTarget = hWnd;
	return TRUE;
}

BOOL CDropTarget::Revoke_DropTarget( void )
{
	BOOL bResult = TRUE;
	if( m_hWnd_DropTarget != nullptr ){
		bResult = SUCCEEDED( ::RevokeDragDrop( m_hWnd_DropTarget ) );
		m_hWnd_DropTarget = nullptr;
	}
	return bResult;
}
HRESULT STDMETHODCALLTYPE CDropTarget::DragEnter( LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect )
{
	DEBUG_TRACE( L"CDropTarget::DragEnter()\n" );
	if( m_pcEditWnd ){	// 2008.06.20 ryoji
		return m_pcEditWnd->DragEnter( pDataObject, dwKeyState, pt, pdwEffect );
	}
	return m_pcEditView->DragEnter( pDataObject, dwKeyState, pt, pdwEffect );
}
HRESULT STDMETHODCALLTYPE CDropTarget::DragOver( DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect )
{
	if( m_pcEditWnd ){	// 2008.06.20 ryoji
		return m_pcEditWnd->DragOver( dwKeyState, pt, pdwEffect );
	}
	return m_pcEditView->DragOver( dwKeyState, pt, pdwEffect );
}
HRESULT STDMETHODCALLTYPE CDropTarget::DragLeave()
{
	if( m_pcEditWnd ){	// 2008.06.20 ryoji
		return m_pcEditWnd->DragLeave();
	}
	return m_pcEditView->DragLeave();
}

HRESULT STDMETHODCALLTYPE CDropTarget::Drop( LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect )
{
	if( m_pcEditWnd ){	// 2008.06.20 ryoji
		return m_pcEditWnd->Drop( pDataObject, dwKeyState, pt, pdwEffect );
	}
	return m_pcEditView->Drop( pDataObject, dwKeyState, pt, pdwEffect );
}

HRESULT STDMETHODCALLTYPE CDropSource::QueryContinueDrag( BOOL bEscapePressed, DWORD dwKeyState )
{
	if( bEscapePressed || (dwKeyState & (m_bLeft ? MK_RBUTTON : MK_LBUTTON)) )
		return DRAGDROP_S_CANCEL;
	if( !(dwKeyState & (m_bLeft ? MK_LBUTTON : MK_RBUTTON)) )
		return DRAGDROP_S_DROP;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE CDropSource::GiveFeedback( [[maybe_unused]] DWORD dropEffect )
{
	return DRAGDROP_S_USEDEFAULTCURSORS;
}

DWORD CDropSource::DoDragDrop(LPDATAOBJECT pDataObject, DWORD dwDesiredEffects)
{
	if (DWORD dwEffects; SUCCEEDED(::DoDragDrop(pDataObject, this, dwDesiredEffects, &dwEffects))) {
		return dwEffects;
	}

	return DROPEFFECT_NONE;
}

/** 転送対象の文字列を設定する
	@param lpszText [in] 文字列
	@param nTextLen [in] pszTextの長さ
	@param bColumnSelect [in] 矩形選択か

	@date 2008.03.26 ryoji 複数フォーマット対応
*/
void CDataObject::SetText( LPCWSTR lpszText, size_t nTextLen, BOOL bColumnSelect )
{
	if (!lpszText) {
		m_formats.clear();
		return;
	}

	// 公開前に全形式を構築する。変換・確保に失敗しても途中の形式を残さない。
	if (nTextLen >= INT_MAX || nTextLen > (SIZE_MAX - sizeof(size_t)) / sizeof(wchar_t)) {
		throw std::length_error("drag text exceeds the clipboard format limit");
	}
	std::vector<Format> formats;
	formats.reserve(bColumnSelect ? 4 : 3);
	const size_t textBytes = nTextLen * sizeof(wchar_t);
	std::vector<BYTE> unicode(textBytes + sizeof(wchar_t));
	memcpy_raw(unicode.data(), lpszText, textBytes);
	formats.push_back({ CF_UNICODETEXT, std::move(unicode) });

	const auto* text = reinterpret_cast<LPCWSTR>(formats.front().bytes.data());
	const auto length = static_cast<int>(nTextLen + 1);
	const auto size = ::WideCharToMultiByte(CP_ACP, 0, text, length, nullptr, 0, nullptr, nullptr);
	std::vector<BYTE> ansi(size);
	if (size == 0 || ::WideCharToMultiByte(CP_ACP, 0, text, length,
		reinterpret_cast<LPSTR>(ansi.data()), size, nullptr, nullptr) != size) {
		throw std::runtime_error("cannot convert drag text");
	}
	formats.push_back({ CF_TEXT, std::move(ansi) });

	std::vector<BYTE> sakura(sizeof(nTextLen) + textBytes);
	memcpy_raw(sakura.data(), &nTextLen, sizeof(nTextLen));
	memcpy_raw(sakura.data() + sizeof(nTextLen), lpszText, textBytes);
	formats.push_back({ static_cast<CLIPFORMAT>(CClipboard::GetSakuraFormat()), std::move(sakura) });
	if (bColumnSelect) {
		formats.push_back({ static_cast<CLIPFORMAT>(::RegisterClipboardFormat(L"MSDEVColumnSelect")), { 0 } });
	}
	m_formats.swap(formats);
}

const CDataObject::Format* CDataObject::FindFormat(CLIPFORMAT id) const noexcept
{
	const auto it = std::ranges::find(m_formats, id, &Format::id);
	return it == m_formats.end() ? nullptr : &*it;
}

/** IDataObject::GetData
	@date 2008.03.26 ryoji 複数フォーマット対応
*/
HRESULT STDMETHODCALLTYPE CDataObject::GetData( LPFORMATETC lpfe, LPSTGMEDIUM lpsm )
{
	//Feb. 26, 2001, fixed by yebisuya sugoroku
	if( lpfe == nullptr || lpsm == nullptr )
		return E_INVALIDARG;
	if( m_formats.empty() )
		return OLE_E_NOTRUNNING;
	if( lpfe->lindex != -1 )
		return DV_E_LINDEX;
	if( (lpfe->tymed & TYMED_HGLOBAL) == 0 )
		return DV_E_TYMED;
	if( lpfe->dwAspect != DVASPECT_CONTENT )
		return DV_E_DVASPECT;

	const auto* format = FindFormat(lpfe->cfFormat);
	if (!format)
		return DV_E_FORMATETC;

	const auto storage = ::GlobalAlloc(GHND | GMEM_DDESHARE, format->bytes.size());
	if (!storage) return STG_E_MEDIUMFULL;
	auto* destination = ::GlobalLock(storage);
	if (!destination) {
		::GlobalFree(storage);
		return STG_E_MEDIUMFULL;
	}
	memcpy_raw(destination, format->bytes.data(), format->bytes.size());
	::GlobalUnlock(storage);
	lpsm->tymed = TYMED_HGLOBAL;
	lpsm->hGlobal = storage;
	lpsm->pUnkForRelease = nullptr;

	return S_OK;
}

/** IDataObject::GetDataHere
	@date 2008.03.26 ryoji 複数フォーマット対応
*/
HRESULT STDMETHODCALLTYPE CDataObject::GetDataHere( LPFORMATETC lpfe, LPSTGMEDIUM lpsm )
{
	//Feb. 26, 2001, fixed by yebisuya sugoroku
	if( lpfe == nullptr || lpsm == nullptr || lpsm->hGlobal == nullptr )
		return E_INVALIDARG;
	if( m_formats.empty() )
		return OLE_E_NOTRUNNING;

	if( lpfe->lindex != -1 )
		return DV_E_LINDEX;
	if( lpfe->tymed != TYMED_HGLOBAL
		|| lpsm->tymed != TYMED_HGLOBAL )
		return DV_E_TYMED;
	if( lpfe->dwAspect != DVASPECT_CONTENT )
		return DV_E_DVASPECT;

	const auto* format = FindFormat(lpfe->cfFormat);
	if (!format)
		return DV_E_FORMATETC;
	if( format->bytes.size() > ::GlobalSize( lpsm->hGlobal ) )
		return STG_E_MEDIUMFULL;

	auto* destination = ::GlobalLock(lpsm->hGlobal);
	if (!destination) return STG_E_MEDIUMFULL;
	memcpy_raw(destination, format->bytes.data(), format->bytes.size());
	::GlobalUnlock( lpsm->hGlobal );

	return S_OK;
}

/** IDataObject::QueryGetData
	@date 2008.03.26 ryoji 複数フォーマット対応
*/
HRESULT STDMETHODCALLTYPE CDataObject::QueryGetData( LPFORMATETC lpfe )
{
	if( lpfe == nullptr )
		return E_INVALIDARG;
	//Feb. 26, 2001, fixed by yebisuya sugoroku
	if( m_formats.empty() )
		return OLE_E_NOTRUNNING;

	if( lpfe->ptd != nullptr
		|| lpfe->dwAspect != DVASPECT_CONTENT
		|| lpfe->lindex != -1
		|| !(lpfe->tymed & TYMED_HGLOBAL) )
		return DATA_E_FORMATETC;

	const auto* format = FindFormat(lpfe->cfFormat);
	if (!format)
		return DATA_E_FORMATETC;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE CDataObject::GetCanonicalFormatEtc( LPFORMATETC, LPFORMATETC )
{
	return DATA_S_SAMEFORMATETC;
}

HRESULT STDMETHODCALLTYPE CDataObject::SetData( LPFORMATETC, LPSTGMEDIUM, BOOL )
{
	return E_NOTIMPL;
}

/** IDataObject::EnumFormatEtc
	@date 2008.03.26 ryoji IEnumFORMATETCをサポート
*/
HRESULT STDMETHODCALLTYPE CDataObject::EnumFormatEtc( DWORD dwDirection, IEnumFORMATETC** ppenumFormatetc )
{
	if (!ppenumFormatetc) return E_POINTER;
	*ppenumFormatetc = nullptr;
	if (dwDirection != DATADIR_GET) return S_FALSE;
	try {
		auto enumerator = CEnumFORMATETC::to_com_pointer(std::make_unique<CEnumFORMATETC>(this));
		*ppenumFormatetc = enumerator.Detach();
		return S_OK;
	} catch (const std::bad_alloc&) {
		return E_OUTOFMEMORY;
	}
}

HRESULT STDMETHODCALLTYPE CDataObject::DAdvise( LPFORMATETC, DWORD, LPADVISESINK, LPDWORD )
{
	return OLE_E_ADVISENOTSUPPORTED;
}

HRESULT STDMETHODCALLTYPE CDataObject::DUnadvise( DWORD )
{
	return OLE_E_ADVISENOTSUPPORTED;
}

HRESULT STDMETHODCALLTYPE CDataObject::EnumDAdvise( LPENUMSTATDATA* )
{
	return OLE_E_ADVISENOTSUPPORTED;
}

// 列挙子は元のデータオブジェクトより長く生存できる。形式 ID だけを保持する。
CEnumFORMATETC::CEnumFORMATETC(const CDataObject* source)
{
	if (!source) return;
	m_formats.reserve(source->m_formats.size());
	std::ranges::transform(source->m_formats, std::back_inserter(m_formats), &CDataObject::Format::id);
}

/** IEnumFORMATETC::Next
	@date 2008.03.26 ryoji 新規作成
*/
HRESULT STDMETHODCALLTYPE CEnumFORMATETC::Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched)
{
	if (pceltFetched) *pceltFetched = 0;
	if( celt == 0 || rgelt == nullptr || m_nIndex >= m_formats.size() )
		return S_FALSE;
	if( celt != 1 && pceltFetched == nullptr )
		return S_FALSE;

	ULONG i = celt;
	while( m_nIndex < m_formats.size() && i > 0 ){
		(*rgelt).cfFormat = m_formats[m_nIndex];
		(*rgelt).ptd = nullptr;
		(*rgelt).dwAspect = DVASPECT_CONTENT;
		(*rgelt).lindex = -1;
		(*rgelt).tymed = TYMED_HGLOBAL;
		rgelt++;
		m_nIndex++;
		i--;
	}
	if( pceltFetched != nullptr )
		*pceltFetched = celt - i;

	return (i == 0)? S_OK : S_FALSE;
}

/** IEnumFORMATETC::Skip
	@date 2008.03.26 ryoji 新規作成
*/
HRESULT STDMETHODCALLTYPE CEnumFORMATETC::Skip(ULONG celt)
{
	while( m_nIndex < m_formats.size() && celt > 0 ){
		++m_nIndex;
		--celt;
	}

	return (celt == 0)? S_OK : S_FALSE;
}

/** IEnumFORMATETC::Reset
	@date 2008.03.26 ryoji 新規作成
*/
HRESULT STDMETHODCALLTYPE CEnumFORMATETC::Reset()
{
	m_nIndex = 0;
	return S_OK;
}

/** IEnumFORMATETC::Clone
	@date 2008.03.26 ryoji 新規作成
*/
HRESULT STDMETHODCALLTYPE CEnumFORMATETC::Clone([[maybe_unused]] IEnumFORMATETC** ppenum)
{
	return E_NOTIMPL;
}
