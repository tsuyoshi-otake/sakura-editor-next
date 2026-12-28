/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CMYSTRING_009A2525_6B06_4C1B_B089_C1B8A424A565_H_
#define SAKURA_CMYSTRING_009A2525_6B06_4C1B_B089_C1B8A424A565_H_
#pragma once

#include <span>
#include <string>
#include "util/string_ex.h"
#include "util/StaticType.h"
#include "config/maxdata.h"

//共通型
using SFilePath = StaticString<_MAX_PATH>;
using SFilePathLong = StaticString<MAX_GREP_PATH>;
//! A path owns its fixed buffer. Unlike a general StaticString, path
//! assignment replaces the entire value, including the unused tail.
class CFilePath final {
	SFilePath m_path;
public:
	static constexpr auto BUFFER_COUNT = SFilePath::BUFFER_COUNT;

	CFilePath() = default;
	explicit CFilePath(const WCHAR* rhs) noexcept { Assign(rhs); }

	//! Snapshot first. The incoming path may point into this object's storage.
	CFilePath& operator=(const WCHAR* rhs) noexcept
	{
		return *this = CFilePath(rhs);
	}

	void Assign(const WCHAR* src) noexcept { m_path.Assign(src); }
	[[nodiscard]] static constexpr size_t GetBufferCount() noexcept { return SFilePath::GetBufferCount(); }
	[[nodiscard]] const WCHAR* c_str() const noexcept { return m_path.c_str(); }
	[[nodiscard]] const WCHAR* GetBufferPointer() const noexcept { return c_str(); }
	[[nodiscard]] int Length() const noexcept { return m_path.Length(); }
	[[nodiscard]] bool IsValidPath() const noexcept { return !m_path.empty(); }

	operator std::span<WCHAR>() & noexcept { return { m_path.data(), BUFFER_COUNT }; }
	operator WCHAR*() & noexcept { return m_path.data(); }
	operator const WCHAR*() const & noexcept { return c_str(); }
	operator std::wstring_view() const & noexcept { return m_path; }
	explicit operator std::filesystem::path() const & { return static_cast<std::wstring_view>(m_path); }

	[[nodiscard]] std::wstring GetDirPath() const
	{
		std::filesystem::path path{ *this };
		return path.remove_filename();
	}

	//拡張子を取得する
	[[nodiscard]] LPCWSTR GetExt( bool bWithoutDot = false ) const
	{
		// 文字列の末尾アドレスを取得
		const WCHAR* tail = c_str() + Length();

		// 文字列末尾から逆方向に L'.' を検索
		if (const auto *p = ::wcsrchr(c_str(), L'.')) {
			// L'.'で始まる文字列がパス区切りを含まない場合のみ「拡張子あり」と看做す
			if (const bool hasExt = !::wcspbrk(p, L"\\/"); hasExt && !bWithoutDot) {
				return p;
			}
			else if (hasExt && p < tail) {
				return p + 1;		//bWithoutDot==trueならドットなしを返す
			}
		}

		// 文字列末尾のアドレスを返す
		return tail;
	}
};

//$$ 仮
class CCommandLineString{
public:
	CCommandLineString()
	{
		m_szCmdLine[0] = L'\0';
		m_pHead = m_szCmdLine;
	}
	void AppendF(const WCHAR* szFormat, ...)
	{
		va_list v;
		va_start(v,szFormat);
		m_pHead+=auto_vsprintf_s(m_pHead, std::size(m_szCmdLine)-(m_pHead-m_szCmdLine),szFormat,v);
		va_end(v);
	}
	const WCHAR* c_str() const
	{
		return m_szCmdLine;
	}
	size_t size() const
	{
		return m_pHead - m_szCmdLine;
	}
	size_t max_size() const
	{
		return int(std::size(m_szCmdLine)) - 1;
	}
private:
	WCHAR	m_szCmdLine[1024];
	WCHAR*	m_pHead;
};
#endif /* SAKURA_CMYSTRING_009A2525_6B06_4C1B_B089_C1B8A424A565_H_ */
