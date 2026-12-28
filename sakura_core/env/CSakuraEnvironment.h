/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CSAKURAENVIRONMENT_4B226B3A_5208_4C29_9D2E_E42DA8EFD875_H_
#define SAKURA_CSAKURAENVIRONMENT_4B226B3A_5208_4C29_9D2E_E42DA8EFD875_H_
#pragma once

#include <optional>
#include <string>
#include "cxx/WindowMessage.hpp"

struct DLLSHAREDATA;

class CEditWnd;

class CSakuraEnvironment{
public:
	static CEditWnd* GetMainWindow();
	static void ExpandParameter(const wchar_t* pszSource, wchar_t* pszBuffer, int nBufferLen);
	static std::wstring GetDlgInitialDir(bool bControlProcess = false);
	//! No change for "current directory" or an empty recent-folder list.
	[[nodiscard]] static std::optional<std::wstring> GetUntitledDirectory();

	static void ResolvePath(WCHAR* pszPath); //!< ショートカットの解決とロングファイル名へ変換を行う。
private:
	static const wchar_t* _ExParam_SkipCond(const wchar_t* pszSource, int part); // Mar. 31, 2003 genta ExpandParameter補助関数
	static int _ExParam_Evaluate( const wchar_t* pCond );
};

//ウィンドウ管理
/* 指定ウィンドウが、編集ウィンドウのフレームウィンドウかどうか調べる */
BOOL IsSakuraMainWindow( cxx::WindowMessage::Handle hWnd );

namespace env {

/*!
 * @brief 共有メモリ依存オブジェクトの基底クラス
 *
 * CShareData がマッピングを所有する。利用側はアンマップ前に破棄する。
 * 既定は共有データ必須。初期化前にも表示するダイアログだけが任意の借用を選ぶ。
 */
class ShareDataClient {
protected:
	enum class ShareDataRequirement { Required, Optional };

	explicit ShareDataClient(ShareDataRequirement requirement = ShareDataRequirement::Required);

	DLLSHAREDATA* const m_pShareData;
};

} // namespace env

#endif /* SAKURA_CSAKURAENVIRONMENT_4B226B3A_5208_4C29_9D2E_E42DA8EFD875_H_ */
