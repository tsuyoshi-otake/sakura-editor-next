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

#include "StdAfx.h"
#include "env/CSortedTagJumpList.h"
#include "util/tchar_convert.h"
#include <algorithm>

/*!
	@date 2005.04.23 genta 管理数の最大値を指定する引数追加
*/
CSortedTagJumpList::CSortedTagJumpList(int max)
	: m_MAX_TAGJUMPLIST( max )
{
	// id==0 を 空文字列にする
	m_baseDirArr.emplace_back(L"");
}

void CSortedTagJumpList::Empty()
{
	m_entries.clear();
	m_bOverflow = false;
	m_baseDirArr.resize(1);
}

/*
	基準フォルダーを登録し、基準フォルダーIDを取得
	@date 2010.07.23 Moca 新規追加
*/
int CSortedTagJumpList::AddBaseDir(std::wstring_view baseDir)
{
	m_baseDirArr.emplace_back(baseDir);
	return int(m_baseDirArr.size() - 1);
}

/*
	アイテムをソートされた状態でリストに追加する。
	アイテムが最大数を超える場合は、超えるアイテムを削除する。
	文字列はコピーを作成するので、呼び出し側は文字列のアドレス先を保持する必要はない。
	
	@param[in] keyword	キーワード
	@param[in] filename	ファイル名
	@param[in] no		行番号
	@param[in] type		種類
	@param[in] note		備考
	@param[in] depth	(さかのぼる)階層
	@param[in] baseDirId	基準フォルダーID。0で空文字列指定 (AddBaseDirの戻り値)
	@retval TRUE  追加した
	@retval FALSE 追加失敗
	@date 2010.07.23 Moca baseDirId 追加
*/
BOOL CSortedTagJumpList::AddParamA( const ACHAR* keyword, const ACHAR* filename, int no,
	ACHAR type, const ACHAR* note, int depth, int baseDirId )
{
	if (!keyword || !filename) return FALSE;
	try {
		// to_wchar の共有変換バッファは次の呼出し前にコピーする。
		const auto convert = [](const ACHAR* source, std::wstring& target) {
			if (!source || !*source) return true;
			const auto* text = to_wchar(source);
			if (!text) return false;
			target.assign(text, wcsnlen(text, MAX_TAG_STRING_LENGTH - 1));
			return true;
		};
		std::wstring key, file, description;
		if (!convert(keyword, key) || !convert(filename, file) || !convert(note, description)) return FALSE;
		// 同名候補は入力順を維持し、上限を超えた場合に限り末尾を捨てる。
		const auto pos = std::upper_bound(m_entries.begin(), m_entries.end(), key,
			[](const auto& word, const auto& entry) { return word < entry->keyword; });
		if (GetCount() >= GetCapacity() && pos == m_entries.end()) {
			m_bOverflow = true;
			return TRUE;
		}
		m_entries.insert(pos, std::make_unique<TagJumpInfo>(std::move(key), std::move(file), no,
			static_cast<WCHAR>(type), std::move(description), depth, baseDirId));
		if (GetCount() > GetCapacity()) {
			m_entries.pop_back();
			m_bOverflow = true;
		}
		return TRUE;
	} catch (const std::bad_alloc&) {
		return FALSE;
	}
}

// パスの一部だけを返すと別ファイルに移動し得るため、長すぎる場合は失敗させる。
bool CSortedTagJumpList::GetJumpTarget(int index, std::span<WCHAR> filename, int* line,
	int& depth, std::span<WCHAR> baseDir) const
{
	const auto* entry = GetPtr(index);
	if( !entry || filename.empty() || baseDir.empty() ) return false;
	const auto id = static_cast<size_t>(entry->baseDirId);
	const auto* base = id < m_baseDirArr.size() ? m_baseDirArr[id].c_str() : L"";
	if( entry->filename.size() >= filename.size() || wcslen(base) >= baseDir.size() ) return false;
	wcscpy_s(filename.data(), filename.size(), entry->filename.c_str());
	wcscpy_s(baseDir.data(), baseDir.size(), base);
	if( line ) *line = entry->no;
	depth = entry->depth;
	return true;
}

/*
	指定の情報を構造体ポインタで取得する。
	取得した情報は参照なので解放してはならない。

	@param[in] index 要素番号
	@return タグジャンプ情報
*/
const CSortedTagJumpList::TagJumpInfo* CSortedTagJumpList::GetPtr(int index) const noexcept
{
	return 0 <= index && index < GetCount() ? m_entries[index].get() : nullptr;
}
