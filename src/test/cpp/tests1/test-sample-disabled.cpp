/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <gtest/gtest-spi.h>

// 失敗例そのものを実行し、失敗の種類と診断を検証する。
// fixture 名、別名、個別テストのいずれにも無効化用の接頭辞は不要。
class FailureExample : public ::testing::Test {};

TEST_F(FailureExample, NonfatalEquality)
{
	EXPECT_NONFATAL_FAILURE(EXPECT_EQ(4, 1 + 2), "1 + 2");
}

TEST_F(FailureExample, FatalEquality)
{
	EXPECT_FATAL_FAILURE(ASSERT_EQ(4, 1 + 2), "1 + 2");
}

using AliasedFailureExample = FailureExample;

TEST_F(AliasedFailureExample, NonfatalFailureContinues)
{
	bool continued = false;
	EXPECT_NONFATAL_FAILURE({
		EXPECT_EQ(4, 1 + 2);
		continued = true;
	}, "1 + 2");
	EXPECT_TRUE(continued);
}

TEST_F(AliasedFailureExample, FatalFailureStops)
{
	EXPECT_FATAL_FAILURE({
		ASSERT_EQ(4, 1 + 2);
		ADD_FAILURE() << "unreachable";
	}, "1 + 2");
}

TEST(FailureExampleWithoutFixture, CustomDiagnostic)
{
	EXPECT_NONFATAL_FAILURE(EXPECT_EQ(4, 1 + 2) << "incorrect sum", "incorrect sum");
}
