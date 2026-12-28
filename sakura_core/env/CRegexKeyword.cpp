/*!	@file
	@brief CRegexKeyword Library

	正規表現キーワードを扱う。
	BREGEXP.DLLを利用する。

	@author MIK
	@date Nov. 17, 2001
*/
/*
	Copyright (C) 2001, MIK
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

//@@@ 2001.11.17 add start MIK

#include "StdAfx.h"
#include "env/CRegexKeyword.h"
#include "extmodule/CBregexp.h"
#include "types/CType.h"
#include "view/colors/EColorIndexType.h"
#include "mem/CNativeW.h"

#include <algorithm>
#include <string_view>
#include <utility>

CRegexKeyword::CRegexKeyword(LPCWSTR regexp_dll)
{
	InitDll(regexp_dll);
}

void CRegexKeyword::ReleasePattern::operator()(BREGEXP_W* expression) const noexcept
{
	m_dll.BRegfree(expression);
}

void CRegexKeyword::ClearRules() noexcept
{
	m_compiled.reset();
	while (m_ruleCount) m_rules[--m_ruleCount].reset();
}

bool CRegexKeyword::DeinitDllImp()
{
	// An explicit unload can precede this object's destructor. No compiled
	// handle may outlive its DLL's release function.
	ClearRules();
	return CBregexp::DeinitDllImp();
}

CRegexKeyword::CompiledRule::CompiledRule(CRegexKeyword& dll, const wchar_t* source, int color, bool enabled)
	: m_pattern(nullptr, ReleasePattern(dll)), m_color(color)
{
	if (!RegexKeyCheckSyntax(source)) return;
	static constexpr wchar_t dummy[2] = L"\0";
	BREGEXP_W* compiled = nullptr;
	dll.m_message[0] = L'\0';
	dll.BMatch(source, dummy, dummy + 1, &compiled, dll.m_message);
	m_pattern.reset(compiled);
	if (!m_pattern || dll.m_message[0] != L'\0') return;
	const std::wstring_view pattern(source);
	m_headOnly = pattern.starts_with(L"/^") || pattern.starts_with(L"m#^") || pattern.starts_with(L"m/^");
	m_enabled = enabled;
}

void CRegexKeyword::CompiledRule::StartLine() noexcept
{
	m_exhausted = !m_enabled;
	m_offset = -1;
	m_length = 0;
}

bool CRegexKeyword::CompiledRule::Match(CRegexKeyword& dll, const CStringRef& line, int pos, int& length)
{
	if (m_exhausted || m_offset > pos) return false;
	if (m_offset < pos) {
		const auto begin = line.GetPtr();
		const auto end = begin + line.GetLength();
		const auto start = begin + pos;
		// BMatch accepts an in/out handle. Re-adopt the returned handle even
		// for a mismatch, before inspecting any offsets supplied by the DLL.
		auto* pattern = m_pattern.release();
		const int matched = dll.ExistBMatchEx()
			? dll.BMatchEx(nullptr, begin, start, end, &pattern, dll.m_message)
			: dll.BMatch(nullptr, start, end, &pattern, dll.m_message);
		m_pattern.reset(pattern);
		if (matched <= 0 || !pattern || pattern->endp[0] <= pattern->startp[0]) {
			m_exhausted = true;
			return false;
		}
		m_offset = static_cast<int>(pattern->startp[0] - begin);
		m_length = static_cast<int>(pattern->endp[0] - pattern->startp[0]);
		if (m_headOnly && (pos != 0 || m_offset != pos)) m_exhausted = true;
	}
	if (m_exhausted || m_offset != pos) return false;
	length = m_length;
	return true;
}

BOOL CRegexKeyword::RegexKeySetTypes(const STypeConfig* type)
{
	if (!type || !type->Syntax().UsesRegexKeywords()) {
		if (m_compiled) ClearRules();
		return FALSE;
	}
	const auto syntax = type->Syntax();
	if (m_compiled && m_compiled->typeId == type->Id() && m_compiled->revision == syntax.RegexRevision()) return TRUE;
	ClearRules();
	if (!IsAvailable()) return TRUE;

	// Pattern and color slots share one revision. Bind each DLL handle to
	// its color at compile time so a subsequent paint never dereferences a
	// discarded settings draft. Stop at the first empty or truncated slot.
	const auto& patterns = syntax.RegexPatterns();
	const auto* cursor = std::begin(patterns);
	const auto* end = std::end(patterns);
	while (m_ruleCount < m_rules.size() && cursor != end && *cursor != L'\0') {
		const auto* terminator = std::find(cursor, end, L'\0');
		if (terminator == end) break;
		const auto color = syntax.RegexStyles()[m_ruleCount].ColorIndex();
		// Only regex-specific colors have an enable switch. A regex may
		// deliberately use a disabled built-in category's color.
		const bool enabled = color < COLORIDX_REGEX1 || color > COLORIDX_REGEX10 || syntax.Colors()[color].Visible();
		m_rules[m_ruleCount].emplace(*this, cursor, color, enabled);
		++m_ruleCount;
		cursor = terminator + 1;
	}
	m_compiled.emplace(type->Id(), syntax.RegexRevision());
	return TRUE;
}

BOOL CRegexKeyword::RegexKeyLineStart()
{
	if (!m_compiled || !IsAvailable()) return FALSE;
	for (std::size_t index = 0; index < m_ruleCount; ++index) m_rules[index]->StartLine();
	return TRUE;
}

BOOL CRegexKeyword::RegexIsKeyword(const CStringRef& line, int pos, int* length, int* color)
{
	if (!m_compiled || !IsAvailable() || pos < 0 || pos > line.GetLength() || !length || !color) return FALSE;
	for (std::size_t index = 0; index < m_ruleCount; ++index) {
		auto& rule = *m_rules[index];
		if (!rule.Match(*this, line, pos, *length)) continue;
		*color = rule.Color();
		return TRUE;
	}
	return FALSE;
}

BOOL CRegexKeyword::RegexKeyCheckSyntax(const wchar_t *s)
{
	using Delimiters = std::pair<std::wstring_view, std::wstring_view>;
	static constexpr Delimiters delimiters[] = {
		{ L"/", L"/k" }, { L"m/", L"/k" }, { L"m#", L"#k" },
		{ L"/", L"/ki" }, { L"m/", L"/ki" }, { L"m#", L"#ki" },
	};
	const std::wstring_view rule(s);
	return std::ranges::any_of(delimiters, [rule](const Delimiters& pair) {
		// 開始・終了の区切りの間に少なくとも1文字必要。
		return rule.size() > pair.first.size() + pair.second.size() &&
			rule.starts_with(pair.first) && rule.ends_with(pair.second);
	});
}

//@@@ 2001.11.17 add end MIK

/*static*/
DWORD CRegexKeyword::GetNewMagicNumber()
{
	return ::GetTickCount();
}
