/*! @file */
/*
	2008.05.18 kobake CShareData から分離
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CTAGJUMPMANAGER_487A43FC_EB78_44CF_B1E4_6FD78EF1F35A_H_
#define SAKURA_CTAGJUMPMANAGER_487A43FC_EB78_44CF_B1E4_6FD78EF1F35A_H_
#pragma once

#include "basis/SakuraBasis.h"
#include "config/maxdata.h"
#include "cxx/WindowMessage.hpp"
#include "util/StaticType.h"
#include <optional>

// The referring window is a borrowed identity, checked by the receiving
// command before use. The logical position belongs to that same window.
class TagJump final {
public:
	TagJump() = default;
	TagJump(cxx::WindowMessage::Handle source, CLogicPoint position) noexcept
		: m_source(source), m_position(position) {}
	[[nodiscard]] cxx::WindowMessage::Handle Source() const noexcept { return m_source; }
	[[nodiscard]] const CLogicPoint& Position() const noexcept { return m_position; }

private:
	cxx::WindowMessage::Handle m_source{};
	CLogicPoint m_position;
};

// Shared-memory layout: preserve field order, sizes and the historical
// convention that the first push stores the entry at slot one.
struct SShare_TagJump {
	void Reset() noexcept;
	void Push(TagJump item) noexcept;
	[[nodiscard]] std::optional<TagJump> Pop() noexcept;
	[[nodiscard]] int Count() const noexcept { return m_TagJumpNum; }
	[[nodiscard]] int Top() const noexcept { return m_TagJumpTop; }
	[[nodiscard]] int KeywordCount() const noexcept { return m_aTagJumpKeywords.size(); }
	[[nodiscard]] bool IgnoreCase() const noexcept { return m_bTagJumpICase != FALSE; }
	[[nodiscard]] bool PartialMatch() const noexcept { return m_bTagJumpPartialMatch != FALSE; }
	void SetMatchOptions(bool ignoreCase, bool partialMatch) noexcept;

private:
	friend class CRecentTagjumpKeyword;
	friend class CShareData_IO;
	using ATagJumpKeywords = StaticVector<StaticString<_MAX_PATH>, MAX_TAGJUMP_KEYWORD>;

	int m_TagJumpNum{};
	int m_TagJumpTop{};
	TagJump m_TagJump[MAX_TAGJUMPNUM]{};
	ATagJumpKeywords m_aTagJumpKeywords{};
	BOOL m_bTagJumpICase{};
	BOOL m_bTagJumpPartialMatch{};
};
#endif /* SAKURA_CTAGJUMPMANAGER_487A43FC_EB78_44CF_B1E4_6FD78EF1F35A_H_ */
