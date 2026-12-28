/*!	@file
	
	@brief GREP support library
	
	@author wakura
	@date 2008/04/28
*/
/*
	Copyright (C) 2008, wakura
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CGREPENUMFILEBASE_6B85547E_13E4_4183_AE06_B4D6395ABC88_H_
#define SAKURA_CGREPENUMFILEBASE_6B85547E_13E4_4183_AE06_B4D6395ABC88_H_
#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>
#include <string.h>
#include <tchar.h>
#include <Shlwapi.h>
#include "grep/CGrepEnumKeys.h"
#include "util/string_ex.h"

typedef std::pair< std::wstring, DWORD > PairGrepEnumItem;
typedef std::vector< PairGrepEnumItem > VPGrepEnumItem;

class CGrepEnumOptions {
public:
	CGrepEnumOptions() = default;
	CGrepEnumOptions(bool hidden, bool readOnly, bool system) noexcept
		: m_excludedAttributes((hidden ? FILE_ATTRIBUTE_HIDDEN : 0)
			| (readOnly ? FILE_ATTRIBUTE_READONLY : 0)
			| (system ? FILE_ATTRIBUTE_SYSTEM : 0))
	{}

	bool Ignores(DWORD attributes) const noexcept {
		return (attributes & m_excludedAttributes) != 0;
	}

private:
	DWORD m_excludedAttributes = 0;
};

class CGrepEnumFileBase {
private:
	VPGrepEnumItem m_vpItems;

	using Me = CGrepEnumFileBase;

public:
	CGrepEnumFileBase() noexcept = default;
	CGrepEnumFileBase(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CGrepEnumFileBase(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	virtual ~CGrepEnumFileBase() = default;

	void ClearItems(){
		m_vpItems.clear();
	}

	BOOL IsExist( LPCWSTR lpFileName ) const {
		return std::ranges::any_of(m_vpItems, [lpFileName](const PairGrepEnumItem& item) {
			return item.first == lpFileName;
		}) ? TRUE : FALSE;
	}

	virtual BOOL IsValid( WIN32_FIND_DATA& w32fd, LPCWSTR pFile = nullptr ){
		if( ! IsExist( pFile ? pFile : w32fd.cFileName ) ){
			return TRUE;
		}
		return FALSE;
	}

	int GetCount( void ){
		return (int)m_vpItems.size();
	}

	LPCWSTR GetFileName( int i ){
		if( i < 0 || i >= GetCount() ) return nullptr;
		return m_vpItems[i].first.c_str();
	}

	DWORD GetFileSizeLow( int i ){
		if( i < 0 || i >= GetCount() ) return 0;
		return m_vpItems[ i ].second;
	}

	int Enumerates( LPCWSTR lpBaseFolder, const VGrepEnumKeys& vecKeys, const CGrepEnumOptions& option, CGrepEnumFileBase* pExceptItems = nullptr ){
		int found = 0;

		if( !lpBaseFolder ) return 0;
		const std::wstring base = std::wstring(lpBaseFolder) + L'\\';
		for (const auto& key : vecKeys) {
			const std::wstring pattern = base + key;
			// 区切りがなければ対象はファイル名だけ。
			const auto separator = key.find_last_of(L"\\/");
			const auto nKeyDirLen = separator == std::wstring::npos ? 0 : separator + 1;

			WIN32_FIND_DATA w32fd;
			HANDLE handle = ::FindFirstFile( pattern.c_str(), &w32fd );
			if( INVALID_HANDLE_VALUE != handle ){
				const std::unique_ptr<void, decltype(&::FindClose)> search(handle, &::FindClose);
				do{
					if( !::PathMatchSpec(w32fd.cFileName, key.c_str() + nKeyDirLen) ){
						continue;
					}
					if (option.Ignores(w32fd.dwFileAttributes)) {
						continue;
					}
					std::wstring name(key, 0, nKeyDirLen);
					name += w32fd.cFileName;
					if( !IsValid(w32fd, name.c_str()) ) continue;
					if( pExceptItems ){
						auto fullPath = base + name;
						if( pExceptItems->IsExist(fullPath.c_str()) ) continue;
						if( nKeyDirLen ){
							pExceptItems->m_vpItems.emplace_back(std::move(fullPath), w32fd.nFileSizeLow);
						}
					}
					m_vpItems.emplace_back(std::move(name), w32fd.nFileSizeLow);
					++found;
				}while( ::FindNextFile( search.get(), &w32fd ) );
			}
		}
		return found;
	}
};

#endif /* SAKURA_CGREPENUMFILEBASE_6B85547E_13E4_4183_AE06_B4D6395ABC88_H_ */
