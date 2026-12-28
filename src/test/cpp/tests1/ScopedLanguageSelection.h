/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "CSelectLang.h"

#include <Windows.h>

#include <filesystem>

namespace tests1 {

//! Restores both the selected resource module and thread UI language on all
//! GoogleTest exit paths, including ASSERT_*/exception unwinding. When the
//! test ran with no language environment at all, the restore also leaves
//! the language catalog and selection uninitialized.
class ScopedLanguageSelection final {
public:
	ScopedLanguageSelection()
		: m_threadLanguage(::GetThreadUILanguage())
		, m_hadLanguageEnvironment(!CSelectLang::GetLangInfo().empty())
	{
		if (m_hadLanguageEnvironment) {
			m_previousDll = CSelectLang::GetLangInfo(CSelectLang::SelectedIndex()).GetDllName();
		}
	}

	~ScopedLanguageSelection()
	{
		if (m_hadLanguageEnvironment) {
			CSelectLang::ChangeLang(m_previousDll);
		} else {
			CSelectLang::ResetLanguageEnvironment();
		}
		::SetThreadUILanguage(m_threadLanguage);
	}

	ScopedLanguageSelection(const ScopedLanguageSelection&) = delete;
	ScopedLanguageSelection& operator=(const ScopedLanguageSelection&) = delete;

private:
	LANGID m_threadLanguage;
	bool m_hadLanguageEnvironment;
	std::filesystem::path m_previousDll;
};

} // namespace tests1
