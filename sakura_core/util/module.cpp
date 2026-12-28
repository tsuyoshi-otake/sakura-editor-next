/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "module.h"
#include <cstdint>
#include <cstring>
#include <utility>
#include "util/os.h"
#include "util/file.h"
#include <Shlwapi.h>	// 2006.06.17 ryoji

/*! 
	カレントディレクトリを実行ファイルの場所に移動
	@date 2010.08.28 Moca 新規作成
*/
void ChangeCurrentDirectoryToExeDir()
{
	WCHAR szExeDir[_MAX_PATH];
	szExeDir[0] = L'\0';
	GetExedir( szExeDir, nullptr );
	if( szExeDir[0] ){
		::SetCurrentDirectory( szExeDir );
	}else{
		// 移動できないときはSYSTEM32(9xではSYSTEM)に移動
		szExeDir[0] = L'\0';
		int n = ::GetSystemDirectory( szExeDir, _MAX_PATH );
		if( n && n < _MAX_PATH ){
			::SetCurrentDirectory( szExeDir );
		}
	}
}

/*! 
	@date 2010.08.28 Moca 新規作成
*/
HMODULE LoadLibraryExedir(LPCWSTR pszDll)
{
	CCurrentDirectoryBackupPoint dirBack;
	// DLL インジェクション対策としてEXEのフォルダーに移動する
	ChangeCurrentDirectoryToExeDir();
	return ::LoadLibrary( pszDll );
}

/*!	シェルやコモンコントロール DLL のバージョン番号を取得

	@param[in] lpszDllName DLL ファイルのパス
	@return DLL のバージョン番号（失敗時は 0）

	@author ? (from MSDN Library document)
	@date 2006.06.17 ryoji MSDNライブラリから引用
*/
DWORD GetDllVersion(LPCWSTR lpszDllName)
{
	HINSTANCE hinstDll;
	DWORD dwVersion = 0;

	/* For security purposes, LoadLibrary should be provided with a
	   fully-qualified path to the DLL. The lpszDllName variable should be
	   tested to ensure that it is a fully qualified path before it is used. */
	hinstDll = LoadLibraryExedir(lpszDllName);

	if(hinstDll)
	{
		DLLGETVERSIONPROC pDllGetVersion;
		pDllGetVersion = (DLLGETVERSIONPROC)GetProcAddress(hinstDll,
						  "DllGetVersion");

		/* Because some DLLs might not implement this function, you
		must test for it explicitly. Depending on the particular
		DLL, the lack of a DllGetVersion function can be a useful
		indicator of the version. */

		if(pDllGetVersion)
		{
			DLLVERSIONINFO dvi;
			HRESULT hr;

			ZeroMemory(&dvi, sizeof(dvi));
			dvi.cbSize = sizeof(dvi);

			hr = (*pDllGetVersion)(&dvi);

			if(SUCCEEDED(hr))
			{
			   dwVersion = PACKVERSION(dvi.dwMajorVersion, dvi.dwMinorVersion);
			}
		}

		FreeLibrary(hinstDll);
	}
	return dwVersion;
}

/*!
	@brief アプリケーションアイコンの取得
	
	アイコンファイルが存在する場合はそこから，無い場合は
	リソースファイルから取得する
	
	@param hInst [in] Instance Handle
	@param nResource [in] デフォルトアイコン用Resource ID
	@param szFile [in] アイコンファイル名
	@param bSmall [in] true: small icon (SM_CXSMICON) / false: large icon (SM_CXICON)
	
	@return アイコンハンドル．失敗した場合はNULL．
	
	@date 2002.12.02 genta 新規作成
	@date 2007.05.20 ryoji iniファイルパスを優先
	@author genta
*/
HICON GetAppIcon( HINSTANCE hInst, int nResource, const WCHAR* szFile, bool bSmall )
{
	// サイズの設定
	int size = GetSystemMetrics( bSmall ? SM_CXSMICON : SM_CXICON );

	WCHAR szPath[_MAX_PATH];
	HICON hIcon;

	// ファイルからの読み込みをまず試みる
	GetInidirOrExedir( szPath, szFile );

	hIcon = (HICON)::LoadImage(
		nullptr,
		szPath,
		IMAGE_ICON,
		size,
		size,
		LR_SHARED | LR_LOADFROMFILE
	);
	if( hIcon != nullptr ){
		return hIcon;
	}

	//	ファイルからの読み込みに失敗したらリソースから取得
	hIcon = (HICON)::LoadImage(
		hInst,
		MAKEINTRESOURCE(nResource),
		IMAGE_ICON,
		size,
		size,
		LR_SHARED
	);
	
	return hIcon;
}

namespace {

// Let Windows locate the aligned VS_FIXEDFILEINFO. Its offset is part of
// the resource's wire format, not a C++ structure layout.
std::pair<DWORD, DWORD> ReadProductVersion(HINSTANCE module, int resourceId)
{
	const auto resource = ::FindResourceW(module, MAKEINTRESOURCEW(resourceId), RT_VERSION);
	if (!resource) return {};
	const DWORD size = ::SizeofResource(module, resource);
	if (size < sizeof(VS_FIXEDFILEINFO)) return {};
	const auto loaded = ::LoadResource(module, resource);
	if (!loaded) return {};
	const auto* data = ::LockResource(loaded);
	if (!data) return {};

	WORD length{};
	std::memcpy(&length, data, sizeof(length));
	if (length < sizeof(VS_FIXEDFILEINFO) || length > size) return {};
	void* root = nullptr;
	UINT bytes = 0;
	if (!::VerQueryValueW(data, L"\\", &root, &bytes) || !root || bytes < sizeof(VS_FIXEDFILEINFO)) return {};
	const auto offset = reinterpret_cast<std::uintptr_t>(root) - reinterpret_cast<std::uintptr_t>(data);
	if (offset > length - sizeof(VS_FIXEDFILEINFO)) return {};
	VS_FIXEDFILEINFO fixed{};
	std::memcpy(&fixed, root, sizeof(fixed));
	if (fixed.dwSignature != VS_FFI_SIGNATURE) return {};
	return { fixed.dwProductVersionMS, fixed.dwProductVersionLS };
}

} // namespace

/*! リソースから製品バージョンの取得
	@date 2004.05.13 Moca 一度取得したらキャッシュする
*/
void GetAppVersionInfo(HINSTANCE module, int resourceId, DWORD* versionMS, DWORD* versionLS)
{
	// The executable's version is immutable. A different resource or a
	// separately loaded module must not use the executable's cached value.
	if (!module && resourceId == VS_VERSION_INFO) {
		static const auto version = ReadProductVersion(nullptr, VS_VERSION_INFO);
		*versionMS = version.first;
		*versionLS = version.second;
		return;
	}
	const auto version = ReadProductVersion(module, resourceId);
	*versionMS = version.first;
	*versionLS = version.second;
}
