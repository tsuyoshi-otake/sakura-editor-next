/*! @file */
/*
	Copyright (C) 2002, SUI
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_FILE_FE33056B_6B48_4668_AE95_923EC960A607_H_
#define SAKURA_FILE_FE33056B_6B48_4668_AE95_923EC960A607_H_
#pragma once

#include <string>
#include <string_view>
#include <filesystem>

bool fexist(LPCWSTR pszPath); //!< ファイルまたはディレクトリが存在すればtrue
bool fexist(const std::filesystem::path& path) noexcept; //!< ファイルまたはディレクトリが存在すればtrue

bool IsFilePath( const wchar_t* pLine, size_t* pnBgn, size_t* pnPathLen, bool bFileOnly = true );
bool IsFileExists(const WCHAR* path, bool bFileOnly = false);
bool IsDirectory(LPCWSTR pszPath);	// 2009.08.20 ryoji

bool IsInvalidFilenameChars(const std::filesystem::path& path) noexcept;
[[nodiscard]] bool IsValidPathAvailableChar(const std::filesystem::path& path) noexcept;

//	Apr. 30, 2003 genta
//	ディレクトリの深さを調べる
int CalcDirectoryDepth(const WCHAR* path);

// 2005.11.26 aroka
bool IsLocalDrive( const WCHAR* pszDrive );

//※サクラ依存
FILE *_wfopen_absini(LPCWSTR fname, LPCWSTR mode, BOOL bOrExedir = TRUE); // 2007.05.19 ryoji

//パス文字列処理
void CutLastYenFromDirectoryPath( WCHAR* pszFolder );			/* フォルダーの最後が半角かつ'\\'の場合は、取り除く "c:\\"等のルートは取り除かない*/
void AddLastYenFromDirectoryPath(std::span<WCHAR> folder);			/* フォルダーの最後が半角かつ'\\'でない場合は、付加する */
std::wstring AddLastYenPath(std::wstring_view path);
// Each non-null output holds at least _MAX_PATH WCHARs.
void SplitPath_FolderAndFile( const WCHAR* pszFilePath, WCHAR* pszFolder, WCHAR* pszFile );	/* ファイルのフルパスを、フォルダーとファイル名に分割 */
void Concat_FolderAndFile( const WCHAR* pszDir, const WCHAR* pszTitle, WCHAR* pszPath );/* フォルダー、ファイル名から、結合したパスを作成 */
BOOL GetLongFileName( const WCHAR* pszFilePathSrc, WCHAR* pszFilePathDes );					/* ロングファイル名を取得する */
BOOL CheckEXT( const WCHAR* pszPath, const WCHAR* pszExt );					/* 拡張子を調べる */
const WCHAR* GetFileTitlePointer(const WCHAR* pszPath);							//!< ファイルフルパス内のファイル名を指すポインタを取得。2007.09.20 kobake 作成
bool _IS_REL_PATH(const WCHAR* path);											//!< 相対パスか判定する。2003.06.23 Moca

std::filesystem::path GetExeFileName();
std::filesystem::path GetIniFileName();

//※サクラ依存
void GetExedir( LPWSTR pDir, LPCWSTR szFile = nullptr );
void GetInidir( LPWSTR pDir, LPCWSTR szFile = nullptr ); // 2007.05.19 ryoji
void GetInidirOrExedir( LPWSTR pDir, LPCWSTR szFile = nullptr, BOOL bRetExedirIfFileEmpty = FALSE ); // 2007.05.22 ryoji

LPCWSTR GetRelPath( LPCWSTR pszPath );

std::filesystem::path GetTempFilePath(std::wstring_view prefix, const std::optional<std::filesystem::path>& optTempDir = std::nullopt);

//ファイル時刻
class CFileTime{
public:
	CFileTime() = default;
	explicit CFileTime(const FILETIME& ftime) noexcept : m_ftime(ftime) {}

	void ClearFILETIME() noexcept { m_ftime = {}; }
	void SetFILETIME(const FILETIME& ftime) noexcept { m_ftime = ftime; }
	[[nodiscard]] const FILETIME& GetFILETIME() const noexcept { return m_ftime; }

	//! UTC is authoritative for comparisons. A display operation takes one independent local snapshot.
	[[nodiscard]] SYSTEMTIME GetSYSTEMTIME() const noexcept
	{
		FILETIME local{};
		SYSTEMTIME result{};
		if (!::FileTimeToLocalFileTime(&m_ftime, &local) || !::FileTimeToSystemTime(&local, &result)) return {};
		return result;
	}
	[[nodiscard]] bool IsZero() const noexcept
	{
		return m_ftime.dwLowDateTime == 0 && m_ftime.dwHighDateTime == 0;
	}

private:
	FILETIME m_ftime{};
};
bool GetLastWriteTimestamp( const WCHAR* filename, CFileTime* pcFileTime ); //	Oct. 22, 2005 genta

//文字列分割
void my_splitpath_w ( const wchar_t *comln , wchar_t *drv,wchar_t *dir,wchar_t *fnm,wchar_t *ext );

int FileMatchScoreSepExt( std::wstring_view file1, std::wstring_view file2 );

void GetStrTrancateWidth( WCHAR* dest, int nSize, const WCHAR* path, HDC hDC, int nPxWidth );
void GetShortViewPath(WCHAR* dest, int nSize, const WCHAR* path, HDC hDC, int nPxWidth, bool bFitMode );
#endif /* SAKURA_FILE_FE33056B_6B48_4668_AE95_923EC960A607_H_ */
