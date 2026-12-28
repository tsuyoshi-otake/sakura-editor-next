/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_SSHARE_HISTORY_9F7E6200_FEE2_4CAC_A5D3_32EEC4130CFC_H_
#define SAKURA_SSHARE_HISTORY_9F7E6200_FEE2_4CAC_A5D3_32EEC4130CFC_H_

#include <algorithm>
#include <span>
#include <string_view>
#include "basis/EditInfo.h"
#include "config/maxdata.h"

//共有メモリ内構造体
struct SShare_History {
private:
	// 各履歴の配列、件数、お気に入りは同じ管理者が結び付けて更新する。
	friend class CRecentFile;
	friend class CRecentFolder;
	friend class CRecentExceptMRU;
	friend class CRecentCmd;
	friend class CRecentCurDir;
	friend class CShareData_IO;

	//@@@ 2001.12.26 YAZAKI	以下の2つは、直接アクセスしないでください。CMRUを経由してください。
	int					m_nMRUArrNum = 0;
	EditInfo			m_fiMRUArr[MAX_MRU];
	bool				m_bMRUArrFavorite[MAX_MRU]{};	//お気に入り	//@@@ 2003.04.08 MIK

	//@@@ 2001.12.26 YAZAKI	以下の2つは、直接アクセスしないでください。CMRUFolderを経由してください。
	int								m_nOPENFOLDERArrNum = 0;
	StaticString<_MAX_PATH>			m_szOPENFOLDERArr[MAX_OPENFOLDER];
	bool							m_bOPENFOLDERArrFavorite[MAX_OPENFOLDER]{};	//お気に入り	//@@@ 2003.04.08 MIK

	//MRU除外リスト一覧
	StaticVector< StaticString<_MAX_PATH>, MAX_MRU,  const WCHAR* >	m_aExceptMRU;

	//MRU以外の情報
	SFilePath													m_szIMPORTFOLDER;	// インポートディレクトリの履歴
	StaticVector< StaticString<MAX_CMDLEN>, MAX_CMDARR > m_aCommands;		// 外部コマンド実行履歴
	StaticVector< StaticString<_MAX_PATH>, MAX_CMDARR > m_aCurDirs;		// カレントディレクトリ履歴
	template<class T>
	static auto Entries(const T& items) noexcept
	{
		const int count = std::clamp(items.size(), 0, items.max_size());
		return std::span<const typename T::ElementType>(items.begin(), static_cast<size_t>(count));
	}

public:
	auto ExcludedPaths() const noexcept { return Entries(m_aExceptMRU); }
	auto Commands() const noexcept { return Entries(m_aCommands); }
	auto CurrentDirectories() const noexcept { return Entries(m_aCurDirs); }
	const SFilePath& ImportFolder() const noexcept { return m_szIMPORTFOLDER; }

	// パスの途中で切り詰めた場合は別ディレクトリになり得るため、元の履歴を残す。
	bool SetImportFolder(std::wstring_view folder) noexcept
	{
		if (folder.size() >= m_szIMPORTFOLDER.size()) return false;
		m_szIMPORTFOLDER.assign(folder);
		return true;
	}

	void InitializeAuxiliaryHistory(const WCHAR (&iniFolder)[_MAX_PATH]) noexcept
	{
		m_aExceptMRU.clear();
		m_aCommands.clear();
		m_aCurDirs.clear();
		SetImportFolder(iniFolder);
	}
};

#endif /* SAKURA_SSHARE_HISTORY_9F7E6200_FEE2_4CAC_A5D3_32EEC4130CFC_H_ */
/*[EOF]*/
