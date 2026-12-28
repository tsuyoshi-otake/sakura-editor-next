/*!	@file
	@brief INIファイル入出力

	@author D.S.Koba
	@date 2003-10-21 D.S.Koba メンバ関数の名前と引数をそのままにしてメンバ変数，関数の中身を書き直し
	@date 2004-01-10 D.S.Koba 返値をBOOLからboolへ変更。IOProfileDataを型別の関数に分け，引数を減らす
	@date 2006-02-11 D.S.Koba 読み込み/書き出しを引数でなく，メンバで判別
	@date 2006-02-12 D.S.Koba IOProfileDataの中身の読み込みと書き出しを関数に分ける
*/
/*
	Copyright (C) 2003, D.S.Koba
	Copyright (C) 2004, D.S.Koba, MIK, genta
	Copyright (C) 2006, D.S.Koba, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "env/CProfile.h"

#include <algorithm>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/CTextStream.h"
#include "charset/CUtf8.h"		// Resource読み込みに使用
#include "basis/CEol.h"
#include "util/file.h"
#include "apiwrap/StdApi.h"

/*!
	sakura.iniの1行を処理する．

	1行の読み込みが完了するごとに呼ばれる．
	
	@param line [in] 読み込んだ行
*/
void CProfile::_ReadOneline(
	std::wstring_view line
)
{
	//	空行を読み飛ばす
	if( line.empty() )
		return;

	//コメント行を読みとばす
	if (';' == line.front() || line.starts_with(L"//")) {
		return;
	}

	// セクション取得
	if (2 < line.length() && L'[' == line.front() && L']' == line.back()) {
		if (const auto sectionName{ line.substr(1, line.length() - 2) };
			std::wstring_view::npos == sectionName.find(L'=')) {
			m_ProfileData.emplace_back(sectionName);
			return;
		}
	}

	// 最初のセクション以前の行のエントリは無視
	if (m_ProfileData.empty()) {
		return;
	}

	// エントリ取得
	if (const auto pos = line.find(L'='); std::wstring_view::npos != pos && 0 < pos && pos + 1 <= line.length()) {
		m_ProfileData.back().m_Entries.try_emplace(std::wstring{ line.substr(0, pos) }, line.substr(pos + 1));
	}
}

/*! Profileをファイルから読み出す
	
	@param pszProfileName [in] ファイル名

	@retval true  成功
	@retval false 失敗

	@date 2003-10-21 D.S.Koba STLで書き直す
	@date 2003-10-26 D.S.Koba ReadProfile()から分離
	@date 2004-01-29 genta stream使用をやめてCライブラリ使用に．
	@date 2004-01-31 genta 行の解析の方を別関数にしてReadFileをReadProfileに
		
*/
bool CProfile::ReadProfile(
	const std::optional<std::filesystem::path>& optProfilePath
) noexcept
{
	try {
		if (optProfilePath.has_value()) {
			m_ProfilePath = optProfilePath.value();
		}

		CTextInputStream in(m_ProfilePath.c_str());
		if(!in){
			return false;
		}

		std::wstring line;

		while (in) {
			//1行読込
			in.ReadLineW(line);
			if (std::ferror(in.GetFp())) return false;

			//解析
			_ReadOneline(line);
		}
	}
	catch (const std::exception&) {
		return false;
	}

	return true;
}

/*! Profileをリソースから読み出す
	
	@param pName [in] リソース名
	@param pType [in] リソースタイプ

	@retval true  成功
	@retval false 失敗

	@date 2010/5/19 MainMenu用に作成

	1行300文字までに制限
*/
bool CProfile::ReadProfileRes( const WCHAR* pName, const WCHAR* pType, std::vector<std::wstring>* pData )
{
	const auto resource = ::FindResource(nullptr, pName, pType);
	if (!resource) return true; // Missing optional resources leave the profile unchanged.
	const auto loaded = ::LoadResource(nullptr, resource);
	if (!loaded) return true;
	const auto* bytes = static_cast<const char*>(::LockResource(loaded));
	const auto length = ::SizeofResource(nullptr, resource);
	if (bytes && length) ReadProfileResourceBytes({ bytes, length }, pData);
	return true;
}

void CProfile::ReadProfileResourceBytes(std::string_view bytes, std::vector<std::wstring>* lines)
{
	constexpr std::string_view bom = "\xEF\xBB\xBF";
	if (bytes.starts_with(bom)) bytes.remove_prefix(bom.size()); // Skip BOM
	CMemory raw;
	CNativeW text;
	while (!bytes.empty()) {
		// 1行切り取り（長すぎた場合切捨て）。リソースの末尾には NUL を仮定しない。
		const auto end = bytes.find_first_of("\n\0", 0, 2);
		const auto consumed = end == std::string_view::npos || bytes[end] == '\0' ? bytes.size() : end + 1;
		auto line = bytes.substr(0, (std::min)(consumed, size_t{300}));
		bytes.remove_prefix(consumed);
		if (line.ends_with('\n')) line.remove_suffix(1);
		if (line.ends_with('\r')) line.remove_suffix(1);

		// UTF-8 -> UNICODE
		std::wstring_view converted;
		if (!line.empty()) {
			raw.SetRawDataHoldBuffer(line.data(), line.size());
			CUtf8::UTF8ToUnicode(raw, &text);
			if (text.IsValid()) converted = text.GetStringPtr();
		}
		if (lines) lines->emplace_back(converted);
		else _ReadOneline(converted); // 解析
	}
}

/*! Profileをファイルへ書き出す
	
	@param pszProfileName [in] ファイル名(NULL=最後に読み書きしたファイル)
	@param pszComment [in] コメント文(NULL=コメント省略)

	@retval true  成功
	@retval false 失敗

	@date 2003-10-21 D.S.Koba STLで書き直す
	@date 2004-01-28 D.S.Koba ファイル書き込み部を分離
	@date 2009.06.24 ryoji 別ファイルに書き込んでから置き換える処理を追加
*/
bool CProfile::WriteProfile(
	const std::optional<std::filesystem::path>& optProfilePath,
	const std::optional<std::wstring>& optComment
)
{
	if (optProfilePath.has_value()) {
		m_ProfilePath = optProfilePath.value();
	}

	if (!m_ProfilePath.has_filename() || m_ProfilePath.filename() == L"." || m_ProfilePath.filename() == L"..") {
		return false;
	}

	if (m_ProfilePath.has_parent_path()) {
		std::error_code ec;
		std::filesystem::create_directories(m_ProfilePath.parent_path(), ec);
		if (ec) return false;
	}

	std::vector<std::wstring> lines;
	if (optComment.has_value()) {
		lines.emplace_back(L";" + optComment.value());		// //->;	2008/5/24 Uchi
		lines.emplace_back();
	}
	for(const auto& section : m_ProfileData) {
		//セクション名を書き込む
		lines.emplace_back( L"[" + section.m_Name + L"]" );
		for(const auto& [key, val] : section.m_Entries) {
			//エントリを書き込む
			lines.emplace_back(key + L"=" + val);
		}
		lines.emplace_back();
	}

	// 別ファイルに書き込んでから置き換える（プロセス強制終了などへの安全対策）
	SFilePath szPath;
	const auto length = ::GetFullPathNameW(m_ProfilePath.c_str(), int(std::size(szPath)), szPath, nullptr);
	if (length == 0 || length >= std::size(szPath)) return false;

	const std::filesystem::path destination{ szPath.c_str() };
	if (!destination.has_filename()) return false;
	auto directory = destination;
	directory.remove_filename(); // Keep the trailing separator required by GetTempFilePath.
	const auto staged = GetTempFilePath(L"sak", directory);
	if (staged.empty()) return false;

	// 一時ファイルは置換に成功した時だけ出力先の所有になる。
	const auto discard = [](const wchar_t* path) { ::DeleteFileW(path); };
	std::unique_ptr<const wchar_t, decltype(discard)> cleanup(staged.c_str(), discard);
	if (!_WriteFile(staged, lines)) return false;
	if (!::ReplaceFileW(destination.c_str(), staged.c_str(), nullptr, 0, nullptr, nullptr)) {
		// 初回作成時に他プロセスが作ったファイルを上書きしない。
		if (::GetLastError() != ERROR_FILE_NOT_FOUND || !::MoveFileW(staged.c_str(), destination.c_str())) return false;
	}
	(void)cleanup.release();
	return true;
}

/*! ファイルへ書き込む
	
	@retval true  成功
	@retval false 失敗

	@date 2004-01-28 D.S.Koba WriteProfile()から分離
	@date 2004-01-29 genta stream使用をやめてCライブラリ使用に．
*/
bool CProfile::_WriteFile(
	const std::filesystem::path&	path,	//!< [in]  ファイル名
	std::span<const std::wstring>	lines			//!< [out] 文字列格納先
)
{
	CTextOutputStream out(path.c_str());
	if(!out){
		return false;
	}

	for(const auto &line : lines){
		// 出力
		out.WriteString(line.c_str());
		out.WriteString(L"\n");
	}

	const bool written = std::fflush(out.GetFp()) == 0 && !std::ferror(out.GetFp());
	out.Close();
	return written;
}

/*! エントリ値をProfileから読み込む
	
	@retval true 成功
	@retval false 失敗

	@date 2003-10-22 D.S.Koba 作成
*/
bool CProfile::GetProfileData(
	const std::wstring&	sectionName,	//!< [in] セクション名
	const std::wstring&	entryKey,		//!< [in] エントリ名
	std::wstring&		strEntryValue	//!< [out] エントリ値
) const
{
	// セクション名が一致するセクションを探す
	const auto foundSection = std::ranges::find_if(m_ProfileData, [&sectionName](const auto& section) { return section.m_Name == sectionName; });
	if (foundSection == m_ProfileData.cend()) {
		return false;
	}

	// キーが一致するエントリを探す
	auto& sectionEntries = foundSection->m_Entries;
	const auto foundEntries = sectionEntries.find(entryKey);
	if (foundEntries == sectionEntries.cend()) {
		return false;
	}

	// エントリの値をコピーする
	strEntryValue = foundEntries->second;

	return true;
}

/*! エントリをProfileへ書き込む
	
	@date 2003-10-21 D.S.Koba 作成
*/
void CProfile::SetProfileData(
	const std::wstring&	sectionName,	//!< [in] セクション名
	const std::wstring&	entryKey,		//!< [in] エントリ名
	std::wstring_view	entryValue		//!< [in] エントリ値
)
{
	// セクション名が一致するセクションがない場合、空のセクションを追加する
	if (const auto iter = std::ranges::find_if(m_ProfileData, [&sectionName](const auto& section) { return section.m_Name == sectionName; }); iter == m_ProfileData.cend()) {
		m_ProfileData.emplace_back(sectionName);
	}

	// セクション名が一致するセクションを探す
	auto foundSection = std::ranges::find_if(m_ProfileData, [&sectionName](const auto& section) { return section.m_Name == sectionName; });
	if (foundSection == m_ProfileData.end()) {
		return;
	}

	// エントリに指定された値を書き込む
	foundSection->m_Entries[entryKey] = entryValue;
}

void CProfile::DUMP( void )
{
#ifdef _DEBUG
	//	2006.02.20 ryoji: MAP_STR_STR_ITER削除時の修正漏れによるコンパイルエラー修正
	MYTRACE( L"\n\nCProfile::DUMP()======================" );
	for (const auto& section : m_ProfileData) {
		MYTRACE( L"\n■strSectionName=%ls", section.m_Name.c_str() );
		for (const auto& [key, val] : section.m_Entries) {
			MYTRACE( L"\"%ls\" = \"%ls\"\n", key.c_str(), val.c_str() );
		}
	}
	MYTRACE( L"========================================\n" );
#endif
	return;
}
