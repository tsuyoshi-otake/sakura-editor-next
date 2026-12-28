/*!	@file
	@brief CRegexKeyword Library

	正規表現キーワードを扱う。
	BREGEXP.DLLを利用する。

	@author MIK
	@date Nov. 17, 2001
*/
/*
	Copyright (C) 2001, MIK
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

//@@@ 2001.11.17 add start MIK

#ifndef SAKURA_CREGEXKEYWORD_84205099_71D3_4F2B_A6E5_821DA1C8D201_H_
#define SAKURA_CREGEXKEYWORD_84205099_71D3_4F2B_A6E5_821DA1C8D201_H_
#pragma once

#include "_main/global.h"
#include "extmodule/CBregexp.h"
#include "config/maxdata.h" //MAX_REGEX_KEYWORD

#include <array>
#include <memory>
#include <optional>
#include <type_traits>

struct STypeConfig;

//! One color slot in the shared type profile. The wire layout is one int.
class RegexKeywordInfo final {
public:
	RegexKeywordInfo() = default;
	explicit constexpr RegexKeywordInfo(int colorIndex) noexcept : m_colorIndex(colorIndex) {}
	[[nodiscard]] constexpr int ColorIndex() const noexcept { return m_colorIndex; }

private:
	int m_colorIndex{};
};
static_assert(sizeof(RegexKeywordInfo) == sizeof(int) && alignof(RegexKeywordInfo) == alignof(int));
static_assert(std::is_trivially_copyable_v<RegexKeywordInfo>);

class CStringRef;

//!	正規表現キーワードクラス
/*!
	正規表現キーワードを扱う。
*/
class CRegexKeyword : public CBregexp {
public:
	explicit CRegexKeyword(LPCWSTR);
	~CRegexKeyword() override = default;

	//! 行検索開始
	BOOL RegexKeyLineStart( void );
	//! 行検索
	BOOL RegexIsKeyword( const CStringRef& cStr, int nPos, int *nMatchLen, int *nMatchColor );
	//! TRUE accepts an enabled profile. RegexKeyLineStart separately reports
	//! whether the module is available. No profile storage is borrowed.
	BOOL RegexKeySetTypes( const STypeConfig *pTypesPtr );

	//! 書式(囲み)チェック
	static BOOL RegexKeyCheckSyntax( const wchar_t *s );

	static DWORD GetNewMagicNumber();

private:
	class ReleasePattern final {
	public:
		explicit ReleasePattern(CRegexKeyword& dll) noexcept : m_dll(dll) {}
		void operator()(BREGEXP_W* expression) const noexcept;
	private:
		CRegexKeyword& m_dll;
	};

	class CompiledRule final {
	public:
		CompiledRule(CRegexKeyword& dll, const wchar_t* source, int color, bool enabled);
		void StartLine() noexcept;
		[[nodiscard]] bool Match(CRegexKeyword& dll, const CStringRef& line, int pos, int& length);
		[[nodiscard]] int Color() const noexcept { return m_color; }

	private:
		std::unique_ptr<BREGEXP_W, ReleasePattern> m_pattern;
		const int m_color;
		bool m_enabled = false;
		bool m_headOnly = false;
		bool m_exhausted = true;
		int m_offset = -1;
		int m_length = 0;
	};

	struct ProfileKey final {
		ProfileKey(int type, DWORD generation) noexcept : typeId(type), revision(generation) {}
		const int typeId;
		const DWORD revision;
	};
	void ClearRules() noexcept;
	bool DeinitDllImp() override;

	std::optional<ProfileKey> m_compiled;
	std::array<std::optional<CompiledRule>, MAX_REGEX_KEYWORD> m_rules;
	std::size_t m_ruleCount = 0;
	wchar_t m_message[256]{};
};

//@@@ 2001.11.17 add end MIK
#endif /* SAKURA_CREGEXKEYWORD_84205099_71D3_4F2B_A6E5_821DA1C8D201_H_ */
