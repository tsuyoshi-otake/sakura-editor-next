/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_GREPINFO_9A59ABAF_04F9_4D29_B216_0B0784DD2290_H_
#define SAKURA_GREPINFO_9A59ABAF_04F9_4D29_B216_0B0784DD2290_H_
#pragma once

#include "_main/global.h"	//SSearchOption
#include "charset/charcode.h"	//ECodeType
#include "mem/CNativeW.h"	//CNativeW
#include <optional>
#include <string_view>

/*!
 * Grep 検索オプション
 *
 * @date 2002/01/18 aroka
 *
 * @note この構造体は CNativeW をメンバに含むため、
 *   memcmp による比較を行ってはならない。
 */
class GrepInfo final {
public:
	enum class Argument { Key, Replacement, Files, Folder };

	GrepInfo() noexcept = default;
	//! Command-line tokenization removed outer quotes. Decode escaped quotes
	//! once, even when a later token replaces an earlier value.
	void SetArgument(Argument argument, std::wstring_view text);
	void ApplyFlags(std::wstring_view flags) noexcept;
	void SetEncoding(ECodeType encoding) noexcept { nGrepCharSet = encoding; }

	[[nodiscard]] const CNativeW& Key() const noexcept { return cmGrepKey; }
	//! Missing -GREPR searches only. Explicit -GREPR="" deletes matches.
	[[nodiscard]] const std::optional<CNativeW>& Replacement() const noexcept { return m_replacement; }
	[[nodiscard]] const CNativeW& Files() const noexcept { return cmGrepFile; }
	[[nodiscard]] const CNativeW& Folder() const noexcept { return cmGrepFolder; }
	[[nodiscard]] const SSearchOption& SearchOptions() const noexcept { return sGrepSearchOption; }
	[[nodiscard]] bool KeepCurrentFolder() const noexcept { return bGrepCurFolder; }
	[[nodiscard]] bool UseStdout() const noexcept { return bGrepStdout; }
	[[nodiscard]] bool ShowHeader() const noexcept { return bGrepHeader; }
	[[nodiscard]] bool IncludeSubfolders() const noexcept { return bGrepSubFolder; }
	[[nodiscard]] ECodeType Encoding() const noexcept { return nGrepCharSet; }
	[[nodiscard]] int OutputStyle() const noexcept { return nGrepOutputStyle; }
	[[nodiscard]] int OutputLineType() const noexcept { return nGrepOutputLineType; }
	[[nodiscard]] bool FirstMatchOnly() const noexcept { return bGrepOutputFileOnly; }
	[[nodiscard]] bool ShowBaseFolder() const noexcept { return bGrepOutputBaseFolder; }
	[[nodiscard]] bool SeparateFolders() const noexcept { return bGrepSeparateFolder; }
	[[nodiscard]] bool PasteFromClipboard() const noexcept { return bGrepPaste; }
	[[nodiscard]] bool Backup() const noexcept { return bGrepBackup; }

	friend bool operator==(const GrepInfo&, const GrepInfo&) noexcept = default;

private:
	CNativeW		cmGrepKey = {};					//!< 検索キー
	std::optional<CNativeW> m_replacement;		//!< 置換キー（空文字と未指定を区別）
	CNativeW		cmGrepFile = {};				//!< 検索対象ファイル
	CNativeW		cmGrepFolder = {};				//!< 検索対象フォルダー
	SSearchOption	sGrepSearchOption = {};			//!< 検索オプション
	bool			bGrepCurFolder = false;			//!< カレントディレクトリを維持
	bool			bGrepStdout = false;			//!< 標準出力モード
	bool			bGrepHeader = true;				//!< ヘッダー情報表示
	bool			bGrepSubFolder = false;			//!< サブフォルダーを検索する
	ECodeType		nGrepCharSet = CODE_SJIS;		//!< 文字コードセット
	int				nGrepOutputStyle = 1;			//!< 結果出力形式
	int				nGrepOutputLineType = 0;		//!< 結果出力：行を出力/該当部分/否マッチ行
	bool			bGrepOutputFileOnly = false;	//!< ファイル毎最初のみ検索
	bool			bGrepOutputBaseFolder = false;	//!< ベースフォルダー表示
	bool			bGrepSeparateFolder = false;	//!< フォルダー毎に表示
	bool			bGrepPaste = false;				//!< クリップボードから貼り付け
	bool			bGrepBackup = false;			//!< 置換でバックアップを保存
};
#endif /* SAKURA_GREPINFO_9A59ABAF_04F9_4D29_B216_0B0784DD2290_H_ */
