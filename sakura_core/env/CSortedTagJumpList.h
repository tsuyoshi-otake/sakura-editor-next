/*!	@file
	@brief タグジャンプリスト

	@author MIK
	@date 2005.3.31
*/
/*
	Copyright (C) 2005, MIK, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CSORTEDTAGJUMPLIST_54B68DB2_20F2_4F62_BB2C_47629293620F_H_
#define SAKURA_CSORTEDTAGJUMPLIST_54B68DB2_20F2_4F62_BB2C_47629293620F_H_
#pragma once

#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "basis/primitive.h"
#include "util/design_template.h"

#define MAX_TAG_STRING_LENGTH _MAX_PATH	//管理する文字列の最大長

/*!	@brief ダイレクトタグジャンプ用検索結果をソートして保持する．
	@author MIK
*/
class CSortedTagJumpList {
public:
	explicit CSortedTagJumpList(int max);

	int		AddBaseDir(std::wstring_view baseDir);
	BOOL AddParamA( const ACHAR* keyword, const ACHAR* filename, int no, ACHAR type, const ACHAR* note, int depth, const int baseDirId );
	bool GetJumpTarget(int index, std::span<WCHAR> filename, int* line, int& depth, std::span<WCHAR> baseDir) const;
	int GetCount() const noexcept { return static_cast<int>(m_entries.size()); }
	void Empty();
	bool IsOverflow() const noexcept { return m_bOverflow; }

	struct TagJumpInfo {
		TagJumpInfo(std::wstring word, std::wstring path, int line, WCHAR kind,
			std::wstring description, int levels, int directoryId) noexcept
			: keyword(std::move(word)), filename(std::move(path)), no(line), type(kind),
			  note(std::move(description)), depth(levels), baseDirId(directoryId) {}

		const std::wstring keyword;
		const std::wstring filename;
		const int no;
		const WCHAR type;
		const std::wstring note;
		const int depth;
		const int baseDirId;
	};

	// 一覧の更新で候補が削除されるか Empty が呼ばれるまで有効。
	const TagJumpInfo* GetPtr(int index) const noexcept;

	/*!	@brief 管理数の最大値を取得する

		@date 2005.04.22 genta 最大値を可変に
	*/
	int GetCapacity(void) const { return m_MAX_TAGJUMPLIST; }

private:
	std::vector<std::unique_ptr<const TagJumpInfo>> m_entries;
	std::vector<std::wstring> m_baseDirArr;	//!< ベースディレクトリ情報
	bool			m_bOverflow = false;	//!< オーバーフロー
	
	//	2005.04.22 genta 最大値を可変に
	const int		m_MAX_TAGJUMPLIST;	//!< 管理する情報の最大数

	DISALLOW_COPY_AND_ASSIGN(CSortedTagJumpList);
};
#endif /* SAKURA_CSORTEDTAGJUMPLIST_54B68DB2_20F2_4F62_BB2C_47629293620F_H_ */
