/*! @file
	@brief 文字コードセットの管理

	@author kobake
	@date 2008
	@date 2010/6/21	Uchi	全面的に作り変え(マージは2013/1/4)
							interfaceはあまり変えない様にした
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2009, rastiv
	Copyright (C) 2010, Uchi
	Copyright (C) 2012, novice
	Copyright (C) 2013, Moca, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "charset.h"
#include "CCodePage.h"
#include <array>
#include <string>
#include "CSelectLang.h"

namespace {

struct SCodeSet {
	const ECodeType		m_eCodeSet;
	const WCHAR* const	m_sNormal;
	const WCHAR* const	m_sShort;
	const WCHAR* const	m_sLong;		// for Combo
	const bool			m_bUseBom;		// BOMが使えるか
	const bool			m_bIsBomDefOn;	// BOMのデフォルトがOnか
	const bool			m_bCanDefault;	// デフォルト文字コードになれるか
};

// 文字コードセット(初期データ)
constexpr SCodeSet ASCodeSet[] = {
	{ CODE_AUTODETECT,	L"Auto",	L"Auto",	L"自動選択",	false,	false,	false },	//!< 文字コード自動判別	//判定用の表には入れない
	{ CODE_SJIS,		L"SJIS",	L"SJIS",	L"SJIS",		false,	false,	true  },	//!< SJIS				(MS-CP932(Windows-31J), シフトJIS(Shift_JIS))
	{ CODE_JIS,			L"JIS",		L"JIS",		L"JIS",			false,	false,	false },	//!< JIS				(MS-CP5022x(ISO-2022-JP-MS))
	{ CODE_EUC,			L"EUC",		L"EUC",		L"EUC-JP",		false,	false,	true  },	//!< EUC				(MS-CP51932)	// eucJP-ms(eucJP-open)ではない
	{ CODE_LATIN1,		L"Latin1",	L"Latin1",	L"Latin1",		false,	false,	true  },	//!< Latin1				(欧文, Windows-932, Windows Codepage 1252 West European)
	{ CODE_UNICODE,		L"UTF-16",	L"UTF-16",	L"UTF-16",		true,	true,	true  },	//!< Unicode			(UTF-16 LittleEndian)	// UCS-2
	{ CODE_UNICODEBE,	L"U16BE",	L"U16BE",	L"UTF-16BE",	true,	true,	true  },	//!< Unicode BigEndian	(UTF-16 BigEndian)		// UCS-2
	{ CODE_UTF8,		L"UTF-8",	L"UTF-8",	L"UTF-8",		true,	false,	true  },	//!< UTF-8
	{ CODE_CESU8,		L"CESU-8",	L"CESU-8",	L"CESU-8",		true,	false,	true  },	//!< CESU-8				(UCS-2からUTF-8化)
	{ CODE_UTF7,		L"UTF-7",	L"UTF-7",	L"UTF-7",		true,	false,	false },	//!< UTF-7
};

// Display order differs from the numeric code IDs. Build the lookup table
// once at compile time, excluding the Auto row used only by the combo box.
constexpr auto kCodeById = [] {
	std::array<const SCodeSet*, CODE_CODEMAX> byId{};
	for (const auto& entry : ASCodeSet) {
		if (entry.m_eCodeSet != CODE_AUTODETECT) byId[entry.m_eCodeSet] = &entry;
	}
	return byId;
}();

const SCodeSet* FindCodeSet(int code) noexcept
{
	return code >= 0 && code < CODE_CODEMAX ? kCodeById[code] : nullptr;
}

} // namespace

extern bool IsValidCodeType(int code)
{
	// 初期化
	return FindCodeSet(code) != nullptr;
}

CCodeTypeName::CCodeTypeName(ECodeType eCodeType)
	: m_eCodeType(eCodeType)
{
}

CCodeTypeName::CCodeTypeName(size_t nCodeType)
	: CCodeTypeName(static_cast<ECodeType>(static_cast<int>(nCodeType)))
{
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           名前                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

LPCWSTR CCodeTypeName::Normal() const
{
	const auto* entry = FindCodeSet(m_eCodeType);
	return entry ? entry->m_sNormal : nullptr;
}

LPCWSTR CCodeTypeName::Short() const
{
	const auto* entry = FindCodeSet(m_eCodeType);
	return entry ? entry->m_sShort : nullptr;
}

LPCWSTR CCodeTypeName::Bracket() const
{
	if (!FindCodeSet(m_eCodeType)) return nullptr;
	static const auto labels = [] {
		std::array<std::wstring, CODE_CODEMAX> result;
		for (const auto* entry : kCodeById) {
			if (entry) result[entry->m_eCodeSet] = std::wstring(L"  [") + entry->m_sShort + L"]";
		}
		return result;
	}();
	return labels[m_eCodeType].c_str();
}

bool CCodeTypeName::UseBom()
{
	const auto* entry = FindCodeSet(m_eCodeType);
	if (!entry) {
		if( IsValidCodeOrCPType(m_eCodeType) ){
			CCodePage encoding(m_eCodeType);
			CMemory mem;
			encoding.GetBom(&mem);
			return 0 < mem.GetRawLength();
		}
		return false;
	}

	return entry->m_bUseBom;
}

bool CCodeTypeName::IsBomDefOn()
{
	const auto* entry = FindCodeSet(m_eCodeType);
	if (!entry) {
		return false;
	}

	return entry->m_bIsBomDefOn;
}

bool CCodeTypeName::CanDefault()
{
	const auto* entry = FindCodeSet(m_eCodeType);
	if (!entry) {
		if( IsValidCodeOrCPType(m_eCodeType) ){
			return true;
		}
		return false;
	}

	return entry->m_bCanDefault;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      コンボボックス                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

size_t CCodeTypesForCombobox::GetCount() noexcept
{
	return std::size(ASCodeSet);
}

ECodeType CCodeTypesForCombobox::GetCode(size_t nIndex)
{
	return ASCodeSet[nIndex].m_eCodeSet;
}

LPCWSTR CCodeTypesForCombobox::GetName(size_t nIndex)
{
	if (nIndex == 0) {
		return LS(STR_ERR_GLOBAL01);
	}
	return ASCodeSet[nIndex].m_sLong;
}
