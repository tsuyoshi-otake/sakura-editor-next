/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "basis/EditInfo.h"

namespace {
template<size_t N>
void StoreText(wchar_t (&buffer)[N], std::wstring_view value) noexcept
{
	const auto length = value.size() < N ? value.size() : N - 1;
	if (length) std::char_traits<wchar_t>::move(buffer, value.data(), length);
	buffer[length] = 0;
}
}

EditInfo::EditInfo() noexcept
{
}

bool EditInfo::TrySetPath(std::wstring_view path) noexcept
{
	if (path.size() >= PathCapacity || path.find(L'\0') != std::wstring_view::npos) return false;
	StoreText(m_szPath, path);
	return true;
}

void EditInfo::SetEncoding(ECodeType encoding, bool bom) noexcept
{
	m_nCharCode = encoding;
	m_bBom = bom;
}

void EditInfo::SetDocType(std::wstring_view name) noexcept
{
	StoreText(m_szDocType, name);
}

void EditInfo::SetViewOrigin(const CLayoutPoint& origin) noexcept
{
	m_nViewLeftCol = origin.x;
	m_nViewTopLine = origin.y;
}

void EditInfo::SetWindowMode(bool grep, std::wstring_view key, bool debug) noexcept
{
	m_bIsGrep = grep;
	StoreText(m_szGrepKey, key);
	m_bIsDebug = debug;
}

void EditInfo::SetBookmarks(std::wstring_view marks) noexcept
{
	StoreText(m_szMarkLines, marks);
}

void EditInfo::SetWindowSize(SIZE size) noexcept
{
	m_nWindowSizeX = size.cx;
	m_nWindowSizeY = size.cy;
}

void EditInfo::SetWindowOrigin(POINT origin) noexcept
{
	m_nWindowOriginX = origin.x;
	m_nWindowOriginY = origin.y;
}
