/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <gtest/gtest.h>

#include <type_traits>
#include <utility>

namespace test_support {

//! Tests expecting delivery must distinguish admission failure from a
//! notification timeout. The returned token owns exactly one cancellation.
template<class Service, class Observer>
[[nodiscard]] auto Observe(Service& service, Observer&& callback)
{
	auto token = [&] {
		if constexpr (requires { service.ObserveChanges(std::forward<Observer>(callback)); }) {
			return service.ObserveChanges(std::forward<Observer>(callback));
		} else {
			return service.Observe(std::forward<Observer>(callback));
		}
	}();
	static_assert(!std::is_copy_constructible_v<decltype(token)>);
	static_assert(std::is_nothrow_destructible_v<decltype(token)>);
	if constexpr (requires { token.IsActive(); }) {
		EXPECT_TRUE(token.IsActive());
	} else {
		EXPECT_TRUE(static_cast<bool>(token));
	}
	return token;
}

} // namespace test_support
