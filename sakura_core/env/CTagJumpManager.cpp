/*! @file */
/*
	2008.05.18 kobake CShareData から分離
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "env/CTagJumpManager.h"

void SShare_TagJump::Reset() noexcept
{
	m_TagJumpNum = 0;
	m_TagJumpTop = 0;
	m_aTagJumpKeywords.clear();
	SetMatchOptions(false, false);
}

void SShare_TagJump::SetMatchOptions(bool ignoreCase, bool partialMatch) noexcept
{
	m_bTagJumpICase = ignoreCase;
	m_bTagJumpPartialMatch = partialMatch;
}

// 2004.06.22 Moca 一杯になったら一番古い情報を削除しそこに新しい情報を入れる
void SShare_TagJump::Push(TagJump item) noexcept
{
	const int next = (m_TagJumpTop + 1) % MAX_TAGJUMPNUM;
	m_TagJump[next] = item;
	m_TagJumpTop = next;
	if (m_TagJumpNum < MAX_TAGJUMPNUM) ++m_TagJumpNum;
}

std::optional<TagJump> SShare_TagJump::Pop() noexcept
{
	if (m_TagJumpNum <= 0) return std::nullopt;
	const auto item = m_TagJump[m_TagJumpTop];
	m_TagJumpTop = (m_TagJumpTop + MAX_TAGJUMPNUM - 1) % MAX_TAGJUMPNUM;
	--m_TagJumpNum;
	return item;
}
