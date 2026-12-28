/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <gtest/gtest.h>

#include <sakura/foundation/CallbackBoundary.h>
#include <exception>
#include <memory>

namespace platform::foundation {
namespace {

struct CallbackFailure final {};
struct RecoveryFailure final {};

TEST(CallbackBoundary, UnwindsBeforeTheOnlyRecoveryAndPreservesTheOuterException)
{
	int calls = 0;
	int failures = 0;
	bool alive = false;
	std::exception_ptr cause;
	const auto result = CallbackBoundary::Invoke([&]() -> std::unique_ptr<int> {
		++calls;
		struct Lifetime final {
			explicit Lifetime(bool& state) : m_state(state) { m_state = true; }
			~Lifetime() { m_state = false; }
		private:
			bool& m_state;
		} guard{ alive };
		throw CallbackFailure{};
	}, [&] {
		++failures;
		EXPECT_FALSE(alive);
		EXPECT_FALSE(CallbackBoundary::Try([] { throw 7; }));
		cause = std::current_exception();
		return std::make_unique<int>(19);
	});
	ASSERT_NE(nullptr, result);
	EXPECT_EQ(19, *result);
	EXPECT_EQ(1, calls);
	EXPECT_EQ(1, failures);
	ASSERT_TRUE(cause);
	EXPECT_THROW(std::rethrow_exception(cause), CallbackFailure);
	EXPECT_FALSE(std::current_exception());
}

TEST(CallbackBoundary, PreservesBorrowedResultsAndDoesNotRetryThrowingRecovery)
{
	int first = 1;
	int second = 2;
	int& borrowed = CallbackBoundary::Invoke(
		[&]() -> int& { return first; },
		[&]() -> int& { return second; });
	EXPECT_EQ(&first, &borrowed);
	borrowed = 7;
	EXPECT_EQ(7, first);
	EXPECT_EQ(2, second);
	int attempts = 0;
	EXPECT_THROW(CallbackBoundary::Invoke([] { throw CallbackFailure{}; }, [&] {
		++attempts;
		throw RecoveryFailure{};
	}), RecoveryFailure);
	EXPECT_EQ(1, attempts);
	EXPECT_TRUE(CallbackBoundary::Try([&] { ++attempts; }));
	EXPECT_EQ(2, attempts);
}

} // namespace
} // namespace platform::foundation
