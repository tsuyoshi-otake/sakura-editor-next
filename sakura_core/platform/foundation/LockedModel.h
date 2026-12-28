/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <ranges>
#include <type_traits>
#include <utility>

namespace platform::foundation {

//! One synchronous transaction over a privately owned model. Read only gives
//! access to a const model. Return owned values, never retain aliases in a
//! capture or a result. Run user code and destroy retired callbacks afterwards,
//! since either can re-enter the owner. The mutex is non-recursive.
template<class Model>
class LockedModel final {
public:
	template<class Action>
	auto Read(Action&& action) const
	{
		return Apply(m_model, std::forward<Action>(action));
	}

	template<class Action>
	auto Write(Action&& action)
	{
		return Apply(m_model, std::forward<Action>(action));
	}

private:
	template<class View, class Action>
	auto Apply(View& model, Action&& action) const
	{
		using Result = std::invoke_result_t<Action, View&>;
		static_assert(!std::is_reference_v<std::unwrap_reference_t<std::remove_cv_t<Result>>>
			&& !std::is_pointer_v<Result> && !std::ranges::borrowed_range<Result>
			&& !std::input_or_output_iterator<Result>, "Return an owned model snapshot");
		const std::lock_guard lock(*m_mutex);
		return std::invoke(std::forward<Action>(action), model);
	}

	// The lock has independent constness. Neither the model nor its lock
	// can move or be shared with another owner after construction.
	const std::unique_ptr<std::mutex> m_mutex = std::make_unique<std::mutex>();
	Model m_model{};
};

} // namespace platform::foundation
