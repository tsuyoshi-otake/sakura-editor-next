/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "outline/CFuncInfoArr.h"
#include "outline/CFuncInfo.h"

/*!
	@brief AppendData adds elements and GetNum reflects count.
 */
TEST(CFuncInfoArr, AppendData_IncreasesCount)
{
	CFuncInfoArr arr;
	ASSERT_EQ(0, arr.GetNum());

	auto pInfo1 = std::make_unique<CFuncInfo>(
		CLogicInt(1), CLogicInt(0),
		CLayoutInt(1), CLayoutInt(0),
		L"func1", L"file.cpp", 0);
	arr.AppendData(std::move(pInfo1));
	ASSERT_EQ(1, arr.GetNum());

	auto pInfo2 = std::make_unique<CFuncInfo>(
		CLogicInt(2), CLogicInt(0),
		CLayoutInt(2), CLayoutInt(0),
		L"func2", L"file.cpp", 0);
	arr.AppendData(std::move(pInfo2));
	ASSERT_EQ(2, arr.GetNum());
}

/*!
	@brief AppendData stores retrievable elements via GetAt.
 */
TEST(CFuncInfoArr, AppendData_GetAtReturnsCorrectElement)
{
	CFuncInfoArr arr;

	auto pInfo = std::make_unique<CFuncInfo>(
		CLogicInt(10), CLogicInt(5),
		CLayoutInt(10), CLayoutInt(5),
		L"myFunc", L"test.cpp", FL_OBJ_FUNCTION);
	const auto* original = pInfo.get();
	arr.AppendData(std::move(pInfo));

	const CFuncInfo* pResult = arr.GetAt(0);
	ASSERT_NE(nullptr, pResult);
	ASSERT_EQ(original, pResult);
}

TEST(CFuncInfoArr, ReadersKeepStableImmutableEntriesAcrossAppends)
{
	CFuncInfoArr entries;
	const auto& reader = entries;
	entries.AppendDataLogical(CLogicInt(8), L"one", FL_OBJ_FUNCTION, 3);
	const auto* first = reader.GetAt(0);
	ASSERT_NE(nullptr, first);
	for (int i = 0; i < 32; ++i) {
		entries.AppendData(CLogicInt(9 + i), CLayoutInt(11 + i), L"other", FL_OBJ_CLASS);
	}
	ASSERT_EQ(first, reader.GetAt(0));
	EXPECT_EQ(3, first->m_nDepth);
	EXPECT_EQ(CLogicInt(1), first->m_nFuncColCRLF);
	EXPECT_EQ(CLayoutInt(0), first->m_nFuncColLAYOUT);
	EXPECT_EQ(CLayoutInt(0), first->m_nFuncLineLAYOUT);
	ASSERT_NE(nullptr, reader.GetAt(1));
	EXPECT_EQ(CLayoutInt(1), reader.GetAt(1)->m_nFuncColLAYOUT);
	entries.Empty();
	EXPECT_EQ(nullptr, reader.GetAt(0));
}
