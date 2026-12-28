/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDOCTYPESETTING_87013082_2E52_4683_8CEE_499218F2D584_H_
#define SAKURA_CDOCTYPESETTING_87013082_2E52_4683_8CEE_499218F2D584_H_
#pragma once

#include <utility>
#include "basis/CMyString.h"	//SFilePath

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          色設定                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! フォント属性
struct SFontAttr final {
	constexpr SFontAttr() noexcept = default;
	constexpr SFontAttr(bool bold, bool underline) noexcept
		: m_bBoldFont(bold), m_bUnderLine(underline) {}
	[[nodiscard]] constexpr bool Bold() const noexcept { return m_bBoldFont; }
	[[nodiscard]] constexpr bool Underline() const noexcept { return m_bUnderLine; }
	[[nodiscard]] constexpr bool operator==(SFontAttr other) const noexcept
	{
		return Bold() == other.Bold() && Underline() == other.Underline();
	}

private:
	bool		m_bBoldFont{};		//!< 太字
	bool		m_bUnderLine{};		//!< 下線
};

//! 色属性
struct SColorAttr final {
	enum class Channel { Text, Background };
	constexpr SColorAttr() noexcept = default;
	constexpr SColorAttr(COLORREF text, COLORREF background) noexcept
		: m_cTEXT(text), m_cBACK(background) {}
	[[nodiscard]] constexpr COLORREF Text() const noexcept { return m_cTEXT; }
	[[nodiscard]] constexpr COLORREF Background() const noexcept { return m_cBACK; }
	[[nodiscard]] constexpr COLORREF Value(Channel channel) const noexcept
	{
		return channel == Channel::Text ? Text() : Background();
	}
	[[nodiscard]] constexpr bool operator==(SColorAttr other) const noexcept
	{
		return Text() == other.Text() && Background() == other.Background();
	}

private:
	COLORREF	m_cTEXT{};			//!< 文字色
	COLORREF	m_cBACK{};			//!< 背景色
};

//! 色設定。色・書体ペアの差し替え時は対象外の属性を保持する。
struct ColorInfoBase {
	constexpr ColorInfoBase() noexcept = default;
	constexpr ColorInfoBase(bool visible, SFontAttr font, SColorAttr colors) noexcept
		: m_bDisp(visible), m_sFontAttr(font), m_sColorAttr(colors) {}

	[[nodiscard]] constexpr bool Visible() const noexcept { return m_bDisp; }
	[[nodiscard]] constexpr SFontAttr Font() const noexcept { return m_sFontAttr; }
	[[nodiscard]] constexpr SColorAttr Colors() const noexcept { return m_sColorAttr; }

	void SetVisible(bool value) noexcept { m_bDisp = value; }
	void SetBold(bool value) noexcept { m_sFontAttr = { value, Font().Underline() }; }
	void SetUnderline(bool value) noexcept { m_sFontAttr = { Font().Bold(), value }; }
	void SetColor(SColorAttr::Channel channel, COLORREF value) noexcept
	{
		m_sColorAttr = channel == SColorAttr::Channel::Text
			? SColorAttr{value, Colors().Background()} : SColorAttr{Colors().Text(), value};
	}

private:
	bool		m_bDisp{};			//!< 表示
	SFontAttr	m_sFontAttr;		//!< フォント属性
	SColorAttr	m_sColorAttr;		//!< 色属性
};

//! 名前とインデックス付き色設定
struct ColorInfo : public ColorInfoBase {
	[[nodiscard]] int ColorIndex() const noexcept { return m_nColorIdx; }
	[[nodiscard]] const auto& Name() const noexcept { return m_szName; }

	// Import and keyword reordering move the style, never the identity or
	// localized label of the slot in the shared color array.
	void ApplyStyle(ColorInfoBase style) noexcept { static_cast<ColorInfoBase&>(*this) = style; }
	void SwapStyle(ColorInfo& other) noexcept
	{
		std::swap(static_cast<ColorInfoBase&>(*this), static_cast<ColorInfoBase&>(other));
	}

private:
	friend void GetDefaultColorInfo(ColorInfo*, size_t) noexcept;
	friend void GetDefaultColorInfoName(ColorInfo*, size_t) noexcept;
	int			m_nColorIdx{};		//!< インデックス
	WCHAR		m_szName[64]{};		//!< 名前
};

//デフォルト色設定
void	GetDefaultColorInfo(ColorInfo* pColorInfo, size_t index) noexcept;
void	GetDefaultColorInfoName(ColorInfo* pColorInfo, size_t nIndex) noexcept;
int		GetDefaultColorInfoCount() noexcept;

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           辞書                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//@@@ 2006.04.10 fon ADD-start
const int DICT_ABOUT_LEN = 50; /*!< 辞書の説明の最大長 -1 */
struct KeyHelpInfo {
	[[nodiscard]] bool Enabled() const noexcept { return m_bUse; }
	[[nodiscard]] const auto& Description() const noexcept { return m_szAbout; }
	[[nodiscard]] const SFilePath& Path() const noexcept { return m_szPath; }

	// Keep the legacy inline buffers. Every source of dictionary entries
	// writes the description and path with space for their terminators.
	void Configure(bool enabled, const WCHAR* description, const WCHAR* path) noexcept
	{
		m_bUse = enabled;
		::wcsncpy_s(m_szAbout, description, _TRUNCATE);
		m_szPath.Assign(path);
	}
	void SetPath(const SFilePath& path) noexcept { m_szPath = path; }

private:
	bool		m_bUse{};						//!< 辞書を 使用する/しない
	WCHAR		m_szAbout[DICT_ABOUT_LEN]{};	//!< 辞書の説明(辞書ファイルの1行目から生成)
	SFilePath	m_szPath{};					//!< ファイルパス
};
//@@@ 2006.04.10 fon ADD-end
#endif /* SAKURA_CDOCTYPESETTING_87013082_2E52_4683_8CEE_499218F2D584_H_ */
