/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <shellapi.h>// HDROP
#include "CClipboard.h"
#include "doc/CEditDoc.h"
#include "charset/CCodeMediator.h"
#include "charset/CCodeFactory.h"
#include "charset/CShiftJis.h"
#include "charset/CUtf8.h"
#include "basis/CEol.h"
#include "mem/CNativeA.h"
#include "cxx/ResourceHolder.hpp"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//               コンストラクタ・デストラクタ                  //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

namespace {
template<class TryOpen>
bool AcquireClipboard(TryOpen tryOpen)
{
	for (int attempt = 0; attempt < CClipboard::CLIPBOARD_RETRY_COUNT; ++attempt) {
		if (tryOpen()) return true;
		if (attempt + 1 < CClipboard::CLIPBOARD_RETRY_COUNT) ::Sleep(CClipboard::CLIPBOARD_RETRY_DELAY_MS);
	}
	return false;
}
}

// Construction owns a native acquisition. A derived opener is available only after construction.
CClipboard::CClipboard(cxx::WindowMessage::Handle owner)
	: m_session(AcquireClipboard([owner] { return ::OpenClipboard(owner); }) ? Session::Acquired : Session::Closed)
{
}

CClipboard::~CClipboard()
{
	Close();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     インターフェース                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

bool CClipboard::Open(cxx::WindowMessage::Handle owner)
{
	if (*this) return true;
	if (!AcquireClipboard([this, owner] { return OpenClipboard(owner); })) return false;
	m_session = Session::Acquired;
	return true;
}

void CClipboard::Close()
{
	// Retire this acquisition before calling out. A nested Close must not
	// release it again or clear an acquisition opened by the callback.
	if (std::exchange(m_session, Session::Closed) == Session::Acquired) {
		(void)CloseClipboard();
	}
}

bool CClipboard::Empty() const
{
	return *this && EmptyClipboard();
}

bool CClipboard::CanStoreText(const wchar_t* text, size_t length) noexcept
{
	// The larger Sakura format also includes a size prefix and trailing NUL.
	constexpr auto capacity = ((std::numeric_limits<size_t>::max)() - sizeof(size_t)) / sizeof(wchar_t);
	return (text || !length) && length < capacity;
}

// Own every allocation until the system accepts that specific format. The
// lock ends before SetClipboardData, even when filling the buffer throws.
template<class Write>
bool CClipboard::PublishFormat(UINT format, size_t bytes, Write&& write) const
{
	if (!*this || !format || !bytes) return false;
	cxx::ResourceHolder<&::GlobalFree> memory{ GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, bytes) };
	if (!memory) return false;
	{
		auto* destination = static_cast<BYTE*>(GlobalLock(memory.get()));
		if (!destination) return false;
		const cxx::ResourceHolder<&::GlobalUnlock> lock{ memory.get() };
		write(destination);
	}
	if (!SetClipboardData(format, memory.get())) return false;
	(void)memory.release();
	return true;
}

bool CClipboard::SetText(const wchar_t* text, size_t length, bool column, bool line, UINT format)
{
	if (!*this || !CanStoreText(text, length)) return false;
	const auto bytes = length * sizeof(wchar_t);
	const auto textBytes = bytes + sizeof(wchar_t);
	const auto writeText = [&](BYTE* target) {
		if (bytes) std::memcpy(target, text, bytes);
		std::memset(target + bytes, 0, sizeof(wchar_t));
	};

	// Continue publishing independent formats after a failed transfer. Preserve
	// the existing return contract, which requires both text formats.
	const bool all = format == static_cast<UINT>(-1);
	const bool unicode = (all || format == CF_UNICODETEXT)
		&& PublishFormat(CF_UNICODETEXT, textBytes, writeText);
	const auto sakuraFormat = GetSakuraFormat();
	const bool sakura = (all || format == sakuraFormat)
		&& PublishFormat(sakuraFormat, sizeof(length) + textBytes, [&](BYTE* target) {
			std::memcpy(target, &length, sizeof(length));
			writeText(target + sizeof(length));
		});

	const auto mark = [this](const wchar_t* name, BYTE value) {
		return PublishFormat(::RegisterClipboardFormatW(name), 1, [value](BYTE* target) {
			*target = value;
		});
	};
	const bool markedColumn = !column || mark(L"MSDEVColumnSelect", 0);
	const bool markedLine = !line || mark(L"MSDEVLineSelect", 1);
	const bool markedLineTag = !line || mark(L"VisualStudioEditorOperationsLineCutCopyClipboardTag", 1);
	return unicode && sakura && markedColumn && markedLine && markedLineTag;
}

bool CClipboard::SetHtmlText(const CNativeW& cmemBUf)
{
	if( !*this ){
		return false;
	}

	CNativeA cmemUtf8;
	CUtf8().UnicodeToCode(cmemBUf, cmemUtf8._GetMemory());

	CNativeA cmemHeader;
	size_t size = cmemUtf8.GetStringLength() + 134;
	cmemHeader.AppendString("Version:0.9\r\n");
	cmemHeader.AppendString("StartHTML:00000097\r\n");
	cmemHeader.AppendStringF("EndHTML:%08Id\r\n", size + 36);
	cmemHeader.AppendString("StartFragment:00000134\r\n");
	cmemHeader.AppendStringF("EndFragment:%08Id\r\n", size);
	cmemHeader.AppendString("<html><body>\r\n<!--StartFragment -->\r\n");
	CNativeA cmemFooter;
	cmemFooter.AppendString("\r\n<!--EndFragment-->\r\n</body></html>\r\n");

	const size_t header = cmemHeader.GetStringLength();
	const size_t content = cmemUtf8.GetStringLength();
	const size_t footer = cmemFooter.GetStringLength();
	const auto format = ::RegisterClipboardFormatW(L"HTML Format");
	return PublishFormat(format, header + content + footer + 1, [&](BYTE* target) {
		std::memcpy(target, cmemHeader.GetStringPtr(), header);
		if (content) std::memcpy(target + header, cmemUtf8.GetStringPtr(), content);
		std::memcpy(target + header + content, cmemFooter.GetStringPtr(), footer);
		target[header + content + footer] = 0;
	});
}

/*! テキストを取得する
	@param [out] cmemBuf 取得したテキストの格納先
	@param [in,out] pbColumnSelect 矩形選択形式
	@param [in,out] pbLineSelect 行選択形式
	@param [in] cEol HDROP形式のときの改行コード
	@param [in] uGetFormat クリップボード形式
*/
bool CClipboard::DecodeSakuraFormat(const void* data, size_t size, std::wstring_view& text) noexcept
{
	text = {};
	if (data == nullptr || size < sizeof(size_t)) {
		return false;
	}
	const auto* bytes = static_cast<const BYTE*>(data);
	size_t length = 0;
	std::memcpy(&length, bytes, sizeof(length));
	const size_t capacity = (size - sizeof(length)) / sizeof(wchar_t);
	// CNativeW stores a signed byte count and reserves a terminator plus alignment.
	const size_t maxLength = (static_cast<size_t>((std::numeric_limits<int>::max)()) - sizeof(wchar_t) - 7) / sizeof(wchar_t);
	if (length > capacity || length > maxLength ||
		(reinterpret_cast<std::uintptr_t>(bytes + sizeof(length)) % alignof(wchar_t)) != 0) {
		return false;
	}
	text = std::wstring_view(reinterpret_cast<const wchar_t*>(bytes + sizeof(length)), length);
	return true;
}

bool CClipboard::GetText(IWBuffer* cmemBuf, bool* pbColumnSelect, bool* pbLineSelect, const CEol& cEol, UINT uGetFormat)
{
	if( !*this ){
		return false;
	}
	if( nullptr != pbColumnSelect ){
		*pbColumnSelect = false;
	}
	if( nullptr != pbLineSelect ){
		*pbLineSelect = false;
	}

	//矩形選択や行選択のデータがあれば取得
	if( nullptr != pbColumnSelect || nullptr != pbLineSelect ){
		UINT uFormat = 0;
		while( ( uFormat = EnumClipboardFormats( uFormat ) ) != 0 ){
			// Jul. 2, 2005 genta : check return value of GetClipboardFormatName
			WCHAR szFormatName[128];
			if( ::GetClipboardFormatName( uFormat, szFormatName, int(std::size(szFormatName)) - 1 ) ){
				if( nullptr != pbColumnSelect && 0 == lstrcmpi( L"MSDEVColumnSelect", szFormatName ) ){
					*pbColumnSelect = true;
					break;
				}
				if( nullptr != pbLineSelect && 0 == lstrcmpi( L"MSDEVLineSelect", szFormatName ) ){
					*pbLineSelect = true;
					break;
				}
				if( nullptr != pbLineSelect && 0 == lstrcmpi( L"VisualStudioEditorOperationsLineCutCopyClipboardTag", szFormatName ) ){
					*pbLineSelect = true;
					break;
				}
			}
		}
	}

	//サクラ形式のデータがあれば取得
	CLIPFORMAT uFormatSakuraClip = CClipboard::GetSakuraFormat();
	if( (uGetFormat == -1 || uGetFormat == uFormatSakuraClip)
		&& IsClipboardFormatAvailable( uFormatSakuraClip ) ){
		HGLOBAL hSakura = GetClipboardData( uFormatSakuraClip );
		if (hSakura != nullptr) {
			const SIZE_T size = ::GlobalSize(hSakura);
			const void* pData = ::GlobalLock(hSakura);
			if (pData != nullptr) {
				cxx::ResourceHolder<&::GlobalUnlock> guard(hSakura);
				std::wstring_view text;
				if (DecodeSakuraFormat(pData, size, text)) {
					cmemBuf->Append(text.data(), text.size());
					return true;
				}
			}
		}
	}

	//UNICODE形式のデータがあれば取得
	// From Here 2005/05/29 novice UNICODE TEXT 対応処理を追加
	HGLOBAL hUnicode = nullptr;
	if( uGetFormat == -1 || uGetFormat == CF_UNICODETEXT ){
		hUnicode = GetClipboardData( CF_UNICODETEXT );
	}
	if( hUnicode != nullptr ){
		wchar_t* szData = static_cast<wchar_t*>(::GlobalLock(hUnicode));
		if (szData) {
			cmemBuf->Append( szData, wcsnlen(szData, GlobalSize(hUnicode) / 2) );
		}
		::GlobalUnlock(hUnicode);
		return true;
	}
	//	To Here 2005/05/29 novice

	//OEMTEXT形式のデータがあれば取得
	HGLOBAL hText = nullptr;
	if( uGetFormat == -1 || uGetFormat == CF_OEMTEXT ){
		hText = GetClipboardData( CF_OEMTEXT );
	}
	if( hText != nullptr ){
		char* szData = static_cast<char*>(::GlobalLock(hText));
		//SJIS→UNICODE
		CMemory cmemSjis( szData, GlobalSize(hText) );
		CNativeW cmemUni;
		CShiftJis::SJISToUnicode(cmemSjis, &cmemUni);
		cmemSjis.Reset();
		// '\0'までを取得
		cmemUni._SetStringLength(wcslen(cmemUni.GetStringPtr()));
		cmemBuf->Append(cmemUni.GetStringPtr(), (size_t)cmemUni.GetStringLength());
		::GlobalUnlock(hText);
		return true;
	}

	/* 2008.09.10 bosagami パス貼り付け対応 */
	//HDROP形式のデータがあれば取得
	if( (uGetFormat == -1 || uGetFormat == CF_HDROP)
		&& IsClipboardFormatAvailable(CF_HDROP) ){
		const auto hDrop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
		if(hDrop != nullptr){
			WCHAR sTmpPath[_MAX_PATH + 1] = {0};
			const int nMaxCnt = DragQueryFile(hDrop, 0xFFFFFFFF, nullptr, 0);

			for(int nLoop = 0; nLoop < nMaxCnt; nLoop++){
				DragQueryFile(hDrop, nLoop, sTmpPath, int(std::size(sTmpPath)) - 1);
				// 2012.10.05 Moca ANSI版に合わせて最終行にも改行コードをつける
				cmemBuf->Append(sTmpPath, wcslen(sTmpPath));
				if(nMaxCnt > 1){
					cmemBuf->Append( cEol.GetValue2(), cEol.GetLen() );
				}
			}
			return true;
		}
	}

	return false;
}

bool CClipboard::GetText(CNativeW* cmemBuf, bool* pbColumnSelect, bool* pbLineSelect, const CEol& cEol, UINT uGetFormat)
{
	CNativeWBuffer buff(cmemBuf);
	return GetText(&buff, pbColumnSelect, pbLineSelect, cEol, uGetFormat);
}

bool CClipboard::GetText(std::wstring* cmemBuf, bool* pbColumnSelect, bool* pbLineSelect, const CEol& cEol, UINT uGetFormat)
{
	StdWStringBuffer buff(cmemBuf);
	return GetText(&buff, pbColumnSelect, pbLineSelect, cEol, uGetFormat);
}

struct SSystemClipFormatNames
{
	CLIPFORMAT	m_nClipFormat;
	const wchar_t* m_pszName{};
};
static const SSystemClipFormatNames sClipFormatNames[] =
{
	{CF_TEXT        ,L"CF_TEXT"},
	{CF_BITMAP      ,L"CF_BITMAP"},
	{CF_METAFILEPICT,L"CF_METAFILEPICT"},
	{CF_SYLK        ,L"CF_SYLK"},
	{CF_DIF         ,L"CF_DIF"},
	{CF_TIFF        ,L"CF_TIFF"},
	{CF_OEMTEXT     ,L"CF_OEMTEXT"},
	{CF_DIB         ,L"CF_DIB"},
	{CF_PALETTE     ,L"CF_PALETTE"},
	{CF_PENDATA     ,L"CF_PENDATA"},
	{CF_RIFF        ,L"CF_RIFF"},
	{CF_WAVE        ,L"CF_WAVE"},
	{CF_UNICODETEXT ,L"CF_UNICODETEXT"},
	{CF_ENHMETAFILE ,L"CF_ENHMETAFILE"},
	{CF_HDROP       ,L"CF_HDROP"},
	{CF_LOCALE      ,L"CF_LOCALE"},
	{CF_DIBV5       ,L"CF_DIBV5"},
};

static CLIPFORMAT GetClipFormat(const wchar_t* pFormatName)
{
	CLIPFORMAT uFormat = (CLIPFORMAT)-1;
	if( pFormatName[0] == L'\0' ){
		return uFormat;
	}
	for(int i = 0; i < int(std::size(sClipFormatNames)); i++){
		if( 0 == _wcsicmp(pFormatName, sClipFormatNames[i].m_pszName) ){
			uFormat = sClipFormatNames[i].m_nClipFormat;
		}
	}
	if( uFormat == (CLIPFORMAT)-1 ){
		bool bNumber = true;
		for( int i =0; pFormatName[i]; i++ ){
			if( !WCODE::Is09(pFormatName[i]) ){
				bNumber = false;
			}
		}
		if( bNumber ){
			uFormat = (CLIPFORMAT)::_wtoi(pFormatName);
		}else{
			uFormat = (CLIPFORMAT)::RegisterClipboardFormatW(pFormatName);
		}
	}
	return uFormat;
}

bool CClipboard::IsIncludeClipboardFormat(const wchar_t* pFormatName)
{
	CLIPFORMAT uFormat = GetClipFormat(pFormatName);
	if( IsClipboardFormatAvailable(uFormat) ){
		return true;
	}
	return false;
}

static int GetEndModeByMode(int nMode, int nEndMode)
{
	if( nEndMode == -1 ){
		switch(nMode){
			case -1: nEndMode = 0; break;
			case CODE_AUTODETECT: nEndMode = 0; break;
			case CODE_SJIS: nEndMode = 1; break;
			case CODE_EUC: nEndMode = 1; break;
			case CODE_LATIN1: nEndMode = 1; break;
			case CODE_UNICODE: nEndMode = 2; break;
			case CODE_UNICODEBE: nEndMode = 2; break;
			case CODE_UTF8: nEndMode = 1; break;
			case CODE_CESU8: nEndMode = 1; break;
			case CODE_UTF7: nEndMode = 1; break;
			default: nEndMode = 0; break;
		}
	}
	return nEndMode;
}

bool CClipboard::SetClipboardByFormat(const CStringRef& cstr, const wchar_t* pFormatName, int nMode, int nEndMode)
{
	CLIPFORMAT uFormat = GetClipFormat(pFormatName);
	if( uFormat == (CLIPFORMAT)-1 ){
		return false;
	}
	if( nMode == -2 ){
		if( uFormat == CF_UNICODETEXT || uFormat == GetSakuraFormat() ){
			return SetText(cstr.GetPtr(), cstr.GetLength(), false, false, uFormat);
		}
		return false;
	}

	CMemory cmemBuf;
	const void* pBuf = nullptr;
	size_t nTextByteLen = 0;
	if( nMode == -1 ){
		// バイナリモード U+00 - U+ffを0x00 - 0xffにマッピング
		cmemBuf.AllocBuffer(cstr.GetLength());
		cmemBuf._SetRawLength(cstr.GetLength());
		pBuf = cmemBuf.GetRawPtr();
		size_t len = cstr.GetLength();
		const wchar_t* pMem = cstr.GetPtr();
		for(size_t i = 0; i < len; i++){
			cmemBuf.GetRawPtr()[i] = static_cast<std::byte>(pMem[i]);
			if( 0xff < pMem[i] ){
				return false;
			}
		}
		nTextByteLen = len;
 	}else{
		ECodeType eMode = (ECodeType)nMode;
		if( !IsValidCodeType(eMode) ){
			return false;
		}
		if( eMode == CODE_UNICODE ){
			pBuf = cstr.GetPtr();
			nTextByteLen = cstr.GetLength() * sizeof(wchar_t);
		}else{
			std::unique_ptr<CCodeBase> pCode(CCodeFactory::CreateCodeBase(eMode, legacy::shareddata::RequireSharedDataCapabilities().Settings().AutoMimeDecode()));
			if( RESULT_FAILURE == pCode->UnicodeToCode(cstr, &cmemBuf) ){
				return false;
			}
			pBuf = cmemBuf.GetRawPtr();
			nTextByteLen = cmemBuf.GetRawLength();
		}
 	}
	nEndMode = GetEndModeByMode(nMode, nEndMode);
	size_t nulLen = 0;
	switch( nEndMode ){
	case 1: nulLen = 1; break;
	case 2: nulLen = 2; break;
	case 4: nulLen = 4; break;
	case 0: nulLen = 0; break;
	default: nulLen = 0; break;
	}
	if (nTextByteLen > (std::numeric_limits<size_t>::max)() - nulLen) return false;
	return PublishFormat(uFormat, nTextByteLen + nulLen, [&](BYTE* target) {
		if (nTextByteLen) std::memcpy(target, pBuf, nTextByteLen);
		if (nulLen) std::memset(target + nTextByteLen, 0, nulLen);
	});
}

static size_t GetLengthByMode(HGLOBAL hClipData, const BYTE* pData, int nMode, int nEndMode)
{
	size_t nMemLength = ::GlobalSize(hClipData);
	nEndMode = GetEndModeByMode(nMode, nEndMode);
	size_t nLength;
	if( nEndMode == 1 ) {
		nLength = strnlen(reinterpret_cast<const char*>(pData), nMemLength);
	}else if( nEndMode == 2 || nEndMode == 4 ){
		// Clipboard bytes need not be aligned or NUL-terminated. Compare
		// complete code units only (including a possible partial tail).
		const size_t width = static_cast<size_t>(nEndMode);
		const size_t complete = nMemLength - nMemLength % width;
		constexpr BYTE nul[4]{};
		nLength = 0;
		while (nLength < complete && std::memcmp(pData + nLength, nul, width) != 0)
			nLength += width;
	}else{
		nLength = nMemLength;
	}
	return nLength;
}

/*!
	指定のクリップボード形式で取得
	
	@param nMode -2:通常のサクラの処理, -1:バイナリモード, それ以外:文字コード
	@param nEndMode -1:文字コードに依存 0:GlobalSize 1:strlen 2:wcslen 4:wchar32_tの文字列
	@date 2013.06.12 Moca 新規作成
*/
bool CClipboard::GetClipboardByFormat(CNativeW& mem, const wchar_t* pFormatName, int nMode, int nEndMode, const CEol& cEol)
{
	mem.SetString(L"");
	CLIPFORMAT uFormat = GetClipFormat(pFormatName);
	if( uFormat == (CLIPFORMAT)-1 ){
		return false;
	}
	if( !IsClipboardFormatAvailable(uFormat) ){
		return false;
	}
	if( nMode == -2 ){
		bool bret = false;
		if( -1 != GetDataType() ){
			bret = GetText(&mem, nullptr, nullptr, cEol, uFormat);
			if( !bret ){
				mem.SetString(L"");
			}
		}
		return bret;
	}
	HGLOBAL hClipData = GetClipboardData( uFormat );
	if( hClipData != nullptr ){
		bool retVal = true;
		const auto* pData = static_cast<const BYTE*>(GlobalLock(hClipData));
		if( pData == nullptr ){
			return false;
		}

		// 長さオプションの解釈
		size_t nLength = GetLengthByMode(hClipData, pData, nMode, nEndMode);

		// エンコードオプション
		if( nMode == -1 ){
			// バイナリモード。1byteをU+00-U+ffにマッピング
			mem.AllocStringBuffer(nLength);
			mem._SetStringLength(nLength);
			auto* pBuf = mem.GetStringPtr();
			for( size_t i = 0; i < nLength; i++ ){
				pBuf[i] = (unsigned char)pData[i];
			}
		}else{
			ECodeType eMode = (ECodeType)nMode;
			if( !IsValidCodeType(eMode) ){
				{
					const STypeConfig& type = CEditDoc::GetInstance(0)->m_cDocType.GetDocumentAttribute();
					CCodeMediator mediator(type.Encoding());
					eMode = mediator.CheckKanjiCode(reinterpret_cast<const char*>(pData), nLength);
				}
				if( !IsValidCodeType(eMode) ){
					eMode = CODE_DEFAULT;
				}
				if( -1 == nEndMode ){
					// nLength 再設定
					nLength = GetLengthByMode(hClipData, pData, eMode, nEndMode);
				}
			}
			if( eMode == CODE_UNICODE ){
				mem._GetMemory()->SetRawData(pData, nLength - nLength % sizeof(wchar_t));
			}else{
				CMemory cmem;
				cmem.SetRawData(pData, nLength);
				if( nullptr != cmem.GetRawPtr() ){
					std::unique_ptr<CCodeBase> pCode(CCodeFactory::CreateCodeBase(eMode, legacy::shareddata::RequireSharedDataCapabilities().Settings().AutoMimeDecode()));
					if( RESULT_FAILURE == pCode->CodeToUnicode(cmem, &mem) ){
						mem.SetString(L"");
						retVal = false;
					}
				}
			}
		}
		::GlobalUnlock(hClipData);
		return retVal;
	}
	return false;
}

//! クリップボード内に、サクラエディタで扱えるデータがあればtrue
bool CClipboard::HasValidData()
{
	//扱える形式が１つでもあればtrue
	if(::IsClipboardFormatAvailable(CF_OEMTEXT))return true;
	if(::IsClipboardFormatAvailable(CF_UNICODETEXT))return true;
	if(::IsClipboardFormatAvailable(GetSakuraFormat()))return true;
	/* 2008.09.10 bosagami パス貼り付け対応 */
	if(::IsClipboardFormatAvailable(CF_HDROP))return true;
	return false;
}

//!< サクラエディタ独自のクリップボードデータ形式
CLIPFORMAT CClipboard::GetSakuraFormat()
{
	/*
		2007.09.30 kobake

		UNICODE形式でクリップボードデータを保持するよう変更したため、
		以前のバージョンのクリップボードデータと競合しないように
		フォーマット名を変更
	*/
	return (CLIPFORMAT)::RegisterClipboardFormat( L"SAKURAClipW" );
}

//!< クリップボードデータ形式(CF_UNICODETEXT等)の取得
int CClipboard::GetDataType() const
{
	//扱える形式が１つでもあればtrue
	// 2013.06.11 GetTextの取得順に変更
	if(IsClipboardFormatAvailable(GetSakuraFormat()))return GetSakuraFormat();
	if(IsClipboardFormatAvailable(CF_UNICODETEXT))return CF_UNICODETEXT;
	if(IsClipboardFormatAvailable(CF_OEMTEXT))return CF_OEMTEXT;
	if(IsClipboardFormatAvailable(CF_HDROP))return CF_HDROP;
	return -1;
}

BOOL CClipboard::OpenClipboard(cxx::WindowMessage::Handle owner) const
{
	return ::OpenClipboard(owner);
}

BOOL CClipboard::CloseClipboard() const
{
	return ::CloseClipboard();
}

HANDLE CClipboard::SetClipboardData(UINT uFormat, HANDLE hMem) const {
	return ::SetClipboardData(uFormat, hMem);
}

HANDLE CClipboard::GetClipboardData(UINT uFormat) const {
	return ::GetClipboardData(uFormat);
}

BOOL CClipboard::EmptyClipboard() const {
	return ::EmptyClipboard();
}

BOOL CClipboard::IsClipboardFormatAvailable(UINT format) const {
	return ::IsClipboardFormatAvailable(format);
}

UINT CClipboard::EnumClipboardFormats(UINT format) const {
	return ::EnumClipboardFormats(format);
}

HGLOBAL CClipboard::GlobalAlloc(UINT uFlags, SIZE_T dwBytes) const {
	return ::GlobalAlloc(uFlags, dwBytes);
}

LPVOID CClipboard::GlobalLock(HGLOBAL hMem) const {
	return ::GlobalLock(hMem);
}
