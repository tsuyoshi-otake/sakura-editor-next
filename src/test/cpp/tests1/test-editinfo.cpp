/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <string>
#include <Windows.h>

#include "basis/EditInfo.h"

/*!
 * 同型との等価比較
 *
 * @param rhs 比較対象
 * @retval true 等しい
 * @retval false 等しくない
 */
bool operator == (const EditInfo& lhs, const EditInfo& rhs) noexcept {
	if (&lhs == &rhs) return true;
	return 0 == wcscmp(lhs.Path(), rhs.Path())
		&& lhs.Encoding() == rhs.Encoding()
		&& lhs.HasBom() == rhs.HasBom()
		&& 0 == wcscmp(lhs.DocType(), rhs.DocType())
		&& lhs.TypeId() == rhs.TypeId()
		&& lhs.ViewOrigin().y == rhs.ViewOrigin().y
		&& lhs.ViewOrigin().x == rhs.ViewOrigin().x
		&& lhs.Caret() == rhs.Caret()
		&& lhs.IsModified() == rhs.IsModified()
		&& lhs.IsGrep() == rhs.IsGrep()
		&& 0 == wcscmp(lhs.GrepKey(), rhs.GrepKey())
		&& lhs.IsDebug() == rhs.IsDebug()
		&& 0 == wcscmp(lhs.Bookmarks(), rhs.Bookmarks())
		&& lhs.WindowSize().cx == rhs.WindowSize().cx
		&& lhs.WindowSize().cy == rhs.WindowSize().cy
		&& lhs.WindowOrigin().x == rhs.WindowOrigin().x
		&& lhs.WindowOrigin().y == rhs.WindowOrigin().y;
}

/*!
 * 同型との否定の等価比較
 *
 * @param rhs 比較対象
 * @retval true 等しくない
 * @retval false 等しい
 */
bool operator != (const EditInfo& lhs, const EditInfo& rhs) noexcept
{
	return !(lhs == rhs);
}

/*!
 * @brief 等価比較演算子のテスト
 *  初期値同士の等価比較を行う
 */
TEST(EditInfo, operatorEqualSame)
{
	EditInfo value, other;
	ASSERT_EQ(value, other);
}

/*!
 * @brief 等価比較演算子のテスト
 *  自分自身との等価比較を行う
 */
TEST(EditInfo, operatorEqualBySelf)
{
	EditInfo value;
	ASSERT_EQ(value, value);
}

/*!
 * @brief 否定の等価比較演算子のテスト
 *  メンバの値を変えて、等価比較を行う
 *
 *  合格条件：メンバの値が1つでも違ったら不一致を検出できること。
 */
TEST(EditInfo, operatorNotEqual)
{
	EditInfo value, other;

	const auto expectChange = [&] {
		EXPECT_NE(value, other);
		value = other;
	};
	ASSERT_TRUE(value.TrySetPath(L"test"));
	expectChange();
	value.SetEncoding(CODE_JIS, other.HasBom());
	expectChange();
	value.SetEncoding(other.Encoding(), !other.HasBom());
	expectChange();
	value.SetDocType(L"test");
	expectChange();
	value.SetTypeId(1234);
	expectChange();
	value.SetViewOrigin({ CLayoutInt(1234), other.ViewOrigin().y });
	expectChange();
	value.SetViewOrigin({ other.ViewOrigin().x, CLayoutInt(1234) });
	expectChange();
	value.SetCaret({ 1234, 5678 });
	expectChange();
	value.SetModified(!other.IsModified());
	expectChange();
	value.SetWindowMode(!other.IsGrep(), other.GrepKey(), other.IsDebug());
	expectChange();
	value.SetWindowMode(other.IsGrep(), L"test", other.IsDebug());
	expectChange();
	value.SetWindowMode(other.IsGrep(), other.GrepKey(), !other.IsDebug());
	expectChange();
	value.SetBookmarks(L"test");
	expectChange();
	value.SetWindowSize({ 1234, other.WindowSize().cy });
	expectChange();
	value.SetWindowSize({ other.WindowSize().cx, 1234 });
	expectChange();
	value.SetWindowOrigin({ 1234, other.WindowOrigin().y });
	expectChange();
	value.SetWindowOrigin({ other.WindowOrigin().x, 1234 });
	expectChange();
}

TEST(EditInfo, PathRejectsTruncationAndRetainsLastRepresentableValue)
{
	EditInfo value;
	const std::wstring maximum(EditInfo::PathCapacity - 1, L'x');
	ASSERT_TRUE(value.TrySetPath(maximum));
	EXPECT_FALSE(value.TrySetPath(maximum + L"x"));
	EXPECT_FALSE(value.TrySetPath(std::wstring_view(L"ab\0cd", 5)));
	EXPECT_EQ(maximum, value.Path());
	ASSERT_TRUE(value.TrySetPath(std::wstring_view(value.Path()).substr(1)));
	EXPECT_EQ(maximum.substr(1), value.Path());
}

/*!
 * @brief 等価比較演算子のテスト
 *  期待結果EQ,期待結果NEでは判定できない、逆条件のテストを行う
 */
TEST(EditInfo, operatorEqualAndNotEqual)
{
	// 初期値同士の比較(等価になる)
	EditInfo v1, v2;

	EXPECT_TRUE(v1 == v2);
	EXPECT_FALSE(v1 != v2);

	// 初期値と値を変えた値の比較(不一致になる)
	v2.SetWindowOrigin({ v2.WindowOrigin().x, 1234 });
	EXPECT_FALSE(v1 == v2);
	EXPECT_TRUE(v1 != v2);
}
