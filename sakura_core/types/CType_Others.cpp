/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "types/CType.h"

void CType_Other::InitTypeConfigImp(LanguageDefaults defaults)
{
	//名前と拡張子
	WCHAR name[MAX_TYPES_NAME]{};
	auto_sprintf(name, L"設定%d", defaults.Index() + 1);
	defaults.Identify(name, L"");
}
