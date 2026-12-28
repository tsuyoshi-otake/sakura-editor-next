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
#ifndef SAKURA_CGREPENUMFILTERFILES_48762BD9_D3E4_4D32_8C3A_502A7A6AE85A_H_
#define SAKURA_CGREPENUMFILTERFILES_48762BD9_D3E4_4D32_8C3A_502A7A6AE85A_H_
#pragma once

#include "grep/CGrepEnumFiles.h"

class CGrepEnumFilterFiles final : public CGrepEnumFiles {
private:
	CGrepEnumFiles m_cGrepEnumExceptFiles;

public:
	CGrepEnumFilterFiles(){
	}

	~CGrepEnumFilterFiles() override = default;

	BOOL IsValid( WIN32_FIND_DATA& w32fd, LPCWSTR pFile = nullptr  ) override {
		if( CGrepEnumFiles::IsValid( w32fd, pFile ) ){
			if( m_cGrepEnumExceptFiles.IsValid( w32fd, pFile ) ){
				return TRUE;
			}
		}
		return FALSE;
	}

	int Enumerates( LPCWSTR lpBaseFolder, const CGrepEnumKeys& cGrepEnumKeys, CGrepEnumOptions option, CGrepEnumFiles& pExcept ){
		m_cGrepEnumExceptFiles.Enumerates( lpBaseFolder, cGrepEnumKeys.ExceptFileKeys(), option, nullptr );
		return CGrepEnumFiles::Enumerates( lpBaseFolder, cGrepEnumKeys.SearchFileKeys(), option, &pExcept );
	}
};
#endif /* SAKURA_CGREPENUMFILTERFILES_48762BD9_D3E4_4D32_8C3A_502A7A6AE85A_H_ */
